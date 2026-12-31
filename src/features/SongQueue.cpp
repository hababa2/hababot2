#include "features/SongQueue.hpp"

#include "core/Config.hpp"
#include "core/Formatting.hpp"
#include "core/Paths.hpp"
#include "features/Commands.hpp"
#include "features/SngReader.hpp"
#include "features/SongLibrary.hpp"
#include "media/TextureLoader.hpp"
#include "net/OAuth.hpp"
#include "twitch/TwitchBot.hpp"
#include "ui/Theme.hpp"
#include "ui/Window.hpp"

#include "cpr/cpr.h"
#include "imgui.h"
#include "json.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <unordered_map>

#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#include <wincrypt.h>
#include <d3d11.h>

#pragma comment(lib, "crypt32.lib")

std::mutex SongQueue::mtx;

std::deque<SongRequest> SongQueue::songQueue;
std::string SongQueue::currentSongDisplay;
std::string SongQueue::currentSongRequester;
int64_t SongQueue::currentSongLengthMs = 0;
std::filesystem::file_time_type SongQueue::lastSongWriteTime{};
std::chrono::steady_clock::time_point SongQueue::lastSongPollTime{};

ID3D11ShaderResourceView* SongQueue::currentAlbumArt = nullptr;
ID3D11ShaderResourceView* SongQueue::defaultAlbumArt = nullptr;
std::string SongQueue::currentAlbumArtDataUri;
std::string SongQueue::defaultAlbumArtDataUri;

void SongQueue::Shutdown()
{
	std::lock_guard<std::mutex> lock(mtx);
	currentAlbumArtDataUri.clear();
	defaultAlbumArtDataUri.clear();
	if (currentAlbumArt)
	{
		currentAlbumArt->Release();
		currentAlbumArt = nullptr;
	}
	if (defaultAlbumArt)
	{
		defaultAlbumArt->Release();
		defaultAlbumArt = nullptr;
	}
}

void SongQueue::LoadFromConfig()
{
	std::vector<PersistedSongRequest> savedItems;
	{
		std::lock_guard<std::mutex> cfgLock(Config::mtx);
		savedItems = Config::data.queue.items;
	}

	std::lock_guard<std::mutex> lock(mtx);

	songQueue.clear();
	for (const auto& item : savedItems)
	{
		int64_t len = item.lengthMs > 0
			? item.lengthMs
			: SongLibrary::FindSongLengthMs(item.request);
		songQueue.push_back(SongRequest{ item.request, item.requester, len });
	}
}

void SongQueue::SaveToConfig()
{
	{
		std::lock_guard<std::mutex> lock(mtx);
		Config::data.queue.items.clear();

		for (const auto& song : songQueue)
		{
			Config::data.queue.items.push_back({ song.request, song.requester, song.lengthMs });
		}
	}

	Config::Save();
}


void SongQueue::UpdateCurrentSong()
{
	auto now = std::chrono::steady_clock::now();

	if (now - lastSongPollTime < std::chrono::milliseconds(1000)) { return; }
	lastSongPollTime = now;

	std::string songPathStr;
	{
		std::lock_guard<std::mutex> lock(Config::mtx);
		songPathStr = Config::data.currentSongPath;
	}
	if (songPathStr.empty()) { return; }

	std::filesystem::path songPath = Paths::FromUtf8(songPathStr);
	std::error_code ec;

	if (!std::filesystem::exists(songPath, ec)) { return; }

	auto writeTime = std::filesystem::last_write_time(songPath, ec);
	if (ec || writeTime == lastSongWriteTime) { return; }
	lastSongWriteTime = writeTime;

	std::ifstream file(songPath);
	if (!file.is_open()) { return; }

	std::string rawContents;
	std::string formattedDisplay;
	std::string line;

	while (std::getline(file, line))
	{
		while (!line.empty() && (line.back() == '\r' || line.back() == '\n'))
		{
			line.pop_back();
		}
		if (line.empty()) { continue; }

		rawContents += line + " ";

		if (!formattedDisplay.empty()) { formattedDisplay += " - "; }
		formattedDisplay += line;
	}

	if (formattedDisplay.empty())
	{
		{
			std::lock_guard<std::mutex> lock(mtx);
			currentSongDisplay.clear();
			currentSongRequester.clear();
			currentSongLengthMs = 0;
		}
		ClearAlbumArt();
		BroadcastNowPlaying();
		return;
	}

	bool changed = false;
	{
		std::lock_guard<std::mutex> lock(mtx);
		changed = (formattedDisplay != currentSongDisplay);
	}

	if (changed)
	{
		int64_t foundLen = SongLibrary::FindSongLengthMs(rawContents);
		UpdateAlbumArt(rawContents);

		bool poppedFromQueue = false;
		{
			std::lock_guard<std::mutex> lock(mtx);
			currentSongDisplay = formattedDisplay;
			currentSongRequester.clear();
			currentSongLengthMs = foundLen;

			for (auto it = songQueue.begin(); it != songQueue.end(); ++it)
			{
				if (DoesSongMatchRequest(rawContents, it->request))
				{
					currentSongRequester = it->requester;
					if (it->lengthMs > 0) { currentSongLengthMs = it->lengthMs; }
					songQueue.erase(it);
					poppedFromQueue = true;
					break;
				}
			}
		}

		if (poppedFromQueue)
		{
			BroadcastQueue();
			SaveToConfig();
		}

		BroadcastNowPlaying();
	}
}

bool SongQueue::DoesSongMatchRequest(std::string_view currentSongRaw, std::string_view requestQuery)
{
	std::string strippedSong = SongLibrary::StripParentheticals(currentSongRaw);
	std::string strippedQuery = SongLibrary::StripParentheticals(requestQuery);

	std::vector<std::string> songTokens = SongLibrary::TokenizeWords(currentSongRaw);
	std::vector<std::string> strippedSongTokens = SongLibrary::TokenizeWords(strippedSong);
	std::vector<std::string> rawQueryTokens = SongLibrary::TokenizeWords(strippedQuery);

	if (songTokens.empty() || rawQueryTokens.empty()) { return false; }

	static constexpr std::array<std::string_view, 51> fillerWords = {
		"play", "some", "something", "anything", "any", "by", "from",
		"the", "a", "an", "of", "on", "in", "to", "for", "with", "and",
		"song", "songs", "track", "tune", "chart", "drums", "drum",
		"clone", "hero", "ch", "pls", "plz", "please", "can", "you",
		"do", "we", "get", "hear", "have", "now", "want",
		"kappa", "lul", "pog", "pogchamp", "catjam", "peped", "kekw",
		"monkas", "sadge", "pepega", "ez", "clap"
	};

	auto isFiller = [&](std::string_view word) {
		return std::find(fillerWords.begin(), fillerWords.end(), word) != fillerWords.end();
	};

	std::vector<std::string> queryTokens;
	for (const std::string& token : rawQueryTokens)
	{
		if (!isFiller(token)) { queryTokens.push_back(token); }
	}

	if (queryTokens.empty()) { queryTokens = std::move(rawQueryTokens); }

	std::string fullAcronym;
	for (const std::string& token : songTokens)
	{
		if (!token.empty()) { fullAcronym.push_back(token[0]); }
	}

	std::string strictAcronym;
	for (const std::string& token : strippedSongTokens)
	{
		if (!token.empty() && !isFiller(token)) { strictAcronym.push_back(token[0]); }
	}

	auto levenshtein = [](std::string_view s1, std::string_view s2) {
		size_t len1 = s1.size();
		size_t len2 = s2.size();

		if (len1 == 0) { return len2; }
		if (len2 == 0) { return len1; }

		std::vector<size_t> col(len2 + 1);
		std::vector<size_t> prevCol(len2 + 1);

		for (size_t i = 0; i <= len2; ++i) { prevCol[i] = i; }
		for (size_t i = 0; i < len1; ++i)
		{
			col[0] = i + 1;
			for (size_t j = 0; j < len2; ++j)
			{
				col[j + 1] = std::min({
					prevCol[j + 1] + 1,
					col[j] + 1,
					prevCol[j] + (s1[i] != s2[j])
					});
			}

			col.swap(prevCol);
		}

		return prevCol[len2];
	};

	int matchedCount = 0;
	for (const std::string& qToken : queryTokens)
	{
		bool tokenMatched = false;

		for (const std::string& sToken : songTokens)
		{
			if (qToken == sToken ||
				(qToken.length() >= 5 && sToken.find(qToken) != std::string::npos) ||
				(sToken.length() >= 5 && qToken.find(sToken) != std::string::npos))
			{
				tokenMatched = true;
				break;
			}

			if (qToken.length() >= 4 && sToken.length() >= 4)
			{
				size_t dist = levenshtein(qToken, sToken);
				if (dist <= 1 || (qToken.length() >= 7 && dist <= 2))
				{
					tokenMatched = true;
					break;
				}
			}
		}

		if (!tokenMatched && qToken.length() >= 3)
		{
			if (fullAcronym.find(qToken) != std::string::npos ||
				strictAcronym.find(qToken) != std::string::npos)
			{
				tokenMatched = true;
			}
		}

		if (tokenMatched) { ++matchedCount; }
	}

	size_t requiredMatches = queryTokens.size();
	if (queryTokens.size() > 3) { requiredMatches = queryTokens.size() - 1; }
	if (queryTokens.size() > 6) { requiredMatches = queryTokens.size() - 2; }

	return matchedCount >= requiredMatches;
}


void SongQueue::LoadDefaultAlbumArt()
{
	if (defaultAlbumArt)
	{
		defaultAlbumArt->Release();
		defaultAlbumArt = nullptr;
	}

	{
		std::lock_guard<std::mutex> lock(mtx);
		defaultAlbumArtDataUri.clear();
	}

	std::error_code ec;
	std::filesystem::path customArt = Paths::DataDir() / L"custom_default_album.img";
	if (std::filesystem::exists(customArt, ec))
	{
		defaultAlbumArt = TextureLoader::CreateSrvFromFile(Window::GetDevice(), Window::GetContext(), customArt);
		if (defaultAlbumArt)
		{
			std::string uri = EncodeFileToDataUri(customArt);
			{
				std::lock_guard<std::mutex> lock(mtx);
				defaultAlbumArtDataUri = std::move(uri);
			}
			BroadcastTheme();
			return;
		}
	}

	EmbeddedResource embedded = Paths::LoadEmbeddedResource(IDR_DEFAULT_ALBUM);
	if (embedded.data && embedded.size > 0)
	{
		defaultAlbumArt = TextureLoader::CreateSrvFromMemory(Window::GetDevice(), Window::GetContext(), embedded.data, embedded.size);
		std::string uri = EncodeImageToDataUri(embedded.data, embedded.size);
		std::lock_guard<std::mutex> lock(mtx);
		defaultAlbumArtDataUri = std::move(uri);
	}

	BroadcastTheme();
}

void SongQueue::ClearAlbumArt()
{
	{
		std::lock_guard<std::mutex> lock(mtx);
		currentAlbumArtDataUri.clear();
	}
	if (currentAlbumArt)
	{
		currentAlbumArt->Release();
		currentAlbumArt = nullptr;
	}
}

void SongQueue::UpdateAlbumArt(std::string_view currentSongRaw)
{
	ClearAlbumArt();

	std::filesystem::path songSource = SongLibrary::FindSongFolder(currentSongRaw);
	if (songSource.empty()) { return; }

	std::error_code ec;
	if (SngReader::IsSngFile(songSource) && std::filesystem::is_regular_file(songSource, ec) && !ec)
	{
		std::vector<uint8_t> artBytes;
		if (SngReader::ExtractAlbumArt(songSource, artBytes) && !artBytes.empty())
		{
			ID3D11ShaderResourceView* loadedSrv = TextureLoader::CreateSrvFromMemory(
				Window::GetDevice(), Window::GetContext(), artBytes.data(), artBytes.size());
			if (loadedSrv)
			{
				currentAlbumArt = loadedSrv;
				std::string uri;
				if (artBytes.size() <= 512 * 1024)
				{
					uri = EncodeImageToDataUri(artBytes.data(), artBytes.size());
				}
				else
				{
					std::vector<uint8_t> compressed = TextureLoader::ResizeAndEncodeJpegFromMemory(
						artBytes.data(), artBytes.size(), 512);
					if (!compressed.empty())
					{
						uri = EncodeImageToDataUri(compressed.data(), compressed.size());
					}
				}
				std::lock_guard<std::mutex> lock(mtx);
				currentAlbumArtDataUri = std::move(uri);
			}
		}
		return;
	}

	static constexpr std::array<const char*, 4> candidates = {
		"album.png", "album.jpg", "album.jpeg", "album.webp"
	};

	for (const char* filename : candidates)
	{
		std::filesystem::path artPath = songSource / filename;
		if (std::filesystem::exists(artPath, ec))
		{
			ID3D11ShaderResourceView* loadedSrv = TextureLoader::CreateSrvFromFile(Window::GetDevice(), Window::GetContext(), artPath);
			if (loadedSrv)
			{
				currentAlbumArt = loadedSrv;
				std::string uri = EncodeFileToDataUri(artPath);
				{
					std::lock_guard<std::mutex> lock(mtx);
					currentAlbumArtDataUri = std::move(uri);
				}
				break;
			}
		}
	}
}

void SongQueue::BroadcastState()
{
	bool reqEnabled = true;
	bool queueVis = true;
	RequestPermission reqPerm = RequestPermission::Everyone;
	{
		std::lock_guard<std::mutex> lock(Config::mtx);
		reqEnabled = Config::data.queue.requestsEnabled;
		queueVis = Config::data.queue.queueVisible;
		reqPerm = Config::data.queue.requestPermission;
	}

	nlohmann::json statePayload = {
		{ "action", "queue_state" },
		{ "requests_enabled", reqEnabled },
		{ "queue_visible", queueVis },
		{ "request_permission", RequestPermissionToString(reqPerm) }
	};
	TwitchBot::SendToRelay(statePayload.dump());
	SaveToConfig();
}

void SongQueue::BroadcastQueue()
{
	nlohmann::json items = nlohmann::json::array();
	{
		std::lock_guard<std::mutex> lock(mtx);
		for (const auto& song : songQueue)
		{
			items.push_back({
				{ "query", song.request },
				{ "requester", song.requester },
				{ "length", song.lengthMs }
				});
		}
	}

	nlohmann::json payload = {
		{ "action", "queue_update" },
		{ "data", std::move(items) }
	};
	TwitchBot::SendToRelay(payload.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace));
}

void SongQueue::BroadcastTheme()
{
	const ThemeData& t = Theme::Current();
	nlohmann::json payload = {
		{ "action", "theme_update" },
		{ "windowBg", ImVec4ToCssRgba(t.windowBg, Config::data.window.backgroundOpacity) },
		{ "titleBar", ImVec4ToCssRgba(t.titleBar) },
		{ "titleBarText", ImVec4ToCssRgba(t.titleBarText) },
		{ "text", ImVec4ToCssRgba(t.text) },
		{ "textMuted", ImVec4ToCssRgba(t.textMuted) },
		{ "accent", ImVec4ToCssRgba(t.accent) },
		{ "surface", ImVec4ToCssRgba(t.surface) },
		{ "border", ImVec4ToCssRgba(t.border) },
		{ "defaultAlbumArt", defaultAlbumArtDataUri },
		{ "earlyBird1stHeader", ImVec4ToCssRgba(t.earlyBird1st.header) },
		{ "earlyBird1stBg", ImVec4ToCssRgba(t.earlyBird1st.background) },
		{ "earlyBird1stAccent", ImVec4ToCssRgba(t.earlyBird1st.accent) },
		{ "earlyBird2ndHeader", ImVec4ToCssRgba(t.earlyBird2nd.header) },
		{ "earlyBird2ndBg", ImVec4ToCssRgba(t.earlyBird2nd.background) },
		{ "earlyBird2ndAccent", ImVec4ToCssRgba(t.earlyBird2nd.accent) },
		{ "earlyBird3rdHeader", ImVec4ToCssRgba(t.earlyBird3rd.header) },
		{ "earlyBird3rdBg", ImVec4ToCssRgba(t.earlyBird3rd.background) },
		{ "earlyBird3rdAccent", ImVec4ToCssRgba(t.earlyBird3rd.accent) }
	};
	TwitchBot::SendToRelay(payload.dump());
}

void SongQueue::BroadcastNowPlaying()
{
	nlohmann::json payload;
	{
		std::lock_guard<std::mutex> lock(mtx);
		payload = {
			{ "action", "now_playing" },
			{ "song", currentSongDisplay },
			{ "requester", currentSongRequester },
			{ "length", currentSongLengthMs },
			{ "album_art", currentAlbumArtDataUri }
		};
	}

	TwitchBot::SendToRelay(payload.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace));
}

void SongQueue::AddToQueue(SongRequest&& request)
{
	int limit = 0;
	int maxLengthSec = 0;
	{
		std::lock_guard<std::mutex> lock(Config::mtx);
		limit = Config::data.queue.maxRequestsPerUser;
		maxLengthSec = Config::data.queue.maxSongLengthSec;
	}

	if (request.lengthMs <= 0)
	{
		request.lengthMs = SongLibrary::FindSongLengthMs(request.request);
	}

	const bool srAction = Commands::IsBuiltInAction("!sr");

	if (maxLengthSec > 0 && request.lengthMs / 1000 > static_cast<int64_t>(maxLengthSec))
	{
		std::string limitStr = Formatting::FormatDuration(static_cast<int64_t>(maxLengthSec) * 1000);
		std::string songStr = Formatting::FormatDuration(request.lengthMs);
		TwitchBot::SendMessage("That song is too long (" + songStr + "). Max allowed length is " + limitStr + ".", srAction);
		return;
	}

	auto toLower = [](std::string s) {
		std::transform(s.begin(), s.end(), s.begin(),
			[](unsigned char c) { return static_cast<char>(std::tolower(c)); });
		return s;
	};
	const std::string lowerNew = toLower(request.request);

	size_t newQueuePos = 0;
	std::string duplicateName;
	bool overLimit = false;

	{
		std::lock_guard<std::mutex> lock(mtx);

		int activeRequests = 0;
		for (const SongRequest& existing : songQueue)
		{
			if (existing.requester == request.requester) { ++activeRequests; }
		}

		if (limit > 0 && activeRequests >= limit)
		{
			overLimit = true;
		}
		else
		{
			for (const SongRequest& existing : songQueue)
			{
				if (toLower(existing.request) == lowerNew)
				{
					duplicateName = existing.request;
					break;
				}
			}
		}

		if (!overLimit && duplicateName.empty())
		{
			songQueue.push_back(request);
			newQueuePos = songQueue.size();
		}
	}

	if (overLimit)
	{
		std::string unit = (limit == 1) ? "song" : "songs";
		TwitchBot::SendMessage("You already have " + std::to_string(limit) + " " + unit +
			" in the queue! Wait for one to play, " + request.requester, srAction);
		return;
	}

	if (!duplicateName.empty())
	{
		TwitchBot::SendMessage("\"" + duplicateName + "\" is already in the queue, " + request.requester, srAction);
		return;
	}

	TwitchBot::SendMessage("Added \"" + request.request + "\" to the queue (#" + std::to_string(newQueuePos) + "), " + request.requester, srAction);

	BroadcastQueue();
	SaveToConfig();
}

size_t SongQueue::QueueSize()
{
	std::lock_guard<std::mutex> lock(mtx);
	return songQueue.size();
}

bool SongQueue::RequestsEnabled()
{
	std::lock_guard<std::mutex> lock(Config::mtx);
	return Config::data.queue.requestsEnabled;
}

RequestPermission SongQueue::GetRequestPermission()
{
	std::lock_guard<std::mutex> lock(Config::mtx);
	return Config::data.queue.requestPermission;
}

namespace
{
	struct RoleCacheEntry
	{
		bool value = false;
		std::chrono::steady_clock::time_point expiresAt{};
	};

	std::mutex roleCacheMtx;
	std::unordered_map<std::string, RoleCacheEntry> roleCache;
	std::unordered_map<std::string, std::string> loginToIdCache;

	bool QueryHelixUserRole(const char* cachePrefix, const char* endpoint, const std::string& userId)
	{
		if (userId.empty()) { return false; }

		const std::string broadcasterId = OAuth::BroadcasterId();
		const std::string token = OAuth::AccessToken();
		const std::string clientId = OAuth::ClientId();
		if (broadcasterId.empty() || token.empty() || clientId.empty()) { return false; }

		if (userId == broadcasterId) { return true; }

		const std::string cacheKey = std::string(cachePrefix) + ":" + broadcasterId + ":" + userId;
		const auto now = std::chrono::steady_clock::now();
		{
			std::lock_guard<std::mutex> lock(roleCacheMtx);
			auto it = roleCache.find(cacheKey);
			if (it != roleCache.end() && now < it->second.expiresAt)
			{
				return it->second.value;
			}
		}

		cpr::Response r = cpr::Get(
			cpr::Url{ endpoint },
			cpr::Parameters{
				{ "broadcaster_id", broadcasterId },
				{ "user_id", userId }
			},
			cpr::Header{
				{ "Authorization", "Bearer " + token },
				{ "Client-Id", clientId }
			},
			cpr::Timeout{ 5000 }
		);

		if (r.status_code != 200)
		{
			return false;
		}

		auto j = nlohmann::json::parse(r.text, nullptr, false);
		bool hasRole = !j.is_discarded() && j.is_object() &&
			j.contains("data") && j["data"].is_array() && !j["data"].empty();

		{
			std::lock_guard<std::mutex> lock(roleCacheMtx);
			if (roleCache.size() > 2048) { roleCache.clear(); }
			roleCache[cacheKey] = RoleCacheEntry{
				hasRole,
				now + (hasRole ? std::chrono::minutes(5) : std::chrono::seconds(15))
			};
		}

		return hasRole;
	}

	std::string ResolveUserIdFromLogin(const std::string& rawLogin)
	{
		if (rawLogin.empty()) { return ""; }

		std::string login = rawLogin;
		std::transform(login.begin(), login.end(), login.begin(),
			[](unsigned char c) { return static_cast<char>(std::tolower(c)); });

		{
			std::lock_guard<std::mutex> lock(roleCacheMtx);
			auto it = loginToIdCache.find(login);
			if (it != loginToIdCache.end()) { return it->second; }
		}

		const std::string token = OAuth::AccessToken();
		const std::string clientId = OAuth::ClientId();
		if (token.empty() || clientId.empty()) { return ""; }

		cpr::Response r = cpr::Get(
			cpr::Url{ "https://api.twitch.tv/helix/users" },
			cpr::Parameters{ { "login", login } },
			cpr::Header{
				{ "Authorization", "Bearer " + token },
				{ "Client-Id", clientId }
			},
			cpr::Timeout{ 5000 }
		);

		if (r.status_code != 200) { return ""; }

		auto j = nlohmann::json::parse(r.text, nullptr, false);
		if (!j.is_discarded() && j.is_object() &&
			j.contains("data") && j["data"].is_array() && !j["data"].empty() &&
			j["data"][0].is_object() && j["data"][0].contains("id") && j["data"][0]["id"].is_string())
		{
			std::string id = j["data"][0]["id"].get<std::string>();
			std::lock_guard<std::mutex> lock(roleCacheMtx);
			if (loginToIdCache.size() > 1024) { loginToIdCache.clear(); }
			loginToIdCache[login] = id;
			return id;
		}

		return "";
	}
}

bool SongQueue::IsUserFollower(const std::string& userId)
{
	return QueryHelixUserRole("follower", "https://api.twitch.tv/helix/channels/followers", userId);
}

bool SongQueue::HasWebRequestPermission(const std::string& userId, const std::string& requesterName, RequestPermission required)
{
	if (required == RequestPermission::Everyone) { return true; }

	std::string uid = userId;
	if (uid.empty() && !requesterName.empty() && requesterName != "Anonymous")
	{
		uid = ResolveUserIdFromLogin(requesterName);
	}
	if (uid.empty()) { return false; }

	const std::string broadcasterId = OAuth::BroadcasterId();
	if (!broadcasterId.empty() && uid == broadcasterId) { return true; }

	if (required == RequestPermission::Broadcaster) { return false; }

	auto isMod = [&]() { return QueryHelixUserRole("mod", "https://api.twitch.tv/helix/moderation/moderators", uid); };
	auto isVip = [&]() { return QueryHelixUserRole("vip", "https://api.twitch.tv/helix/channels/vips", uid); };
	auto isSub = [&]() { return QueryHelixUserRole("sub", "https://api.twitch.tv/helix/subscriptions", uid); };
	auto isFollower = [&]() { return IsUserFollower(uid); };

	switch (required)
	{
	case RequestPermission::Follower:    return isFollower() || isSub() || isVip() || isMod();
	case RequestPermission::Subscriber:  return isSub() || isVip() || isMod();
	case RequestPermission::VIP:         return isVip() || isMod();
	case RequestPermission::Moderator:   return isMod();
	default:                             return false;
	}
}

const char* SongQueue::DetectImageMime(const uint8_t* data, size_t size)
{
	if (size >= 8 && data[0] == 0x89 && data[1] == 'P' && data[2] == 'N' && data[3] == 'G') { return "image/png"; }
	if (size >= 3 && data[0] == 0xFF && data[1] == 0xD8 && data[2] == 0xFF) { return "image/jpeg"; }
	if (size >= 12 && std::memcmp(data, "RIFF", 4) == 0 && std::memcmp(data + 8, "WEBP", 4) == 0) { return "image/webp"; }
	return "image/png";
}

std::string SongQueue::EncodeImageToDataUri(const void* data, size_t size)
{
	if (!data || size == 0 || size > 750 * 1024) { return ""; }

	DWORD b64Len = 0;
	const DWORD flags = CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF;
	if (!CryptBinaryToStringA(static_cast<const BYTE*>(data), static_cast<DWORD>(size), flags, nullptr, &b64Len) || b64Len == 0) { return ""; }

	std::string b64(b64Len, '\0');
	if (!CryptBinaryToStringA(static_cast<const BYTE*>(data), static_cast<DWORD>(size), flags, b64.data(), &b64Len)) { return ""; }
	b64.resize(b64Len);

	const char* mime = DetectImageMime(static_cast<const uint8_t*>(data), size);
	return std::string("data:") + mime + ";base64," + b64;
}

std::string SongQueue::EncodeFileToDataUri(const std::filesystem::path& filepath)
{
	std::ifstream f(filepath, std::ios::binary | std::ios::ate);
	if (!f.is_open()) { return ""; }

	std::streamsize sz = f.tellg();
	if (sz <= 0) { return ""; }

	if (sz <= 512 * 1024)
	{
		std::vector<uint8_t> buf(static_cast<size_t>(sz));
		f.seekg(0, std::ios::beg);
		if (f.read(reinterpret_cast<char*>(buf.data()), sz))
		{
			return EncodeImageToDataUri(buf.data(), buf.size());
		}
		return "";
	}
	f.close();

	std::vector<uint8_t> compressed = TextureLoader::ResizeAndEncodeJpeg(filepath, 512);
	if (compressed.empty()) { return ""; }
	return EncodeImageToDataUri(compressed.data(), compressed.size());
}

std::string SongQueue::ImVec4ToCssRgba(const ImVec4& c, float alphaOverride)
{
	int r = static_cast<int>(std::clamp(c.x, 0.0f, 1.0f) * 255.0f + 0.5f);
	int g = static_cast<int>(std::clamp(c.y, 0.0f, 1.0f) * 255.0f + 0.5f);
	int b = static_cast<int>(std::clamp(c.z, 0.0f, 1.0f) * 255.0f + 0.5f);
	float a = (alphaOverride >= 0.0f) ? std::clamp(alphaOverride, 0.0f, 1.0f) : std::clamp(c.w, 0.0f, 1.0f);

	char buf[64];
	snprintf(buf, sizeof(buf), "rgba(%d, %d, %d, %.3f)", r, g, b, a);
	return std::string(buf);
}
