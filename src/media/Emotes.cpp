#include "media/Emotes.hpp"

#include "core/TaskPool.hpp"

#include "json.hpp"

#include "imgui.h"

#include "cpr/cpr.h"

#include <d3d11.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstdint>
#include <iostream>

#pragma comment(lib, "windowscodecs.lib")

using Microsoft::WRL::ComPtr;

namespace
{
	constexpr int EmoteHttpTimeoutMs = 10000;
	constexpr int GifHttpTimeoutMs = 15000;
	constexpr size_t MaxGifDownloadBytes = 16 * 1024 * 1024;
	constexpr UINT MaxEmoteDimension = 2048;
	constexpr UINT MaxGifTargetDimension = 320;
	constexpr UINT MaxGifUploadedFrames = 120;
	constexpr size_t MaxCachedGifs = 24;

	bool SafeBool(const nlohmann::json& obj, const char* key, bool fallback = false)
	{
		if (!obj.is_object()) { return fallback; }
		auto it = obj.find(key);
		if (it != obj.end() && it->is_boolean()) { return it->get<bool>(); }
		return fallback;
	}

	// Bilinear downsample of an RGBA8 buffer when a GIF exceeds MaxGifTargetDimension.
	void DownsampleRgba(
		const BYTE* src, UINT srcW, UINT srcH,
		BYTE* dst, UINT dstW, UINT dstH)
	{
		const float scaleX = static_cast<float>(srcW) / static_cast<float>(dstW);
		const float scaleY = static_cast<float>(srcH) / static_cast<float>(dstH);

		for (UINT y = 0; y < dstH; ++y)
		{
			float fy = (static_cast<float>(y) + 0.5f) * scaleY - 0.5f;
			UINT y0 = static_cast<UINT>(std::clamp(std::floor(fy), 0.0f, static_cast<float>(srcH - 1)));
			UINT y1 = std::min(y0 + 1, srcH - 1);
			float wy = std::clamp(fy - static_cast<float>(y0), 0.0f, 1.0f);

			for (UINT x = 0; x < dstW; ++x)
			{
				float fx = (static_cast<float>(x) + 0.5f) * scaleX - 0.5f;
				UINT x0 = static_cast<UINT>(std::clamp(std::floor(fx), 0.0f, static_cast<float>(srcW - 1)));
				UINT x1 = std::min(x0 + 1, srcW - 1);
				float wx = std::clamp(fx - static_cast<float>(x0), 0.0f, 1.0f);

				const BYTE* p00 = src + (static_cast<size_t>(y0) * srcW + x0) * 4;
				const BYTE* p10 = src + (static_cast<size_t>(y0) * srcW + x1) * 4;
				const BYTE* p01 = src + (static_cast<size_t>(y1) * srcW + x0) * 4;
				const BYTE* p11 = src + (static_cast<size_t>(y1) * srcW + x1) * 4;
				BYTE* out = dst + (static_cast<size_t>(y) * dstW + x) * 4;

				for (int c = 0; c < 4; ++c)
				{
					float top = p00[c] * (1.0f - wx) + p10[c] * wx;
					float bot = p01[c] * (1.0f - wx) + p11[c] * wx;
					out[c] = static_cast<BYTE>(std::clamp(top * (1.0f - wy) + bot * wy + 0.5f, 0.0f, 255.0f));
				}
			}
		}
	}
}

void EmoteTexture::ReleaseFrames()
{
	for (ID3D11ShaderResourceView* srv : frames)
	{
		if (srv) { srv->Release(); }
	}
	frames.clear();
	delays.clear();
	totalDurationMs = 0;
	width = 0;
	height = 0;
	isAnimated = false;
}

std::unordered_map<std::string, EmoteTexture> Emotes::cache;
std::unordered_map<std::string, EmoteTexture> Emotes::gifCache;
std::mutex Emotes::mutex;
ID3D11Device* Emotes::device = nullptr;

std::unordered_map<std::string, std::string> Emotes::thirdPartyEmotes;
std::mutex Emotes::thirdPartyMutex;

void Emotes::Initialize(ID3D11Device* device_)
{
	std::lock_guard<std::mutex> lock(mutex);
	device = device_;
}

void Emotes::Shutdown()
{
	{
		std::lock_guard<std::mutex> lock(mutex);
		for (auto& [_, tex] : cache)
		{
			tex.ReleaseFrames();
		}
		cache.clear();
		for (auto& [_, tex] : gifCache)
		{
			tex.ReleaseFrames();
		}
		gifCache.clear();
		device = nullptr;
	}
	{
		std::lock_guard<std::mutex> lock(thirdPartyMutex);
		thirdPartyEmotes.clear();
	}
}

ID3D11ShaderResourceView* Emotes::SelectCurrentFrame(const EmoteTexture& emote)
{
	if (emote.frames.empty()) { return nullptr; }
	if (!emote.isAnimated || emote.totalDurationMs <= 0 || emote.frames.size() != emote.delays.size())
	{
		return emote.frames[0];
	}

	int64_t currentTimeMs = static_cast<int64_t>(ImGui::GetTime() * 1000.0) % emote.totalDurationMs;
	if (currentTimeMs < 0) { currentTimeMs += emote.totalDurationMs; }

	int64_t accumulatedTime = 0;
	for (size_t i = 0; i < emote.frames.size(); ++i)
	{
		accumulatedTime += emote.delays[i];
		if (currentTimeMs < accumulatedTime)
		{
			return emote.frames[i];
		}
	}
	return emote.frames.back();
}

void Emotes::EvictOldestGifsLocked()
{
	while (gifCache.size() > MaxCachedGifs)
	{
		auto oldestIt = gifCache.end();
		for (auto it = gifCache.begin(); it != gifCache.end(); ++it)
		{
			if (it->second.inFlight) { continue; }
			if (oldestIt == gifCache.end() || it->second.lastUsed < oldestIt->second.lastUsed)
			{
				oldestIt = it;
			}
		}
		if (oldestIt == gifCache.end()) { break; }
		oldestIt->second.ReleaseFrames();
		gifCache.erase(oldestIt);
	}
}

GifFrame Emotes::GetGif(const std::string& url)
{
	if (url.empty() || (!url.starts_with("https://") && !url.starts_with("http://")))
	{
		return {};
	}

	const auto now = std::chrono::steady_clock::now();
	std::lock_guard<std::mutex> lock(mutex);

	auto it = gifCache.find(url);
	if (it != gifCache.end())
	{
		EmoteTexture& gif = it->second;
		gif.lastUsed = now;

		if (!gif.frames.empty())
		{
			return GifFrame{
				SelectCurrentFrame(gif),
				static_cast<float>(gif.width),
				static_cast<float>(gif.height),
				false
			};
		}

		if (gif.inFlight)
		{
			return GifFrame{ nullptr, 0.0f, 0.0f, true };
		}

		if (now < gif.retryAfter)
		{
			return {};
		}
	}

	if (!device) { return {}; }

	EmoteTexture& slot = gifCache[url];
	slot.inFlight = true;
	slot.lastUsed = now;
	EvictOldestGifsLocked();

	TaskPool::Post([url]() {
		if (TaskPool::IsShuttingDown()) { return; }

		HRESULT hrInit = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
		const bool shouldUninit = SUCCEEDED(hrInit);

		EmoteTexture newGif;
		bool loaded = false;

		if (SUCCEEDED(hrInit) || hrInit == RPC_E_CHANGED_MODE)
		{
			cpr::Response r = cpr::Get(
				cpr::Url{ url },
				cpr::Timeout{ GifHttpTimeoutMs },
				cpr::ProgressCallback([](cpr::cpr_off_t total, cpr::cpr_off_t nowBytes, cpr::cpr_off_t, cpr::cpr_off_t, intptr_t) {
					if (TaskPool::IsShuttingDown()) { return false; }
					if (total > static_cast<cpr::cpr_off_t>(MaxGifDownloadBytes) ||
						nowBytes > static_cast<cpr::cpr_off_t>(MaxGifDownloadBytes))
					{
						return false;
					}
					return true;
				})
			);

			if (!TaskPool::IsShuttingDown() && r.status_code == 200 &&
				!r.text.empty() && r.text.size() <= MaxGifDownloadBytes)
			{
				ID3D11Device* localDevice = nullptr;
				{
					std::lock_guard<std::mutex> devLock(mutex);
					localDevice = device;
				}
				if (localDevice)
				{
					loaded = LoadGifFromMemory(
						reinterpret_cast<const unsigned char*>(r.text.data()),
						r.text.size(), localDevice, newGif);
					if (!loaded)
					{
						std::cerr << "[GIF] WIC decode failed for " << url << "\n";
					}
				}
			}
			else if (!TaskPool::IsShuttingDown())
			{
				std::cerr << "[GIF] HTTP " << r.status_code << " for " << url << "\n";
			}
		}

		if (shouldUninit) { CoUninitialize(); }

		std::lock_guard<std::mutex> innerLock(mutex);
		if (TaskPool::IsShuttingDown() || !device)
		{
			newGif.ReleaseFrames();
			return;
		}

		EmoteTexture& dst = gifCache[url];
		dst.lastUsed = std::chrono::steady_clock::now();
		if (loaded)
		{
			dst.ReleaseFrames();
			dst = std::move(newGif);
			dst.inFlight = false;
			dst.lastUsed = std::chrono::steady_clock::now();
			EvictOldestGifsLocked();
		}
		else
		{
			newGif.ReleaseFrames();
			dst.inFlight = false;
			dst.retryAfter = std::chrono::steady_clock::now() + std::chrono::seconds(60);
		}
	});

	return GifFrame{ nullptr, 0.0f, 0.0f, true };
}

bool Emotes::LoadGifFromMemory(const unsigned char* buffer, size_t bufferLength, ID3D11Device* d3dDevice, EmoteTexture& outGif)
{
	if (!buffer || bufferLength == 0 || bufferLength > static_cast<size_t>(UINT_MAX) || !d3dDevice)
	{
		return false;
	}

	ComPtr<IWICImagingFactory> factory;
	if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory)))) { return false; }

	ComPtr<IWICStream> stream;
	if (FAILED(factory->CreateStream(&stream))) { return false; }
	if (FAILED(stream->InitializeFromMemory(const_cast<BYTE*>(buffer), static_cast<DWORD>(bufferLength)))) { return false; }

	ComPtr<IWICBitmapDecoder> decoder;
	if (FAILED(factory->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnLoad, &decoder))) { return false; }

	UINT frameCount = 0;
	if (FAILED(decoder->GetFrameCount(&frameCount)) || frameCount == 0) { return false; }

	UINT logicalWidth = 0, logicalHeight = 0;
	ComPtr<IWICMetadataQueryReader> decoderMetadata;
	if (SUCCEEDED(decoder->GetMetadataQueryReader(&decoderMetadata)))
	{
		PROPVARIANT propValue;
		PropVariantInit(&propValue);
		if (SUCCEEDED(decoderMetadata->GetMetadataByName(L"/logscrdesc/Width", &propValue)) && propValue.vt == VT_UI2) { logicalWidth = propValue.uiVal; }
		PropVariantClear(&propValue);

		if (SUCCEEDED(decoderMetadata->GetMetadataByName(L"/logscrdesc/Height", &propValue)) && propValue.vt == VT_UI2) { logicalHeight = propValue.uiVal; }
		PropVariantClear(&propValue);
	}

	if (logicalWidth == 0 || logicalHeight == 0)
	{
		ComPtr<IWICBitmapFrameDecode> firstFrame;
		if (SUCCEEDED(decoder->GetFrame(0, &firstFrame))) { firstFrame->GetSize(&logicalWidth, &logicalHeight); }
	}

	if (logicalWidth == 0 || logicalHeight == 0 || logicalWidth > MaxEmoteDimension || logicalHeight > MaxEmoteDimension)
	{
		return false;
	}

	uint64_t canvasStride64 = static_cast<uint64_t>(logicalWidth) * 4u;
	uint64_t canvasBufSize64 = canvasStride64 * static_cast<uint64_t>(logicalHeight);
	if (canvasBufSize64 == 0 || canvasBufSize64 > 64ull * 1024ull * 1024ull) { return false; }

	UINT outW = logicalWidth;
	UINT outH = logicalHeight;
	if (outW > MaxGifTargetDimension || outH > MaxGifTargetDimension)
	{
		if (outW >= outH)
		{
			outW = MaxGifTargetDimension;
			outH = std::max<UINT>(1, static_cast<UINT>((static_cast<uint64_t>(logicalHeight) * MaxGifTargetDimension) / logicalWidth));
		}
		else
		{
			outH = MaxGifTargetDimension;
			outW = std::max<UINT>(1, static_cast<UINT>((static_cast<uint64_t>(logicalWidth) * MaxGifTargetDimension) / logicalHeight));
		}
	}

	const bool needsDownsample = (outW != logicalWidth || outH != logicalHeight);
	std::vector<BYTE> scaledBuf(needsDownsample ? (static_cast<size_t>(outW) * outH * 4) : 0);

	const UINT frameStep = (frameCount > MaxGifUploadedFrames)
		? ((frameCount + MaxGifUploadedFrames - 1) / MaxGifUploadedFrames)
		: 1;

	const UINT canvasStride = static_cast<UINT>(canvasStride64);
	std::vector<BYTE> canvas(static_cast<size_t>(canvasBufSize64), 0);
	std::vector<BYTE> previousCanvas;

	int accumulatedDelayMs = 0;

	for (UINT i = 0; i < frameCount; ++i)
	{
		ComPtr<IWICBitmapFrameDecode> frame;
		if (FAILED(decoder->GetFrame(i, &frame))) { continue; }

		int frameDelayMs = 33;
		UINT frameLeft = 0, frameTop = 0;
		BYTE disposal = 0;

		ComPtr<IWICMetadataQueryReader> frameMetadata;
		if (SUCCEEDED(frame->GetMetadataQueryReader(&frameMetadata)))
		{
			PROPVARIANT propValue;
			PropVariantInit(&propValue);

			if (SUCCEEDED(frameMetadata->GetMetadataByName(L"/grctlext/Delay", &propValue)))
			{
				if (propValue.vt == VT_UI2 && propValue.uiVal > 0) { frameDelayMs = propValue.uiVal * 10; }
				PropVariantClear(&propValue);
			}
			if (SUCCEEDED(frameMetadata->GetMetadataByName(L"/imgdesc/Left", &propValue)))
			{
				if (propValue.vt == VT_UI2) { frameLeft = propValue.uiVal; }
				PropVariantClear(&propValue);
			}
			if (SUCCEEDED(frameMetadata->GetMetadataByName(L"/imgdesc/Top", &propValue)))
			{
				if (propValue.vt == VT_UI2) { frameTop = propValue.uiVal; }
				PropVariantClear(&propValue);
			}
			if (SUCCEEDED(frameMetadata->GetMetadataByName(L"/grctlext/Disposal", &propValue)))
			{
				if (propValue.vt == VT_UI1) { disposal = propValue.bVal; }
				PropVariantClear(&propValue);
			}
		}

		if (frameDelayMs <= 0) { frameDelayMs = 33; }
		if (disposal == 3) { previousCanvas = canvas; }

		ComPtr<IWICFormatConverter> converter;
		if (FAILED(factory->CreateFormatConverter(&converter))) { continue; }
		if (FAILED(converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom))) { continue; }

		UINT frameWidth = 0, frameHeight = 0;
		if (FAILED(converter->GetSize(&frameWidth, &frameHeight))) { continue; }
		if (frameWidth == 0 || frameHeight == 0 || frameWidth > MaxEmoteDimension || frameHeight > MaxEmoteDimension) { continue; }

		uint64_t frameStride64 = static_cast<uint64_t>(frameWidth) * 4u;
		uint64_t frameBufSize64 = frameStride64 * static_cast<uint64_t>(frameHeight);
		if (frameBufSize64 == 0 || frameBufSize64 > 64ull * 1024ull * 1024ull) { continue; }

		UINT frameStride = static_cast<UINT>(frameStride64);
		std::vector<BYTE> framePixels(static_cast<size_t>(frameBufSize64));
		if (FAILED(converter->CopyPixels(nullptr, frameStride, static_cast<UINT>(framePixels.size()), framePixels.data()))) { continue; }

		for (UINT y = 0; y < frameHeight; ++y)
		{
			uint64_t dstY = static_cast<uint64_t>(frameTop) + y;
			if (dstY >= logicalHeight) { continue; }

			for (UINT x = 0; x < frameWidth; ++x)
			{
				uint64_t dstX = static_cast<uint64_t>(frameLeft) + x;
				if (dstX >= logicalWidth) { continue; }

				const BYTE* src = &framePixels[(static_cast<size_t>(y) * frameStride) + (static_cast<size_t>(x) * 4)];
				BYTE* dst = &canvas[(static_cast<size_t>(dstY) * canvasStride) + (static_cast<size_t>(dstX) * 4)];

				BYTE srcA = src[3];
				if (srcA == 255)
				{
					dst[0] = src[0];
					dst[1] = src[1];
					dst[2] = src[2];
					dst[3] = 255;
				}
				else if (srcA > 0)
				{
					float alpha = srcA / 255.0f;
					float invAlpha = 1.0f - alpha;
					dst[0] = static_cast<BYTE>(src[0] * alpha + dst[0] * invAlpha);
					dst[1] = static_cast<BYTE>(src[1] * alpha + dst[1] * invAlpha);
					dst[2] = static_cast<BYTE>(src[2] * alpha + dst[2] * invAlpha);
					dst[3] = static_cast<BYTE>(std::min(255.0f, srcA + dst[3] * invAlpha));
				}
			}
		}

		accumulatedDelayMs += frameDelayMs;

		const bool shouldUpload = (i % frameStep == 0) || (i + 1 == frameCount);
		if (shouldUpload && outGif.frames.size() < MaxGifUploadedFrames)
		{
			const BYTE* uploadPixels = canvas.data();
			UINT uploadPitch = canvasStride;
			if (needsDownsample)
			{
				DownsampleRgba(canvas.data(), logicalWidth, logicalHeight, scaledBuf.data(), outW, outH);
				uploadPixels = scaledBuf.data();
				uploadPitch = outW * 4;
			}

			D3D11_TEXTURE2D_DESC desc = {};
			desc.Width = outW;
			desc.Height = outH;
			desc.MipLevels = 1;
			desc.ArraySize = 1;
			desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
			desc.SampleDesc.Count = 1;
			desc.Usage = D3D11_USAGE_DEFAULT;
			desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;

			D3D11_SUBRESOURCE_DATA subData = {};
			subData.pSysMem = uploadPixels;
			subData.SysMemPitch = uploadPitch;

			ComPtr<ID3D11Texture2D> pTexture;
			if (SUCCEEDED(d3dDevice->CreateTexture2D(&desc, &subData, &pTexture)))
			{
				ID3D11ShaderResourceView* srv = nullptr;
				D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc = {};
				srvDesc.Format = desc.Format;
				srvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
				srvDesc.Texture2D.MipLevels = 1;

				if (SUCCEEDED(d3dDevice->CreateShaderResourceView(pTexture.Get(), &srvDesc, &srv)) && srv)
				{
					outGif.frames.push_back(srv);
					outGif.delays.push_back(accumulatedDelayMs);
					outGif.totalDurationMs += accumulatedDelayMs;
					accumulatedDelayMs = 0;
				}
			}
		}

		if (disposal == 2)
		{
			for (UINT y = 0; y < frameHeight; ++y)
			{
				uint64_t dstY = static_cast<uint64_t>(frameTop) + y;
				if (dstY >= logicalHeight) { continue; }

				for (UINT x = 0; x < frameWidth; ++x)
				{
					uint64_t dstX = static_cast<uint64_t>(frameLeft) + x;
					if (dstX >= logicalWidth) { continue; }

					BYTE* dst = &canvas[(static_cast<size_t>(dstY) * canvasStride) + (static_cast<size_t>(dstX) * 4)];
					dst[0] = 0;
					dst[1] = 0;
					dst[2] = 0;
					dst[3] = 0;
				}
			}
		}
		else if (disposal == 3 && !previousCanvas.empty())
		{
			canvas = previousCanvas;
		}
	}

	outGif.width = outW;
	outGif.height = outH;
	outGif.isAnimated = (outGif.frames.size() > 1);
	return !outGif.frames.empty();
}

ID3D11ShaderResourceView* Emotes::GetEmote(const std::string& emoteId, bool isJumbo)
{
	std::lock_guard<std::mutex> lock(mutex);

	std::string cacheKey = isJumbo ? (emoteId + "_jumbo") : emoteId;

	auto it = cache.find(cacheKey);
	if (it != cache.end())
	{
		EmoteTexture& emote = it->second;

		if (!emote.frames.empty())
		{
			if (!emote.isAnimated || emote.totalDurationMs <= 0 || emote.frames.size() != emote.delays.size())
			{
				return emote.frames[0];
			}

			int64_t currentTimeMs = static_cast<int64_t>(ImGui::GetTime() * 1000.0) % emote.totalDurationMs;
			if (currentTimeMs < 0) { currentTimeMs += emote.totalDurationMs; }

			int64_t accumulatedTime = 0;
			for (size_t i = 0; i < emote.frames.size(); ++i)
			{
				accumulatedTime += emote.delays[i];
				if (currentTimeMs < accumulatedTime)
				{
					return emote.frames[i];
				}
			}
			return emote.frames.back();
		}

		if (emote.inFlight || std::chrono::steady_clock::now() < emote.retryAfter)
		{
			return nullptr;
		}
	}

	if (!device) { return nullptr; }

	EmoteTexture& slot = cache[cacheKey];
	slot.inFlight = true;

	std::string url;
	if (emoteId.starts_with("http"))
	{
		url = emoteId;
	}
	else if (emoteId.starts_with("emoji_"))
	{
		std::string hexCode = emoteId.substr(6);
		url = "https://cdnjs.cloudflare.com/ajax/libs/twemoji/14.0.2/72x72/" + hexCode + ".png";
	}
	else
	{
		url = "https://static-cdn.jtvnw.net/emoticons/v2/" + emoteId + "/default/dark/" + (isJumbo ? "3.0" : "2.0");
	}

	TaskPool::Post([cacheKey, url]() {
		if (TaskPool::IsShuttingDown()) { return; }

		HRESULT hrInit = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
		const bool shouldUninit = SUCCEEDED(hrInit);

		EmoteTexture newEmote;
		bool loaded = false;

		if (SUCCEEDED(hrInit) || hrInit == RPC_E_CHANGED_MODE)
		{
			cpr::Response r = cpr::Get(cpr::Url{ url }, cpr::Timeout{ EmoteHttpTimeoutMs });
			if (!TaskPool::IsShuttingDown() && r.status_code == 200 && !r.text.empty())
			{
				ID3D11Device* localDevice = nullptr;
				{
					std::lock_guard<std::mutex> devLock(mutex);
					localDevice = device;
				}
				if (localDevice)
				{
					loaded = LoadEmoteFromMemory(reinterpret_cast<const unsigned char*>(r.text.data()), r.text.size(), localDevice, newEmote);
					if (!loaded)
					{
						std::cerr << "[Emotes] WIC decode failed for " << url
							<< " (Content-Type: " << r.header["content-type"] << ")\n";
					}
				}
			}
			else if (!TaskPool::IsShuttingDown())
			{
				std::cerr << "[Emotes] HTTP " << r.status_code << " for " << url << "\n";
			}
		}

		if (shouldUninit) { CoUninitialize(); }

		std::lock_guard<std::mutex> innerLock(mutex);
		if (TaskPool::IsShuttingDown() || !device)
		{
			newEmote.ReleaseFrames();
			return;
		}

		EmoteTexture& dst = cache[cacheKey];
		if (loaded)
		{
			dst.ReleaseFrames();
			dst = std::move(newEmote);
			dst.inFlight = false;
		}
		else
		{
			newEmote.ReleaseFrames();
			dst.inFlight = false;
			dst.retryAfter = std::chrono::steady_clock::now() + std::chrono::seconds(60);
		}
	});

	return nullptr;
}

bool Emotes::LoadEmoteFromMemory(const unsigned char* buffer, size_t bufferLength, ID3D11Device* d3dDevice, EmoteTexture& outEmote)
{
	if (!buffer || bufferLength == 0 || bufferLength > static_cast<size_t>(UINT_MAX) || !d3dDevice)
	{
		return false;
	}

	HRESULT hr;

	ComPtr<IWICImagingFactory> factory;
	hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory));
	if (FAILED(hr)) { return false; }

	ComPtr<IWICStream> stream;
	hr = factory->CreateStream(&stream);
	if (FAILED(hr)) { return false; }

	hr = stream->InitializeFromMemory(const_cast<BYTE*>(buffer), static_cast<DWORD>(bufferLength));
	if (FAILED(hr)) { return false; }

	ComPtr<IWICBitmapDecoder> decoder;
	hr = factory->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnLoad, &decoder);
	if (FAILED(hr)) { return false; }

	UINT frameCount = 0;
	if (FAILED(decoder->GetFrameCount(&frameCount)) || frameCount == 0) { return false; }
	outEmote.isAnimated = (frameCount > 1);

	UINT logicalWidth = 0, logicalHeight = 0;
	ComPtr<IWICMetadataQueryReader> decoderMetadata;
	if (SUCCEEDED(decoder->GetMetadataQueryReader(&decoderMetadata)))
	{
		PROPVARIANT propValue;
		PropVariantInit(&propValue);
		if (SUCCEEDED(decoderMetadata->GetMetadataByName(L"/logscrdesc/Width", &propValue)) && propValue.vt == VT_UI2) { logicalWidth = propValue.uiVal; }
		PropVariantClear(&propValue);

		if (SUCCEEDED(decoderMetadata->GetMetadataByName(L"/logscrdesc/Height", &propValue)) && propValue.vt == VT_UI2) { logicalHeight = propValue.uiVal; }
		PropVariantClear(&propValue);
	}

	if (logicalWidth == 0 || logicalHeight == 0)
	{
		ComPtr<IWICBitmapFrameDecode> firstFrame;
		if (SUCCEEDED(decoder->GetFrame(0, &firstFrame))) { firstFrame->GetSize(&logicalWidth, &logicalHeight); }
	}

	if (logicalWidth == 0 || logicalHeight == 0 || logicalWidth > MaxEmoteDimension || logicalHeight > MaxEmoteDimension)
	{
		return false;
	}

	constexpr UINT MinStandardCanvas = 56;
	UINT canvasSize = std::max(MinStandardCanvas, std::max(logicalWidth, logicalHeight));
	uint64_t canvasStride64 = static_cast<uint64_t>(canvasSize) * 4u;
	uint64_t canvasBufferSize64 = canvasStride64 * static_cast<uint64_t>(canvasSize);
	if (canvasBufferSize64 == 0 || canvasBufferSize64 > 64ull * 1024ull * 1024ull)
	{
		return false;
	}

	UINT canvasStride = static_cast<UINT>(canvasStride64);
	UINT baseOffsetX = (canvasSize - logicalWidth) / 2;
	UINT baseOffsetY = (canvasSize - logicalHeight) / 2;

	std::vector<BYTE> canvas(static_cast<size_t>(canvasBufferSize64), 0);
	std::vector<BYTE> previousCanvas;

	for (UINT i = 0; i < frameCount; ++i)
	{
		ComPtr<IWICBitmapFrameDecode> frame;
		if (FAILED(decoder->GetFrame(i, &frame))) { continue; }

		int frameDelayMs = 33;
		UINT frameLeft = 0, frameTop = 0;
		BYTE disposal = 0;

		ComPtr<IWICMetadataQueryReader> frameMetadata;
		if (SUCCEEDED(frame->GetMetadataQueryReader(&frameMetadata)))
		{
			PROPVARIANT propValue;
			PropVariantInit(&propValue);

			if (SUCCEEDED(frameMetadata->GetMetadataByName(L"/grctlext/Delay", &propValue)))
			{
				if (propValue.vt == VT_UI2 && propValue.uiVal > 0)
					frameDelayMs = propValue.uiVal * 10;
				PropVariantClear(&propValue);
			}
			if (SUCCEEDED(frameMetadata->GetMetadataByName(L"/imgdesc/Left", &propValue)))
			{
				if (propValue.vt == VT_UI2) frameLeft = propValue.uiVal;
				PropVariantClear(&propValue);
			}
			if (SUCCEEDED(frameMetadata->GetMetadataByName(L"/imgdesc/Top", &propValue)))
			{
				if (propValue.vt == VT_UI2) frameTop = propValue.uiVal;
				PropVariantClear(&propValue);
			}
			if (SUCCEEDED(frameMetadata->GetMetadataByName(L"/grctlext/Disposal", &propValue)))
			{
				if (propValue.vt == VT_UI1) disposal = propValue.bVal;
				PropVariantClear(&propValue);
			}
		}

		if (frameDelayMs <= 0) { frameDelayMs = 33; }

		if (disposal == 3)
		{
			previousCanvas = canvas;
		}

		ComPtr<IWICFormatConverter> converter;
		if (FAILED(factory->CreateFormatConverter(&converter))) { continue; }
		if (FAILED(converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom))) { continue; }

		UINT frameWidth = 0, frameHeight = 0;
		if (FAILED(converter->GetSize(&frameWidth, &frameHeight))) { continue; }
		if (frameWidth == 0 || frameHeight == 0 || frameWidth > MaxEmoteDimension || frameHeight > MaxEmoteDimension) { continue; }

		uint64_t frameStride64 = static_cast<uint64_t>(frameWidth) * 4u;
		uint64_t frameBufSize64 = frameStride64 * static_cast<uint64_t>(frameHeight);
		if (frameBufSize64 == 0 || frameBufSize64 > 64ull * 1024ull * 1024ull) { continue; }

		UINT frameStride = static_cast<UINT>(frameStride64);
		std::vector<BYTE> framePixels(static_cast<size_t>(frameBufSize64));
		if (FAILED(converter->CopyPixels(nullptr, frameStride, static_cast<UINT>(framePixels.size()), framePixels.data()))) { continue; }

		for (UINT y = 0; y < frameHeight; ++y)
		{
			uint64_t dstY = static_cast<uint64_t>(baseOffsetY) + frameTop + y;
			if (dstY >= canvasSize) { continue; }

			for (UINT x = 0; x < frameWidth; ++x)
			{
				uint64_t dstX = static_cast<uint64_t>(baseOffsetX) + frameLeft + x;
				if (dstX >= canvasSize) { continue; }

				const BYTE* src = &framePixels[(static_cast<size_t>(y) * frameStride) + (static_cast<size_t>(x) * 4)];
				BYTE* dst = &canvas[(static_cast<size_t>(dstY) * canvasStride) + (static_cast<size_t>(dstX) * 4)];

				BYTE srcA = src[3];
				if (srcA == 255)
				{
					dst[0] = src[0];
					dst[1] = src[1];
					dst[2] = src[2];
					dst[3] = 255;
				}
				else if (srcA > 0)
				{
					float alpha = srcA / 255.0f;
					float invAlpha = 1.0f - alpha;
					dst[0] = static_cast<BYTE>(src[0] * alpha + dst[0] * invAlpha);
					dst[1] = static_cast<BYTE>(src[1] * alpha + dst[1] * invAlpha);
					dst[2] = static_cast<BYTE>(src[2] * alpha + dst[2] * invAlpha);
					dst[3] = static_cast<BYTE>(std::min(255.0f, srcA + dst[3] * invAlpha));
				}
			}
		}

		D3D11_TEXTURE2D_DESC desc = {};
		desc.Width = canvasSize;
		desc.Height = canvasSize;
		desc.MipLevels = 1;
		desc.ArraySize = 1;
		desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
		desc.SampleDesc.Count = 1;
		desc.Usage = D3D11_USAGE_DEFAULT;
		desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;

		D3D11_SUBRESOURCE_DATA subData = {};
		subData.pSysMem = canvas.data();
		subData.SysMemPitch = canvasStride;

		ComPtr<ID3D11Texture2D> pTexture;
		if (SUCCEEDED(d3dDevice->CreateTexture2D(&desc, &subData, &pTexture)))
		{
			ID3D11ShaderResourceView* srv = nullptr;
			D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc = {};
			srvDesc.Format = desc.Format;
			srvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
			srvDesc.Texture2D.MipLevels = 1;

			if (SUCCEEDED(d3dDevice->CreateShaderResourceView(pTexture.Get(), &srvDesc, &srv)) && srv)
			{
				outEmote.frames.push_back(srv);
				outEmote.delays.push_back(frameDelayMs);
				outEmote.totalDurationMs += frameDelayMs;
			}
		}

		if (disposal == 2)
		{
			for (UINT y = 0; y < frameHeight; ++y)
			{
				uint64_t dstY = static_cast<uint64_t>(baseOffsetY) + frameTop + y;
				if (dstY >= canvasSize) { continue; }

				for (UINT x = 0; x < frameWidth; ++x)
				{
					uint64_t dstX = static_cast<uint64_t>(baseOffsetX) + frameLeft + x;
					if (dstX >= canvasSize) { continue; }

					BYTE* dst = &canvas[(static_cast<size_t>(dstY) * canvasStride) + (static_cast<size_t>(dstX) * 4)];
					dst[0] = 0;
					dst[1] = 0;
					dst[2] = 0;
					dst[3] = 0;
				}
			}
		}
		else if (disposal == 3 && !previousCanvas.empty())
		{
			canvas = previousCanvas;
		}
	}

	outEmote.isAnimated = (outEmote.frames.size() > 1);
	return !outEmote.frames.empty();
}

void Emotes::LoadThirdPartyEmotesAsync(const std::string& broadcasterId)
{
	TaskPool::Post([broadcasterId]() {
		if (TaskPool::IsShuttingDown()) { return; }

		std::unordered_map<std::string, std::string> loaded;

		try { LoadFFZ(broadcasterId, loaded); }
		catch (const std::exception& e) { std::cerr << "[Emotes] FFZ error: " << e.what() << "\n"; }
		size_t afterFfz = loaded.size();

		try { LoadBTTV(broadcasterId, loaded); }
		catch (const std::exception& e) { std::cerr << "[Emotes] BTTV error: " << e.what() << "\n"; }
		size_t afterBttv = loaded.size();

		try { Load7TV(broadcasterId, loaded); }
		catch (const std::exception& e) { std::cerr << "[Emotes] 7TV error: " << e.what() << "\n"; }

		if (TaskPool::IsShuttingDown()) { return; }

		const size_t totalLoaded = loaded.size();
		std::cout << "[Emotes] Loaded (FFZ: " << afterFfz
			<< ", +BTTV: " << (afterBttv - afterFfz)
			<< ", +7TV: " << (totalLoaded - afterBttv)
			<< ", broadcasterId=" << broadcasterId << ")\n";

		size_t storedCount = 0;
		{
			std::lock_guard<std::mutex> lock(thirdPartyMutex);
			thirdPartyEmotes = std::move(loaded);
			storedCount = thirdPartyEmotes.size();
		}

		std::cout << "[Emotes] Loaded " << storedCount << " third-party emotes.\n";
	});
}

std::optional<std::string> Emotes::FindThirdPartyEmote(std::string_view code)
{
	std::lock_guard<std::mutex> lock(thirdPartyMutex);
	auto it = thirdPartyEmotes.find(std::string(code));
	if (it != thirdPartyEmotes.end())
	{
		return it->second;
	}
	return std::nullopt;
}

void Emotes::Parse7TVEmotesArray(const nlohmann::json& emotes, std::unordered_map<std::string, std::string>& out)
{
	if (!emotes.is_array()) { return; }

	for (const auto& item : emotes)
	{
		if (!item.is_object()) { continue; }
		std::string name = JsonString(item, "name");
		if (name.empty() || !item.contains("data") || !item["data"].is_object()) { continue; }

		const auto& data = item["data"];
		if (!data.contains("host") || !data["host"].is_object()) { continue; }

		std::string hostUrl = EnsureHttps(JsonString(data["host"], "url"));
		if (hostUrl.empty()) { continue; }

		bool animated = SafeBool(data, "animated", false);
		const char* preferredFmt = animated ? "GIF" : "PNG";
		std::string chosenFile;

		if (data["host"].contains("files") && data["host"]["files"].is_array())
		{
			for (const auto& f : data["host"]["files"])
			{
				if (!f.is_object()) { continue; }
				std::string fmt = JsonString(f, "format");
				std::string fname = JsonString(f, "name");
				if (fmt != preferredFmt) { continue; }

				if (fname.starts_with("2x.")) { chosenFile = fname; break; }
				if (chosenFile.empty()) { chosenFile = fname; }
			}
		}

		if (chosenFile.empty())
		{
			chosenFile = animated ? "2x.gif" : "2x.png";
		}

		out[name] = hostUrl + "/" + chosenFile;
	}
}

void Emotes::Load7TV(const std::string& broadcasterId, std::unordered_map<std::string, std::string>& out)
{
	cpr::Response globalRes = cpr::Get(cpr::Url{ "https://7tv.io/v3/emote-sets/global" }, cpr::Timeout{ EmoteHttpTimeoutMs });
	if (globalRes.status_code == 200)
	{
		auto j = nlohmann::json::parse(globalRes.text, nullptr, false);
		if (!j.is_discarded() && j.contains("emotes"))
		{
			Parse7TVEmotesArray(j["emotes"], out);
		}
	}

	if (broadcasterId.empty()) { return; }
	cpr::Response userRes = cpr::Get(cpr::Url{ "https://7tv.io/v3/users/twitch/" + broadcasterId }, cpr::Timeout{ EmoteHttpTimeoutMs });
	if (userRes.status_code != 200) { return; }

	auto userJson = nlohmann::json::parse(userRes.text, nullptr, false);
	if (userJson.is_discarded()) { return; }

	if (userJson.contains("emote_set") && userJson["emote_set"].is_object() &&
		userJson["emote_set"].contains("emotes"))
	{
		Parse7TVEmotesArray(userJson["emote_set"]["emotes"], out);
		return;
	}

	std::string setId = JsonString(userJson, "emote_set_id");
	if (setId.empty() && userJson.contains("emote_set") && userJson["emote_set"].is_object())
	{
		setId = JsonString(userJson["emote_set"], "id");
	}
	if (setId.empty()) { return; }

	cpr::Response setRes = cpr::Get(cpr::Url{ "https://7tv.io/v3/emote-sets/" + setId }, cpr::Timeout{ EmoteHttpTimeoutMs });
	if (setRes.status_code == 200)
	{
		auto setJson = nlohmann::json::parse(setRes.text, nullptr, false);
		if (!setJson.is_discarded() && setJson.contains("emotes"))
		{
			Parse7TVEmotesArray(setJson["emotes"], out);
		}
	}
}

void Emotes::ParseBTTVArray(const nlohmann::json& arr, std::unordered_map<std::string, std::string>& out)
{
	if (!arr.is_array()) { return; }

	for (const auto& item : arr)
	{
		if (!item.is_object()) { continue; }
		std::string id = JsonString(item, "id");
		std::string code = JsonString(item, "code");
		if (id.empty() || code.empty()) { continue; }

		bool animated = SafeBool(item, "animated", false) || (JsonString(item, "imageType") == "gif");
		out[code] = "https://cdn.betterttv.net/emote/" + id + (animated ? "/2x.gif" : "/2x.png");
	}
}

void Emotes::LoadBTTV(const std::string& broadcasterId, std::unordered_map<std::string, std::string>& out)
{
	cpr::Response globalRes = cpr::Get(cpr::Url{ "https://api.betterttv.net/3/cached/emotes/global" }, cpr::Timeout{ EmoteHttpTimeoutMs });
	if (globalRes.status_code == 200)
	{
		auto j = nlohmann::json::parse(globalRes.text, nullptr, false);
		if (!j.is_discarded()) { ParseBTTVArray(j, out); }
	}

	if (broadcasterId.empty()) { return; }
	cpr::Response userRes = cpr::Get(cpr::Url{ "https://api.betterttv.net/3/cached/users/twitch/" + broadcasterId }, cpr::Timeout{ EmoteHttpTimeoutMs });
	if (userRes.status_code == 200)
	{
		auto j = nlohmann::json::parse(userRes.text, nullptr, false);
		if (!j.is_discarded() && j.is_object())
		{
			if (j.contains("channelEmotes")) { ParseBTTVArray(j["channelEmotes"], out); }
			if (j.contains("sharedEmotes")) { ParseBTTVArray(j["sharedEmotes"], out); }
		}
	}
}

void Emotes::ParseFFZSets(const nlohmann::json& sets, std::unordered_map<std::string, std::string>& out)
{
	if (!sets.is_object()) { return; }

	for (const auto& [setId, setObj] : sets.items())
	{
		if (!setObj.is_object() || !setObj.contains("emoticons") || !setObj["emoticons"].is_array()) { continue; }

		for (const auto& item : setObj["emoticons"])
		{
			if (!item.is_object()) { continue; }
			std::string name = JsonString(item, "name");
			if (name.empty() || !item.contains("urls") || !item["urls"].is_object()) { continue; }

			const auto& urls = item["urls"];
			std::string url = JsonString(urls, "2");
			if (url.empty()) { url = JsonString(urls, "1"); }
			if (!url.empty())
			{
				out[name] = EnsureHttps(url);
			}
		}
	}
}

void Emotes::LoadFFZ(const std::string& broadcasterId, std::unordered_map<std::string, std::string>& out)
{
	cpr::Response globalRes = cpr::Get(cpr::Url{ "https://api.frankerfacez.com/v1/set/global" }, cpr::Timeout{ EmoteHttpTimeoutMs });
	if (globalRes.status_code == 200)
	{
		auto j = nlohmann::json::parse(globalRes.text, nullptr, false);
		if (!j.is_discarded() && j.is_object() && j.contains("sets")) { ParseFFZSets(j["sets"], out); }
	}

	if (broadcasterId.empty()) { return; }
	cpr::Response roomRes = cpr::Get(cpr::Url{ "https://api.frankerfacez.com/v1/room/id/" + broadcasterId }, cpr::Timeout{ EmoteHttpTimeoutMs });
	if (roomRes.status_code == 200)
	{
		auto j = nlohmann::json::parse(roomRes.text, nullptr, false);
		if (!j.is_discarded() && j.is_object() && j.contains("sets")) { ParseFFZSets(j["sets"], out); }
	}
}

std::string Emotes::EnsureHttps(std::string url)
{
	if (url.starts_with("//")) { return "https:" + url; }
	return url;
}

std::string Emotes::JsonString(const nlohmann::json& obj, const char* key)
{
	if (!obj.is_object()) { return ""; }
	auto it = obj.find(key);
	if (it != obj.end() && it->is_string())
	{
		return it->get<std::string>();
	}
	return "";
}