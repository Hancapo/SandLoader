#include "sandloader/rpf.hpp"
#include <zopfli/deflate.h>
#include <cstdlib>
#include <iostream>
#include <stdexcept>
unsigned calls = 0;
extern "C" void ZopfliDeflate(const ZopfliOptions*, int type, int final, const unsigned char*, std::size_t,
                              unsigned char*, unsigned char** output, std::size_t* size) {
    if (type != 2 || final != 1) std::abort();
    *output = calls++ ? static_cast<unsigned char*>(std::malloc(1)) : nullptr;
    *size = 0;
}
int main() {
    try {
        for (unsigned i = 0; i < 2; ++i) {
            sandloader::Bytes input(2048, 'M');
            auto encoded = sandloader::deflate_raw(input);
            if (calls != i + 1 || sandloader::inflate_raw(encoded, input.size()) != input)
                throw std::runtime_error("miniz fallback failed");
        }
        std::cout << "miniz fallback after null and empty Zopfli output passed\n";
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
