#pragma once

#include <chrono>
#include <mutex>
#include <string>
#include <unordered_map>

struct ID3D11Device;
struct ID3D11ShaderResourceView;

class Badges
{
	struct CacheEntry
	{
		ID3D11ShaderResourceView* srv = nullptr;
		bool inFlight = false;
		std::chrono::steady_clock::time_point retryAfter{};
	};

public:
	static void Initialize(ID3D11Device* device);
	static void Shutdown();

	static void LoadBadgeMappings(const std::string& accessToken, const std::string& clientId, const std::string& channelName);
	static ID3D11ShaderResourceView* GetBadge(const std::string& badgeKey);

private:
	static std::unordered_map<std::string, CacheEntry> cache;
	static std::unordered_map<std::string, std::string> urlMap;
	static std::mutex mutex;
	static ID3D11Device* device;
};
