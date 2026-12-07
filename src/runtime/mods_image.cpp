#include "mods_image.hpp"
#include <windows.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <algorithm>
#include <fstream>
#include <stdexcept>

namespace sandloader::mods_ui {
namespace {
void check(HRESULT hr) {
    if (FAILED(hr)) throw std::runtime_error(std::format("image decoder HRESULT 0x{:08x}", static_cast<unsigned>(hr)));
}
struct ComApartment {
    HRESULT status = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    ComApartment() {
        if (status != RPC_E_CHANGED_MODE) check(status);
    }
    ~ComApartment() {
        if (SUCCEEDED(status)) CoUninitialize();
    }
};
}  // namespace
Preview read_preview(const fs::path& path) {
    if (!fs::is_regular_file(path)) throw std::runtime_error("preview is not a regular file");
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    auto size = file.tellg();
    if (size <= 0 || size > 16 * 1024 * 1024) throw std::runtime_error("preview must be between 1 byte and 16 MiB");
    Bytes bytes(static_cast<std::size_t>(size));
    file.seekg(0);
    if (!file.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size())))
        throw std::runtime_error("could not read preview");
    ComApartment apartment;
    using Microsoft::WRL::ComPtr;
    ComPtr<IWICImagingFactory> factory;
    check(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory)));
    ComPtr<IWICStream> stream;
    check(factory->CreateStream(&stream));
    // The encoded buffer outlives every WIC object using this stream.
    check(stream->InitializeFromMemory(bytes.data(), static_cast<DWORD>(bytes.size())));
    ComPtr<IWICBitmapDecoder> decoder;
    check(factory->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand, &decoder));
    ComPtr<IWICBitmapFrameDecode> frame;
    check(decoder->GetFrame(0, &frame));
    unsigned width{}, height{};
    check(frame->GetSize(&width, &height));
    if (!width || !height || width > 8192 || height > 8192 ||
        static_cast<std::uint64_t>(width) * height > 32 * 1024 * 1024)
        throw std::runtime_error("preview dimensions exceed limits");
    auto scale = std::min({1.0, 512.0 / width, 256.0 / height});
    Preview result{
        std::max(1u, static_cast<unsigned>(width * scale)), std::max(1u, static_cast<unsigned>(height * scale)), {}};
    ComPtr<IWICBitmapSource> source = frame;
    if (result.width != width || result.height != height) {
        ComPtr<IWICBitmapScaler> scaler;
        check(factory->CreateBitmapScaler(&scaler));
        check(scaler->Initialize(frame.Get(), result.width, result.height, WICBitmapInterpolationModeFant));
        source = scaler;
    }
    ComPtr<IWICFormatConverter> converter;
    check(factory->CreateFormatConverter(&converter));
    check(converter->Initialize(source.Get(), GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr, 0,
                                WICBitmapPaletteTypeCustom));
    result.rgba.resize(static_cast<std::size_t>(result.width) * result.height * 4);
    check(converter->CopyPixels(nullptr, result.width * 4, static_cast<UINT>(result.rgba.size()), result.rgba.data()));
    return result;
}
}  // namespace sandloader::mods_ui
