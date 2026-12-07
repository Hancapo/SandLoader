#pragma once

namespace sandloader {
namespace raw_io_detail {
inline thread_local unsigned depth = 0;
}
inline bool raw_file_io() noexcept { return raw_io_detail::depth != 0; }
// Offline discovery/build/read operations need physical input, not our live hooks.
// Keep this scope on its creating thread and out of native consumer callbacks.
class RawFileScope {
public:
    RawFileScope() noexcept { ++raw_io_detail::depth; }
    ~RawFileScope() { --raw_io_detail::depth; }
    RawFileScope(const RawFileScope&) = delete;
    RawFileScope& operator=(const RawFileScope&) = delete;
};
}  // namespace sandloader
