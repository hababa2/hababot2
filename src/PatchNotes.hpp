#pragma once

#include <atomic>
#include <mutex>
#include <string>
#include <vector>

struct ReleaseNote
{
	std::string tag;
	std::string title;
	std::string date;
	std::string body;
	std::string htmlUrl;
};

class PatchNotes
{
	enum class FetchState { Idle, Loading, Loaded, Error };

public:
	static void CheckOnStartup(const std::string& currentVersion);
	static void OpenLatest(const std::string& currentVersion);
	static void OpenAll();
	static void Render();

private:
	static void FetchReleasesAsync(bool forceRefresh = false);
	static void RenderMarkdownBody(const std::string& body);
	static std::string NormalizeVersion(std::string_view v);

	static bool isOpen;
	static bool showAll;
	static std::string targetVersion;

	static std::atomic<FetchState> fetchState;
	static std::mutex dataMtx;
	static std::vector<ReleaseNote> releases;
	static std::string fetchError;
};