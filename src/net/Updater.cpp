#include "net/Updater.hpp"

#include "core/Paths.hpp"
#include "core/TaskPool.hpp"
#include "ui/Window.hpp"

#include "json.hpp"
#include "cpr/cpr.h"

#include <algorithm>
#include <fstream>
#include <sstream>
#include <vector>

#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#include <bcrypt.h>

#pragma comment(lib, "bcrypt.lib")

namespace
{
	std::string SafeStr(const nlohmann::json& obj, const char* key, const std::string& fallback = "")
	{
		if (!obj.is_object()) { return fallback; }
		auto it = obj.find(key);
		return (it != obj.end() && it->is_string()) ? it->get<std::string>() : fallback;
	}
}

std::atomic<UpdateState> Updater::state{ UpdateState::Idle };
std::atomic<int> Updater::progress{ 0 };

std::mutex Updater::updateMtx;
std::string Updater::availableVersion;
std::string Updater::downloadUrl;
std::string Updater::statusMessage;
std::string Updater::expectedSha256;

void Updater::CleanupOldBinary()
{
	std::filesystem::path exePath = GetCurrentExePath();
	if (exePath.empty()) { return; }

	std::filesystem::path oldPath = exePath.wstring() + L".old";

	std::error_code ec;
	if (!std::filesystem::exists(oldPath, ec)) { return; }

	TaskPool::Post([oldPath]() {
		DWORD lastErr = 0;
		for (int attempt = 0; attempt < 20 && !TaskPool::IsShuttingDown(); ++attempt)
		{
			if (DeleteFileW(oldPath.c_str()) || GetLastError() == ERROR_FILE_NOT_FOUND)
			{
				return;
			}
			lastErr = GetLastError();
			Sleep(250);
		}

		if (!TaskPool::IsShuttingDown())
		{
			std::ofstream errLog(Paths::ErrorLogFile(), std::ios::app);
			errLog << "[Updater] CleanupOldBinary failed for " << Paths::ToUtf8(oldPath)
				<< " (Win32 error " << lastErr << ")\n";
		}
	});
}

void Updater::CheckAsync()
{
	UpdateState cur = state.load();
	while (true)
	{
		if (cur == UpdateState::Checking || cur == UpdateState::Downloading) { return; }
		if (state.compare_exchange_weak(cur, UpdateState::Checking)) { break; }
	}

	TaskPool::Post([]() {
		if (TaskPool::IsShuttingDown())
		{
			state.store(UpdateState::Idle);
			return;
		}

		try
		{
			cpr::Response r = cpr::Get(
				cpr::Url{ LatestReleaseApi },
				cpr::Header{
					{ "User-Agent", std::string("Hababot2/") + APP_VERSION },
					{ "Accept", "application/vnd.github+json" }
				},
				cpr::Timeout{ 10000 }
			);

			if (TaskPool::IsShuttingDown()) { return; }

			if (r.status_code != 200)
			{
				std::lock_guard<std::mutex> lock(updateMtx);
				statusMessage = "Update check failed (HTTP " + std::to_string(r.status_code) + ")";
				state.store(UpdateState::Error);
				return;
			}

			auto j = nlohmann::json::parse(r.text, nullptr, false);
			if (j.is_discarded() || !j.is_object() || !j.contains("assets") || !j["assets"].is_array())
			{
				std::lock_guard<std::mutex> lock(updateMtx);
				statusMessage = "Unexpected update response from GitHub.";
				state.store(UpdateState::Error);
				return;
			}

			std::string latestTag = SafeStr(j, "tag_name");
			if (latestTag.empty() || ParseSemVer(latestTag) <= ParseSemVer(APP_VERSION))
			{
				std::lock_guard<std::mutex> lock(updateMtx);
				statusMessage = "Up to date (v" + std::string(APP_VERSION) + ")";
				state.store(UpdateState::UpToDate);
				return;
			}

			std::string foundUrl;
			std::string foundDigest;
			for (const auto& asset : j["assets"])
			{
				if (!asset.is_object()) { continue; }
				if (SafeStr(asset, "name") == ExpectedAssetName)
				{
					foundUrl = SafeStr(asset, "browser_download_url");
					std::string rawDigest = SafeStr(asset, "digest");
					if (!rawDigest.empty())
					{
						foundDigest = NormalizeSha256Digest(rawDigest);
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
				state.store(UpdateState::Error);
				return;
			}

			std::lock_guard<std::mutex> lock(updateMtx);
			availableVersion = latestTag;
			downloadUrl = foundUrl;
			expectedSha256 = foundDigest;
			statusMessage = "Update " + latestTag + " available";
			state.store(UpdateState::Available);
		}
		catch (const std::exception& e)
		{
			std::lock_guard<std::mutex> lock(updateMtx);
			statusMessage = std::string("Update check error: ") + e.what();
			state.store(UpdateState::Error);
		}
	});
}

void Updater::DownloadAndApplyAsync()
{
	UpdateState expected = UpdateState::Available;
	if (!state.compare_exchange_strong(expected, UpdateState::Downloading)) { return; }
	progress.store(0);

	TaskPool::Post([]() {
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

		auto failUpdate = [&](const std::string& msg) {
			std::error_code rmEc;
			std::filesystem::remove(newPath, rmEc);
			std::lock_guard<std::mutex> lock(updateMtx);
			statusMessage = msg;
			state.store(UpdateState::Error);
		};

		{
			std::ofstream out(newPath, std::ios::binary | std::ios::trunc);
			if (!out.is_open())
			{
				failUpdate("Cannot write update next to Hababot2.exe (check folder permissions).");
				return;
			}

			cpr::Response r = cpr::Download(
				out,
				cpr::Url{ url },
				cpr::Header{ { "User-Agent", std::string("Hababot2/") + APP_VERSION } },
				cpr::ConnectTimeout{ 15000 },
				cpr::LowSpeed{ 1024, std::chrono::seconds{ 30 } },
				cpr::ProgressCallback([](cpr::cpr_off_t total, cpr::cpr_off_t now, cpr::cpr_off_t, cpr::cpr_off_t, intptr_t) {
					if (TaskPool::IsShuttingDown()) { return false; }
					if (total > 0)
					{
						progress.store(static_cast<int>((now * 100) / total));
					}
					return true;
				})
			);

			out.flush();
			const bool streamOk = out.good();
			out.close();

			if (TaskPool::IsShuttingDown())
			{
				std::error_code rmEc;
				std::filesystem::remove(newPath, rmEc);
				return;
			}

			if (r.status_code != 200 || !streamOk)
			{
				failUpdate("Download failed (HTTP " + std::to_string(r.status_code) + ")");
				return;
			}
		}

		std::string actualHash = ComputeFileSha256(newPath);
		if (actualHash.empty() || actualHash != expectedHash)
		{
			failUpdate("Update verification failed (SHA-256 mismatch).");
			return;
		}

		DWORD err = 0;
		if (!MoveWithRetry(exePath, oldPath, err))
		{
			std::ofstream errLog(Paths::ErrorLogFile(), std::ios::app);
			errLog << "[Updater] Failed moving current exe to .old (Win32 error " << err << ")\n";
			failUpdate("Failed to swap executable (error " + std::to_string(err) + ").");
			return;
		}

		if (!MoveWithRetry(newPath, exePath, err))
		{
			const DWORD moveErr = err;
			DWORD rollbackErr = 0;
			MoveWithRetry(oldPath, exePath, rollbackErr);
			std::ofstream errLog(Paths::ErrorLogFile(), std::ios::app);
			errLog << "[Updater] Failed moving .new to exe (Win32 error " << moveErr
				<< ", rollback err " << rollbackErr << ")\n";
			failUpdate("Failed to install downloaded update (error " + std::to_string(moveErr) + ").");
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

			{
				std::lock_guard<std::mutex> lock(updateMtx);
				statusMessage = "Restarting to apply update...";
			}
			state.store(UpdateState::ReadyToRestart);
			Window::Close();
		}
		else
		{
			DWORD launchErr = GetLastError();
			std::ofstream errLog(Paths::ErrorLogFile(), std::ios::app);
			errLog << "[Updater] CreateProcessW failed (Win32 error " << launchErr << ")\n";
			failUpdate("Update installed, but automatic restart failed (error " + std::to_string(launchErr) + "). Please reopen Hababot2.");
		}
	});
}

std::filesystem::path Updater::GetCurrentExePath()
{
	std::wstring buf(MAX_PATH, L'\0');
	while (true)
	{
		DWORD len = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
		if (len == 0) { return std::filesystem::path(L"Hababot2.exe"); }
		if (len < buf.size() - 1)
		{
			buf.resize(len);
			return std::filesystem::path(buf);
		}
		if (buf.size() >= 32768)
		{
			buf.resize(len);
			return std::filesystem::path(buf);
		}
		buf.resize(buf.size() * 2);
	}
}

std::tuple<int, int, int> Updater::ParseSemVer(std::string v)
{
	if (!v.empty() && (v[0] == 'v' || v[0] == 'V')) { v.erase(0, 1); }
	size_t dash = v.find('-');
	if (dash != std::string::npos) { v.erase(dash); }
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
