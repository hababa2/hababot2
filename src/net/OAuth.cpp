#include "net/OAuth.hpp"

#include "media/Badges.hpp"
#include "core/Config.hpp"
#include "core/TaskPool.hpp"
#include "twitch/TwitchBot.hpp"
#include "ui/Window.hpp"

#include "cpr/cpr.h"

#include "boost/asio/ip/tcp.hpp"
#include "boost/asio/steady_timer.hpp"
#include "boost/beast/core.hpp"
#include "boost/beast/http.hpp"

#include <algorithm>
#include <chrono>
#include <iostream>
#include <vector>

#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#include <bcrypt.h>

#pragma comment(lib, "bcrypt.lib")

using json = nlohmann::json;

namespace beast = boost::beast;
namespace http = beast::http;
namespace net = boost::asio;
using tcp = boost::asio::ip::tcp;

namespace
{
	std::mutex listenerMtx;
	net::io_context* activeListenerIoc = nullptr;
	tcp::acceptor* activeAcceptor = nullptr;
	constexpr int OAuthHttpTimeoutMs = 10000;
}

std::mutex OAuth::identityMtx;
std::string OAuth::broadcasterId;
std::string OAuth::clientId = "or5qfnj2finuzd3120a42rlfx9tcyc";
std::string OAuth::channelName;
std::string OAuth::pendingState;

std::atomic<AuthState> OAuth::authState = AuthState::NotConnected;
std::mutex OAuth::errorMtx;
std::string OAuth::authErrorMessage;

std::thread OAuth::oauthThread;
std::atomic<bool> OAuth::cancelRequested{ false };
std::atomic<bool> OAuth::needsReauth{ false };

std::atomic<RewardCreateState> OAuth::earlyBirdCreateState{ RewardCreateState::Idle };
std::mutex OAuth::earlyBirdStatusMtx;
std::string OAuth::earlyBirdCreateStatus;

std::string OAuth::GenerateRandomHex(size_t numBytes)
{
	std::vector<BYTE> bytes(numBytes, 0);
	if (!BCRYPT_SUCCESS(BCryptGenRandom(nullptr, bytes.data(), static_cast<ULONG>(bytes.size()), BCRYPT_USE_SYSTEM_PREFERRED_RNG)))
	{
		for (size_t i = 0; i < bytes.size(); ++i)
		{
			bytes[i] = static_cast<BYTE>((std::chrono::steady_clock::now().time_since_epoch().count() >> ((i % 8) * 4)) ^ (i * 131));
		}
	}

	static constexpr char hexDigits[] = "0123456789abcdef";
	std::string out;
	out.reserve(numBytes * 2);
	for (BYTE b : bytes)
	{
		out.push_back(hexDigits[b >> 4]);
		out.push_back(hexDigits[b & 0x0F]);
	}
	return out;
}

void OAuth::SetAuthError(const std::string& msg)
{
	std::lock_guard<std::mutex> lock(errorMtx);
	authErrorMessage = msg;
}

std::string OAuth::GetAuthError()
{
	std::lock_guard<std::mutex> lock(errorMtx);
	return authErrorMessage;
}

bool OAuth::HasAllRequiredScopes(const nlohmann::json& validateJson)
{
	static const std::vector<std::string> requiredScopes = {
		"bits:read",
		"chat:read",
		"chat:edit",
		"user:bot",
		"user:read:chat",
		"channel:read:hype_train",
		"channel:read:redemptions",
		"channel:read:subscriptions",
		"channel:read:vips",
		"channel:manage:redemptions",
		"moderation:read",
		"moderator:read:chatters",
		"moderator:read:followers",
		"moderator:read:shoutouts",
		"moderator:manage:banned_users",
		"moderator:manage:chat_messages",
	};

	if (!validateJson.contains("scopes") || !validateJson["scopes"].is_array())
	{
		return false;
	}

	const auto& granted = validateJson["scopes"];
	for (const std::string& req : requiredScopes)
	{
		bool found = false;
		for (const auto& s : granted)
		{
			if (s.is_string() && s.get<std::string>() == req)
			{
				found = true;
				break;
			}
		}
		if (!found) { return false; }
	}
	return true;
}

std::string OAuth::GetOAuthUrl()
{
	static const std::string redirectUri = "http://localhost:3000/";
	static const std::string scopes =
		"bits:read+"
		"chat:read+"
		"chat:edit+"
		"user:bot+"
		"user:read:chat+"
		"channel:read:hype_train+"
		"channel:read:redemptions+"
		"channel:read:subscriptions+"
		"channel:read:vips+"
		"channel:manage:redemptions+"
		"moderation:read+"
		"moderator:read:chatters+"
		"moderator:read:followers+"
		"moderator:read:shoutouts+"
		"moderator:manage:banned_users+"
		"moderator:manage:chat_messages";

	std::string state;
	std::string cid;
	{
		std::lock_guard<std::mutex> lock(identityMtx);
		state = pendingState;
		cid = clientId;
	}

	std::string url = "https://id.twitch.tv/oauth2/authorize?client_id=" + cid +
		"&redirect_uri=" + redirectUri + "&response_type=token&force_verify=true&scope=" + scopes;
	if (!state.empty())
	{
		url += "&state=" + state;
	}
	return url;
}

void OAuth::OpenAuthUrlInBrowser()
{
	Window::OpenUrl(GetOAuthUrl());
}

void OAuth::Reconnect()
{
	Config::showSettings = false;
	earlyBirdCreateState.store(RewardCreateState::Idle);
	needsReauth.store(false);
	StartOAuthFlow();
}

bool OAuth::TryRestoreSession()
{
	if (!Valid())
	{
		authState.store(AuthState::NotConnected);
		return false;
	}

	ValidationResult res = ValidateAndExtractUserData();
	if (res == ValidationResult::Valid)
	{
		Badges::LoadBadgeMappings(AccessToken(), ClientId(), ChannelName());
		authState.store(AuthState::Connected);
		std::cout << "[SYSTEM] Saved access token is valid for channel: " << ChannelName() << '\n';
		return true;
	}

	if (res == ValidationResult::Unauthorized)
	{
		std::cout << "[SYSTEM] Saved access token expired or invalid.\n";
		{
			std::lock_guard<std::mutex> lock(Config::mtx);
			Config::data.oauthAccessToken.clear();
		}
		Config::Save();
		SetAuthError("Your Twitch session expired. Please reconnect your account.");
		authState.store(AuthState::Failed);
		return false;
	}

	std::cout << "[SYSTEM] Could not reach Twitch to validate saved session (network error).\n";
	SetAuthError("Could not reach Twitch to verify your saved session. Check your internet connection and retry.");
	authState.store(AuthState::Failed);
	return false;
}

void OAuth::StartOAuthFlow()
{
	if (authState.load() == AuthState::WaitingForBrowser) { return; }

	if (oauthThread.joinable())
	{
		oauthThread.join();
	}

	std::string state = GenerateRandomHex(16);
	std::string csrf = GenerateRandomHex(16);
	{
		std::lock_guard<std::mutex> lock(identityMtx);
		pendingState = state;
	}

	cancelRequested.store(false);
	SetAuthError("");
	authState.store(AuthState::WaitingForBrowser);

	oauthThread = std::thread([state, csrf]() {
		std::optional<std::string> newToken = CatchOAuthToken(state, csrf);

		if (cancelRequested.load())
		{
			authState.store(AuthState::NotConnected);
			return;
		}

		if (!newToken || newToken->empty())
		{
			if (GetAuthError().empty())
			{
				SetAuthError("Twitch authorization was cancelled or timed out. Try again.");
			}
			authState.store(AuthState::Failed);
			return;
		}

		{
			std::lock_guard<std::mutex> lock(Config::mtx);
			Config::data.oauthAccessToken = *newToken;
		}
		Config::Save();

		if (ValidateAndExtractUserData() != ValidationResult::Valid)
		{
			{
				std::lock_guard<std::mutex> lock(Config::mtx);
				Config::data.oauthAccessToken.clear();
			}
			Config::Save();
			SetAuthError("Received a token from Twitch, but validation failed. Please try again.");
			authState.store(AuthState::Failed);
			return;
		}

		OAuth::needsReauth.store(false);

		Badges::LoadBadgeMappings(AccessToken(), ClientId(), ChannelName());
		authState.store(AuthState::Connected);
		std::cout << "[SYSTEM] Authentication successful for channel: " << ChannelName() << '\n';

		TwitchBot::RequestReconnect();
		Window::BringToFront();
	});
}

void OAuth::CancelOAuthFlow()
{
	cancelRequested.store(true);

	{
		std::lock_guard<std::mutex> lock(listenerMtx);
		if (activeListenerIoc)
		{
			net::post(*activeListenerIoc, []() {
				std::lock_guard<std::mutex> inner(listenerMtx);
				if (activeAcceptor && activeAcceptor->is_open())
				{
					boost::system::error_code ec;
					activeAcceptor->close(ec);
				}
			});
			activeListenerIoc->stop();
		}
	}

	if (authState.load() == AuthState::WaitingForBrowser)
	{
		authState.store(AuthState::NotConnected);
	}
}

void OAuth::Shutdown()
{
	CancelOAuthFlow();
	if (oauthThread.joinable())
	{
		oauthThread.join();
	}
}

OAuth::ValidationResult OAuth::ValidateAndExtractUserData()
{
	const std::string token = AccessToken();
	if (token.empty()) { return ValidationResult::Unauthorized; }

	cpr::Response r = cpr::Get(
		cpr::Url{ "https://id.twitch.tv/oauth2/validate" },
		cpr::Header{ { "Authorization", "OAuth " + token } },
		cpr::Timeout{ OAuthHttpTimeoutMs }
	);

	if (r.status_code == 200)
	{
		try
		{
			json j = json::parse(r.text);
			if (!j.is_object()) { return ValidationResult::NetworkError; }

			OAuth::needsReauth.store(!HasAllRequiredScopes(j));
			std::string login = (j.contains("login") && j["login"].is_string()) ? j["login"].get<std::string>() : "";
			std::string userId = (j.contains("user_id") && j["user_id"].is_string()) ? j["user_id"].get<std::string>() : "";
			if (login.empty() || userId.empty())
			{
				return ValidationResult::Unauthorized;
			}

			{
				std::lock_guard<std::mutex> lock(identityMtx);
				channelName = std::move(login);
				broadcasterId = std::move(userId);
			}
			return ValidationResult::Valid;
		}
		catch (...)
		{
			return ValidationResult::NetworkError;
		}
	}

	if (r.status_code == 401)
	{
		needsReauth.store(true);
		return ValidationResult::Unauthorized;
	}

	return ValidationResult::NetworkError;
}

std::optional<std::string> OAuth::CatchOAuthToken(const std::string& expectedState, const std::string& csrfToken)
{
	try
	{
		net::io_context ioc;
		tcp::acceptor acceptor(ioc, { net::ip::make_address("127.0.0.1"), 3000 });

		{
			std::lock_guard<std::mutex> lock(listenerMtx);
			activeListenerIoc = &ioc;
			activeAcceptor = &acceptor;
		}

		struct ListenerGuard
		{
			~ListenerGuard()
			{
				std::lock_guard<std::mutex> lock(listenerMtx);
				activeAcceptor = nullptr;
				activeListenerIoc = nullptr;
			}
		} guard;

		OpenAuthUrlInBrowser();
		std::cout << "[OAuth] Waiting for Twitch authentication in browser...\n";

		std::optional<std::string> capturedToken;
		bool authDenied = false;

		std::function<void()> doAccept;
		doAccept = [&]() {
			if (capturedToken.has_value() || authDenied || cancelRequested.load() || !acceptor.is_open())
			{
				ioc.stop();
				return;
			}

			auto stream = std::make_shared<beast::tcp_stream>(ioc);
			acceptor.async_accept(stream->socket(), [&, stream](boost::system::error_code acceptEc) {
				if (acceptEc || cancelRequested.load())
				{
					ioc.stop();
					return;
				}

				stream->expires_after(std::chrono::seconds(5));
				auto buffer = std::make_shared<beast::flat_buffer>();
				auto req = std::make_shared<http::request<http::string_body>>();

				http::async_read(*stream, *buffer, *req, [&, stream, buffer, req](beast::error_code readEc, size_t) {
					if (readEc)
					{
						doAccept();
						return;
					}

					auto res = std::make_shared<http::response<http::string_body>>(http::status::ok, req->version());
					res->set(http::field::server, "Hababot2-OAuth");
					res->keep_alive(false);

					const std::string target = std::string(req->target());

					auto isValidLocalOrigin = [&]() -> bool {
						auto originIt = req->find(http::field::origin);
						if (originIt == req->end()) { return true; }
						std::string_view origin = originIt->value();
						return origin == "http://localhost:3000" || origin == "http://127.0.0.1:3000";
					};

					if (req->method() == http::verb::get && (target == "/" || target.rfind("/?", 0) == 0))
					{
						res->set(http::field::content_type, "text/html; charset=utf-8");
						res->set(http::field::cache_control, "no-store");
						res->body() =
							"<!DOCTYPE html>"
							"<html><head><title>Hababot2 - Twitch Login</title>"
							"<style>"
							"body{background:#121215;color:#efeff1;font-family:system-ui,sans-serif;display:flex;align-items:center;justify-content:center;height:100vh;margin:0;}"
							".card{background:#1c1c21;padding:32px 40px;border-radius:12px;text-align:center;max-width:420px;}"
							"h2{margin:0 0 8px;} p{margin:0;color:#adadb8;}"
							"</style>"
							"</head><body>"
							"<div class=\"card\" id=\"msg\"><h2>Connecting to Hababot2...</h2><p>Finishing Twitch authorization.</p></div>"
							"<script>"
							"const hashParams = new URLSearchParams(window.location.hash.substring(1));"
							"const queryParams = new URLSearchParams(window.location.search);"
							"const token = hashParams.get('access_token');"
							"const state = hashParams.get('state') || queryParams.get('state') || '';"
							"const err = queryParams.get('error') || hashParams.get('error');"
							"const csrf = '" + csrfToken + "';"
							"if (token) {"
							"  fetch('/token', { method: 'POST', headers: { 'X-Hababot-CSRF': csrf, 'X-Hababot-State': state }, body: token }).then((r) => {"
							"    if (r.ok) {"
							"      document.getElementById('msg').innerHTML = \"<h2 style='color:#4ade80;'>Twitch Connected!</h2><p>You can close this tab and return to Hababot2.</p>\";"
							"    } else {"
							"      document.getElementById('msg').innerHTML = \"<h2 style='color:#f87171;'>Security Check Failed</h2><p>State mismatch. Please retry from Hababot2.</p>\";"
							"    }"
							"  });"
							"} else {"
							"  fetch('/denied', { method: 'POST', headers: { 'X-Hababot-CSRF': csrf }, body: err || 'denied' }).finally(() => {"
							"    document.getElementById('msg').innerHTML = \"<h2 style='color:#f87171;'>Authorization Cancelled</h2><p>You can close this tab and try again in Hababot2.</p>\";"
							"  });"
							"}"
							"</script>"
							"</body></html>";
					}
					else if (req->method() == http::verb::post && target == "/token")
					{
						auto csrfIt = req->find("X-Hababot-CSRF");
						auto stateIt = req->find("X-Hababot-State");
						const bool csrfOk = (csrfIt != req->end() && csrfIt->value() == csrfToken);
						const bool stateOk = (stateIt != req->end() && stateIt->value() == expectedState);

						if (isValidLocalOrigin() && csrfOk && stateOk && !req->body().empty())
						{
							capturedToken = req->body();
							res->set(http::field::content_type, "text/plain");
							res->body() = "ok";
						}
						else
						{
							res->result(http::status::forbidden);
							res->set(http::field::content_type, "text/plain");
							res->body() = "invalid state or csrf";
						}
					}
					else if (req->method() == http::verb::post && target == "/denied")
					{
						auto csrfIt = req->find("X-Hababot-CSRF");
						if (isValidLocalOrigin() && csrfIt != req->end() && csrfIt->value() == csrfToken)
						{
							authDenied = true;
							SetAuthError("Twitch authorization was denied in the browser.");
							res->set(http::field::content_type, "text/plain");
							res->body() = "ok";
						}
						else
						{
							res->result(http::status::forbidden);
						}
					}
					else
					{
						res->result(http::status::not_found);
					}

					res->prepare_payload();
					http::async_write(*stream, *res, [&, stream, res](beast::error_code, size_t) {
						boost::system::error_code shutdownEc;
						stream->socket().shutdown(tcp::socket::shutdown_send, shutdownEc);
						if (capturedToken.has_value() || authDenied || cancelRequested.load())
						{
							boost::system::error_code closeEc;
							acceptor.close(closeEc);
							ioc.stop();
						}
						else
						{
							doAccept();
						}
					});
				});
			});
		};

		net::steady_timer flowTimeout(ioc, std::chrono::minutes(5));
		flowTimeout.async_wait([&](boost::system::error_code ec) {
			if (!ec)
			{
				boost::system::error_code closeEc;
				acceptor.close(closeEc);
				ioc.stop();
			}
		});

		doAccept();
		ioc.run();

		return capturedToken;
	}
	catch (const std::exception& e)
	{
		SetAuthError(std::string("Could not start local login listener on port 3000: ") + e.what());
		std::cerr << "[OAuth] Local Server Error: " << e.what() << '\n';
		return std::nullopt;
	}
}

void OAuth::SetEarlyBirdStatus(RewardCreateState state, std::string msg)
{
	{
		std::lock_guard<std::mutex> lock(earlyBirdStatusMtx);
		earlyBirdCreateStatus = std::move(msg);
	}
	OAuth::earlyBirdCreateState.store(state);
}

std::string OAuth::GetEarlyBirdCreateStatus()
{
	std::lock_guard<std::mutex> lock(earlyBirdStatusMtx);
	return earlyBirdCreateStatus;
}

void OAuth::CreateEarlyBirdRewardAsync(int cost)
{
	if (earlyBirdCreateState.load() == RewardCreateState::Creating) { return; }

	const std::string token = AccessToken();
	const std::string bid = BroadcasterId();
	const std::string cid = ClientId();

	if (token.empty() || bid.empty())
	{
		SetEarlyBirdStatus(RewardCreateState::Error, "Connect your Twitch account first.");
		return;
	}

	cost = std::clamp(cost, 1, 1000000);
	SetEarlyBirdStatus(RewardCreateState::Creating, "Creating reward on Twitch...");

	TaskPool::Post([token, bid, cid, cost]() {
		if (TaskPool::IsShuttingDown()) { return; }

		nlohmann::json body = {
			{ "title", "Early Bird" },
			{ "cost", cost },
			{ "prompt", "Claim 1st, 2nd, or 3rd Early Bird for this stream!" },
			{ "is_max_per_stream_enabled", true },
			{ "max_per_stream", 3 },
			{ "is_max_per_user_per_stream_enabled", true },
			{ "max_per_user_per_stream", 1 }
		};

		cpr::Response r = cpr::Post(
			cpr::Url{ "https://api.twitch.tv/helix/channel_points/custom_rewards?broadcaster_id=" + bid },
			cpr::Header{
				{ "Authorization", "Bearer " + token },
				{ "Client-Id", cid },
				{ "Content-Type", "application/json" }
			},
			cpr::Body{ body.dump() },
			cpr::Timeout{ OAuthHttpTimeoutMs }
		);

		if (TaskPool::IsShuttingDown()) { return; }

		if (r.status_code == 200)
		{
			{
				std::lock_guard<std::mutex> lock(Config::mtx);
				Config::data.showEarlyBirdBar = true;
				Config::data.hasSavedEarlyBirdBar = true;
			}
			Config::Save();
			SetEarlyBirdStatus(RewardCreateState::Success, "Created \"Early Bird\" reward on Twitch!");
		}
		else if (r.status_code == 400 && r.text.find("DUPLICATE_REWARD") != std::string::npos)
		{
			{
				std::lock_guard<std::mutex> lock(Config::mtx);
				Config::data.showEarlyBirdBar = true;
				Config::data.hasSavedEarlyBirdBar = true;
			}
			Config::Save();
			SetEarlyBirdStatus(RewardCreateState::Success, "An \"Early Bird\" reward already exists on your channel.");
		}
		else if (r.status_code == 401)
		{
			SetEarlyBirdStatus(RewardCreateState::Error, "Missing permission — reconnect Twitch to grant reward access.");
		}
		else if (r.status_code == 403)
		{
			SetEarlyBirdStatus(RewardCreateState::Error, "Channel Points rewards require Twitch Affiliate or Partner.");
		}
		else
		{
			SetEarlyBirdStatus(RewardCreateState::Error, "Twitch returned HTTP " + std::to_string(r.status_code) + ".");
		}
	});
}

bool OAuth::Valid()
{
	std::lock_guard<std::mutex> lock(Config::mtx);
	return !Config::data.oauthAccessToken.empty();
}

std::string OAuth::ChannelName()
{
	std::lock_guard<std::mutex> lock(identityMtx);
	return channelName;
}

std::string OAuth::BroadcasterId()
{
	std::lock_guard<std::mutex> lock(identityMtx);
	return broadcasterId;
}

std::string OAuth::ClientId()
{
	std::lock_guard<std::mutex> lock(identityMtx);
	return clientId;
}

std::string OAuth::AccessToken()
{
	std::lock_guard<std::mutex> lock(Config::mtx);
	return Config::data.oauthAccessToken;
}
