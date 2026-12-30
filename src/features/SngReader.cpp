#include "features/SngReader.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstring>
#include <cwctype>
#include <fstream>
#include <string>

namespace
{
	constexpr std::array<char, 6> SngMagic = { 'S', 'N', 'G', 'P', 'K', 'G' };
	constexpr uint32_t SupportedSngVersion = 1;
	constexpr uint64_t MaxMetadataSectionBytes = 8ull * 1024ull * 1024ull;
	constexpr uint64_t MaxMetadataPairs = 4096;
	constexpr int32_t MaxMetadataFieldBytes = 1024 * 1024;
	constexpr uint64_t MaxFileIndexBytes = 8ull * 1024ull * 1024ull;
	constexpr uint64_t MaxFileEntries = 4096;
	constexpr uint64_t MaxAlbumArtBytes = 16ull * 1024ull * 1024ull;

	struct SngHeader
	{
		uint32_t version = 0;
		std::array<uint8_t, 16> xorMask{};
	};

	template <typename T>
	bool ReadLE(std::ifstream& in, T& out)
	{
		return static_cast<bool>(in.read(reinterpret_cast<char*>(&out), sizeof(T)));
	}

	bool ReadHeader(std::ifstream& in, SngHeader& outHeader)
	{
		std::array<char, 6> magic{};
		if (!in.read(magic.data(), static_cast<std::streamsize>(magic.size()))) { return false; }
		if (magic != SngMagic) { return false; }

		if (!ReadLE(in, outHeader.version) || outHeader.version != SupportedSngVersion)
		{
			return false;
		}

		if (!in.read(reinterpret_cast<char*>(outHeader.xorMask.data()),
			static_cast<std::streamsize>(outHeader.xorMask.size())))
		{
			return false;
		}

		return true;
	}

	std::string ToLowerAscii(std::string_view sv)
	{
		std::string out;
		out.reserve(sv.size());
		for (unsigned char c : sv)
		{
			out.push_back(static_cast<char>(std::tolower(c)));
		}
		return out;
	}

	int AlbumArtPriority(std::string_view entryName)
	{
		size_t slash = entryName.find_last_of("/\\");
		std::string base = ToLowerAscii(slash == std::string_view::npos ? entryName : entryName.substr(slash + 1));

		if (base == "album.png")  { return 1; }
		if (base == "album.jpg")  { return 2; }
		if (base == "album.jpeg") { return 3; }
		if (base == "album.webp") { return 4; }
		return 0;
	}
}

namespace SngReader
{
	bool IsSngFile(const std::filesystem::path& path)
	{
		std::wstring ext = path.extension().wstring();
		if (ext.size() != 4) { return false; }
		std::transform(ext.begin(), ext.end(), ext.begin(), ::towlower);
		return ext == L".sng";
	}

	bool ReadMetadata(
		const std::filesystem::path& sngPath,
		const std::function<void(std::string_view key, std::string_view value)>& onPair)
	{
		std::ifstream in(sngPath, std::ios::binary);
		if (!in.is_open()) { return false; }

		SngHeader header{};
		if (!ReadHeader(in, header)) { return false; }

		uint64_t metadataLen = 0;
		if (!ReadLE(in, metadataLen) || metadataLen < sizeof(uint64_t) || metadataLen > MaxMetadataSectionBytes)
		{
			return false;
		}

		const std::streamoff sectionEnd = static_cast<std::streamoff>(in.tellg()) + static_cast<std::streamoff>(metadataLen);

		uint64_t metadataCount = 0;
		if (!ReadLE(in, metadataCount) || metadataCount > MaxMetadataPairs)
		{
			return false;
		}

		std::string keyBuf;
		std::string valBuf;

		for (uint64_t i = 0; i < metadataCount; ++i)
		{
			if (static_cast<std::streamoff>(in.tellg()) >= sectionEnd) { break; }

			int32_t keyLen = 0;
			if (!ReadLE(in, keyLen) || keyLen < 0 || keyLen > MaxMetadataFieldBytes) { return false; }
			keyBuf.resize(static_cast<size_t>(keyLen));
			if (keyLen > 0 && !in.read(keyBuf.data(), keyLen)) { return false; }

			int32_t valLen = 0;
			if (!ReadLE(in, valLen) || valLen < 0 || valLen > MaxMetadataFieldBytes) { return false; }
			valBuf.resize(static_cast<size_t>(valLen));
			if (valLen > 0 && !in.read(valBuf.data(), valLen)) { return false; }

			if (onPair)
			{
				onPair(keyBuf, valBuf);
			}
		}

		return true;
	}

	bool ExtractAlbumArt(
		const std::filesystem::path& sngPath,
		std::vector<uint8_t>& outBytes)
	{
		outBytes.clear();

		std::ifstream in(sngPath, std::ios::binary);
		if (!in.is_open()) { return false; }

		SngHeader header{};
		if (!ReadHeader(in, header)) { return false; }

		uint64_t metadataLen = 0;
		if (!ReadLE(in, metadataLen) || metadataLen > MaxMetadataSectionBytes) { return false; }
		in.seekg(static_cast<std::streamoff>(metadataLen), std::ios::cur);
		if (!in.good()) { return false; }

		uint64_t fileIndexLen = 0;
		if (!ReadLE(in, fileIndexLen) || fileIndexLen < sizeof(uint64_t) || fileIndexLen > MaxFileIndexBytes)
		{
			return false;
		}
		const std::streamoff indexEnd = static_cast<std::streamoff>(in.tellg()) + static_cast<std::streamoff>(fileIndexLen);

		uint64_t fileCount = 0;
		if (!ReadLE(in, fileCount) || fileCount > MaxFileEntries) { return false; }

		int bestPriority = 0;
		uint64_t bestOffset = 0;
		uint64_t bestLength = 0;

		std::string nameBuf;
		for (uint64_t i = 0; i < fileCount; ++i)
		{
			if (static_cast<std::streamoff>(in.tellg()) >= indexEnd) { break; }

			uint8_t nameLen = 0;
			if (!ReadLE(in, nameLen)) { return false; }
			nameBuf.resize(nameLen);
			if (nameLen > 0 && !in.read(nameBuf.data(), nameLen)) { return false; }

			uint64_t contentsLen = 0;
			uint64_t contentsIndex = 0;
			if (!ReadLE(in, contentsLen) || !ReadLE(in, contentsIndex)) { return false; }

			const int prio = AlbumArtPriority(nameBuf);
			if (prio > 0 && contentsLen > 0 && contentsLen <= MaxAlbumArtBytes)
			{
				if (bestPriority == 0 || prio < bestPriority)
				{
					bestPriority = prio;
					bestOffset = contentsIndex;
					bestLength = contentsLen;
				}
			}
		}

		if (bestPriority == 0 || bestLength == 0) { return false; }

		in.seekg(static_cast<std::streamoff>(bestOffset), std::ios::beg);
		if (!in.good()) { return false; }

		outBytes.resize(static_cast<size_t>(bestLength));
		if (!in.read(reinterpret_cast<char*>(outBytes.data()), static_cast<std::streamsize>(bestLength)))
		{
			outBytes.clear();
			return false;
		}

		std::array<uint8_t, 256> mask256{};
		for (size_t j = 0; j < 256; ++j)
		{
			mask256[j] = header.xorMask[j & 0x0F] ^ static_cast<uint8_t>(j);
		}

		for (size_t i = 0; i < outBytes.size(); ++i)
		{
			outBytes[i] ^= mask256[i & 0xFF];
		}

		return true;
	}
}