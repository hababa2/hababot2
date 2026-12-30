#include "media/Badges.hpp"

#include "media/TextureLoader.hpp"
#include "net/OAuth.hpp"
#include "core/TaskPool.hpp"

#include "json.hpp"

#include "cpr/cpr.h"

#include <d3d11.h>

#include <iostream>

std::unordered_map<std::string, Badges::CacheEntry> Badges::cache;
std::unordered_map<std::string, std::string> Badges::urlMap;
std::mutex Badges::mutex;
ID3D11Device* Badges::device = nullptr;

void Badges::Initialize(ID3D11Device* device_)
{
	std::lock_guard<std::mutex> lock(mutex);
	device = device_;
}

void Badges::Shutdown()
{
	std::lock_guard<std::mutex> lock(mutex);
	for (auto& [_, entry] : cache)
	{
		if (entry.srv)
		{
			entry.srv->Release();
			entry.srv = nullptr;
		}
	}
	cache.clear();
	urlMap.clear();
	device = nullptr;
}

void Badges::LoadBadgeMappings(const std::string& accessToken, const std::string& clientId, const std::string& /*channelName*/)
{
	std::string broadcasterId = OAuth::BroadcasterId();

	TaskPool::Post([accessToken, clientId, broadcasterId]() {
		if (TaskPool::IsShuttingDown()) { return; }

		cpr::Header helixHeaders{
			{"Authorization", "Bearer " + accessToken},
			{"Client-Id", clientId}
		};

		std::unordered_map<std::string, std::string> fetchedUrls;

		auto FetchEndpoint = [&](const std::string& url) {
			cpr::Response r = cpr::Get(cpr::Url{ url }, helixHeaders, cpr::Timeout{ 10000 });
			if (r.status_code != 200)
			{
				std::cerr << "[Badges] HTTP " << r.status_code << " fetching " << url << "\n";
				return;
			}

			try
			{
				nlohmann::json j = nlohmann::json::parse(r.text);
				if (!j.is_object() || !j.contains("data") || !j["data"].is_array()) { return; }

				for (const auto& set : j["data"])
				{
					if (!set.is_object() || !set.contains("set_id") || !set["set_id"].is_string()) { continue; }
					if (!set.contains("versions") || !set["versions"].is_array()) { continue; }

					std::string setId = set["set_id"].get<std::string>();
					for (const auto& version : set["versions"])
					{
						if (!version.is_object()) { continue; }
						if (!version.contains("id") || !version["id"].is_string()) { continue; }
						if (!version.contains("image_url_1x") || !version["image_url_1x"].is_string()) { continue; }

						std::string versionId = version["id"].get<std::string>();
						fetchedUrls[setId + "/" + versionId] = version["image_url_1x"].get<std::string>();
					}
				}
			}
			catch (const std::exception& e)
			{
				std::cerr << "[Badges] Parse error for " << url << ": " << e.what() << "\n";
			}
		};

		FetchEndpoint("https://api.twitch.tv/helix/chat/badges/global");

		if (!broadcasterId.empty())
		{
			FetchEndpoint("https://api.twitch.tv/helix/chat/badges?broadcaster_id=" + broadcasterId);
			std::cout << "[SYSTEM] Badge mappings loaded successfully for ID: " << broadcasterId << '\n';
		}
		else
		{
			std::cout << "[SYSTEM] Global badges loaded. Skipped channel badges (No ID).\n";
		}

		if (TaskPool::IsShuttingDown()) { return; }

		std::lock_guard<std::mutex> lock(mutex);
		for (auto& [k, v] : fetchedUrls)
		{
			urlMap[k] = std::move(v);
		}
	});
}

ID3D11ShaderResourceView* Badges::GetBadge(const std::string& badgeKey)
{
	std::lock_guard<std::mutex> lock(mutex);

	auto it = cache.find(badgeKey);
	if (it != cache.end())
	{
		if (it->second.srv) { return it->second.srv; }
		if (it->second.inFlight || std::chrono::steady_clock::now() < it->second.retryAfter)
		{
			return nullptr;
		}
	}

	auto urlIt = urlMap.find(badgeKey);
	if (urlIt == urlMap.end() || !device) { return nullptr; }

	CacheEntry& entry = cache[badgeKey];
	entry.inFlight = true;
	std::string url = urlIt->second;

	TaskPool::Post([badgeKey, url]() {
		if (TaskPool::IsShuttingDown()) { return; }

		cpr::Response r = cpr::Get(cpr::Url{ url }, cpr::Timeout{ 10000 });
		ID3D11ShaderResourceView* srv = nullptr;

		if (!TaskPool::IsShuttingDown() && r.status_code == 200 && !r.text.empty())
		{
			ID3D11Device* localDevice = nullptr;
			{
				std::lock_guard<std::mutex> devLock(mutex);
				localDevice = device;
			}
			if (localDevice)
			{
				srv = TextureLoader::CreateSrvFromMemory(localDevice, nullptr, r.text.data(), r.text.size());
			}
		}

		std::lock_guard<std::mutex> innerLock(mutex);
		if (TaskPool::IsShuttingDown() || !device)
		{
			if (srv) { srv->Release(); }
			return;
		}

		auto& slot = cache[badgeKey];
		slot.inFlight = false;
		if (srv)
		{
			if (slot.srv) { slot.srv->Release(); }
			slot.srv = srv;
		}
		else
		{
			slot.retryAfter = std::chrono::steady_clock::now() + std::chrono::seconds(60);
		}
	});

	return nullptr;
}
