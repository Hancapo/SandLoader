#pragma once
#include "native_array.hpp"
#include <array>
#include <cstring>
#include <string>

namespace sandloader {
using CloudHatBytes = std::array<std::uint8_t, 464>;
using CloudLayerBytes = std::array<std::uint8_t, 144>;
inline std::string cloud_hat_name(const CloudHatBytes& hat) {
    auto begin = reinterpret_cast<const char*>(hat.data() + 64);
    auto end = static_cast<const char*>(std::memchr(begin, 0, 64));
    if (!end || begin == end) throw std::runtime_error("invalid native cloud hat name");
    return {begin, end};
}
inline NativeArray<CloudHatBytes>& cloud_hat_array(void* manager) {
    if (!manager) throw std::runtime_error("native cloud hat manager is missing");
    return *reinterpret_cast<NativeArray<CloudHatBytes>*>(static_cast<std::uint8_t*>(manager) + 40);
}
inline NativeArray<CloudLayerBytes>& cloud_layer_array(CloudHatBytes& hat) {
    return *reinterpret_cast<NativeArray<CloudLayerBytes>*>(hat.data() + 128);
}
inline std::span<const CloudHatBytes> cloud_hats(const void* manager) {
    auto hats = cloud_hat_array(const_cast<void*>(manager)).values(512);
    if (hats.empty()) throw std::runtime_error("native cloud hat catalog is empty");
    return hats;
}
inline std::span<const CloudLayerBytes> cloud_layers(const CloudHatBytes& hat) {
    return cloud_layer_array(const_cast<CloudHatBytes&>(hat)).values(256);
}
inline bool cloud_hats_idle(const void* manager) {
    for (const auto& hat : cloud_hats(manager)) {
        if (hat[153] || hat[154] || hat[155] || hat[160]) return false;
        for (const auto& layer : cloud_layers(hat))
            if (layer[56] || layer[57] || layer[58] || layer[77] || layer[120] || layer[121] ||
                *reinterpret_cast<const std::int32_t*>(layer.data() + 60) != -1)
                return false;
    }
    return true;
}
}  // namespace sandloader
