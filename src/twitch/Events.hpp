#pragma once

#include "json.hpp"

#include "boost/asio.hpp"
#include "boost/beast.hpp"
#include "boost/beast/ssl.hpp"

#include "cpr/cpr.h"

#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

struct ChatMessage;

class Events
{
	struct PendingGift
	{
		std::string gifter;
		std::string userId;
		std::string username;
		std::string colorHex = "#9146FF";
		std::string tier = "Tier 1";
		int expectedTotal = 0;
		int cumulativeTotal = 0;
		bool hasSummary = false;
		std::vector<std::string> recipients;
	};

public:
	static boost::asio::awaitable<void> Run();
	static void RequestReconnect();
	static void ParseMessage(const std::string& rawJson);

private:
    static void SubscribeToEvent(const std::string& type, const std::string& version);
    static void ProcessChatNotification(const nlohmann::json& event);

	static std::string JsonStr(const nlohmann::json& j, const char* key, const std::string& fallback = "");
	static int JsonInt(const nlohmann::json& j, const char* key, int fallback = 0);
	static bool JsonBool(const nlohmann::json& j, const char* key, bool fallback = false);
	static std::string FormatTier(const nlohmann::json& subObj);
	static bool HasVisibleText(std::string_view sv);
	static bool PopulateMessageFragments(const nlohmann::json& event, ChatMessage& msg);

	static std::string JoinRecipients(const std::vector<std::string>& names);
	static void SendGiftCard(const PendingGift& gift);
	static void FlushPendingGift(const std::string& giftId);
	static void ScheduleGiftFallback(const std::string& giftId);

	static std::string sessionId;
	static std::string pendingReconnectUrl;

	static std::optional<boost::asio::any_io_executor> eventExecutor;
	static std::mutex pendingGiftMtx;
	static std::unordered_map<std::string, PendingGift> pendingGifts;
};