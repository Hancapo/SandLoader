#pragma once
#include <cstdint>
#include <span>
#include <stdexcept>

namespace sandloader {
template <class T>
struct NativeArray {
    T* data = nullptr;
    std::uint16_t count = 0, capacity = 0;
    std::uint32_t padding = 0;
    std::span<const T> values(std::size_t limit) const {
        if (count > capacity || count > limit || (count && !data)) throw std::runtime_error("invalid native array");
        return {data, count};
    }
};
}  // namespace sandloader
