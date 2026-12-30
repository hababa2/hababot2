#include "media/BackgroundPattern.hpp"

#include "media/TextureLoader.hpp"
#include "ui/Theme.hpp"
#include "core/Paths.hpp"
#include "ui/Window.hpp"

#include <algorithm>
#include <chrono>

#include <d3d11.h>

std::unordered_map<std::string, BackgroundPattern::PatternTexture> BackgroundPattern::cache;

std::filesystem::path BackgroundPattern::PatternsDir()
{
	std::filesystem::path dir = Paths::DataDir() / L"patterns";
	std::error_code ec;
	std::filesystem::create_directories(dir, ec);
	return dir;
}

std::string BackgroundPattern::ImportImage(const std::filesystem::path& sourcePath, const std::string& themeName)
{
	std::string safeName;
	for (char c : themeName)
	{
		if (std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_')
		{
			safeName.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
		}
	}
	if (safeName.empty()) { safeName = "theme"; }

	std::string ext = sourcePath.extension().string();
	if (ext.empty()) { ext = ".img"; }

	const auto stamp = std::chrono::duration_cast<std::chrono::milliseconds>(
		std::chrono::steady_clock::now().time_since_epoch()).count();
	std::string filename = safeName + "_" + std::to_string(stamp) + ext;
	std::filesystem::path dst = PatternsDir() / filename;

	std::error_code ec;
	if (!std::filesystem::copy_file(sourcePath, dst, std::filesystem::copy_options::overwrite_existing, ec))
	{
		return "";
	}
	return filename;
}

const BackgroundPattern::PatternTexture* BackgroundPattern::GetOrLoad(const std::string& imageFile)
{
	if (imageFile.empty()) { return nullptr; }

	std::string safeFile = Paths::ToUtf8(Paths::FromUtf8(imageFile).filename());
	if (safeFile.empty() || safeFile == "." || safeFile == "..") { return nullptr; }

	auto it = cache.find(safeFile);
	if (it != cache.end())
	{
		if (it->second.srv) { return &it->second; }
		if (std::chrono::steady_clock::now() < it->second.retryAfter) { return nullptr; }
	}

	PatternTexture entry{};

	std::filesystem::path fullPath = PatternsDir() / Paths::FromUtf8(safeFile);
	std::error_code ec;
	if (std::filesystem::exists(fullPath, ec))
	{
		entry.srv = TextureLoader::CreateSrvFromFile(Window::GetDevice(), Window::GetContext(), fullPath);
		if (entry.srv)
		{
			ID3D11Resource* res = nullptr;
			entry.srv->GetResource(&res);
			if (res)
			{
				ID3D11Texture2D* tex = nullptr;
				if (SUCCEEDED(res->QueryInterface(__uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&tex))) && tex)
				{
					D3D11_TEXTURE2D_DESC desc{};
					tex->GetDesc(&desc);
					entry.width = static_cast<float>(std::max(1u, desc.Width));
					entry.height = static_cast<float>(std::max(1u, desc.Height));
					tex->Release();
				}
				res->Release();
			}
		}
	}

	if (!entry.srv)
	{
		entry.retryAfter = std::chrono::steady_clock::now() + std::chrono::seconds(10);
	}

	cache[safeFile] = entry;
	return entry.srv ? &cache[safeFile] : nullptr;
}

ID3D11ShaderResourceView* BackgroundPattern::GetPreviewSrv(const std::string& imageFile)
{
	const PatternTexture* tex = GetOrLoad(imageFile);
	return tex ? tex->srv : nullptr;
}

void BackgroundPattern::Shutdown()
{
	for (auto& [_, tex] : cache)
	{
		if (tex.srv) { tex.srv->Release(); }
	}
	cache.clear();
}

void BackgroundPattern::Render(ImDrawList* drawList, ImVec2 bodyMin, ImVec2 bodyMax, float dpiScale)
{
	const BackgroundPatternConfig& cfg = Theme::Current().bgPattern;
	if (!cfg.enabled || cfg.imageFile.empty() || cfg.opacity <= 0.001f || dpiScale <= 0.0f) { return; }

	const PatternTexture* tex = GetOrLoad(cfg.imageFile);
	if (!tex || !tex->srv) { return; }

	const float bodyW = bodyMax.x - bodyMin.x;
	const float bodyH = bodyMax.y - bodyMin.y;
	if (bodyW <= 1.0f || bodyH <= 1.0f) { return; }

	const float maxDim = std::max(tex->width, tex->height);
	const float drawW = (tex->width / maxDim) * cfg.iconSize * dpiScale;
	const float drawH = (tex->height / maxDim) * cfg.iconSize * dpiScale;
	const float halfW = drawW * 0.5f;
	const float halfH = drawH * 0.5f;

	const float step = std::max(16.0f * dpiScale, (cfg.iconSize + cfg.spacing) * dpiScale);

	const int cols = static_cast<int>(std::ceil(bodyW / step)) + 1;
	const int rows = static_cast<int>(std::ceil(bodyH / step)) + 1;

	const ImU32 tint = ImGui::ColorConvertFloat4ToU32(ImVec4(1.0f, 1.0f, 1.0f, cfg.opacity));
	constexpr float DegToRad = 0.017453292519943295f;
	constexpr float TwoPi = 6.283185307179586f;
	const float fixedAngle = cfg.rotationDeg * DegToRad;
	const float fixedCos = std::cos(fixedAngle);
	const float fixedSin = std::sin(fixedAngle);

	drawList->PushClipRect(bodyMin, bodyMax, true);

	for (int row = -1; row <= rows; ++row)
	{
		for (int col = -1; col <= cols; ++col)
		{
			float cx = bodyMin.x + (static_cast<float>(col) + 0.5f) * step;
			float cy = bodyMin.y + (static_cast<float>(row) + 0.5f) * step;

			if (cfg.randomPlacement)
			{
				float jx = (HashToUnitFloat(HashCell(col, row, cfg.seed + 1u)) - 0.5f) * step * cfg.jitter;
				float jy = (HashToUnitFloat(HashCell(col, row, cfg.seed + 2u)) - 0.5f) * step * cfg.jitter;
				cx += jx;
				cy += jy;
			}
			else if (cfg.staggerRows && (row & 1))
			{
				cx += step * 0.5f;
			}

			float cosA = fixedCos;
			float sinA = fixedSin;
			if (cfg.randomRotation)
			{
				float angleRad = HashToUnitFloat(HashCell(col, row, cfg.seed + 3u)) * TwoPi;
				cosA = std::cos(angleRad);
				sinA = std::sin(angleRad);
			}

			auto rot = [&](float lx, float ly) -> ImVec2 {
				return ImVec2(cx + lx * cosA - ly * sinA, cy + lx * sinA + ly * cosA);
			};

			ImVec2 p0 = rot(-halfW, -halfH);
			ImVec2 p1 = rot(halfW, -halfH);
			ImVec2 p2 = rot(halfW, halfH);
			ImVec2 p3 = rot(-halfW, halfH);

			drawList->AddImageQuad(
				reinterpret_cast<ImTextureID>(tex->srv),
				p0, p1, p2, p3,
				ImVec2(0.0f, 0.0f), ImVec2(1.0f, 0.0f), ImVec2(1.0f, 1.0f), ImVec2(0.0f, 1.0f),
				tint
			);
		}
	}

	drawList->PopClipRect();
}

uint32_t BackgroundPattern::HashCell(int col, int row, uint32_t seed)
{
	uint32_t h = static_cast<uint32_t>(col) * 374761393u
		^ static_cast<uint32_t>(row) * 668265263u
		^ seed * 2246822519u;
	h = (h ^ (h >> 13)) * 1274126177u;
	return h ^ (h >> 16);
}

float BackgroundPattern::HashToUnitFloat(uint32_t h)
{
	return static_cast<float>(h & 0x00FFFFFFu) / static_cast<float>(0x01000000u);
}