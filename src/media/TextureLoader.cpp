#include "media/TextureLoader.hpp"

#define STB_IMAGE_IMPLEMENTATION
#include "stb_image.h"

#include <d3d11.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <climits>
#include <cstdio>

#pragma comment(lib, "windowscodecs.lib")

namespace
{
	ID3D11ShaderResourceView* CreateSrvFromRgba(
		ID3D11Device* device,
		ID3D11DeviceContext* context,
		const unsigned char* pixels,
		int width,
		int height)
	{
		if (!device || !pixels || width <= 0 || height <= 0) { return nullptr; }

		const bool generateMips = (context != nullptr);

		D3D11_TEXTURE2D_DESC desc{};
		desc.Width = static_cast<UINT>(width);
		desc.Height = static_cast<UINT>(height);
		desc.MipLevels = generateMips ? 0 : 1;
		desc.ArraySize = 1;
		desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
		desc.SampleDesc.Count = 1;
		desc.Usage = D3D11_USAGE_DEFAULT;
		desc.BindFlags = generateMips
			? (D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET)
			: D3D11_BIND_SHADER_RESOURCE;
		desc.MiscFlags = generateMips ? D3D11_RESOURCE_MISC_GENERATE_MIPS : 0;

		D3D11_SUBRESOURCE_DATA initData{};
		initData.pSysMem = pixels;
		initData.SysMemPitch = static_cast<UINT>(width) * 4;

		ID3D11Texture2D* tex = nullptr;
		HRESULT hr = device->CreateTexture2D(&desc, generateMips ? nullptr : &initData, &tex);
		if (FAILED(hr) || !tex) { return nullptr; }

		if (generateMips)
		{
			context->UpdateSubresource(tex, 0, nullptr, pixels, static_cast<UINT>(width) * 4, 0);
		}

		D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
		srvDesc.Format = desc.Format;
		srvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
		srvDesc.Texture2D.MostDetailedMip = 0;
		srvDesc.Texture2D.MipLevels = generateMips ? static_cast<UINT>(-1) : 1;

		ID3D11ShaderResourceView* srv = nullptr;
		if (SUCCEEDED(device->CreateShaderResourceView(tex, &srvDesc, &srv)) && srv)
		{
			if (generateMips)
			{
				context->GenerateMips(srv);
			}
		}

		tex->Release();
		return srv;
	}
}

namespace TextureLoader
{
	ID3D11ShaderResourceView* CreateSrvFromFile(
		ID3D11Device* device,
		ID3D11DeviceContext* context,
		const std::filesystem::path& filepath)
	{
		if (!device || !context) { return nullptr; }

		FILE* f = nullptr;
		if (_wfopen_s(&f, filepath.c_str(), L"rb") != 0 || !f) { return nullptr; }

		int width = 0, height = 0, channels = 0;
		unsigned char* pixels = stbi_load_from_file(f, &width, &height, &channels, 4);
		fclose(f);

		if (!pixels) { return nullptr; }

		ID3D11ShaderResourceView* srv = CreateSrvFromRgba(device, context, pixels, width, height);
		stbi_image_free(pixels);
		return srv;
	}

	ID3D11ShaderResourceView* CreateSrvFromMemory(
		ID3D11Device* device,
		ID3D11DeviceContext* context,
		const void* data,
		size_t size)
	{
		if (!device || !data || size == 0 || size > static_cast<size_t>(INT_MAX)) { return nullptr; }

		int width = 0, height = 0, channels = 0;
		unsigned char* pixels = stbi_load_from_memory(
			static_cast<const unsigned char*>(data),
			static_cast<int>(size),
			&width, &height, &channels, 4);
		if (!pixels) { return nullptr; }

		ID3D11ShaderResourceView* srv = CreateSrvFromRgba(device, context, pixels, width, height);
		stbi_image_free(pixels);
		return srv;
	}

	namespace
	{
		std::vector<uint8_t> EncodeDecoderFrameToJpeg(
			IWICImagingFactory* factory,
			IWICBitmapDecoder* decoder,
			uint32_t maxDim)
		{
			using Microsoft::WRL::ComPtr;
			std::vector<uint8_t> result;
			if (!factory || !decoder) { return result; }

			ComPtr<IWICBitmapFrameDecode> frame;
			if (FAILED(decoder->GetFrame(0, &frame)) || !frame) { return result; }

			UINT srcW = 0, srcH = 0;
			if (FAILED(frame->GetSize(&srcW, &srcH)) || srcW == 0 || srcH == 0) { return result; }

			UINT dstW = srcW;
			UINT dstH = srcH;
			if (srcW > maxDim || srcH > maxDim)
			{
				if (srcW >= srcH)
				{
					dstW = maxDim;
					dstH = std::max<UINT>(1, static_cast<UINT>((static_cast<uint64_t>(srcH) * maxDim) / srcW));
				}
				else
				{
					dstH = maxDim;
					dstW = std::max<UINT>(1, static_cast<UINT>((static_cast<uint64_t>(srcW) * maxDim) / srcH));
				}
			}

			ComPtr<IWICBitmapSource> source = frame;
			if (dstW != srcW || dstH != srcH)
			{
				ComPtr<IWICBitmapScaler> scaler;
				if (SUCCEEDED(factory->CreateBitmapScaler(&scaler)) &&
					SUCCEEDED(scaler->Initialize(source.Get(), dstW, dstH, WICBitmapInterpolationModeFant)))
				{
					source = scaler;
				}
			}

			ComPtr<IWICFormatConverter> converter;
			if (FAILED(factory->CreateFormatConverter(&converter)) ||
				FAILED(converter->Initialize(source.Get(), GUID_WICPixelFormat24bppBGR,
					WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom)))
			{
				return result;
			}

			ComPtr<IStream> memStream;
			if (FAILED(CreateStreamOnHGlobal(nullptr, TRUE, &memStream)) || !memStream) { return result; }

			ComPtr<IWICBitmapEncoder> encoder;
			if (FAILED(factory->CreateEncoder(GUID_ContainerFormatJpeg, nullptr, &encoder)) ||
				FAILED(encoder->Initialize(memStream.Get(), WICBitmapEncoderNoCache)))
			{
				return result;
			}

			ComPtr<IWICBitmapFrameEncode> frameEnc;
			ComPtr<IPropertyBag2> props;
			if (FAILED(encoder->CreateNewFrame(&frameEnc, &props)) || !frameEnc) { return result; }

			if (props)
			{
				PROPBAG2 opt{};
				opt.pstrName = const_cast<LPOLESTR>(L"ImageQuality");
				VARIANT var{};
				VariantInit(&var);
				var.vt = VT_R4;
				var.fltVal = 0.85f;
				props->Write(1, &opt, &var);
			}

			WICPixelFormatGUID fmt = GUID_WICPixelFormat24bppBGR;
			if (SUCCEEDED(frameEnc->Initialize(props.Get())) &&
				SUCCEEDED(frameEnc->SetSize(dstW, dstH)) &&
				SUCCEEDED(frameEnc->SetPixelFormat(&fmt)) &&
				SUCCEEDED(frameEnc->WriteSource(converter.Get(), nullptr)) &&
				SUCCEEDED(frameEnc->Commit()) &&
				SUCCEEDED(encoder->Commit()))
			{
				STATSTG stg{};
				if (SUCCEEDED(memStream->Stat(&stg, STATFLAG_NONAME)) &&
					stg.cbSize.QuadPart > 0 && stg.cbSize.QuadPart <= 700 * 1024)
				{
					LARGE_INTEGER zero{};
					memStream->Seek(zero, STREAM_SEEK_SET, nullptr);
					result.resize(static_cast<size_t>(stg.cbSize.QuadPart));
					ULONG readBytes = 0;
					if (FAILED(memStream->Read(result.data(), static_cast<ULONG>(result.size()), &readBytes)) ||
						readBytes != result.size())
					{
						result.clear();
					}
				}
			}

			return result;
		}
	}

	std::vector<uint8_t> ResizeAndEncodeJpeg(const std::filesystem::path& filepath, uint32_t maxDim)
	{
		using Microsoft::WRL::ComPtr;

		HRESULT hrInit = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
		const bool shouldUninit = SUCCEEDED(hrInit);
		if (FAILED(hrInit) && hrInit != RPC_E_CHANGED_MODE) { return {}; }

		std::vector<uint8_t> result;
		{
			ComPtr<IWICImagingFactory> factory;
			if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))) && factory)
			{
				ComPtr<IWICBitmapDecoder> decoder;
				if (SUCCEEDED(factory->CreateDecoderFromFilename(filepath.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnLoad, &decoder)) && decoder)
				{
					result = EncodeDecoderFrameToJpeg(factory.Get(), decoder.Get(), maxDim);
				}
			}
		}

		if (shouldUninit) { CoUninitialize(); }
		return result;
	}

	std::vector<uint8_t> ResizeAndEncodeJpegFromMemory(const void* data, size_t size, uint32_t maxDim)
	{
		using Microsoft::WRL::ComPtr;
		if (!data || size == 0 || size > static_cast<size_t>(UINT_MAX)) { return {}; }

		HRESULT hrInit = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
		const bool shouldUninit = SUCCEEDED(hrInit);
		if (FAILED(hrInit) && hrInit != RPC_E_CHANGED_MODE) { return {}; }

		std::vector<uint8_t> result;
		{
			ComPtr<IWICImagingFactory> factory;
			if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))) && factory)
			{
				ComPtr<IWICStream> stream;
				if (SUCCEEDED(factory->CreateStream(&stream)) && stream &&
					SUCCEEDED(stream->InitializeFromMemory(const_cast<BYTE*>(static_cast<const BYTE*>(data)), static_cast<DWORD>(size))))
				{
					ComPtr<IWICBitmapDecoder> decoder;
					if (SUCCEEDED(factory->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnLoad, &decoder)) && decoder)
					{
						result = EncodeDecoderFrameToJpeg(factory.Get(), decoder.Get(), maxDim);
					}
				}
			}
		}

		if (shouldUninit) { CoUninitialize(); }
		return result;
	}
}

