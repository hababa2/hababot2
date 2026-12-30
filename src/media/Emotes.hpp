#pragma once

#include "json.hpp"

#include <chrono>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

struct ID3D11Device;
struct ID3D11ShaderResourceView;

struct EmoteTexture
{
	std::vector<ID3D11ShaderResourceView*> frames;
	std::vector<int> delays;
	int totalDurationMs = 0;
	uint32_t width = 0;
	uint32_t height = 0;
	bool isAnimated = false;
	bool inFlight = false;
	std::chrono::steady_clock::time_point retryAfter{};
	std::chrono::steady_clock::time_point lastUsed{};

	void ReleaseFrames();
};

struct GifFrame
{
	ID3D11ShaderResourceView* srv = nullptr;
	float width = 0.0f;
	float height = 0.0f;
	bool loading = false;
};

class Emotes
{
public:
	static void Initialize(ID3D11Device* device);
	static void Shutdown();

	static ID3D11ShaderResourceView* GetEmote(const std::string& emoteId, bool isJumbo = false);
	static GifFrame GetGif(const std::string& url);
	static bool LoadEmoteFromMemory(const unsigned char* buffer, size_t bufferLength, ID3D11Device* d3dDevice, EmoteTexture& outEmote);
	static bool LoadGifFromMemory(const unsigned char* buffer, size_t bufferLength, ID3D11Device* d3dDevice, EmoteTexture& outGif);

	static void LoadThirdPartyEmotesAsync(const std::string& broadcasterId);
	static std::optional<std::string> FindThirdPartyEmote(std::string_view code);

private:
	static ID3D11ShaderResourceView* SelectCurrentFrame(const EmoteTexture& tex);
	static void EvictOldestGifsLocked();

	static void Parse7TVEmotesArray(const nlohmann::json& emotes, std::unordered_map<std::string, std::string>& out);
	static void Load7TV(const std::string& broadcasterId, std::unordered_map<std::string, std::string>& out);
	static void ParseBTTVArray(const nlohmann::json& arr, std::unordered_map<std::string, std::string>& out);
	static void LoadBTTV(const std::string& broadcasterId, std::unordered_map<std::string, std::string>& out);
	static void ParseFFZSets(const nlohmann::json& sets, std::unordered_map<std::string, std::string>& out);
	static void LoadFFZ(const std::string& broadcasterId, std::unordered_map<std::string, std::string>& out);
	static std::string EnsureHttps(std::string url);
	static std::string JsonString(const nlohmann::json& obj, const char* key);

	static std::unordered_map<std::string, EmoteTexture> cache;
	static std::unordered_map<std::string, EmoteTexture> gifCache;
	static std::mutex mutex;
	static ID3D11Device* device;

	static std::unordered_map<std::string, std::string> thirdPartyEmotes;
	static std::mutex thirdPartyMutex;
};