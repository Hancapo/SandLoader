#pragma once
#include "native_streaming.hpp"
#include "sandloader/map_data.hpp"
#include <optional>

namespace sandloader {
// fwMapDataStore 0x143ED9110 (IMAP/YMAP definitions) on the game thread at the render-done safe
// point. Local indices are store slots; streaming index = first() + local.
class NativeMapData {
    std::uint8_t* image_;
    std::uint8_t* store_;
    NativeStreaming streaming_;

public:
    // Every function-byte guard and the store vtable; empty when live maps may be armed.
    static std::string unsupported(std::uint8_t* verified_image);
    explicit NativeMapData(std::uint8_t* verified_image);
    unsigned first() const;
    std::optional<unsigned> local(std::uint32_t streaming_index) const;
    map_data::Definition definition(unsigned local) const;
    // Children (defs whose parent is this def), recursively; any archive.
    std::vector<unsigned> descendants(unsigned local) const;
    unsigned depth(unsigned local) const;
    // Manifest type dependencies of a def (ApplyDependencies 0xC2E170: count in def+36 bits 16-31, one MapTypes
    // slot in def+24 or a pointer to up to six) and every def that depends on a MapTypes slot.
    std::vector<unsigned> dependants(unsigned type_slot) const;
    StreamingState state(unsigned local) const;
    // Box streamer bits (store+248): 4 = ignored (SetStreamable false), 1 = selected last update.
    bool ignored(unsigned local) const;
    bool selected(unsigned local) const;
    void set_ignored(unsigned local, bool) const;
    // SafeRemove 0x934650: drops the loader reference and removes the contents. Callers check
    // status 1, one reference and no request flags or dependants first.
    void remove(unsigned local) const;
    // Global game states during which map content is owned by a transition, island switch,
    // deferred IPL update or pending world flush; empty when a live map switch may start.
    std::string busy() const;
};
// One static bounds slot (16 bytes: +0 phBound*, +8 name hash, +12 u16 refs, +14 u16 flags).
struct BoundsSlot {
    std::uint16_t flags = 0;               // 0x2000 interior collision copy, 0x4000 MLO source (copies depend on it)
    std::optional<map_data::Box> extents;  // store+216 streaming box; nullopt while still inverted (never initialised)
    unsigned detail = 0;                   // box flags bits 6+ (box class)
};
inline constexpr std::uint16_t bounds_copy = 0x2000, bounds_source = 0x4000;
// StaticBounds store 0x143ED8D80 ("StaticBounds", file type 6 = .ybn, resource version 43)
// on the game thread at the render-done safe point. Local indices are store slots; streaming
// index = first() + local. Only reads, the box-flag ignore bit the game's own SetGroupEnabled 0x931E90 writes and
// NativeStreaming::drain (RemoveObject 0xCE4CD0 -> Remove 0x93A810) are used; physics is never touched directly.
class NativeBounds {
    std::uint8_t* image_;
    std::uint8_t* store_;
    NativeStreaming streaming_;

public:
    // Function-byte guards, store/physics-interface wiring and the deferred physics delete byte; empty when live
    // collision switching may be armed. Also requires NativeMapData::unsupported() to be empty.
    static std::string unsupported(std::uint8_t* verified_image);
    explicit NativeBounds(std::uint8_t* verified_image);
    unsigned first() const;
    std::optional<unsigned> local(std::uint32_t streaming_index) const;
    BoundsSlot slot(unsigned local) const;
    // Copy slots (0x2000) of an MLO source slot (0x4000), from the copy -> source map store+512 (GetDependencies 0x93B650).
    std::vector<unsigned> copies(unsigned source) const;
    StreamingState state(unsigned local) const;
    // Box flags store+232: bit2 ignored (the box streamer 0x92CE10/0x92D280 then drops its required flag 1 and
    // HasLoadedAround 0x92D520 treats the slot as loaded), bit0 selected last update.
    bool ignored(unsigned local) const;
    bool selected(unsigned local) const;
    void set_ignored(unsigned local, bool) const;
    // One nonblocking NativeStreaming::drain pass over these slots (refs 0, no foreign flags or dependants).
    bool drain(std::span<const unsigned> locals) const;
};
}  // namespace sandloader
