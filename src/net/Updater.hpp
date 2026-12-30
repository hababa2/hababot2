#pragma once

#include "Version.hpp"

#include <tuple>
#include <mutex>
#include <atomic>
#include <string>
#include <filesystem>

enum class UpdateState
{
	Idle,
	Checking,
	Available,
	Downloading,
	ReadyToRestart,
	UpToDate,
	Error
};

class Updater
{
public:
	static void CleanupOldBinary();
	static void CheckAsync();
	static void DownloadAndApplyAsync();

	static UpdateState State();
	static std::string CurrentVersion();
	static std::string AvailableVersion();
	static int DownloadProgress();
	static std::string StatusMessage();

private:
	static std::filesystem::path GetCurrentExePath();
	static std::tuple<int, int, int> ParseSemVer(std::string v);

	static std::string NormalizeSha256Digest(std::string digest);
	static std::string ComputeFileSha256(const std::filesystem::path& filePath);
	static bool MoveWithRetry(const std::filesystem::path& src, const std::filesystem::path& dst, unsigned long& outErr);

	static std::atomic<UpdateState> state;
	static std::atomic<int> progress;

	static constexpr inline const char* LatestReleaseApi = "https://api.github.com/repos/hababa2/Hababot2/releases/latest";
	static constexpr inline const char* ExpectedAssetName = "Hababot2.exe";

	static std::mutex updateMtx;
	static std::string availableVersion;
	static std::string downloadUrl;
	static std::string statusMessage;
	static std::string expectedSha256;
};