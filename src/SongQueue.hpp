#pragma once

#include "boost/asio.hpp"
#include "boost/beast.hpp"

#include <queue>
#include <string>
#include <filesystem>

#undef SendMessage

namespace beast = boost::beast;
namespace asio = boost::asio;
namespace http = beast::http;

using asio::awaitable;
using asio::use_awaitable;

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

	static void RenderSongQueue();

	static void UpdateCurrentSong();
	static bool DoesSongMatchRequest(std::string_view currentSongRaw, std::string_view requestQuery);

	static ID3D11ShaderResourceView* CreateSrvFromFile(ID3D11Device* device, ID3D11DeviceContext* context, const std::filesystem::path& filepath);
	static ID3D11ShaderResourceView* CreateSrvFromMemory(ID3D11Device* device, ID3D11DeviceContext* context, const void* data, int size);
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

private:
	static std::string FormatDuration(int64_t ms);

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

	static bool requestsEnabled;
	static bool queueVisible;

	static HANDLE JobHandle;
	static HANDLE ProcessHandle;

	friend class TwitchBot;
	friend class Commands;
};