#pragma once

#include <filesystem>
#include <string>
#include <string_view>

#include "../../resource.h"

struct EmbeddedResource
{
	const void* data = nullptr;
	size_t size = 0;
};

class Paths
{
public:
	static void Initialize();

	static const std::filesystem::path& DataDir();
	static const std::filesystem::path& ExeDir();

	static std::filesystem::path ConfigFile();
	static std::filesystem::path ThemesDir();
	static std::filesystem::path SongsCacheFile();
	static std::filesystem::path ErrorLogFile();

	static std::filesystem::path Asset(const std::filesystem::path& relativePath);
	static EmbeddedResource LoadEmbeddedResource(int resourceId);

	static std::filesystem::path FromUtf8(std::string_view utf8);
	static std::string ToUtf8(const std::filesystem::path& path);
	static bool AtomicReplaceFile(const std::filesystem::path& tmpPath, const std::filesystem::path& targetPath);

private:
	static std::filesystem::path dataDir;
	static std::filesystem::path exeDir;

	static void MigrateLegacyFiles();
};