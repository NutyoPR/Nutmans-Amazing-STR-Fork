#include <TiltedOnlinePCH.h>

#include <Systems/ImageTexture.h>

#include <wincodec.h>

using Microsoft::WRL::ComPtr;

namespace
{
// Larger than any icon: a wrong file shouldn't take all the memory.
constexpr UINT kMaxSize = 1024;

struct Image
{
    UINT Width{};
    UINT Height{};
    std::vector<uint8_t> Pixels{};
};

HRESULT DecodeImage(const std::filesystem::path& acPath, Image& aImage)
{
    ComPtr<IWICImagingFactory> pFactory;
    HRESULT result = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&pFactory));
    if (FAILED(result))
        return result;

    ComPtr<IWICBitmapDecoder> pDecoder;
    result = pFactory->CreateDecoderFromFilename(acPath.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &pDecoder);
    if (FAILED(result))
        return result;

    ComPtr<IWICBitmapFrameDecode> pFrame;
    result = pDecoder->GetFrame(0, &pFrame);
    if (FAILED(result))
        return result;

    ComPtr<IWICFormatConverter> pConverter;
    result = pFactory->CreateFormatConverter(&pConverter);
    if (FAILED(result))
        return result;

    result = pConverter->Initialize(pFrame.Get(), GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom);
    if (FAILED(result))
        return result;

    result = pConverter->GetSize(&aImage.Width, &aImage.Height);
    if (FAILED(result))
        return result;
    if (aImage.Width == 0 || aImage.Height == 0 || aImage.Width > kMaxSize || aImage.Height > kMaxSize)
        return E_INVALIDARG;

    const UINT cStride = aImage.Width * 4;
    aImage.Pixels.resize(static_cast<size_t>(cStride) * aImage.Height);
    return pConverter->CopyPixels(nullptr, cStride, static_cast<UINT>(aImage.Pixels.size()), aImage.Pixels.data());
}

HRESULT CreateTexture(ID3D11Device* apDevice, const Image& acImage, ComPtr<ID3D11ShaderResourceView>& aView)
{
    // Icons are drawn at about half their size or less: without mipmaps they'd look ragged.
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = acImage.Width;
    desc.Height = acImage.Height;
    desc.MipLevels = 0;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    desc.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;

    ComPtr<ID3D11Texture2D> pTexture;
    HRESULT result = apDevice->CreateTexture2D(&desc, nullptr, &pTexture);
    if (FAILED(result))
        return result;

    result = apDevice->CreateShaderResourceView(pTexture.Get(), nullptr, &aView);
    if (FAILED(result))
        return result;

    ComPtr<ID3D11DeviceContext> pContext;
    apDevice->GetImmediateContext(&pContext);
    pContext->UpdateSubresource(pTexture.Get(), 0, nullptr, acImage.Pixels.data(), acImage.Width * 4, 0);
    pContext->GenerateMips(aView.Get());
    return S_OK;
}
} // namespace

ComPtr<ID3D11ShaderResourceView> LoadImageTexture(ID3D11Device* apDevice, const std::filesystem::path& acPath) noexcept
{
    std::error_code error;
    if (!apDevice || !std::filesystem::is_regular_file(acPath, error))
        return nullptr;

    // Fails if this thread already uses COM in another mode, which works as well.
    const HRESULT cInitialized = CoInitializeEx(nullptr, COINIT_MULTITHREADED);

    Image image;
    ComPtr<ID3D11ShaderResourceView> pView;
    HRESULT result = DecodeImage(acPath, image);
    if (SUCCEEDED(result))
        result = CreateTexture(apDevice, image, pView);

    if (SUCCEEDED(cInitialized))
        CoUninitialize();

    if (FAILED(result))
    {
        spdlog::warn("Couldn't load the image {} ({:X})", acPath.string(), static_cast<uint32_t>(result));
        return nullptr;
    }

    return pView;
}
