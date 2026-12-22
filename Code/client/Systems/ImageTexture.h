#pragma once

#include <filesystem>

#include <d3d11.h>
#include <wrl/client.h>

/**
 * @brief Loads an image file (PNG and what else Windows decodes) into a texture ImGui can draw, with mipmaps.
 *
 * Render thread only. Null if the file is missing or can't be read; the latter is logged.
 */
[[nodiscard]] Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> LoadImageTexture(ID3D11Device* apDevice, const std::filesystem::path& acPath) noexcept;
