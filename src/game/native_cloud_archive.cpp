#include "native_cloud_archive.hpp"
#include "native_archive.hpp"
#include "native_map_types.hpp"
#include "native_streaming.hpp"
#include <algorithm>
#include <functional>
#include <stdexcept>

namespace sandloader {
namespace {
bool archive_header_idle(const StreamingState& state, unsigned archive) {
    if (state.handle != (0x80000000u | archive)) throw std::runtime_error("cloud archive streaming identity changed");
    return (state.flags & 3) <= 1 && !(state.flags & 0xfbfffc);
}
struct CloudArchiveSwitch {
    std::function<bool()> drain;
    std::function<void(bool)> archive, request;
    std::function<bool()> loaded;
    std::function<void(bool)> models;
    std::function<bool()> cancel;
    std::function<void()> restore;
    unsigned phase = 0;
    bool touched = false, failed = false, reverting = false, models_started = false;
    bool retire() {
        if (failed || reverting) throw std::runtime_error("cloud archive change requires rollback");
        if (phase) return true;
        touched = true;
        try {
            return drain();
        } catch (...) {
            failed = true;
            throw;
        }
    }
    bool apply() {
        if (failed || reverting) throw std::runtime_error("cloud archive change requires rollback");
        try {
            if (!phase) {
                if (!retire()) return false;
                archive(true);
                request(true);
                phase = 1;
            }
            if (phase == 1) {
                if (!loaded()) return false;
                models_started = true;
                models(true);
                phase = 2;
            }
            return true;
        } catch (...) {
            failed = true;
            throw;
        }
    }
    bool rollback() {
        reverting = true;
        if (phase == 4) return true;
        if (!touched) {
            phase = 4;
            return true;
        }
        if (phase != 3) {
            if (!cancel()) return false;
            if (models_started) {
                models(false);
                models_started = false;
            }
            if (!drain()) return false;
            archive(false);
            request(false);
            phase = 3;
        }
        if (!loaded()) return false;
        try {
            restore();
        } catch (...) {
            phase = 0;
            throw;
        }
        phase = 4;
        return true;
    }
};
}  // namespace
struct NativeCloudArchiveChange::Impl {
    std::uint8_t* image;
    NativeStreaming streaming;
    std::uint16_t owner = 0, archive_id = 0;
    unsigned archive_index = 0;
    MapTypeBinding binding{};
    std::vector<std::uint32_t> members;
    std::unique_ptr<NativeArchiveChange> archive;
    std::unique_ptr<NativeMapTypeCapture> capture;
    std::unique_ptr<NativeArchetypeChange> models;
    CloudArchiveSwitch change;
    StreamingState inspect() const {
        auto current = streaming.map_type(owner);
        if (current.entry != binding.entry || current.name != binding.name ||
            current.streaming_index != binding.streaming_index)
            throw std::runtime_error("cloud type identity changed during archive replacement");
        return streaming.inspect(binding.streaming_index);
    }
    bool drain() {
        auto state = inspect();
        if (!state.unloaded()) {
            // Only the permanent loader's retention flag belongs to this transaction.
            if ((state.flags & 3) != 1 || state.references != 1 || (state.flags & 0xfafffc)) return false;
            reinterpret_cast<void (*)(void*, unsigned, unsigned)>(image + 0xcebba0)(image + 0x42f9e48,
                                                                                    binding.streaming_index, 1);
            if (!streaming.release_map_type(owner)) return false;
        }
        auto current = streaming.archive_entries(archive_id);
        current.insert(current.end(), members.begin(), members.end());
        std::sort(current.begin(), current.end());
        current.erase(std::unique(current.begin(), current.end()), current.end());
        if (!streaming.drain(current)) return false;
        // A rejected child request may leave its parent header IO pending.
        return archive_header_idle(streaming.inspect(archive_index), archive_id);
    }
    Impl(std::uint8_t* base, std::string_view name, const fs::path& before, const fs::path& after, const Crypto& crypto)
        : image(base), streaming(base) {
        if (!normalize_hook_path(name).ends_with(".ytyp"))
            throw std::runtime_error("cloud archive needs a YTYP filename");
        auto file = streaming.file(name);
        auto first = *reinterpret_cast<unsigned*>(image + 0x3ed6628);
        if (!file.supported || file.index == UINT32_MAX || file.index < first || file.index - first > 0xfff)
            throw std::runtime_error("cloud YTYP is not registered in the map type module");
        owner = static_cast<std::uint16_t>(file.index - first);
        binding = streaming.map_type(owner);
        auto state = inspect();
        if (!(binding.flags & 4) || *reinterpret_cast<std::uint16_t*>(binding.entry + 18) || !state.handle ||
            (state.handle & 0xc0000000) || (state.flags & 3) != 1 || !state.resident || state.references < 1)
            throw std::runtime_error("cloud archive requires a resident permanent YTYP without parents");
        archive_id = static_cast<std::uint16_t>(state.handle >> 16);
        members = streaming.archive_entries(archive_id);
        if (std::find(members.begin(), members.end(), binding.streaming_index) == members.end())
            throw std::runtime_error("cloud YTYP does not belong to the selected archive");
        archive = std::make_unique<NativeArchiveChange>(image, archive_id, before, after, crypto);
        archive_index = *reinterpret_cast<unsigned*>(image + 0x42f9c28) + archive_id;
        archive_header_idle(streaming.inspect(archive_index), archive_id);
        change = {[this] { return drain(); },
                  [this](bool next) {
                      if (next)
                          archive->commit();
                      else
                          archive->rollback();
                  },
                  [this](bool) {
                      capture = std::make_unique<NativeMapTypeCapture>(image, owner);
                      capture->request();
                  },
                  [this] {
                      auto state = inspect();
                      return capture && capture->finished() && (state.flags & 3) == 1 && state.resident &&
                             state.references >= 1;
                  },
                  [this](bool next) {
                      if (next) {
                          models = capture->stage();
                          models->commit();
                      } else if (models) {
                          models->rollback();
                          models.reset();
                      }
                  },
                  [this] {
                      if (capture && !capture->cancel()) return false;
                      capture.reset();
                      return true;
                  },
                  [this] {
                      capture->finish_restoration();
                      capture.reset();
                  }};
    }
};
NativeCloudArchiveChange::NativeCloudArchiveChange(std::uint8_t* image, std::string_view name,
                                                   const std::filesystem::path& before,
                                                   const std::filesystem::path& after, const Crypto& crypto)
    : impl_(std::make_unique<Impl>(image, name, before, after, crypto)) {}
NativeCloudArchiveChange::~NativeCloudArchiveChange() = default;
bool NativeCloudArchiveChange::retire() { return impl_->change.retire(); }
bool NativeCloudArchiveChange::apply() { return impl_->change.apply(); }
bool NativeCloudArchiveChange::rollback() { return impl_->change.rollback(); }
}  // namespace sandloader
