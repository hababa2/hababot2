#pragma once

#include "imgui.h"

#include <chrono>
#include <cmath>
#include <filesystem>
#include <string>
#include <unordered_map>

struct ID3D11ShaderResourceView;

class BackgroundPattern
{
	struct PatternTexture
	{
		ID3D11ShaderResourceView* srv = nullptr;
		float width = 1.0f;
		float height = 1.0f;
		std::chrono::steady_clock::time_point retryAfter{};
	};

public:
	static std::filesystem::path PatternsDir();
	static std::string ImportImage(const std::filesystem::path& sourcePath, const std::string& themeName);
	static ID3D11ShaderResourceView* GetPreviewSrv(const std::string& imageFile);
	static void Shutdown();

	static void Render(ImDrawList* drawList, ImVec2 bodyMin, ImVec2 bodyMax, float dpiScale);

private:
	static const PatternTexture* GetOrLoad(const std::string& imageFile);
	static uint32_t HashCell(int col, int row, uint32_t seed);
	static float HashToUnitFloat(uint32_t h);

	static std::unordered_map<std::string, PatternTexture> cache;
};