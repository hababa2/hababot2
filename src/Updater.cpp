#include "Updater.hpp"
#include "Window.hpp"
#include "Paths.hpp"

#include "json.hpp"
#include "cpr/cpr.h"

#include <fstream>
#include <sstream>
#include <thread>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>
#include <bcrypt.h>

#pragma comment(lib, "bcrypt.lib")

std::atomic<UpdateState> Updater::state{ UpdateState::Idle };
std::atomic<int> Updater::progress{ 0 };

std::mutex Updater::updateMtx;
std::string Updater::availableVersion;
std::string Updater::downloadUrl;
std::string Updater::statusMessage;
std::string Updater::expectedSha256;

void Updater::CleanupOldBinary()
{
	wchar_t buf[MAX_PATH]{};
	DWORD len = GetModuleFileNameW(nullptr, buf, MAX_PATH);
	if (len == 0 || len >= MAX_PATH) { return; }

	std::filesystem::path oldPath = std::wstring(buf, len) + L".old";

	std::error_code ec;
	if (!std::filesystem::exists(oldPath, ec)) { return; }

	std::thread([oldPath]() {
		DWORD lastErr = 0;
		for (int attempt = 0; attempt < 20; ++attempt)
		{
			if (DeleteFileW(oldPath.c_str()) || GetLastError() == ERROR_FILE_NOT_FOUND)
			{
				return;
			}
			lastErr = GetLastError();
			Sleep(250);
		}

		std::ofstream errLog(Paths::ErrorLogFile(), std::ios::app);
		errLog << "[Updater] CleanupOldBinary failed for " << oldPath.string()
			<< " (Win32 error " << lastErr << ")\n";
	}).detach();
}

void Updater::CheckAsync()
{
	UpdateState cur = state.load();
	if (cur == UpdateState::Checking || cur == UpdateState::Downloading) { return; }
	state = UpdateState::Checking;

	std::thread([]() {
		cpr::Response r = cpr::Get(
			cpr::Url{ LatestReleaseApi },
			cpr::Header{
				{ "User-Agent", std::string("Hababot2/") + APP_VERSION },
				{ "Accept", "application/vnd.github+json" }
			},
			cpr::Timeout{ 10000 }
		);

		if (r.status_code != 200)
		{
			std::lock_guard<std::mutex> lock(updateMtx);
			statusMessage = "Update check failed (HTTP " + std::to_string(r.status_code) + ")";
			state = UpdateState::Error;
			return;
		}

		auto j = nlohmann::json::parse(r.text, nullptr, false);
		if (j.is_discarded() || !j.contains("tag_name") || !j.contains("assets"))
		{
			state = UpdateState::Error;
			return;
		}

		std::string latestTag = j.value("tag_name", "");
		if (ParseSemVer(latestTag) <= ParseSemVer(APP_VERSION))
		{
			std::lock_guard<std::mutex> lock(updateMtx);
			statusMessage = "Up to date (v" + std::string(APP_VERSION) + ")";
			state = UpdateState::UpToDate;
			return;
		}

		std::string foundUrl;
		std::string foundDigest;
		for (const auto& asset : j["assets"])
		{
			if (asset.value("name", "") == ExpectedAssetName)
			{
				foundUrl = asset.value("browser_download_url", "");
				if (asset.contains("digest") && asset["digest"].is_string())
				{
					foundDigest = NormalizeSha256Digest(asset["digest"].get<std::string>());
				}
				break;
			}
		}

		if (foundUrl.empty() || foundDigest.empty())
		{
			std::lock_guard<std::mutex> lock(updateMtx);
			statusMessage = foundUrl.empty()
				? "Release found, but Hababot2.exe asset is missing."
				: "Release asset is missing a SHA-256 digest.";
			state = UpdateState::Error;
			return;
		}

		std::lock_guard<std::mutex> lock(updateMtx);
		availableVersion = latestTag;
		downloadUrl = foundUrl;
		expectedSha256 = foundDigest;
		statusMessage = "Update " + latestTag + " available";
		state = UpdateState::Available;
	}).detach();
}

void Updater::DownloadAndApplyAsync()
{
	if (state.load() != UpdateState::Available) { return; }
	state = UpdateState::Downloading;
	progress = 0;

	std::thread([]() {
		std::string url;
		std::string expectedHash;
		{
			std::lock_guard<std::mutex> lock(updateMtx);
			url = downloadUrl;
			expectedHash = expectedSha256;
		}

		std::filesystem::path exePath = GetCurrentExePath();
		std::filesystem::path oldPath = exePath.wstring() + L".old";
		std::filesystem::path newPath = exePath.wstring() + L".new";

		{
			std::ofstream out(newPath, std::ios::binary | std::ios::trunc);
			if (!out.is_open())
			{
				std::lock_guard<std::mutex> lock(updateMtx);
				statusMessage = "Cannot write update next to Hababot2.exe (check folder permissions).";
				state = UpdateState::Error;
				return;
			}

			cpr::Response r = cpr::Download(
				out,
				cpr::Url{ url },
				cpr::Header{ { "User-Agent", std::string("Hababot2/") + APP_VERSION } },
				cpr::ProgressCallback([](cpr::cpr_off_t total, cpr::cpr_off_t now, cpr::cpr_off_t, cpr::cpr_off_t, intptr_t) {
				if (total > 0)
				{
					progress = static_cast<int>((now * 100) / total);
				}
				return true;
			})
			);

			if (r.status_code != 200)
			{
				out.close();
				std::error_code ec;
				std::filesystem::remove(newPath, ec);
				std::lock_guard<std::mutex> lock(updateMtx);
				statusMessage = "Download failed (HTTP " + std::to_string(r.status_code) + ")";
				state = UpdateState::Error;
				return;
			}
		}

		std::string actualHash = ComputeFileSha256(newPath);
		if (actualHash.empty() || actualHash != expectedHash)
		{
			std::error_code ec;
			std::filesystem::remove(newPath, ec);
			std::lock_guard<std::mutex> lock(updateMtx);
			statusMessage = "Update verification failed (SHA-256 mismatch).";
			state = UpdateState::Error;
			return;
		}

		DWORD err = 0;
		if (!MoveWithRetry(exePath, oldPath, err))
		{
			std::ofstream errLog(Paths::ErrorLogFile(), std::ios::app);
			errLog << "[Updater] Failed moving current exe to .old (Win32 error " << err << ")\n";
			return;
		}

		if (!MoveWithRetry(newPath, exePath, err))
		{
			MoveWithRetry(oldPath, exePath, err);
			std::ofstream errLog(Paths::ErrorLogFile(), std::ios::app);
			errLog << "[Updater] Failed moving .new to exe (Win32 error " << err << ")\n";
			return;
		}

		std::wstring cmdLine = L"\"" + exePath.wstring() + L"\"";
		STARTUPINFOW si{};
		si.cb = sizeof(si);
		PROCESS_INFORMATION pi{};

		if (CreateProcessW(
			exePath.c_str(),
			cmdLine.data(),
			nullptr, nullptr, FALSE,
			CREATE_NEW_PROCESS_GROUP,
			nullptr,
			exePath.parent_path().c_str(),
			&si, &pi))
		{
			CloseHandle(pi.hThread);
			CloseHandle(pi.hProcess);
			ExitProcess(0);
		}
		else
		{
			std::ofstream errLog(Paths::ErrorLogFile(), std::ios::app);
			errLog << "[Updater] CreateProcessW failed (Win32 error " << GetLastError() << ")\n";
		}
	}).detach();
}

std::filesystem::path Updater::GetCurrentExePath()
{
	wchar_t buf[MAX_PATH]{};
	DWORD len = GetModuleFileNameW(nullptr, buf, MAX_PATH);
	return (len > 0) ? std::filesystem::path(buf) : std::filesystem::path(L"Hababot2.exe");
}

std::tuple<int, int, int> Updater::ParseSemVer(std::string v)
{
	if (!v.empty() && (v[0] == 'v' || v[0] == 'V')) { v.erase(0, 1); }
	int major = 0, minor = 0, patch = 0;
	char dot = 0;
	std::istringstream iss(v);
	iss >> major >> dot >> minor >> dot >> patch;
	return { major, minor, patch };
}

std::string Updater::NormalizeSha256Digest(std::string digest)
{
	constexpr std::string_view prefix = "sha256:";
	if (digest.size() >= prefix.size() &&
		_strnicmp(digest.c_str(), prefix.data(), prefix.size()) == 0)
	{
		digest.erase(0, prefix.size());
	}

	std::transform(digest.begin(), digest.end(), digest.begin(),
		[](unsigned char c) { return static_cast<char>(std::tolower(c)); });

	return (digest.size() == 64) ? digest : "";
}

std::string Updater::ComputeFileSha256(const std::filesystem::path& filePath)
{
	std::ifstream in(filePath, std::ios::binary);
	if (!in.is_open()) { return ""; }

	BCRYPT_ALG_HANDLE hAlg = nullptr;
	BCRYPT_HASH_HANDLE hHash = nullptr;

	auto cleanup = [&]() {
		if (hHash) { BCryptDestroyHash(hHash); }
		if (hAlg) { BCryptCloseAlgorithmProvider(hAlg, 0); }
	};

	if (!BCRYPT_SUCCESS(BCryptOpenAlgorithmProvider(&hAlg, BCRYPT_SHA256_ALGORITHM, nullptr, 0)))
	{
		cleanup();
		return "";
	}

	DWORD hashLen = 0;
	DWORD cbData = 0;
	if (!BCRYPT_SUCCESS(BCryptGetProperty(
		hAlg, BCRYPT_HASH_LENGTH,
		reinterpret_cast<PUCHAR>(&hashLen), sizeof(hashLen), &cbData, 0)) ||
		hashLen == 0)
	{
		cleanup();
		return "";
	}

	if (!BCRYPT_SUCCESS(BCryptCreateHash(hAlg, &hHash, nullptr, 0, nullptr, 0, 0)))
	{
		cleanup();
		return "";
	}

	std::vector<char> buffer(64 * 1024);
	while (in.read(buffer.data(), static_cast<std::streamsize>(buffer.size())) || in.gcount() > 0)
	{
		ULONG bytesRead = static_cast<ULONG>(in.gcount());
		if (!BCRYPT_SUCCESS(BCryptHashData(hHash, reinterpret_cast<PUCHAR>(buffer.data()), bytesRead, 0)))
		{
			cleanup();
			return "";
		}
	}

	if (in.bad())
	{
		cleanup();
		return "";
	}

	std::vector<BYTE> hash(hashLen);
	if (!BCRYPT_SUCCESS(BCryptFinishHash(hHash, hash.data(), hashLen, 0)))
	{
		cleanup();
		return "";
	}

	cleanup();

	static constexpr char hexDigits[] = "0123456789abcdef";
	std::string hex;
	hex.reserve(hashLen * 2);
	for (BYTE b : hash)
	{
		hex.push_back(hexDigits[b >> 4]);
		hex.push_back(hexDigits[b & 0x0F]);
	}
	return hex;
}

bool Updater::MoveWithRetry(const std::filesystem::path& src, const std::filesystem::path& dst, DWORD& outErr)
{
	for (int attempt = 0; attempt < 20; ++attempt)
	{
		if (MoveFileExW(src.c_str(), dst.c_str(), MOVEFILE_REPLACE_EXISTING))
		{
			return true;
		}

		outErr = GetLastError();
		if (outErr != ERROR_SHARING_VIOLATION && outErr != ERROR_ACCESS_DENIED && outErr != ERROR_LOCK_VIOLATION)
		{
			return false;
		}
		Sleep(150);
	}
	return false;
}

UpdateState Updater::State() { return state.load(); }
int Updater::DownloadProgress() { return progress.load(); }

std::string Updater::CurrentVersion()
{
	return "v" + std::string(APP_VERSION);
}

std::string Updater::AvailableVersion()
{
	std::lock_guard<std::mutex> lock(updateMtx);
	return availableVersion;
}

std::string Updater::StatusMessage()
{
	std::lock_guard<std::mutex> lock(updateMtx);
	return statusMessage;
}