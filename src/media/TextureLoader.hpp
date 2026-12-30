#pragma once

#include <cstdint>
#include <filesystem>
#include <vector>

struct ID3D11Device;
struct ID3D11DeviceContext;
struct ID3D11ShaderResourceView;

namespace TextureLoader
{
	ID3D11ShaderResourceView* CreateSrvFromFile(
		ID3D11Device* device,
		ID3D11DeviceContext* context,
		const std::filesystem::path& filepath);

	ID3D11ShaderResourceView* CreateSrvFromMemory(
		ID3D11Device* device,
		ID3D11DeviceContext* context,
		const void* data,
		size_t size);

	std::vector<uint8_t> ResizeAndEncodeJpeg(const std::filesystem::path& filepath, uint32_t maxDim = 512);
	std::vector<uint8_t> ResizeAndEncodeJpegFromMemory(const void* data, size_t size, uint32_t maxDim = 512);
}

