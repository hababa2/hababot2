#include "OAuth.hpp"
#include "Badges.hpp"
#include "Config.hpp"
#include "Window.hpp"

#include "json.hpp"
#include "cpr/cpr.h"

#include "boost/beast/core.hpp"
#include "boost/beast/http.hpp"
#include "boost/asio/ip/tcp.hpp"

#include <shellapi.h>
#include <iostream>

using json = nlohmann::json;

namespace beast = boost::beast;
namespace http = beast::http;
namespace net = boost::asio;
using tcp = boost::asio::ip::tcp;

namespace
{
	std::mutex acceptorMtx;
	tcp::acceptor* activeAcceptor = nullptr;
}

std::string OAuth::broadcasterId;
std::string OAuth::clientId = "or5qfnj2finuzd3120a42rlfx9tcyc";
std::string OAuth::channelName;

std::atomic<AuthState> OAuth::authState = AuthState::NotConnected;
std::mutex OAuth::errorMtx;
std::string OAuth::authErrorMessage;

std::thread OAuth::oauthThread;
std::atomic<bool> OAuth::cancelRequested = false;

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
		"moderator:read:followers+"
		"moderator:read:shoutouts+"
		"moderator:manage:banned_users+"
		"moderator:manage:chat_messages";

	return "https://id.twitch.tv/oauth2/authorize?client_id=" + clientId +
		"&redirect_uri=" + redirectUri +
		"&response_type=token&scope=" + scopes;
}

void OAuth::OpenAuthUrlInBrowser()
{
	std::string url = GetOAuthUrl();
	ShellExecuteA(nullptr, "open", url.c_str(), nullptr, nullptr, SW_SHOW);
}

bool OAuth::TryRestoreSession()
{
	if (!Valid())
	{
		authState.store(AuthState::NotConnected);
		return false;
	}

	if (ValidateAndExtractUserData())
	{
		Badges::LoadBadgeMappings(Config::data.oauthAccessToken, clientId, channelName);
		authState.store(AuthState::Connected);
		std::cout << "[SYSTEM] Saved access token is valid for channel: " << channelName << '\n';
		return true;
	}

	std::cout << "[SYSTEM] Saved access token expired or invalid.\n";
	Config::data.oauthAccessToken.clear();
	Config::Save();
	SetAuthError("Your Twitch session expired. Please reconnect your account.");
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

	cancelRequested.store(false);
	SetAuthError("");
	authState.store(AuthState::WaitingForBrowser);

	oauthThread = std::thread([]() {
		std::optional<std::string> newToken = CatchOAuthToken();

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

		Config::data.oauthAccessToken = *newToken;
		Config::Save();

		if (!ValidateAndExtractUserData())
		{
			Config::data.oauthAccessToken.clear();
			Config::Save();
			SetAuthError("Received a token from Twitch, but validation failed. Please try again.");
			authState.store(AuthState::Failed);
			return;
		}

		Badges::LoadBadgeMappings(Config::data.oauthAccessToken, clientId, channelName);
		authState.store(AuthState::Connected);
		std::cout << "[SYSTEM] Authentication successful for channel: " << channelName << '\n';

		Window::BringToFront();
	});
}

void OAuth::CancelOAuthFlow()
{
	cancelRequested.store(true);

	{
		std::lock_guard<std::mutex> lock(acceptorMtx);
		if (activeAcceptor)
		{
			boost::system::error_code ec;
			activeAcceptor->close(ec);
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

bool OAuth::ValidateAndExtractUserData()
{
	cpr::Response r = cpr::Get(
		cpr::Url{ "https://id.twitch.tv/oauth2/validate" },
		cpr::Header{ { "Authorization", "OAuth " + Config::data.oauthAccessToken } }
	);

	if (r.status_code == 200)
	{
		try
		{
			json j = json::parse(r.text);
			channelName = j.value("login", "");
			broadcasterId = j.value("user_id", "");
			return !channelName.empty() && !broadcasterId.empty();
		}
		catch (...)
		{
			return false;
		}
	}
	return false;
}

std::optional<std::string> OAuth::CatchOAuthToken()
{
	try
	{
		net::io_context ioc;
		tcp::acceptor acceptor(ioc, { net::ip::make_address("127.0.0.1"), 3000 });

		{
			std::lock_guard<std::mutex> lock(acceptorMtx);
			activeAcceptor = &acceptor;
		}

		struct AcceptorGuard
		{
			~AcceptorGuard()
			{
				std::lock_guard<std::mutex> lock(acceptorMtx);
				activeAcceptor = nullptr;
			}
		} guard;

		OpenAuthUrlInBrowser();
		std::cout << "[OAuth] Waiting for Twitch authentication in browser...\n";

		std::optional<std::string> capturedToken;
		bool authDenied = false;

		while (!capturedToken.has_value() && !authDenied && !cancelRequested.load())
		{
			tcp::socket socket(ioc);
			boost::system::error_code acceptEc;
			acceptor.accept(socket, acceptEc);

			if (acceptEc) { break; }

			beast::flat_buffer buffer;
			http::request<http::string_body> req;
			beast::error_code ec;
			http::read(socket, buffer, req, ec);

			if (ec) { continue; }

			http::response<http::string_body> res{ http::status::ok, req.version() };
			res.set(http::field::server, "Hababot2-OAuth");
			res.keep_alive(false);

			const std::string target = std::string(req.target());

			if (req.method() == http::verb::get && (target == "/" || target.rfind("/?", 0) == 0))
			{
				res.set(http::field::content_type, "text/html; charset=utf-8");
				res.body() = R"(
					<!DOCTYPE html>
					<html><head><title>Hababot2 - Twitch Login</title>
					<style>
						body{background:#121215;color:#efeff1;font-family:system-ui,sans-serif;display:flex;align-items:center;justify-content:center;height:100vh;margin:0;}
						.card{background:#1c1c21;padding:32px 40px;border-radius:12px;text-align:center;max-width:420px;}
						h2{margin:0 0 8px;} p{margin:0;color:#adadb8;}
					</style>
					</head><body>
					<div class="card" id="msg"><h2>Connecting to Hababot2...</h2><p>Finishing Twitch authorization.</p></div>
					<script>
						const hashParams = new URLSearchParams(window.location.hash.substring(1));
						const queryParams = new URLSearchParams(window.location.search);
						const token = hashParams.get('access_token');
						const err = queryParams.get('error') || hashParams.get('error');
						if (token) {
							fetch('/token', { method: 'POST', body: token }).then(() => {
								document.getElementById('msg').innerHTML =
									"<h2 style='color:#4ade80;'>Twitch Connected!</h2><p>You can close this tab and return to Hababot2.</p>";
							});
						} else {
							fetch('/denied', { method: 'POST', body: err || 'denied' }).finally(() => {
								document.getElementById('msg').innerHTML =
									"<h2 style='color:#f87171;'>Authorization Cancelled</h2><p>You can close this tab and try again in Hababot2.</p>";
							});
						}
					</script>
					</body></html>
				)";
			}
			else if (req.method() == http::verb::post && target == "/token")
			{
				capturedToken = req.body();
				res.set(http::field::content_type, "text/plain");
				res.body() = "ok";
			}
			else if (req.method() == http::verb::post && target == "/denied")
			{
				authDenied = true;
				SetAuthError("Twitch authorization was denied in the browser.");
				res.set(http::field::content_type, "text/plain");
				res.body() = "ok";
			}
			else
			{
				res.result(http::status::not_found);
			}

			res.prepare_payload();
			http::write(socket, res, ec);
			socket.shutdown(tcp::socket::shutdown_send, ec);
		}

		return capturedToken;
	}
	catch (const std::exception& e)
	{
		SetAuthError(std::string("Could not start local login listener on port 3000: ") + e.what());
		std::cerr << "[OAuth] Local Server Error: " << e.what() << '\n';
		return std::nullopt;
	}
}

bool OAuth::Valid() { return !Config::data.oauthAccessToken.empty(); }
const std::string& OAuth::ChannelName() { return channelName; }
const std::string& OAuth::BroadcasterId() { return broadcasterId; }
const std::string& OAuth::ClientId() { return clientId; }
const std::string& OAuth::AccessToken() { return Config::data.oauthAccessToken; }