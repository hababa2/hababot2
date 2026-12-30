#pragma once

#include "core/Config.hpp"

#include <chrono>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <mutex>
#include <string>
#include <string_view>

struct ImVec4;

struct ID3D11Device;
struct ID3D11DeviceContext;
struct ID3D11ShaderResourceView;

struct SongRequest
{
	std::string request;
	std::string requester;
	int64_t lengthMs = 0;
};

class SongQueue
{
public:
	static void LoadFromConfig();
	static void SaveToConfig();
	static void Shutdown();

	static void RenderSongQueue();

	static void UpdateCurrentSong();
	static bool DoesSongMatchRequest(std::string_view currentSongRaw, std::string_view requestQuery);

	static void LoadDefaultAlbumArt();
	static void UpdateAlbumArt(std::string_view currentSongRaw);
	static void ClearAlbumArt();

	static void BroadcastState();
	static void BroadcastQueue();
	static void BroadcastTheme();
	static void BroadcastNowPlaying();

	static void AddToQueue(SongRequest&& request);

	static size_t QueueSize();
	static bool RequestsEnabled();
	static RequestPermission GetRequestPermission();
	static bool HasWebRequestPermission(const std::string& userId, const std::string& requesterName, RequestPermission required);
	static bool IsUserFollower(const std::string& userId);

private:
	static const char* DetectImageMime(const uint8_t* data, size_t size);
	static std::string EncodeImageToDataUri(const void* data, size_t size);
	static std::string EncodeFileToDataUri(const std::filesystem::path& filepath);
	static std::string ImVec4ToCssRgba(const ImVec4& c, float alphaOverride = -1.0f);

	static std::mutex mtx;

	static std::deque<SongRequest> songQueue;
	static std::string currentSongDisplay;
	static std::string currentSongRequester;
	static int64_t currentSongLengthMs;
	static std::filesystem::file_time_type lastSongWriteTime;
	static std::chrono::steady_clock::time_point lastSongPollTime;

	static ID3D11ShaderResourceView* currentAlbumArt;
	static ID3D11ShaderResourceView* defaultAlbumArt;
	static std::string currentAlbumArtDataUri;
	static std::string defaultAlbumArtDataUri;

	friend class TwitchBot;
	friend class Commands;
	friend class Config;
};