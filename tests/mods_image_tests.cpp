#include "runtime/mods_image.hpp"
#include <windows.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <fstream>
#include <iostream>
#include <stdexcept>

#define CHECK(x)                                                                                                       \
    do {                                                                                                               \
        if (!(x)) throw std::runtime_error(#x);                                                                        \
    } while (false)
using namespace sandloader;
namespace {
void write_png(const fs::path& path) {
    using Microsoft::WRL::ComPtr;
    ComPtr<IWICImagingFactory> factory;
    CHECK(SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))));
    ComPtr<IWICStream> stream;
    CHECK(SUCCEEDED(factory->CreateStream(&stream)));
    CHECK(SUCCEEDED(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE)));
    ComPtr<IWICBitmapEncoder> encoder;
    CHECK(SUCCEEDED(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder)));
    CHECK(SUCCEEDED(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache)));
    ComPtr<IWICBitmapFrameEncode> frame;
    CHECK(SUCCEEDED(encoder->CreateNewFrame(&frame, nullptr)));
    CHECK(SUCCEEDED(frame->Initialize(nullptr)) && SUCCEEDED(frame->SetSize(2, 1)));
    auto format = GUID_WICPixelFormat32bppBGRA;
    CHECK(SUCCEEDED(frame->SetPixelFormat(&format)) && format == GUID_WICPixelFormat32bppBGRA);
    BYTE pixels[]{0, 0, 255, 128, 255, 0, 0, 64};
    CHECK(SUCCEEDED(frame->WritePixels(1, 8, 8, pixels)));
    CHECK(SUCCEEDED(frame->Commit()) && SUCCEEDED(encoder->Commit()));
}
void write_bmp(const fs::path& path, unsigned width, unsigned height) {
    BITMAPFILEHEADER file{0x4d42, 54 + width * height * 4, 0, 0, 54};
    BITMAPINFOHEADER info{40, static_cast<LONG>(width), -static_cast<LONG>(height), 1, 32, BI_RGB};
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(&file), sizeof(file));
    out.write(reinterpret_cast<const char*>(&info), sizeof(info));
    for (unsigned i = 0; i < width * height; ++i) {
        const unsigned pixel = i == 0 ? 0x00ff0000 : 0x000000ff;
        out.write(reinterpret_cast<const char*>(&pixel), 4);
    }
}
void rejects(const fs::path& path) {
    bool rejected = false;
    try {
        mods_ui::read_preview(path);
    } catch (const std::exception&) { rejected = true; }
    CHECK(rejected);
}
}  // namespace
int main() {
    auto dir = fs::temp_directory_path() / std::format("sandloader-image-test-{}", GetCurrentProcessId());
    try {
        fs::create_directory(dir);
        auto file = dir / L"préview.bmp";
        write_bmp(file, 2, 1);
        auto result = mods_ui::read_preview(file);
        CHECK(result.width == 2 && result.height == 1 && result.rgba.size() == 8);
        CHECK(result.rgba == Bytes({255, 0, 0, 255, 0, 0, 255, 255}));
        CHECK(SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED)));
        write_png(dir / "alpha.png");
        auto alpha = mods_ui::read_preview(dir / "alpha.png");
        CoUninitialize();
        CHECK(alpha.width == 2 && alpha.height == 1 && alpha.rgba == Bytes({255, 0, 0, 128, 0, 0, 255, 64}));
        write_bmp(file, 1024, 1024);
        result = mods_ui::read_preview(file);
        CHECK(result.width == 256 && result.height == 256 && result.rgba.size() == 256 * 256 * 4);
        write_bmp(file, 1024, 128);
        result = mods_ui::read_preview(file);
        CHECK(result.width == 512 && result.height == 64);
        rejects(dir / "missing.png");
        rejects(dir);
        {
            std::ofstream out(file, std::ios::binary | std::ios::trunc);
            out << "not an image";
        }
        rejects(file);
        {
            std::ofstream out(file, std::ios::binary | std::ios::trunc);
            out.seekp(16 * 1024 * 1024);
            out.put(0);
        }
        rejects(file);
        fs::remove_all(dir);
        std::cout << "preview decoding, scaling and rejection passed\n";
        return 0;
    } catch (const std::exception& e) {
        fs::remove_all(dir);
        std::cerr << e.what() << '\n';
        return 1;
    }
}
