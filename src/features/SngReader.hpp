#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string_view>
#include <vector>

namespace SngReader
{
	bool ReadMetadata(
		const std::filesystem::path& sngPath,
		const std::function<void(std::string_view key, std::string_view value)>& onPair);

	bool ExtractAlbumArt(
		const std::filesystem::path& sngPath,
		std::vector<uint8_t>& outBytes);

	bool IsSngFile(const std::filesystem::path& path);
}