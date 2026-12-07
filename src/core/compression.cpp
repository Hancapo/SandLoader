#include "sandloader/rpf.hpp"
#include <zopfli/deflate.h>
#include <miniz.h>
#include <cstdlib>
#include <memory>
#include <stdexcept>

namespace sandloader {
std::string_view deflate_identity() {
    // Keep in step with deflate_raw below: any change here invalidates persistent cache entries.
    return "zopfli-1.0.3 iterations=15 btype=2 final=1; fallback miniz-2.2.0 level=10 window=-15 raw";
}
Bytes deflate_raw(std::span<const std::uint8_t> input) {
    if (input.size() > UINT32_MAX) throw std::runtime_error("deflate input too large");
    ZopfliOptions options;
    ZopfliInitOptions(&options);
    options.numiterations = 15;
    unsigned char bits = 0, *data = nullptr;
    const unsigned char empty = 0;
    auto source = input.empty() ? &empty : input.data();
    std::size_t length = 0;
    ZopfliDeflate(&options, 2, 1, source, input.size(), &bits, &data, &length);
    std::unique_ptr<void, decltype(&std::free)> allocation(data, &std::free);
    if (!data || !length) {
        allocation.reset();
        auto flags = tdefl_create_comp_flags_from_zip_params(10, -15, 0) & ~TDEFL_WRITE_ZLIB_HEADER;
        allocation.reset(tdefl_compress_mem_to_heap(source, input.size(), &length, flags));
        data = static_cast<unsigned char*>(allocation.get());
        if (!data || !length) throw std::runtime_error("deflate failed");
    }
    return {data, data + length};
}
}  // namespace sandloader
