#include "core/Paths.hpp"

#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#include <shlobj.h>

#pragma comment(lib, "shell32.lib")

std::filesystem::path Paths::dataDir;
std::filesystem::path Paths::exeDir;

void Paths::Initialize()
{
	std::wstring exeBuf(MAX_PATH, L'\0');
	while (true)
	{
		DWORD len = GetModuleFileNameW(nullptr, exeBuf.data(), static_cast<DWORD>(exeBuf.size()));
		if (len == 0)
		{
			exeBuf.clear();
			break;
		}
		if (len < exeBuf.size() - 1)
		{
			exeBuf.resize(len);
			break;
		}
		if (exeBuf.size() >= 32768)
		{
			exeBuf.resize(len);
			break;
		}
		exeBuf.resize(exeBuf.size() * 2);
	}
	std::error_code cwdEc;
	exeDir = !exeBuf.empty() ? std::filesystem::path(exeBuf).parent_path() : std::filesystem::current_path(cwdEc);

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
			std::error_code entryEc;
			if (entry.is_regular_file(entryEc) && !entryEc && entry.path().extension() == L".json")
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

std::filesystem::path Paths::FromUtf8(std::string_view utf8)
{
	return std::filesystem::path(std::u8string_view(
		reinterpret_cast<const char8_t*>(utf8.data()), utf8.size()));
}

std::string Paths::ToUtf8(const std::filesystem::path& path)
{
	auto u8 = path.u8string();
	return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
}

bool Paths::AtomicReplaceFile(const std::filesystem::path& tmpPath, const std::filesystem::path& targetPath)
{
	if (MoveFileExW(tmpPath.c_str(), targetPath.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0)
	{
		return true;
	}
	std::error_code ec;
	std::filesystem::rename(tmpPath, targetPath, ec);
	return !ec;
}