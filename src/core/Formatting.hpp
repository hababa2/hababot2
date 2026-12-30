#pragma once

#include "json.hpp"

#include <cctype>
#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>

namespace Formatting
{
	inline std::string FormatDuration(int64_t ms)
	{
		if (ms <= 0) { return ""; }
		int64_t totalSec = ms / 1000;
		int64_t hours = totalSec / 3600;
		int64_t mins = (totalSec % 3600) / 60;
		int64_t secs = totalSec % 60;

		char buf[32];
		if (hours > 0)
		{
			snprintf(buf, sizeof(buf), "%lld:%02lld:%02lld", hours, mins, secs);
		}
		else
		{
			snprintf(buf, sizeof(buf), "%lld:%02lld", mins, secs);
		}
		return std::string(buf);
	}

	inline bool EqualsIgnoreCaseAscii(std::string_view a, std::string_view b)
	{
		if (a.size() != b.size()) { return false; }
		for (size_t i = 0; i < a.size(); ++i)
		{
			if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i])))
			{
				return false;
			}
		}
		return true;
	}
}

namespace JsonUtils
{
	inline std::string Str(const nlohmann::json& obj, const char* key, const std::string& fallback = "")
	{
		if (!obj.is_object()) { return fallback; }
		auto it = obj.find(key);
		return (it != obj.end() && it->is_string()) ? it->get<std::string>() : fallback;
	}

	inline int Int(const nlohmann::json& obj, const char* key, int fallback = 0)
	{
		if (!obj.is_object()) { return fallback; }
		auto it = obj.find(key);
		return (it != obj.end() && it->is_number_integer()) ? it->get<int>() : fallback;
	}

	inline int64_t Int64(const nlohmann::json& obj, const char* key, int64_t fallback = 0)
	{
		if (!obj.is_object()) { return fallback; }
		auto it = obj.find(key);
		return (it != obj.end() && it->is_number_integer()) ? it->get<int64_t>() : fallback;
	}

	inline uint32_t UInt(const nlohmann::json& obj, const char* key, uint32_t fallback = 0)
	{
		if (!obj.is_object()) { return fallback; }
		auto it = obj.find(key);
		return (it != obj.end() && it->is_number_unsigned()) ? it->get<uint32_t>() : fallback;
	}

	inline float Float(const nlohmann::json& obj, const char* key, float fallback = 0.0f)
	{
		if (!obj.is_object()) { return fallback; }
		auto it = obj.find(key);
		return (it != obj.end() && it->is_number()) ? it->get<float>() : fallback;
	}

	inline bool Bool(const nlohmann::json& obj, const char* key, bool fallback = false)
	{
		if (!obj.is_object()) { return fallback; }
		auto it = obj.find(key);
		return (it != obj.end() && it->is_boolean()) ? it->get<bool>() : fallback;
	}
}
