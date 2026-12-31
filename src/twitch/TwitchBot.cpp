#include "twitch/TwitchBot.hpp"

#include "core/Config.hpp"
#include "core/Formatting.hpp"
#include "core/Paths.hpp"
#include "core/TaskPool.hpp"
#include "features/Commands.hpp"
#include "features/SongLibrary.hpp"
#include "features/SongQueue.hpp"
#include "media/Badges.hpp"
#include "media/Emotes.hpp"
#include "net/OAuth.hpp"
#include "net/TlsContext.hpp"
#include "net/Updater.hpp"
#include "twitch/Events.hpp"
#include "ui/PatchNotes.hpp"

#include "json.hpp"
#include "cpr/cpr.h"

#include <boost/asio/ssl/host_name_verification.hpp>

#include <algorithm>
#include <charconv>
#include <filesystem>
#include <fstream>
#include <iostream>

namespace
{
	constexpr int HelixHttpTimeoutMs = 10000;

	std::string SanitizeIrcPayload(std::string text)
	{
		text.erase(std::remove_if(text.begin(), text.end(),
			[](char c) { return c == '\r' || c == '\n' || c == '\0'; }),
			text.end());
		return text;
	}

	std::string_view ExtractIrcCommand(std::string_view line)
	{
		size_t pos = 0;
		if (pos < line.size() && line[pos] == '@')
		{
			size_t sp = line.find(' ', pos);
			if (sp == std::string_view::npos) { return {}; }
			pos = sp + 1;
		}
		while (pos < line.size() && line[pos] == ' ') { ++pos; }
		if (pos < line.size() && line[pos] == ':')
		{
			size_t sp = line.find(' ', pos);
			if (sp == std::string_view::npos) { return {}; }
			pos = sp + 1;
		}
		while (pos < line.size() && line[pos] == ' ') { ++pos; }
		size_t cmdEnd = line.find(' ', pos);
		return (cmdEnd == std::string_view::npos) ? line.substr(pos) : line.substr(pos, cmdEnd - pos);
	}

	std::string_view ExtractIrcTag(std::string_view line, std::string_view tagName)
	{
		if (!line.starts_with('@')) { return {}; }
		size_t tagsEnd = line.find(' ');
		if (tagsEnd == std::string_view::npos) { return {}; }
		std::string_view tags = line.substr(1, tagsEnd - 1);

		size_t pos = 0;
		while (pos < tags.size())
		{
			size_t semi = tags.find(';', pos);
			std::string_view kv = (semi == std::string_view::npos) ? tags.substr(pos) : tags.substr(pos, semi - pos);
			size_t eq = kv.find('=');
			if (eq != std::string_view::npos && kv.substr(0, eq) == tagName)
			{
				return kv.substr(eq + 1);
			}
			if (semi == std::string_view::npos) { break; }
			pos = semi + 1;
		}
		return {};
	}

	std::string SafeJsonStr(const nlohmann::json& obj, const char* key, const std::string& fallback = "")
	{
		if (!obj.is_object()) { return fallback; }
		auto it = obj.find(key);
		return (it != obj.end() && it->is_string()) ? it->get<std::string>() : fallback;
	}
}

bool TwitchBot::botStarted = false;
std::atomic<bool> TwitchBot::isRunning{ true };
bool TwitchBot::ircWriteInProgress = false;
bool TwitchBot::relayWriteInProgress = false;
std::atomic<bool> TwitchBot::relayConnected{ false };
std::mutex TwitchBot::mtx;
TwitchUser TwitchBot::bot;

ImFont* TwitchBot::font = nullptr;
ImFont* TwitchBot::boldFont = nullptr;
ImFont* TwitchBot::italicFont = nullptr;
ImFont* TwitchBot::headerFont = nullptr;

asio::io_context* TwitchBot::ioc = nullptr;
asio::ssl::context* TwitchBot::sslCtx = nullptr;
std::shared_ptr<TwitchBot::WsStream> TwitchBot::ws;
std::shared_ptr<TwitchBot::WsStream> TwitchBot::relayWs;
std::queue<std::string> TwitchBot::relayWriteQueue;

std::unordered_map<std::string, std::vector<CheermoteTier>> TwitchBot::cheermotes;
std::unordered_set<std::string> TwitchBot::knownChatters;
std::unordered_set<std::string> TwitchBot::confirmedRaiders;
ThreadSafeQueue<ChatMessage> TwitchBot::chatQueue;
std::queue<std::string> TwitchBot::writeQueue;
std::deque<ChatMessage> TwitchBot::chatHistory;
RaidTrackerState TwitchBot::activeRaid;
HypeTrainState TwitchBot::hypeTrain;

std::mutex TwitchBot::sharedChannelMtx;
std::unordered_map<std::string, SharedChannelInfo> TwitchBot::sharedChannels;
std::unordered_set<std::string> TwitchBot::sharedChannelPending;

std::atomic<int> TwitchBot::earlyBirdCount{ 0 };
std::mutex TwitchBot::earlyBirdMtx;
std::array<EarlyBirdSlot, 3> TwitchBot::earlyBirdSlots{};

std::mutex TwitchBot::chatterMtx;
std::vector<ChatterEntry> TwitchBot::chatterList;
std::unordered_map<std::string, ChatterRoleHint> TwitchBot::chatterRoleHints;
int TwitchBot::chatterTotal = 0;
std::atomic<bool> TwitchBot::chatterLoading{ false };
bool TwitchBot::chatterNeedsReauth = false;
std::string TwitchBot::chatterError;
std::chrono::steady_clock::time_point TwitchBot::chatterLastFetch{};

void TwitchBot::Initialize(asio::io_context& ioc_, asio::ssl::context& ctx_)
{
	ioc = &ioc_;
	sslCtx = &ctx_;
	isRunning.store(true);

	PatchNotes::CheckOnStartup(APP_VERSION);
	LoadFonts();
	SongLibrary::Initialize();
	SongQueue::LoadDefaultAlbumArt();
	SongQueue::LoadFromConfig();

	Commands::RegisterCommands();

	Updater::CheckAsync();
}

void TwitchBot::Shutdown()
{
	isRunning.store(false);
	relayConnected.store(false);

	if (ioc)
	{
		asio::post(*ioc, []() {
			boost::system::error_code ec;
			if (ws)
			{
				beast::get_lowest_layer(*ws).close(ec);
				ws.reset();
			}
			if (relayWs)
			{
				beast::get_lowest_layer(*relayWs).close(ec);
				relayWs.reset();
			}
		});
	}
	Events::RequestReconnect();
}

void TwitchBot::RequestReconnect()
{
	if (!botStarted || !ioc) { return; }

	asio::post(*ioc, []() {
		boost::system::error_code ec;
		if (ws)
		{
			beast::get_lowest_layer(*ws).close(ec);
		}
		if (relayWs)
		{
			beast::get_lowest_layer(*relayWs).close(ec);
		}
	});
	Events::RequestReconnect();
}

bool TwitchBot::IsRunning()
{
	return isRunning.load();
}

void TwitchBot::UpdateHypeTrain(int level, int progress, int goal, bool setActive)
{
	std::lock_guard<std::mutex> lock(mtx);
	if (setActive) { hypeTrain.isActive = true; }
	if (level > hypeTrain.level)
	{
		hypeTrain.level = level;
		hypeTrain.progress = progress;
		hypeTrain.goal = goal;
	}
	else if (level == hypeTrain.level)
	{
		hypeTrain.progress = std::max(progress, hypeTrain.progress);
		hypeTrain.goal = std::max(goal, hypeTrain.goal);
	}
}

void TwitchBot::ResetHypeTrain()
{
	std::lock_guard<std::mutex> lock(mtx);
	hypeTrain.isActive = false;
	hypeTrain.level = 0;
	hypeTrain.progress = 0;
	hypeTrain.goal = 0;
}

HypeTrainState TwitchBot::GetHypeTrainSnapshot()
{
	std::lock_guard<std::mutex> lock(mtx);
	return hypeTrain;
}


void TwitchBot::Start()
{
	if (botStarted) { return; }
	botStarted = true;

	asio::co_spawn(*ioc, TwitchBot::Run(), asio::detached);
	asio::co_spawn(*ioc, TwitchBot::ConnectToRelay(), asio::detached);
	asio::co_spawn(*ioc, Events::Run(), asio::detached);
}

awaitable<void> TwitchBot::Run()
{
	TaskPool::Post([]() {
		SyncEarlyBirdCount();
		FetchCheermotes();
	});
	Emotes::LoadThirdPartyEmotesAsync(OAuth::BroadcasterId());

	int backoffSec = 2;

	while (isRunning.load())
	{
		const std::string token = OAuth::AccessToken();
		const std::string channel = OAuth::ChannelName();
		if (token.empty() || channel.empty())
		{
			asio::steady_timer waitTimer(*ioc, std::chrono::seconds(2));
			boost::system::error_code ec;
			co_await waitTimer.async_wait(asio::redirect_error(use_awaitable, ec));
			continue;
		}

		auto localWs = std::make_shared<WsStream>(*ioc, *sslCtx);
		ws = localWs;
		while (!writeQueue.empty()) { writeQueue.pop(); }
		ircWriteInProgress = false;

		bool reconnectNow = false;

		try
		{
			asio::ip::tcp::resolver resolver(*ioc);

			auto const results = co_await resolver.async_resolve("irc-ws.chat.twitch.tv", "443", use_awaitable);
			co_await asio::async_connect(beast::get_lowest_layer(*localWs), results, use_awaitable);

			if (!SSL_set_tlsext_host_name(localWs->next_layer().native_handle(), "irc-ws.chat.twitch.tv"))
			{
				throw std::runtime_error("Failed to set SNI Hostname");
			}
			localWs->next_layer().set_verify_callback(asio::ssl::host_name_verification("irc-ws.chat.twitch.tv"));

			localWs->set_option(websocket::stream_base::timeout{
				std::chrono::seconds(30),
				std::chrono::seconds(360),
				true
			});

			co_await localWs->next_layer().async_handshake(asio::ssl::stream_base::client, use_awaitable);
			co_await localWs->async_handshake("irc-ws.chat.twitch.tv:443", "/", use_awaitable);

			localWs->text(true);

			std::string capReq = "CAP REQ :twitch.tv/tags twitch.tv/commands\r\n";
			co_await localWs->async_write(asio::buffer(capReq), use_awaitable);

			std::string passCmd = "PASS oauth:" + token + "\r\n";
			co_await localWs->async_write(asio::buffer(passCmd), use_awaitable);

			std::string nickCmd = "NICK " + channel + "\r\n";
			co_await localWs->async_write(asio::buffer(nickCmd), use_awaitable);

			std::string joinCmd = "JOIN #" + channel + "\r\n";
			co_await localWs->async_write(asio::buffer(joinCmd), use_awaitable);

			backoffSec = 2;
			std::cout << "[IRC] Connected to #" << channel << "\n";

			beast::flat_buffer buffer;
			while (isRunning.load())
			{
				co_await localWs->async_read(buffer, use_awaitable);
				std::string frame = beast::buffers_to_string(buffer.data());
				buffer.consume(buffer.size());

				size_t lineStart = 0;
				while (lineStart < frame.size())
				{
					size_t lineEnd = frame.find('\n', lineStart);
					if (lineEnd == std::string::npos) { lineEnd = frame.size(); }

					std::string_view line(frame.data() + lineStart, lineEnd - lineStart);
					while (!line.empty() && (line.back() == '\r' || line.back() == '\n'))
					{
						line.remove_suffix(1);
					}
					lineStart = (lineEnd < frame.size()) ? (lineEnd + 1) : frame.size();

					if (line.empty()) { continue; }

					try
					{
						std::string_view cmd = ExtractIrcCommand(line);

						if (cmd == "PING")
						{
							asio::post(*ioc, []() {
								writeQueue.push("PONG :tmi.twitch.tv\r\n");
								if (!ircWriteInProgress)
								{
									ircWriteInProgress = true;
									asio::co_spawn(*ioc, WriteLoop(), asio::detached);
								}
							});
						}
						else if (cmd == "RECONNECT")
						{
							std::cout << "[IRC] Twitch requested RECONNECT.\n";
							reconnectNow = true;
							break;
						}
						else if (cmd == "PRIVMSG")
						{
							if (std::optional<ChatMessage> parsed = ParseMsg(line))
							{
								chatQueue.Push(std::move(parsed.value()));
							}
						}
						else if (cmd == "USERSTATE" || cmd == "GLOBALUSERSTATE")
						{
							std::string_view displayNameTag = ExtractIrcTag(line, "display-name");
							std::string curChannel = OAuth::ChannelName();
							if (displayNameTag.empty() || Formatting::EqualsIgnoreCaseAscii(displayNameTag, curChannel))
							{
								std::lock_guard<std::mutex> lock(mtx);
								ParseState(line, bot);
							}
						}
						else if (cmd == "CLEARMSG")
						{
							std::string_view targetId = ExtractIrcTag(line, "target-msg-id");
							if (!targetId.empty())
							{
								ChatMessage deleteCmd;
								deleteCmd.action = ChatQueueAction::DeleteMessage;
								deleteCmd.targetMsgId = std::string(targetId);
								chatQueue.Push(std::move(deleteCmd));
							}
						}
						else if (cmd == "CLEARCHAT")
						{
							ChatMessage clearCmd;
							std::string_view targetUser = ExtractIrcTag(line, "target-user-id");
							if (!targetUser.empty())
							{
								clearCmd.action = ChatQueueAction::DeleteUser;
								clearCmd.targetUserId = std::string(targetUser);
							}
							else
							{
								clearCmd.action = ChatQueueAction::ClearAll;
							}
							chatQueue.Push(std::move(clearCmd));
						}
					}
					catch (const std::exception& lineErr)
					{
						std::cerr << "[IRC] Failed to handle IRC line: " << lineErr.what() << "\n";
					}
				}

				if (reconnectNow) { break; }
			}
		}
		catch (std::exception const& e)
		{
			if (isRunning.load())
			{
				std::cerr << "\n>>> IRC Network Error: " << e.what() << std::endl;
			}
		}

		ws.reset();
		while (!writeQueue.empty()) { writeQueue.pop(); }
		ircWriteInProgress = false;

		if (!isRunning.load()) { break; }

		if (!reconnectNow)
		{
			asio::steady_timer timer(*ioc, std::chrono::seconds(backoffSec));
			boost::system::error_code ec;
			co_await timer.async_wait(asio::redirect_error(use_awaitable, ec));
			backoffSec = std::min(backoffSec * 2, 30);
		}
	}
}

asio::awaitable<void> TwitchBot::ConnectToRelay()
{
	const std::filesystem::path errorLog = Paths::ErrorLogFile();

	asio::ssl::context ctx(asio::ssl::context::tlsv12_client);
	TlsContext::ConfigureClient(ctx);

	while (isRunning.load())
	{
		relayConnected.store(false);

		const std::string channel = OAuth::ChannelName();
		const std::string token = OAuth::AccessToken();
		if (channel.empty() || token.empty())
		{
			asio::steady_timer waitTimer(*ioc, std::chrono::seconds(2));
			boost::system::error_code ec;
			co_await waitTimer.async_wait(asio::redirect_error(use_awaitable, ec));
			continue;
		}

		auto localRelay = std::make_shared<WsStream>(*ioc, ctx);
		relayWs = localRelay;

		try
		{
			asio::ip::tcp::resolver resolver(*ioc);
			auto const results = co_await resolver.async_resolve("songs.hababot2.com", "443", use_awaitable);
			co_await asio::async_connect(beast::get_lowest_layer(*localRelay), results, use_awaitable);

			if (!SSL_set_tlsext_host_name(localRelay->next_layer().native_handle(), "songs.hababot2.com"))
			{
				throw std::runtime_error("Failed to set SNI Hostname for relay");
			}
			localRelay->next_layer().set_verify_callback(asio::ssl::host_name_verification("songs.hababot2.com"));

			localRelay->set_option(boost::beast::websocket::stream_base::decorator(
				[](boost::beast::websocket::request_type& req) {
				req.set(boost::beast::http::field::user_agent, "Hababot-Desktop-Client/1.0");
			}
			));

			localRelay->set_option(boost::beast::websocket::stream_base::timeout{
				std::chrono::seconds(30),
				std::chrono::seconds(45),
				true
				});

			co_await localRelay->next_layer().async_handshake(asio::ssl::stream_base::client, use_awaitable);
			co_await localRelay->async_handshake("songs.hababot2.com", "/ws-relay", use_awaitable);
			localRelay->text(true);

			nlohmann::json auth = {
				{ "role", "streamer" },
				{ "channel", channel },
				{ "token", token }
			};
			co_await localRelay->async_write(asio::buffer(auth.dump()), use_awaitable);

			while (!relayWriteQueue.empty()) { relayWriteQueue.pop(); }
			relayWriteInProgress = false;
			relayConnected.store(true);

			std::cout << "[Relay] Connected to central hub as " << channel << "\n";
			SendToRelay(SongLibrary::GetPayload());
			SongQueue::BroadcastTheme();
			SongQueue::BroadcastState();
			SongQueue::BroadcastQueue();
			SongQueue::BroadcastNowPlaying();
			BroadcastEarlyBird();

			beast::flat_buffer buffer;
			while (isRunning.load())
			{
				co_await localRelay->async_read(buffer, use_awaitable);
				std::string payload = beast::buffers_to_string(buffer.data());
				buffer.consume(buffer.size());

				std::cout << "[Relay] Received: " << payload << "\n";

				auto j = nlohmann::json::parse(payload, nullptr, false);
				if (j.is_discarded() || !j.is_object()) { continue; }

				std::string action = SafeJsonStr(j, "action");

				try
				{
					if (action == "auth_error")
					{
						std::cerr << "[Relay] Authentication rejected: " << SafeJsonStr(j, "error") << "\n";
						break;
					}
					else if (action == "get_songs")
					{
						SendToRelay(SongLibrary::GetPayload());
						SongQueue::BroadcastTheme();
						SongQueue::BroadcastState();
						SongQueue::BroadcastQueue();
						SongQueue::BroadcastNowPlaying();
						BroadcastEarlyBird();
					}
					else if (action == "request_song")
					{
						bool requestsEnabled = true;
						int limit = 0;
						int maxLengthSec = 0;
						RequestPermission reqPerm = RequestPermission::Everyone;
						{
							std::lock_guard<std::mutex> lock(Config::mtx);
							requestsEnabled = Config::data.queue.requestsEnabled;
							limit = Config::data.queue.maxRequestsPerUser;
							maxLengthSec = Config::data.queue.maxSongLengthSec;
							reqPerm = Config::data.queue.requestPermission;
						}

						if (!requestsEnabled)
						{
							std::cout << "[BOT] Request ignored: Queue is currently closed.\n";
							continue;
						}

						std::string query = SanitizeIrcPayload(SafeJsonStr(j, "query"));
						std::string requester = SanitizeIrcPayload(SafeJsonStr(j, "requester", "Anonymous"));
						std::string userId = SanitizeIrcPayload(SafeJsonStr(j, "user_id"));
						int64_t lengthMs = (j.contains("length") && j["length"].is_number_integer())
							? j["length"].get<int64_t>() : 0;

						if (query.empty()) { continue; }

						auto processWebRequest = [query, requester, lengthMs, limit, maxLengthSec]() {
							bool isDuplicate = false;
							bool limitReached = false;
							bool tooLong = false;
							size_t queuePos = 0;

							{
								std::lock_guard<std::mutex> lock(SongQueue::mtx);
								int activeRequests = 0;

								for (const auto& existing : SongQueue::songQueue)
								{
									if (existing.requester == requester && requester != "Anonymous")
									{
										++activeRequests;
									}
									if (Formatting::EqualsIgnoreCaseAscii(existing.request, query))
									{
										isDuplicate = true;
									}
								}

								if (limit > 0 && activeRequests >= limit)
								{
									limitReached = true;
								}
								else if (maxLengthSec > 0 && lengthMs / 1000 > static_cast<int64_t>(maxLengthSec))
								{
									tooLong = true;
								}
								else if (!isDuplicate)
								{
									SongQueue::songQueue.push_back(SongRequest{ query, requester, lengthMs });
									queuePos = SongQueue::songQueue.size();
								}
							}

							if (limitReached)
							{
								std::string unit = (limit == 1) ? "song" : "songs";
								SendToRelay(nlohmann::json{
									{ "action", "request_failed" },
									{ "requester", requester },
									{ "error", "You already have " + std::to_string(limit) + " " + unit + " in the queue!" }
									}.dump());
							}
							else if (tooLong)
							{
								std::string limitStr = Formatting::FormatDuration(static_cast<int64_t>(maxLengthSec) * 1000);
								std::string songStr = Formatting::FormatDuration(lengthMs);
								SendToRelay(nlohmann::json{
									{ "action", "request_failed" },
									{ "requester", requester },
									{ "error", "That song is too long (" + songStr + "). Max allowed length is " + limitStr + "." }
									}.dump());
							}
							else if (isDuplicate)
							{
								SendToRelay(nlohmann::json{
									{ "action", "request_failed" },
									{ "requester", requester },
									{ "error", "Song is already in the queue!" }
									}.dump());
							}
							else
							{
								SongQueue::SaveToConfig();
								SendMessage("Added \"" + query + "\" to the queue (#" + std::to_string(queuePos) + ") requested by " + requester + "!",
									Commands::IsBuiltInAction("!sr"));
								SongQueue::BroadcastQueue();
							}
						};

						if (reqPerm == RequestPermission::Everyone)
						{
							processWebRequest();
						}
						else
						{
							TaskPool::Post([userId = std::move(userId), requester, reqPerm, processWebRequest = std::move(processWebRequest)]() {
								if (TaskPool::IsShuttingDown()) { return; }
								if (!SongQueue::HasWebRequestPermission(userId, requester, reqPerm))
								{
									SendToRelay(nlohmann::json{
										{ "action", "request_failed" },
										{ "requester", requester },
										{ "error", "Song requests are currently restricted to " + std::string(RequestPermissionLabel(reqPerm)) + " only!" }
										}.dump());
									return;
								}
								processWebRequest();
							});
						}
					}
				}
				catch (const std::exception& e)
				{
					std::ofstream errLog(errorLog, std::ios::app);
					errLog << "[WS Handler Error] " << e.what() << "\n";
				}
			}
		}
		catch (const std::exception& e)
		{
			relayConnected.store(false);
			while (!relayWriteQueue.empty()) { relayWriteQueue.pop(); }

			if (isRunning.load())
			{
				std::ofstream errLog(errorLog, std::ios::app);
				errLog << "[Relay Dropped] " << e.what() << "\n";
			}
		}

		relayConnected.store(false);
		relayWs.reset();

		if (!isRunning.load()) { break; }

		asio::steady_timer timer(*ioc, std::chrono::seconds(5));
		boost::system::error_code ec;
		co_await timer.async_wait(asio::redirect_error(use_awaitable, ec));
	}
}

void TwitchBot::SendToRelay(const std::string& msg)
{
	if (!ioc || !relayConnected.load()) { return; }

	asio::post(*ioc, [msg]() mutable {
		if (!relayWs || !relayConnected.load()) { return; }

		relayWriteQueue.push(std::move(msg));

		if (!relayWriteInProgress)
		{
			relayWriteInProgress = true;
			asio::co_spawn(*ioc, RelayWriteLoop(), asio::detached);
		}
	});
}

asio::awaitable<void> TwitchBot::RelayWriteLoop()
{
	try
	{
		while (!relayWriteQueue.empty())
		{
			std::shared_ptr<WsStream> localRelay = relayWs;
			if (!localRelay || !relayConnected.load())
			{
				while (!relayWriteQueue.empty()) { relayWriteQueue.pop(); }
				break;
			}
			co_await localRelay->async_write(asio::buffer(relayWriteQueue.front()), use_awaitable);
			relayWriteQueue.pop();
		}
	}
	catch (const std::exception& e)
	{
		std::ofstream errLog(Paths::ErrorLogFile(), std::ios::app);
		errLog << "[RelayWriteLoop Error] " << e.what() << "\n";

		while (!relayWriteQueue.empty()) { relayWriteQueue.pop(); }
		relayConnected.store(false);
	}

	relayWriteInProgress = false;
}


void TwitchBot::SendMessage(const std::string& text, bool isAction)
{
	std::string safeText = SanitizeIrcPayload(text);
	if (safeText.empty()) { return; }

	if (safeText.size() > 4 &&
		safeText[0] == '/' &&
		(safeText[1] == 'm' || safeText[1] == 'M') &&
		(safeText[2] == 'e' || safeText[2] == 'E') &&
		safeText[3] == ' ')
	{
		isAction = true;
		safeText.erase(0, 4);
		if (safeText.empty()) { return; }
	}

	TwitchUser botSnapshot;
	{
		std::lock_guard<std::mutex> lock(mtx);
		botSnapshot = bot;
	}

	ChatMessage localEcho;
	localEcho.username = botSnapshot.displayName;
	localEcho.displayName = botSnapshot.displayName;
	localEcho.colorHex = botSnapshot.color;
	localEcho.text = safeText;
	localEcho.isAction = isAction;
	localEcho.mod = botSnapshot.mod;
	localEcho.broadcaster = botSnapshot.broadcaster;
	localEcho.vip = botSnapshot.vip;
	localEcho.subscriber = botSnapshot.subscriber;
	localEcho.rawBadgesTag = botSnapshot.rawBadges;

	AppendTextWithEmojis(localEcho.segments, localEcho.text);

	if (IsExactMention(localEcho.segments))
	{
		localEcho.cardType = ChatCardType::Mention;
	}

	chatQueue.Push(std::move(localEcho));

	const std::string channel = OAuth::ChannelName();
	if (!ioc || !isRunning.load() || channel.empty()) { return; }

	std::string wireText = isAction ? ("/me " + safeText) : safeText;
	std::string rawIrc = "PRIVMSG #" + channel + " :" + wireText + "\r\n";

	asio::post(*ioc, [msg = std::move(rawIrc)]() mutable {
		if (!ws) { return; }
		writeQueue.push(std::move(msg));

		if (!ircWriteInProgress)
		{
			ircWriteInProgress = true;
			asio::co_spawn(*ioc, WriteLoop(), asio::detached);
		}
	});
}

void TwitchBot::SendAlert(ChatMessage& alert)
{
	chatQueue.Push(std::move(alert));
}

void TwitchBot::NotifyRaid(const std::string& fromChannelName)
{
	std::lock_guard<std::mutex> lock(mtx);
	activeRaid.raiderChannel = fromChannelName;
	activeRaid.expiresAt = std::chrono::steady_clock::now() + std::chrono::minutes(5);
	confirmedRaiders.clear();

	std::string lowerRaider = fromChannelName;
	std::transform(lowerRaider.begin(), lowerRaider.end(), lowerRaider.begin(),
		[](unsigned char c) { return static_cast<char>(std::tolower(c)); });
	knownChatters.erase(lowerRaider);
}

void TwitchBot::BanUser(const std::string& targetUserId, int durationSeconds, const std::string& reason)
{
	if (targetUserId.empty()) { return; }

	const std::string broadcasterId = OAuth::BroadcasterId();
	const std::string token = OAuth::AccessToken();
	const std::string cid = OAuth::ClientId();
	if (broadcasterId.empty() || token.empty()) { return; }

	TaskPool::Post([targetUserId, durationSeconds, reason, broadcasterId, token, cid]() {
		if (TaskPool::IsShuttingDown()) { return; }

		std::string url = "https://api.twitch.tv/helix/moderation/bans?broadcaster_id=" + broadcasterId + "&moderator_id=" + broadcasterId;

		nlohmann::json data = {
			{ "user_id", targetUserId },
			{ "reason", reason }
		};

		if (durationSeconds > 0)
		{
			data["duration"] = durationSeconds;
		}

		nlohmann::json payload = { { "data", data } };

		cpr::Post(
			cpr::Url{ url },
			cpr::Header{
				{ "Authorization", "Bearer " + token },
				{ "Client-Id", cid },
				{ "Content-Type", "application/json" }
			},
			cpr::Body{ payload.dump() },
			cpr::Timeout{ HelixHttpTimeoutMs }
		);
	});
}

void TwitchBot::DeleteChatMessage(const std::string& messageId)
{
	if (messageId.empty()) { return; }

	const std::string broadcasterId = OAuth::BroadcasterId();
	const std::string token = OAuth::AccessToken();
	const std::string cid = OAuth::ClientId();
	if (broadcasterId.empty() || token.empty()) { return; }

	TaskPool::Post([messageId, broadcasterId, token, cid]() {
		if (TaskPool::IsShuttingDown()) { return; }

		std::string url = "https://api.twitch.tv/helix/moderation/chat?broadcaster_id=" + broadcasterId +
			"&moderator_id=" + broadcasterId + "&message_id=" + messageId;

		cpr::Delete(
			cpr::Url{ url },
			cpr::Header{
				{ "Authorization", "Bearer " + token },
				{ "Client-Id", cid }
			},
			cpr::Timeout{ HelixHttpTimeoutMs }
		);
	});
}

void TwitchBot::RecordEarlyBirdClaim(int placeNum, const std::string& displayName, int timesCount)
{
	if (placeNum < 1 || placeNum > 3) { return; }
	{
		std::lock_guard<std::mutex> lock(earlyBirdMtx);
		EarlyBirdSlot& slot = earlyBirdSlots[static_cast<size_t>(placeNum - 1)];
		slot.claimed = true;
		slot.displayName = displayName;
		slot.timesCount = timesCount;
	}
	BroadcastEarlyBird();
}

std::array<EarlyBirdSlot, 3> TwitchBot::GetEarlyBirdSlots()
{
	std::lock_guard<std::mutex> lock(earlyBirdMtx);
	return earlyBirdSlots;
}

void TwitchBot::ResetEarlyBirdSlots()
{
	earlyBirdCount.store(0);
	{
		std::lock_guard<std::mutex> lock(earlyBirdMtx);
		earlyBirdSlots = {};
	}
	BroadcastEarlyBird();
}

void TwitchBot::BroadcastEarlyBird()
{
	std::array<EarlyBirdSlot, 3> snapshot = GetEarlyBirdSlots();
	nlohmann::json arr = nlohmann::json::array();
	for (const auto& slot : snapshot)
	{
		arr.push_back({
			{ "claimed", slot.claimed },
			{ "name", slot.displayName },
			{ "count", slot.timesCount }
		});
	}

	nlohmann::json payload = {
		{ "action", "early_bird_update" },
		{ "slots", std::move(arr) }
	};
	SendToRelay(payload.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace));
}

void TwitchBot::SyncEarlyBirdCount()
{
	const std::string bid = OAuth::BroadcasterId();
	const std::string token = OAuth::AccessToken();
	const std::string cid = OAuth::ClientId();
	if (bid.empty() || token.empty()) { return; }

	std::string url = "https://api.twitch.tv/helix/channel_points/custom_rewards?broadcaster_id=" + bid;

	cpr::Response r = cpr::Get(
		cpr::Url{ url },
		cpr::Header{
			{ "Authorization", "Bearer " + token },
			{ "Client-Id", cid }
		},
		cpr::Timeout{ HelixHttpTimeoutMs }
	);

	if (r.status_code != 200) { return; }

	auto j = nlohmann::json::parse(r.text, nullptr, false);
	if (j.is_discarded() || !j.is_object() || !j.contains("data") || !j["data"].is_array()) { return; }

	for (const auto& reward : j["data"])
	{
		if (!reward.is_object()) { continue; }
		std::string title = SafeJsonStr(reward, "title");
		std::transform(title.begin(), title.end(), title.begin(),
			[](unsigned char c) { return static_cast<char>(std::tolower(c)); });

		if (title == "early bird")
		{
			bool shouldSaveVis = false;
			{
				std::lock_guard<std::mutex> lock(Config::mtx);
				if (!Config::data.hasSavedEarlyBirdBar)
				{
					Config::data.showEarlyBirdBar = true;
					Config::data.hasSavedEarlyBirdBar = true;
					shouldSaveVis = true;
				}
			}
			if (shouldSaveVis) { Config::Save(); }

			int count = 0;
			if (reward.contains("redemptions_redeemed_current_stream") &&
				reward["redemptions_redeemed_current_stream"].is_number_integer())
			{
				count = std::max(0, reward["redemptions_redeemed_current_stream"].get<int>());
			}

			earlyBirdCount.store(count);
			std::cout << "[EarlyBird] Synced current stream redemptions: " << count << "\n";

			std::vector<std::string> syncedNames;
			const std::string rewardId = SafeJsonStr(reward, "id");
			if (count > 0 && !rewardId.empty())
			{
				cpr::Response rr = cpr::Get(
					cpr::Url{ "https://api.twitch.tv/helix/channel_points/custom_rewards/redemptions" },
					cpr::Parameters{
						{ "broadcaster_id", bid },
						{ "reward_id", rewardId },
						{ "status", "UNFULFILLED" },
						{ "sort", "OLDEST" },
						{ "first", "3" }
					},
					cpr::Header{
						{ "Authorization", "Bearer " + token },
						{ "Client-Id", cid }
					},
					cpr::Timeout{ HelixHttpTimeoutMs }
				);

				if (rr.status_code == 200)
				{
					auto rj = nlohmann::json::parse(rr.text, nullptr, false);
					if (!rj.is_discarded() && rj.is_object() && rj.contains("data") && rj["data"].is_array())
					{
						for (const auto& red : rj["data"])
						{
							if (red.is_object())
							{
								std::string name = SafeJsonStr(red, "user_name");
								if (!name.empty()) { syncedNames.push_back(std::move(name)); }
							}
						}
					}
				}
			}

			{
				std::lock_guard<std::mutex> lock(earlyBirdMtx);
				for (size_t i = 0; i < 3; ++i)
				{
					if (static_cast<int>(i) < count)
					{
						earlyBirdSlots[i].claimed = true;
						if (earlyBirdSlots[i].displayName.empty())
						{
							earlyBirdSlots[i].displayName = (i < syncedNames.size()) ? syncedNames[i] : "Claimed";
						}
					}
					else
					{
						earlyBirdSlots[i] = {};
					}
				}
			}
			BroadcastEarlyBird();
			break;
		}
	}
}

void TwitchBot::RecordChatterRoleHint(const ChatMessage& msg)
{
	if (msg.userId.empty()) { return; }
	std::lock_guard<std::mutex> lock(chatterMtx);
	if (chatterRoleHints.size() > 4096) { chatterRoleHints.clear(); }
	ChatterRoleHint& hint = chatterRoleHints[msg.userId];
	hint.broadcaster = msg.broadcaster;
	hint.mod = msg.mod;
	hint.vip = msg.vip;
	hint.subscriber = msg.subscriber;
	if (!msg.colorHex.empty())
	{
		hint.colorHex = msg.colorHex;
	}
}

ChatterListSnapshot TwitchBot::GetChatterListSnapshot()
{
	ChatterListSnapshot snap;
	std::lock_guard<std::mutex> lock(chatterMtx);
	snap.chatters = chatterList;
	snap.roleHints = chatterRoleHints;
	snap.total = chatterTotal;
	snap.isLoading = chatterLoading.load();
	snap.needsReauth = chatterNeedsReauth;
	snap.errorMsg = chatterError;
	return snap;
}

void TwitchBot::FetchChattersAsync(bool force)
{
	const auto now = std::chrono::steady_clock::now();
	if (!force)
	{
		std::lock_guard<std::mutex> lock(chatterMtx);
		if (chatterLastFetch.time_since_epoch().count() != 0 &&
			(now - chatterLastFetch) < std::chrono::seconds(30))
		{
			return;
		}
	}

	bool expected = false;
	if (!chatterLoading.compare_exchange_strong(expected, true)) { return; }

	TaskPool::Post([]() {
		struct LoadingGuard
		{
			~LoadingGuard() { TwitchBot::chatterLoading.store(false); }
		} guard;

		if (TaskPool::IsShuttingDown()) { return; }

		const std::string bid = OAuth::BroadcasterId();
		const std::string token = OAuth::AccessToken();
		const std::string cid = OAuth::ClientId();
		if (bid.empty() || token.empty() || cid.empty())
		{
			std::lock_guard<std::mutex> lock(chatterMtx);
			chatterError = "Connect your Twitch account to view chatters.";
			chatterLastFetch = std::chrono::steady_clock::now();
			return;
		}

		std::vector<ChatterEntry> fetched;
		int totalCount = 0;
		std::string cursor;
		constexpr int MaxPages = 5;

		for (int page = 0; page < MaxPages; ++page)
		{
			if (TaskPool::IsShuttingDown()) { return; }

			cpr::Parameters params{
				{ "broadcaster_id", bid },
				{ "moderator_id", bid },
				{ "first", "1000" }
			};
			if (!cursor.empty())
			{
				params.Add({ "after", cursor });
			}

			cpr::Response r = cpr::Get(
				cpr::Url{ "https://api.twitch.tv/helix/chat/chatters" },
				params,
				cpr::Header{
					{ "Authorization", "Bearer " + token },
					{ "Client-Id", cid }
				},
				cpr::Timeout{ HelixHttpTimeoutMs }
			);

			if (r.status_code == 401 || r.status_code == 403)
			{
				std::lock_guard<std::mutex> lock(chatterMtx);
				chatterNeedsReauth = true;
				chatterError = "Missing permission (moderator:read:chatters). Reconnect Twitch to view the chatter list.";
				chatterLastFetch = std::chrono::steady_clock::now();
				return;
			}

			if (r.status_code != 200)
			{
				std::lock_guard<std::mutex> lock(chatterMtx);
				chatterNeedsReauth = false;
				chatterError = "Failed to fetch chatters (HTTP " + std::to_string(r.status_code) + ").";
				chatterLastFetch = std::chrono::steady_clock::now();
				return;
			}

			auto j = nlohmann::json::parse(r.text, nullptr, false);
			if (j.is_discarded() || !j.is_object())
			{
				std::lock_guard<std::mutex> lock(chatterMtx);
				chatterError = "Unexpected response from Twitch.";
				chatterLastFetch = std::chrono::steady_clock::now();
				return;
			}

			if (page == 0 && j.contains("total") && j["total"].is_number_integer())
			{
				totalCount = j["total"].get<int>();
			}

			if (j.contains("data") && j["data"].is_array())
			{
				for (const auto& entry : j["data"])
				{
					if (!entry.is_object()) { continue; }
					ChatterEntry c;
					c.userId = SafeJsonStr(entry, "user_id");
					c.login = SafeJsonStr(entry, "user_login");
					c.displayName = SafeJsonStr(entry, "user_name", c.login);
					if (!c.displayName.empty())
					{
						fetched.push_back(std::move(c));
					}
				}
			}

			cursor.clear();
			if (j.contains("pagination") && j["pagination"].is_object())
			{
				cursor = SafeJsonStr(j["pagination"], "cursor");
			}
			if (cursor.empty()) { break; }
		}

		std::sort(fetched.begin(), fetched.end(), [](const ChatterEntry& a, const ChatterEntry& b) {
			const size_t minLen = std::min(a.displayName.size(), b.displayName.size());
			for (size_t i = 0; i < minLen; ++i)
			{
				unsigned char ca = static_cast<unsigned char>(std::tolower(static_cast<unsigned char>(a.displayName[i])));
				unsigned char cb = static_cast<unsigned char>(std::tolower(static_cast<unsigned char>(b.displayName[i])));
				if (ca != cb) { return ca < cb; }
			}
			return a.displayName.size() < b.displayName.size();
		});

		if (totalCount < static_cast<int>(fetched.size()))
		{
			totalCount = static_cast<int>(fetched.size());
		}

		{
			std::lock_guard<std::mutex> lock(chatterMtx);
			chatterList = std::move(fetched);
			chatterTotal = totalCount;
			chatterNeedsReauth = false;
			chatterError.clear();
			chatterLastFetch = std::chrono::steady_clock::now();
		}
	});
}

void TwitchBot::FetchCheermotes()
{
	const std::string token = OAuth::AccessToken();
	const std::string cid = OAuth::ClientId();
	if (token.empty() || cid.empty()) { return; }

	cpr::Response r = cpr::Get(
		cpr::Url{ "https://api.twitch.tv/helix/bits/cheermotes" },
		cpr::Header{
			{ "Authorization", "Bearer " + token },
			{ "Client-Id", cid }
		},
		cpr::Timeout{ HelixHttpTimeoutMs }
	);

	if (r.status_code != 200) { return; }

	auto json = nlohmann::json::parse(r.text, nullptr, false);
	if (json.is_discarded() || !json.is_object() || !json.contains("data") || !json["data"].is_array()) { return; }

	std::unordered_map<std::string, std::vector<CheermoteTier>> loaded;

	for (const auto& item : json["data"])
	{
		if (!item.is_object()) { continue; }
		std::string prefix = SafeJsonStr(item, "prefix");
		if (prefix.empty() || !item.contains("tiers") || !item["tiers"].is_array()) { continue; }

		std::transform(prefix.begin(), prefix.end(), prefix.begin(),
			[](unsigned char c) { return static_cast<char>(std::tolower(c)); });

		std::vector<CheermoteTier> tiers;
		for (const auto& tierJson : item["tiers"])
		{
			if (!tierJson.is_object()) { continue; }
			CheermoteTier tier;
			tier.minBits = (tierJson.contains("min_bits") && tierJson["min_bits"].is_number_integer())
				? tierJson["min_bits"].get<int>() : 0;
			tier.color = HexToImvec4(SafeJsonStr(tierJson, "color", "#FFFFFF"));

			if (tierJson.contains("images") && tierJson["images"].is_object() &&
				tierJson["images"].contains("dark") && tierJson["images"]["dark"].is_object() &&
				tierJson["images"]["dark"].contains("animated") && tierJson["images"]["dark"]["animated"].is_object())
			{
				tier.url = SafeJsonStr(tierJson["images"]["dark"]["animated"], "2");
			}

			if (!tier.url.empty())
			{
				tiers.push_back(std::move(tier));
			}
		}

		std::sort(tiers.begin(), tiers.end(), [](const CheermoteTier& a, const CheermoteTier& b) {
			return a.minBits > b.minBits;
		});

		loaded[prefix] = std::move(tiers);
	}

	std::lock_guard<std::mutex> lock(mtx);
	cheermotes = std::move(loaded);
}


awaitable<void> TwitchBot::WriteLoop()
{
	try
	{
		while (!writeQueue.empty())
		{
			std::shared_ptr<WsStream> localWs = ws;
			if (!localWs)
			{
				while (!writeQueue.empty()) { writeQueue.pop(); }
				break;
			}
			co_await localWs->async_write(asio::buffer(writeQueue.front()), use_awaitable);
			writeQueue.pop();
		}
	}
	catch (const std::exception& e)
	{
		std::cerr << "[IRC] WriteLoop error: " << e.what() << "\n";
		while (!writeQueue.empty()) { writeQueue.pop(); }
	}
	ircWriteInProgress = false;
}

SharedChannelInfo TwitchBot::GetSharedChannelInfo(const std::string& roomId)
{
	std::lock_guard<std::mutex> lock(sharedChannelMtx);
	auto it = sharedChannels.find(roomId);
	return (it != sharedChannels.end()) ? it->second : SharedChannelInfo{};
}

void TwitchBot::RequestSharedChannelInfoAsync(const std::string& roomId)
{
	if (roomId.empty()) { return; }

	const std::string token = OAuth::AccessToken();
	const std::string clientId = OAuth::ClientId();
	if (token.empty() || clientId.empty()) { return; }

	{
		std::lock_guard<std::mutex> lock(sharedChannelMtx);
		if (sharedChannels.contains(roomId) || sharedChannelPending.contains(roomId)) { return; }
		sharedChannelPending.insert(roomId);
	}

	TaskPool::Post([roomId, token, clientId]() {
		if (TaskPool::IsShuttingDown()) { return; }

		cpr::Response r = cpr::Get(
			cpr::Url{ "https://api.twitch.tv/helix/users?id=" + roomId },
			cpr::Header{
				{ "Authorization", "Bearer " + token },
				{ "Client-Id", clientId }
			},
			cpr::Timeout{ HelixHttpTimeoutMs }
		);

		SharedChannelInfo info{};
		if (!TaskPool::IsShuttingDown() && r.status_code == 200)
		{
			auto j = nlohmann::json::parse(r.text, nullptr, false);
			if (!j.is_discarded() && j.is_object() && j.contains("data") && j["data"].is_array() && !j["data"].empty())
			{
				const auto& user = j["data"][0];
				if (user.is_object())
				{
					info.displayName = SafeJsonStr(user, "display_name", SafeJsonStr(user, "login"));
					info.avatarUrl = SafeJsonStr(user, "profile_image_url");
				}
			}
		}

		std::lock_guard<std::mutex> lock(sharedChannelMtx);
		sharedChannelPending.erase(roomId);
		if (!info.displayName.empty() || !info.avatarUrl.empty())
		{
			sharedChannels[roomId] = std::move(info);
		}
	});
}

