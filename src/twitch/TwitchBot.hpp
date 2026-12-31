#pragma once

#include "core/Queue.hpp"
#include "ui/Theme.hpp"

#include "imgui.h"

#include "boost/asio.hpp"
#include "boost/beast.hpp"
#include "boost/beast/ssl.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <deque>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <queue>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <variant>
#include <vector>

#undef SendMessage

namespace asio = boost::asio;
namespace beast = boost::beast;
namespace websocket = beast::websocket;

using asio::awaitable;
using asio::use_awaitable;

enum class ChatQueueAction
{
	AddMessage,
	DeleteMessage,
	DeleteUser,
	ClearAll
};

enum class AutoModAction
{
	Allow,
	Hold,
	Timeout,
	Ban
};

struct TwitchUser
{
	std::string id;
	std::string login;
	std::string displayName;
	std::string color = "#FFFFFF";

	std::string badgeInfo;
	std::string rawBadges = "";

	bool mod = false;
	bool vip = false;
	bool turbo = false;
	bool firstMsg = false;
	bool returning = false;
	bool subscriber = false;
	bool broadcaster = false;
};

struct EmotePlacement
{
	std::string imageId;
	int startIndex = 0;
	int endIndex = 0;
};

struct GifPlacement
{
	std::string gifId;
	std::string url;
	int startIndex = 0;
	int endIndex = 0;
};

struct CheermoteTier
{
	int minBits = 0;
	std::string url;
	ImVec4 color;
};

struct TextSegment
{
	std::string text;
};

struct EmoteSegment
{
	std::string emoteId;
};

struct CheerSegment
{
	std::string url;
	std::string amountText;
	ImVec4 color;
};

struct LinkSegment
{
	std::string displayText;
	std::string url;
};

struct GifSegment
{
	std::string gifId;
	std::string url;
	std::string altText;
};

using ChatSegment = std::variant<TextSegment, EmoteSegment, CheerSegment, LinkSegment, GifSegment>;

struct ChatMessage
{
	ChatQueueAction action = ChatQueueAction::AddMessage;

	std::string targetMsgId;
	std::string targetUserId;
	std::string roomId;
	std::string sourceRoomId;
	std::string autoModReason;
	bool isDeleted = false;
	bool isAction = false;
	bool isAlert = false;
	bool isGigantified = false;

	std::string id;
	std::string userId;
	std::string username;
	std::string displayName;
	std::string colorHex;

	std::string text;
	std::vector<ChatSegment> segments;
	uint64_t timestamp = 0;
	uint32_t bits = 0;

	ChatCardType cardType = ChatCardType::None;
	bool hasBackground = false;
	ImVec4 backgroundColor = ImVec4(0.0f, 0.0f, 0.0f, 0.0f);
	std::string headerText;
	ImVec4 headerColor = ImVec4(1.0f, 1.0f, 1.0f, 1.0f);
	bool hasAccentBar = false;
	ImVec4 accentColor = ImVec4(1.0f, 1.0f, 1.0f, 1.0f);

	bool mod = false;
	bool vip = false;
	bool turbo = false;
	bool firstMsg = false;
	bool returning = false;
	bool subscriber = false;
	bool broadcaster = false;
	bool isFromSharedChat = false;

	std::string badgeInfo;
	std::string rawBadgesTag;
	std::string customRewardId;
	std::string messageEffect;
	std::vector<EmotePlacement> emotes;
	std::vector<GifPlacement> gifs;

	std::string replyParentId;
	std::string replyParentUser;
	std::string replyParentMsg;
};

struct RaidTrackerState
{
	std::string raiderChannel;
	std::chrono::steady_clock::time_point expiresAt;
};

struct HypeTrainState
{
	bool isActive = false;
	int level = 0;
	int progress = 0;
	int goal = 100;
};

struct ParsedLink
{
	LinkSegment segment;
	size_t consumedLen = 0;
};

struct SharedChannelInfo
{
	std::string displayName;
	std::string avatarUrl;
};

struct EarlyBirdSlot
{
	bool claimed = false;
	std::string displayName;
	int timesCount = 0;
};

struct ChatterEntry
{
	std::string userId;
	std::string login;
	std::string displayName;
};

struct ChatterRoleHint
{
	bool broadcaster = false;
	bool mod = false;
	bool vip = false;
	bool subscriber = false;
	std::string colorHex;
};

struct ChatterListSnapshot
{
	std::vector<ChatterEntry> chatters;
	std::unordered_map<std::string, ChatterRoleHint> roleHints;
	int total = 0;
	bool isLoading = false;
	bool needsReauth = false;
	std::string errorMsg;
};

struct TwitchTokens;

class TwitchBot
{
public:
	static void Initialize(asio::io_context& ioc, asio::ssl::context& ctx);
	static void Shutdown();
	static void RequestReconnect();
	static bool IsRunning();
	static void LoadFonts();
	static awaitable<void> Run();
	static void Render();

	static void SendMessage(const std::string& text, bool isAction = false);
	static void SendAlert(ChatMessage& alert);
	static void NotifyRaid(const std::string& fromChannelName);

	static void UpdateHypeTrain(int level, int progress, int goal, bool setActive);
	static void ResetHypeTrain();
	static HypeTrainState GetHypeTrainSnapshot();

	static void RecordEarlyBirdClaim(int placeNum, const std::string& displayName, int timesCount);
	static std::array<EarlyBirdSlot, 3> GetEarlyBirdSlots();
	static void ResetEarlyBirdSlots();
	static void BroadcastEarlyBird();

	static void FetchChattersAsync(bool force = false);
	static ChatterListSnapshot GetChatterListSnapshot();
	static void RecordChatterRoleHint(const ChatMessage& msg);

	static void BanUser(const std::string& targetUserId, int durationSeconds = 0, const std::string& reason = "Spam bot");
	static void DeleteChatMessage(const std::string& messageId);

	static ImFont* font;
	static ImFont* boldFont;
	static ImFont* italicFont;
	static ImFont* headerFont;

private:
	static void Start();

	static asio::awaitable<void> ConnectToRelay();
	static asio::awaitable<void> RelayWriteLoop();
	static void SendToRelay(const std::string& msg);

	static ImFont* LoadFontWithFallbacks(ImGuiIO& io, int resourceId, float sizePx);

	static void RenderChat();
	static void RenderEarlyBirdBar();
	static void RenderQueueWindow();
	static void RenderChatterListWindow();
	static void DrawUsername(const ChatMessage& msg);
	static void DrawMessage(const ChatMessage& msg);
	static void DrawPinIcon(ImDrawList* drawList, ImVec2 pMin, ImVec2 pMax, bool pinned, ImVec4 baseCol);

	static void FetchCheermotes();
	static void SyncEarlyBirdCount();

	static std::optional<ChatMessage> ParseMsg(std::string_view raw);
	static bool IsEmojiCodepoint(uint32_t cp);
	static std::optional<CheerSegment> TryParseCheermote(std::string_view word);
	static void AppendTextWithEmojis(std::vector<ChatSegment>& segments, const std::string& text, bool hasBits = false);
	static bool IsExactMention(const std::vector<ChatSegment>& segments);
	static std::vector<EmotePlacement> ParseEmotes(const std::string& rawEmotes);
	static std::vector<GifPlacement> ParseGifs(std::string_view rawGifs);
	static void ParseState(std::string_view raw, TwitchUser& user);
	static std::optional<ParsedLink> TryParseLink(std::string_view word);
	static std::string FormatEffectName(std::string_view rawId);
	static AutoModAction EvaluateMessage(ChatMessage& msg);
	static std::string NormalizeForSpamCheck(std::string_view input);
	static awaitable<void> WriteLoop();

	static SharedChannelInfo GetSharedChannelInfo(const std::string& roomId);
	static void RequestSharedChannelInfoAsync(const std::string& roomId);

	static size_t Utf8CharLen(unsigned char c);
	static size_t NextFittingChunk(std::string_view sv, float maxWidth);

	static void DrawEffectAccentBar(ImDrawList* drawList, ImVec2 posMin, ImVec2 posMax, std::string_view effectId, const ImVec4& baseAccent, float dpiScale);
	static ImVec4 HexToImvec4(const std::string& hex);
	static ImVec4 HsvToRgba(float h, float s, float v, float a);
	static ImVec4 LerpColor(const ImVec4& a, const ImVec4& b, float t);

	static constexpr size_t MaxChatHistory = 200;

	using WsStream = websocket::stream<beast::ssl_stream<asio::ip::tcp::socket>>;

	static bool botStarted;
	static std::atomic<bool> isRunning;
	static bool ircWriteInProgress;
	static bool relayWriteInProgress;
	static std::atomic<bool> relayConnected;
	static std::mutex mtx;
	static TwitchUser bot;

	static asio::io_context* ioc;
	static asio::ssl::context* sslCtx;
	static std::shared_ptr<WsStream> ws;
	static std::shared_ptr<WsStream> relayWs;
	static std::queue<std::string> relayWriteQueue;

	static std::unordered_map<std::string, std::vector<CheermoteTier>> cheermotes;
	static std::unordered_set<std::string> knownChatters;
	static std::unordered_set<std::string> confirmedRaiders;
	static ThreadSafeQueue<ChatMessage> chatQueue;
	static std::queue<std::string> writeQueue;
	static std::deque<ChatMessage> chatHistory;
	static RaidTrackerState activeRaid;
	static HypeTrainState hypeTrain;

	static std::mutex sharedChannelMtx;
	static std::unordered_map<std::string, SharedChannelInfo> sharedChannels;
	static std::unordered_set<std::string> sharedChannelPending;

	static std::atomic<int> earlyBirdCount;
	static std::mutex earlyBirdMtx;
	static std::array<EarlyBirdSlot, 3> earlyBirdSlots;

	static std::mutex chatterMtx;
	static std::vector<ChatterEntry> chatterList;
	static std::unordered_map<std::string, ChatterRoleHint> chatterRoleHints;
	static int chatterTotal;
	static std::atomic<bool> chatterLoading;
	static bool chatterNeedsReauth;
	static std::string chatterError;
	static std::chrono::steady_clock::time_point chatterLastFetch;

	friend class Events;
	friend class SongQueue;
	friend class SongLibrary;
	friend class Commands;
	friend class Config;
	friend class Debug;
};