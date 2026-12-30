#include "twitch/Events.hpp"

#include "net/OAuth.hpp"
#include "net/TlsContext.hpp"
#include "twitch/TwitchBot.hpp"
#include "core/Config.hpp"
#include "core/TaskPool.hpp"
#include "ui/Theme.hpp"
#include "core/Paths.hpp"

#include <boost/asio/ssl/host_name_verification.hpp>

#include <algorithm>
#include <chrono>
#include <iostream>
#include <memory>

namespace asio = boost::asio;
namespace beast = boost::beast;
namespace websocket = beast::websocket;
using asio::awaitable;

namespace
{
	using EventWsStream = websocket::stream<beast::ssl_stream<beast::tcp_stream>>;
	std::mutex activeEventWsMtx;
	std::weak_ptr<EventWsStream> activeEventWs;

	bool ParseWssUrl(const std::string& url, std::string& outHost, std::string& outPort, std::string& outTarget)
	{
		constexpr std::string_view prefix = "wss://";
		if (!url.starts_with(prefix)) { return false; }

		std::string_view rest(url.data() + prefix.size(), url.size() - prefix.size());
		size_t slashPos = rest.find('/');
		std::string_view authority = (slashPos == std::string_view::npos) ? rest : rest.substr(0, slashPos);
		outTarget = (slashPos == std::string_view::npos) ? "/ws" : std::string(rest.substr(slashPos));

		size_t colonPos = authority.find(':');
		if (colonPos != std::string_view::npos)
		{
			outHost = std::string(authority.substr(0, colonPos));
			outPort = std::string(authority.substr(colonPos + 1));
		}
		else
		{
			outHost = std::string(authority);
			outPort = "443";
		}

		return !outHost.empty() && !outPort.empty();
	}
}

std::string Events::sessionId;
std::string Events::pendingReconnectUrl;

std::optional<asio::any_io_executor> Events::eventExecutor;
std::mutex Events::pendingGiftMtx;
std::unordered_map<std::string, Events::PendingGift> Events::pendingGifts;

void Events::RequestReconnect()
{
	std::shared_ptr<EventWsStream> ws;
	{
		std::lock_guard<std::mutex> lock(activeEventWsMtx);
		ws = activeEventWs.lock();
	}
	if (ws && eventExecutor)
	{
		asio::post(*eventExecutor, [ws]() {
			beast::error_code ec;
			beast::get_lowest_layer(*ws).close();
			ws->next_layer().next_layer().socket().close(ec);
		});
	}
}

awaitable<void> Events::Run()
{
	auto executor = co_await asio::this_coro::executor;
	eventExecutor = executor;

	asio::ssl::context ctx(asio::ssl::context::tlsv12_client);
	TlsContext::ConfigureClient(ctx);

	int backoffSec = 2;

	while (TwitchBot::IsRunning())
	{
		std::string host = "eventsub.wss.twitch.tv";
		std::string port = "443";
		std::string target = "/ws";

		if (!pendingReconnectUrl.empty())
		{
			std::string rHost, rPort, rTarget;
			if (ParseWssUrl(pendingReconnectUrl, rHost, rPort, rTarget))
			{
				host = std::move(rHost);
				port = std::move(rPort);
				target = std::move(rTarget);
			}
			pendingReconnectUrl.clear();
		}

		auto ws = std::make_shared<EventWsStream>(executor, ctx);
		{
			std::lock_guard<std::mutex> lock(activeEventWsMtx);
			activeEventWs = ws;
		}

		bool immediateReconnect = false;

		try
		{
			asio::ip::tcp::resolver resolver(executor);
			auto const results = co_await resolver.async_resolve(host, port, asio::use_awaitable);
			co_await beast::get_lowest_layer(*ws).async_connect(results, asio::use_awaitable);

			if (!SSL_set_tlsext_host_name(ws->next_layer().native_handle(), host.c_str()))
			{
				throw boost::system::system_error(::ERR_get_error(), boost::asio::error::get_ssl_category());
			}
			ws->next_layer().set_verify_callback(asio::ssl::host_name_verification(host));

			ws->set_option(websocket::stream_base::timeout{
				std::chrono::seconds(30),
				std::chrono::seconds(60),
				true
			});

			co_await ws->next_layer().async_handshake(asio::ssl::stream_base::client, asio::use_awaitable);
			co_await ws->async_handshake(host, target, asio::use_awaitable);

			std::cout << "[EVENTSUB] Secure WebSocket Connected to " << host << target << ".\n";
			backoffSec = 2;

			beast::flat_buffer buffer;
			while (TwitchBot::IsRunning())
			{
				co_await ws->async_read(buffer, asio::use_awaitable);

				std::string rawJson = beast::buffers_to_string(buffer.data());
				buffer.consume(buffer.size());

				ParseMessage(rawJson);

				if (!pendingReconnectUrl.empty())
				{
					std::cout << "[EVENTSUB] Reconnecting to Twitch-requested URL...\n";
					immediateReconnect = true;
					break;
				}
			}
		}
		catch (const std::exception& e)
		{
			if (TwitchBot::IsRunning())
			{
				std::cerr << "[EVENTSUB] Connection Error: " << e.what() << '\n';
			}
		}

		{
			std::lock_guard<std::mutex> lock(activeEventWsMtx);
			activeEventWs.reset();
		}

		if (!TwitchBot::IsRunning()) { break; }

		if (!immediateReconnect)
		{
			asio::steady_timer timer(executor, std::chrono::seconds(backoffSec));
			boost::system::error_code ec;
			co_await timer.async_wait(asio::redirect_error(asio::use_awaitable, ec));
			backoffSec = std::min(backoffSec * 2, 30);
		}
	}
}

void Events::ParseMessage(const std::string& rawJson)
{
	try
	{
		nlohmann::json j = nlohmann::json::parse(rawJson);
		if (!j.is_object() || !j.contains("metadata") || !j["metadata"].is_object()) { return; }

		const auto& meta = j["metadata"];
		std::string messageType = JsonStr(meta, "message_type");

		if (messageType == "session_welcome")
		{
			if (!j.contains("payload") || !j["payload"].is_object() ||
				!j["payload"].contains("session") || !j["payload"]["session"].is_object())
			{
				return;
			}
			sessionId = JsonStr(j["payload"]["session"], "id");
			if (sessionId.empty()) { return; }
			std::cout << "[EVENTSUB] Connected! Session ID: " << sessionId << '\n';

			SubscribeToEvent("channel.follow", "2");
			SubscribeToEvent("channel.chat.notification", "1");
			SubscribeToEvent("channel.bits.use", "1");
			SubscribeToEvent("channel.raid", "1");
			SubscribeToEvent("channel.channel_points_custom_reward_redemption.add", "1");
			SubscribeToEvent("channel.hype_train.begin", "2");
			SubscribeToEvent("channel.hype_train.progress", "2");
			SubscribeToEvent("channel.hype_train.end", "2");
			SubscribeToEvent("channel.shoutout.create", "1");
		}
		else if (messageType == "session_keepalive") {}
		else if (messageType == "session_reconnect")
		{
			if (j.contains("payload") && j["payload"].is_object() &&
				j["payload"].contains("session") && j["payload"]["session"].is_object())
			{
				std::string url = JsonStr(j["payload"]["session"], "reconnect_url");
				if (!url.empty())
				{
					pendingReconnectUrl = std::move(url);
				}
			}
		}
		else if (messageType == "revocation")
		{
			std::cout << "[EVENTSUB] Subscription revoked: " << JsonStr(meta, "subscription_type") << "\n";
		}
		else if (messageType == "notification")
		{
			if (!j.contains("payload") || !j["payload"].is_object() ||
				!j["payload"].contains("event") || !j["payload"]["event"].is_object())
			{
				return;
			}

			std::string subType = JsonStr(meta, "subscription_type");
			const nlohmann::json& event = j["payload"]["event"];

			ChatMessage alertMsg;
			alertMsg.isAlert = true;

			if (subType == "channel.follow")
			{
				std::string userName = JsonStr(event, "user_name", "Someone");
				alertMsg.text = userName + " followed the channel!";
				alertMsg.cardType = ChatCardType::Follow;
			}
			else if (subType == "channel.chat.notification")
			{
				ProcessChatNotification(event);
			}
			else if (subType == "channel.bits.use")
			{
				std::string userName = JsonStr(event, "user_name", "Anonymous");
				int bits = JsonInt(event, "bits", 0);
				std::string useType = JsonStr(event, "type");

				if (useType == "cheer") { return; }

				if (useType == "power_up")
				{
					std::string powerUpType;
					if (event.contains("power_up") && event["power_up"].is_object())
					{
						powerUpType = JsonStr(event["power_up"], "type");
					}

					if (powerUpType == "gigantify_an_emote" || powerUpType == "message_effect") { return; }
					else if (powerUpType == "celebration")
					{
						alertMsg.text = userName + " triggered an on-screen celebration for " + std::to_string(bits) + " bits!";
					}
					else
					{
						alertMsg.text = userName + " used a Bits power-up for " + std::to_string(bits) + " bits!";
					}
				}
				else if (useType == "combo")
				{
					alertMsg.text = userName + " contributed " + std::to_string(bits) + " bits to a Combo!";
				}
				else
				{
					alertMsg.text = userName + " used " + std::to_string(bits) + " bits!";
				}

				alertMsg.cardType = ChatCardType::Bits;
			}
			else if (subType == "channel.raid")
			{
				std::string userName = JsonStr(event, "from_broadcaster_user_name", "Someone");
				int viewerCount = JsonInt(event, "viewers", 0);

				alertMsg.text = userName + " is raiding with a party of " + std::to_string(viewerCount) + "!";
				alertMsg.cardType = ChatCardType::Raid;

				TwitchBot::NotifyRaid(userName);
			}
			else if (subType == "channel.channel_points_custom_reward_redemption.add")
			{
				std::string userName = JsonStr(event, "user_name", "Someone");
				std::string rewardTitle = (event.contains("reward") && event["reward"].is_object())
					? JsonStr(event["reward"], "title", "a reward")
					: "a reward";

				if (rewardTitle == "Early Bird")
				{
					int placeNum = TwitchBot::earlyBirdCount.fetch_add(1) + 1;

					if (placeNum >= 1 && placeNum <= 3)
					{
						alertMsg.userId = JsonStr(event, "user_id");
						alertMsg.username = JsonStr(event, "user_login");
						alertMsg.displayName = JsonStr(event, "user_name", alertMsg.username);

						std::string placement;
						int timesCount = 0;

						{
							std::lock_guard<std::mutex> cfgLock(Config::mtx);
							EarlyBirdStats& stats = Config::data.earlyBirds[alertMsg.userId];
							if (placeNum == 1)
							{
								placement = "1st";
								alertMsg.colorHex = "#d4af37";
								alertMsg.cardType = ChatCardType::EarlyBird1st;
								timesCount = ++stats.first;
							}
							else if (placeNum == 2)
							{
								placement = "2nd";
								alertMsg.colorHex = "#c0c0c0";
								alertMsg.cardType = ChatCardType::EarlyBird2nd;
								timesCount = ++stats.second;
							}
							else
							{
								placement = "3rd";
								alertMsg.colorHex = "#cd7f32";
								alertMsg.cardType = ChatCardType::EarlyBird3rd;
								timesCount = ++stats.third;
							}
						}

						std::string count = placement + " " + std::to_string(timesCount) + " Time" + (timesCount > 1 ? "s" : "");
						alertMsg.headerText = "EARLY BIRD!";
						alertMsg.text = alertMsg.displayName + " is the " + placement + " early bird to the stream! They've been " + count;
						alertMsg.segments.push_back(TextSegment{ alertMsg.text });

						TwitchBot::RecordEarlyBirdClaim(placeNum, alertMsg.displayName, timesCount);
						TwitchBot::SendAlert(alertMsg);
						Config::Save();
						return;
					}

					alertMsg.text = userName + " redeemed: " + rewardTitle;
					alertMsg.cardType = ChatCardType::Redemption;
				}
				else
				{
					alertMsg.text = userName + " redeemed: " + rewardTitle;
					alertMsg.cardType = ChatCardType::Redemption;
				}
			}
			else if (subType == "channel.hype_train.begin")
			{
				TwitchBot::UpdateHypeTrain(
					JsonInt(event, "level", 1),
					JsonInt(event, "progress", 0),
					JsonInt(event, "goal", 100),
					true);

				alertMsg.text = "A hype train has just started!";
				alertMsg.cardType = ChatCardType::HypeTrain;
			}
			else if (subType == "channel.hype_train.progress")
			{
				TwitchBot::UpdateHypeTrain(
					JsonInt(event, "level", 1),
					JsonInt(event, "progress", 0),
					JsonInt(event, "goal", 100),
					false);
			}
			else if (subType == "channel.hype_train.end")
			{
				TwitchBot::ResetHypeTrain();
			}
			else if (subType == "channel.shoutout.create")
			{
				std::string target = JsonStr(event, "to_broadcaster_user_name", "a streamer");

				alertMsg.text = "Shoutout to " + target + "! Go give them a follow!";
				alertMsg.cardType = ChatCardType::Shoutout;
			}

			if (!alertMsg.text.empty())
			{
				std::cout << "[EVENTSUB] " << alertMsg.text << '\n';
				alertMsg.segments.push_back(TextSegment{ alertMsg.text });
				TwitchBot::SendAlert(alertMsg);
			}
		}
	}
	catch (const std::exception& e)
	{
		std::cerr << "[EVENTSUB] JSON Parse Error: " << e.what() << '\n';
	}
}

void Events::ProcessChatNotification(const nlohmann::json& event)
{
	std::string noticeType = JsonStr(event, "notice_type");
	std::string broadcasterId = JsonStr(event, "broadcaster_user_id");
	std::string sourceBroadcasterId = JsonStr(event, "source_broadcaster_user_id");

	const bool isFromOtherChannel = !sourceBroadcasterId.empty() && sourceBroadcasterId != broadcasterId;
	const bool isSharedNotice = noticeType.starts_with("shared_chat_");

	if (isFromOtherChannel || isSharedNotice)
	{
		if (noticeType == "shared_chat_raid" && isFromOtherChannel && event.contains("shared_chat_raid") && event["shared_chat_raid"].is_object())
		{
			const auto& raid = event["shared_chat_raid"];
			std::string raiderName = JsonStr(raid, "user_name", "Someone");
			int viewerCount = JsonInt(raid, "viewer_count", 0);
			std::string targetChannel = JsonStr(event, "source_broadcaster_user_name", "another channel");

			ChatMessage alertMsg{};
			alertMsg.isAlert = true;
			alertMsg.isFromSharedChat = true;
			alertMsg.sourceRoomId = sourceBroadcasterId;
			alertMsg.cardType = ChatCardType::Raid;
			alertMsg.headerText = "Shared Chat Raid -> " + targetChannel;
			alertMsg.text = raiderName + " is raiding " + targetChannel +
				" with a party of " + std::to_string(viewerCount) + "!";
			alertMsg.segments.push_back(TextSegment{ alertMsg.text });

			std::cout << "[EVENTSUB] " << alertMsg.headerText << " | " << alertMsg.text << '\n';
			TwitchBot::SendAlert(alertMsg);
		}

		return;
	}
	else
	{
		bool isAnon = JsonBool(event, "chatter_is_anonymous");
		std::string chatterName = isAnon ? "Anonymous" : JsonStr(event, "chatter_user_name", "Someone");

		ChatMessage msg{};
		msg.userId = JsonStr(event, "chatter_user_id");
		msg.username = JsonStr(event, "chatter_user_login");
		msg.displayName = chatterName;
		msg.colorHex = JsonStr(event, "color", "#9146FF");

		if (noticeType == "sub" && event.contains("sub") && event["sub"].is_object())
		{
			msg.cardType = ChatCardType::Sub;
			const auto& sub = event["sub"];
			std::string tier = FormatTier(sub);
			int duration = JsonInt(sub, "duration_months", 1);

			msg.headerText = "New Sub • " + tier;
			if (duration > 1)
			{
				msg.headerText += " (" + std::to_string(duration) + " Months)";
			}

			if (!PopulateMessageFragments(event, msg))
			{
				msg.isAlert = true;
				msg.text = chatterName + " just subscribed with " + tier + "!";
				msg.segments.push_back(TextSegment{ msg.text });
			}
		}
		else if (noticeType == "resub" && event.contains("resub") && event["resub"].is_object())
		{
			msg.cardType = ChatCardType::Sub;
			const auto& resub = event["resub"];
			std::string tier = FormatTier(resub);
			int cumulative = JsonInt(resub, "cumulative_months", 1);
			int streak = JsonInt(resub, "streak_months", 0);

			msg.headerText = "Resub (" + tier + ") • " + std::to_string(cumulative) +
				(cumulative == 1 ? " Month" : " Months");
			if (streak > 1)
			{
				msg.headerText += " • " + std::to_string(streak) + " Month Streak";
			}

			if (!PopulateMessageFragments(event, msg))
			{
				msg.isAlert = true;
				msg.text = chatterName + " resubscribed for " + std::to_string(cumulative) +
					(cumulative == 1 ? " month!" : " months!");
				msg.segments.push_back(TextSegment{ msg.text });
			}
		}
		else if (noticeType == "sub_gift" && event.contains("sub_gift") && event["sub_gift"].is_object())
		{
			const auto& gift = event["sub_gift"];
			std::string tier = FormatTier(gift);
			std::string recipient = JsonStr(gift, "recipient_user_name", "someone");
			std::string communityGiftId = JsonStr(gift, "community_gift_id");

			if (communityGiftId.empty())
			{
				PendingGift single{};
				single.gifter = chatterName;
				single.userId = msg.userId;
				single.username = msg.username;
				single.colorHex = msg.colorHex;
				single.tier = tier;
				single.expectedTotal = 1;
				single.cumulativeTotal = JsonInt(gift, "cumulative_total", 0);
				single.recipients.push_back(recipient);
				SendGiftCard(single);
				return;
			}

			bool shouldFlush = false;
			bool isNewEntry = false;
			{
				std::lock_guard<std::mutex> lock(pendingGiftMtx);
				auto [it, inserted] = pendingGifts.try_emplace(communityGiftId);
				isNewEntry = inserted;

				PendingGift& pending = it->second;
				if (pending.gifter.empty())
				{
					pending.gifter = chatterName;
					pending.userId = msg.userId;
					pending.username = msg.username;
					pending.colorHex = msg.colorHex;
					pending.tier = tier;
				}

				pending.recipients.push_back(recipient);

				if (pending.hasSummary && static_cast<int>(pending.recipients.size()) >= pending.expectedTotal)
				{
					shouldFlush = true;
				}
			}

			if (shouldFlush)
			{
				FlushPendingGift(communityGiftId);
			}
			else if (isNewEntry)
			{
				ScheduleGiftFallback(communityGiftId);
			}
			return;
		}
		else if (noticeType == "community_sub_gift" && event.contains("community_sub_gift") && event["community_sub_gift"].is_object())
		{
			const auto& gift = event["community_sub_gift"];
			std::string giftId = JsonStr(gift, "id");
			std::string tier = FormatTier(gift);
			int total = JsonInt(gift, "total", 1);
			int cumulative = JsonInt(gift, "cumulative_total", 0);

			if (giftId.empty())
			{
				PendingGift fallback{};
				fallback.gifter = chatterName;
				fallback.userId = msg.userId;
				fallback.username = msg.username;
				fallback.colorHex = msg.colorHex;
				fallback.tier = tier;
				fallback.expectedTotal = total;
				fallback.cumulativeTotal = cumulative;
				SendGiftCard(fallback);
				return;
			}

			bool shouldFlush = false;
			bool isNewEntry = false;
			{
				std::lock_guard<std::mutex> lock(pendingGiftMtx);
				auto [it, inserted] = pendingGifts.try_emplace(giftId);
				isNewEntry = inserted;

				PendingGift& pending = it->second;
				pending.gifter = chatterName;
				pending.userId = msg.userId;
				pending.username = msg.username;
				pending.colorHex = msg.colorHex;
				pending.tier = tier;
				pending.expectedTotal = total;
				pending.cumulativeTotal = cumulative;
				pending.hasSummary = true;

				if (static_cast<int>(pending.recipients.size()) >= pending.expectedTotal)
				{
					shouldFlush = true;
				}
			}

			if (shouldFlush)
			{
				FlushPendingGift(giftId);
			}
			else if (isNewEntry)
			{
				ScheduleGiftFallback(giftId);
			}
			return;
		}
		else if (noticeType == "gift_paid_upgrade" || noticeType == "prime_paid_upgrade")
		{
			msg.cardType = ChatCardType::Sub;
			msg.isAlert = true;
			msg.headerText = (noticeType == "prime_paid_upgrade") ? "Prime Upgrade" : "Gift Sub Upgrade";
			msg.text = chatterName + " upgraded their subscription!";
			msg.segments.push_back(TextSegment{ msg.text });
		}
		else if (noticeType == "watch_streak" && event.contains("watch_streak") && event["watch_streak"].is_object())
		{
			msg.cardType = ChatCardType::Sub;
			int streak = JsonInt(event["watch_streak"], "streak_count", 1);
			msg.headerText = "Watch Streak • " + std::to_string(streak) + " Streams";

			if (!PopulateMessageFragments(event, msg))
			{
				msg.isAlert = true;
				msg.text = chatterName + " is on a " + std::to_string(streak) + "-stream watch streak!";
				msg.segments.push_back(TextSegment{ msg.text });
			}
		}
		else
		{
			return;
		}

		std::cout << "[EVENTSUB] " << msg.headerText << " | " << msg.text << '\n';
		TwitchBot::SendAlert(msg);
	}
}

std::string Events::JoinRecipients(const std::vector<std::string>& names)
{
	if (names.empty()) { return ""; }
	if (names.size() == 1) { return names[0]; }
	if (names.size() == 2) { return names[0] + " and " + names[1]; }

	std::string out;
	for (size_t i = 0; i < names.size(); ++i)
	{
		if (i > 0)
		{
			out += (i + 1 == names.size()) ? ", and " : ", ";
		}
		out += names[i];
	}
	return out;
}

void Events::SendGiftCard(const PendingGift& gift)
{
	ChatMessage msg{};
	msg.isAlert = true;
	msg.userId = gift.userId;
	msg.username = gift.username;
	msg.displayName = gift.gifter;
	msg.colorHex = gift.colorHex;

	msg.cardType = ChatCardType::Gift;

	int count = std::max(gift.expectedTotal, static_cast<int>(gift.recipients.size()));

	if (count <= 1 && gift.recipients.size() == 1)
	{
		msg.headerText = "Gift Sub • " + gift.tier;
		msg.text = gift.gifter + " gifted a " + gift.tier + " sub to " + gift.recipients[0] + "!";
		if (gift.cumulativeTotal > 1)
		{
			msg.text += " (" + std::to_string(gift.cumulativeTotal) + " total gifted)";
		}
	}
	else
	{
		msg.headerText = "Community Gift (" + gift.tier + ") • " + std::to_string(count) + " Subs";
		if (gift.cumulativeTotal > count)
		{
			msg.headerText += " • " + std::to_string(gift.cumulativeTotal) + " Total";
		}

		if (!gift.recipients.empty())
		{
			msg.text = gift.gifter + " gifted " + std::to_string(count) + " " + gift.tier +
				" subs to: " + JoinRecipients(gift.recipients) + "!";
		}
		else
		{
			msg.text = gift.gifter + " gifted " + std::to_string(count) + " " + gift.tier +
				" subs to the community!";
		}
	}

	msg.segments.push_back(TextSegment{ msg.text });
	std::cout << "[EVENTSUB] " << msg.headerText << " | " << msg.text << '\n';
	TwitchBot::SendAlert(msg);
}

void Events::FlushPendingGift(const std::string& giftId)
{
	PendingGift ready;
	{
		std::lock_guard<std::mutex> lock(pendingGiftMtx);
		auto it = pendingGifts.find(giftId);
		if (it == pendingGifts.end()) { return; }
		ready = std::move(it->second);
		pendingGifts.erase(it);
	}

	SendGiftCard(ready);
}

void Events::ScheduleGiftFallback(const std::string& giftId)
{
	if (!eventExecutor.has_value()) { return; }

	asio::co_spawn(*eventExecutor, [giftId]() -> awaitable<void> {
		asio::steady_timer timer(co_await asio::this_coro::executor, std::chrono::seconds(3));
		co_await timer.async_wait(asio::use_awaitable);
		FlushPendingGift(giftId);
	}, asio::detached);
}

void Events::SubscribeToEvent(const std::string& type, const std::string& version)
{
	const std::string bid = OAuth::BroadcasterId();
	if (bid.empty() || sessionId.empty()) { return; }

	nlohmann::json condition = nlohmann::json::object();

	if (type == "channel.raid")
	{
		condition["to_broadcaster_user_id"] = bid;
	}
	else
	{
		condition["broadcaster_user_id"] = bid;
		if (type == "channel.follow" || type == "channel.shoutout.create")
		{
			condition["moderator_user_id"] = bid;
		}
		else if (type == "channel.chat.notification")
		{
			condition["user_id"] = bid;
		}
	}

	nlohmann::json payload = {
		{ "type", type },
		{ "version", version },
		{ "condition", condition },
		{ "transport", {
			{ "method", "websocket" },
			{ "session_id", sessionId }
		} }
	};

	const std::string token = OAuth::AccessToken();
	const std::string cid = OAuth::ClientId();

	TaskPool::Post([payload = std::move(payload), token, cid]() {
		if (TaskPool::IsShuttingDown()) { return; }

		cpr::Response r = cpr::Post(
			cpr::Url{ "https://api.twitch.tv/helix/eventsub/subscriptions" },
			cpr::Header{
				{ "Authorization", "Bearer " + token },
				{ "Client-Id", cid },
				{ "Content-Type", "application/json" }
			},
			cpr::Body{ payload.dump() },
			cpr::Timeout{ 10000 }
		);

		if (r.status_code == 202)
		{
			std::cout << "[EVENTSUB] Successfully subscribed to: " << payload["type"] << '\n';
		}
		else if (!TaskPool::IsShuttingDown())
		{
			std::cerr << "[EVENTSUB] Failed to subscribe to " << payload["type"]
				<< " (HTTP " << r.status_code << "): " << r.text << '\n';
		}
	});
}

std::string Events::JsonStr(const nlohmann::json& j, const char* key, const std::string& fallback)
{
	if (j.contains(key) && j[key].is_string()) { return j[key].get<std::string>(); }
	return fallback;
}

int Events::JsonInt(const nlohmann::json& j, const char* key, int fallback)
{
	if (j.contains(key) && j[key].is_number_integer()) { return j[key].get<int>(); }
	return fallback;
}

bool Events::JsonBool(const nlohmann::json& j, const char* key, bool fallback)
{
	if (j.contains(key) && j[key].is_boolean()) { return j[key].get<bool>(); }
	return fallback;
}

std::string Events::FormatTier(const nlohmann::json& subObj)
{
	if (JsonBool(subObj, "is_prime")) { return "Prime"; }
	std::string raw = JsonStr(subObj, "sub_tier", "1000");
	if (raw == "2000") { return "Tier 2"; }
	if (raw == "3000") { return "Tier 3"; }
	return "Tier 1";
}

bool Events::HasVisibleText(std::string_view sv)
{
	return sv.find_first_not_of(" \t\r\n") != std::string_view::npos;
}

bool Events::PopulateMessageFragments(const nlohmann::json& event, ChatMessage& msg)
{
	if (!event.contains("message") || !event["message"].is_object()) { return false; }

	const auto& m = event["message"];
	std::string rawText = JsonStr(m, "text");
	if (!HasVisibleText(rawText)) { return false; }

	msg.text = rawText;

	if (m.contains("fragments") && m["fragments"].is_array() && !m["fragments"].empty())
	{
		for (const auto& frag : m["fragments"])
		{
			std::string type = JsonStr(frag, "type", "text");
			if (type == "emote" && frag.contains("emote") && frag["emote"].is_object())
			{
				std::string emoteId = JsonStr(frag["emote"], "id");
				if (!emoteId.empty())
				{
					msg.segments.push_back(EmoteSegment{ emoteId });
					continue;
				}
			}
			else if (type == "gif" && frag.contains("gif") && frag["gif"].is_object())
			{
				std::string gifId = JsonStr(frag["gif"], "gif_id");
				std::string gifUrl = JsonStr(frag["gif"], "url");
				if (!gifUrl.empty() && (gifUrl.starts_with("https://") || gifUrl.starts_with("http://")))
				{
					msg.segments.push_back(GifSegment{ std::move(gifId), std::move(gifUrl), JsonStr(frag, "text") });
					continue;
				}
			}

			std::string fragText = JsonStr(frag, "text");
			if (!fragText.empty())
			{
				msg.segments.push_back(TextSegment{ fragText });
			}
		}
	}
	else
	{
		msg.segments.push_back(TextSegment{ rawText });
	}

	return !msg.segments.empty();
}