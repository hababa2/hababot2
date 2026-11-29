#include "Paths.hpp"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>
#include <shlobj.h>

#pragma comment(lib, "shell32.lib")

std::filesystem::path Paths::dataDir;
std::filesystem::path Paths::exeDir;

void Paths::Initialize()
{
	wchar_t exeBuf[MAX_PATH]{};
	DWORD len = GetModuleFileNameW(nullptr, exeBuf, MAX_PATH);
	exeDir = (len > 0) ? std::filesystem::path(exeBuf).parent_path() : std::filesystem::current_path();

	PWSTR appDataRaw = nullptr;
	if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, KF_FLAG_CREATE, nullptr, &appDataRaw)) && appDataRaw)
	{
		dataDir = std::filesystem::path(appDataRaw) / L"Hababot2";
		CoTaskMemFree(appDataRaw);
	}
	else
	{
		dataDir = exeDir / L"data";
	}

	std::error_code ec;
	std::filesystem::create_directories(dataDir, ec);
	std::filesystem::create_directories(dataDir / L"themes", ec);

	MigrateLegacyFiles();
}

void Paths::MigrateLegacyFiles()
{
	std::error_code ec;
	auto copyIfMissing = [&](const std::filesystem::path& src, const std::filesystem::path& dst) {
		if (std::filesystem::exists(src, ec) && !std::filesystem::exists(dst, ec))
		{
			std::filesystem::copy_file(src, dst, ec);
		}
	};

	copyIfMissing(exeDir / L"config.json", ConfigFile());
	copyIfMissing(exeDir / L"songs.json", SongsCacheFile());

	std::filesystem::path legacyThemes = exeDir / L"themes";
	if (std::filesystem::exists(legacyThemes, ec) && std::filesystem::is_directory(legacyThemes, ec))
	{
		for (const auto& entry : std::filesystem::directory_iterator(legacyThemes, ec))
		{
			if (entry.is_regular_file() && entry.path().extension() == L".json")
			{
				copyIfMissing(entry.path(), ThemesDir() / entry.path().filename());
			}
		}
	}
}

EmbeddedResource Paths::LoadEmbeddedResource(int resourceId)
{
	HRSRC hRes = FindResourceW(nullptr, MAKEINTRESOURCEW(resourceId), RT_RCDATA);
	if (!hRes) { return {}; }

	HGLOBAL hData = LoadResource(nullptr, hRes);
	if (!hData) { return {}; }

	return { LockResource(hData), static_cast<size_t>(SizeofResource(nullptr, hRes)) };
}

const std::filesystem::path& Paths::DataDir() { return dataDir; }
const std::filesystem::path& Paths::ExeDir() { return exeDir; }

std::filesystem::path Paths::ConfigFile() { return dataDir / L"config.json"; }
std::filesystem::path Paths::ThemesDir() { return dataDir / L"themes"; }
std::filesystem::path Paths::SongsCacheFile() { return dataDir / L"songs.json"; }
std::filesystem::path Paths::ErrorLogFile() { return dataDir / L"hababot2_error.log"; }

std::filesystem::path Paths::Asset(const std::filesystem::path& relativePath)
{
	std::error_code ec;
	std::filesystem::path userOverride = dataDir / relativePath;
	if (std::filesystem::exists(userOverride, ec))
	{
		return userOverride;
	}
	return exeDir / relativePath;
}