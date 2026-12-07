#pragma once
#include "loader.hpp"
#include <array>

// Live map switching: what a YMAP (RSC7 version 2 META resource) declares about itself and
// whether replacing an already-initialised map data definition with it is "simple" enough to
// switch while the game runs (docs/live-maps.md). The same META reader also
// reads YTYPs and _manifest.ymf for live interior switching (docs/live-interiors.md).
namespace sandloader::map_data {
// Case-sensitive joaat, as used by the game's parser tables and META member names.
std::uint32_t joaat(std::string_view);
// Asset names (file stems, manifest entries) are hashed lowercase by the game.
std::uint32_t name_hash(std::string_view);
inline constexpr std::uint32_t cmapdata = 0xd3593fa6, centitydef = 0xce501483, cmloinstancedef = 0x09cc28be;
struct Box {
    std::array<float, 3> min{}, max{};
    // Inclusive with a small tolerance for float round trips through editors.
    bool contains(const Box&) const;
    bool same(const Box&) const;
};
// One CMloInstanceDef: the placement the game freezes into the interior proxy at def init
// (InitFromInstanceDef 0xC6F300: archetype +212, position +96, rotation +80, exit portals +28,
// group +43); default entity sets are appended to the proxy whenever the instance is created.
struct MloInstance {
    std::uint32_t archetype = 0, exit_portals = 0, group = 0;
    std::array<float, 3> position{};
    std::array<float, 4> rotation{};
    std::vector<std::uint32_t> default_sets;
};
struct Header {
    std::uint32_t name = 0, parent = 0, flags = 0, content_flags = 0;
    Box streaming, entities;
    std::size_t entities_count = 0, mlo_instances = 0;
    std::vector<MloInstance> mlos;
    // Non-empty members the live switch does not handle (META member name, element count).
    std::vector<std::pair<std::string, std::size_t>> unsupported;
};
// Throws for anything but a self-describing RSC7 v2 META resource whose root block is CMapData.
Header read(std::span<const std::uint8_t> resource);
// The same resource with CMapData.flags bit 0 set ("off by default", script-managed IPL): the game
// then ignores the map until REQUEST_IPL. Deterministic (zlib level 9), so identical input always
// gives identical bytes; only the flags field differs from the input.
Bytes script_managed(std::span<const std::uint8_t> resource);
// Content flags a live-switched map may carry: HD (1), LOD (2), SLOD (0x10), physics (0x40).
inline constexpr std::uint32_t live_content_flags = 0x1 | 0x2 | 0x10 | 0x40;
// The map data definition the game initialised from the original file (native def + store arrays).
struct Definition {
    std::uint32_t flags = 0;          // def+32: 0x100 script, 0x200 interior list, 0x800 initialised, 0x4000 flags&2
    std::uint16_t content_flags = 0;  // def+36
    std::uint32_t parent = 0;         // parent def name hash, 0 without parent
    Box streaming, entities;          // store+464 / store+232
    bool swapped = false;             // listed in the store's IPL swap table
};
// Reasons are short phrases completing "Restart required: <file>: ..."; empty means supported.
// interior: the map places exactly one existing interior whose instance is checked separately
// (instance_refusal); content flag 0x8 and the manifest map-group flag 0x200 are then accepted.
std::string file_refusal(const Header&, bool interior = false);
std::string definition_refusal(const Definition&, bool interior = false);
// The game keeps parent, flags, content flags and extents from the first initialisation, so a
// live replacement must declare the same parent/flags and stay inside the existing extents.
// previous: the currently mounted file; an interior map switches only with the same instance.
std::string switch_refusal(const Definition&, const Header&, const Header* previous = nullptr);
// Interior proxies are created once (def init) and keep archetype, placement, exit portals,
// group and the map's entity extents; a replacement must leave all of them unchanged.
std::string instance_refusal(const MloInstance& current, const MloInstance& next);

// YTYP (CMapTypes): archetype names; MLO archetypes with their exit portals (portals touching
// room 0, the exterior) and entity set names.
struct Archetype {
    std::uint32_t name = 0;
    bool mlo = false;
    std::size_t exit_portals = 0;
    std::vector<std::uint32_t> entity_sets;
};
struct Types {
    std::uint32_t name = 0;
    std::vector<Archetype> archetypes;
};
Types read_types(std::span<const std::uint8_t> resource);
// A streamed YTYP replacement keeps every archetype the loaded maps instantiate: same names and,
// for interiors, the same exit portal count (frozen in the proxy).
std::string types_refusal(const Types& current, const Types& next);

// _manifest.ymf (CPackFileMetaData): the dependency and group data the game appends at mount.
struct Manifest {
    struct Group {
        std::uint32_t name = 0;
        std::vector<std::uint32_t> bounds;
    };
    std::vector<Group> map_groups;  // mapDataGroups: IPL group name, collision files
    std::vector<Group> interiors;   // Interiors: MLO archetype name, extra collision files
    std::vector<std::pair<std::uint32_t, std::vector<std::uint32_t>>> map_types;     // imap -> ityp
    std::vector<std::pair<std::uint32_t, std::vector<std::uint32_t>>> type_parents;  // ityp -> ityp
    std::size_t hd_bindings = 0;                                                     // HDTxdBindingArray entries
};
// RSC7 META, or PSO ("PSIN" ... "PMAP" ... "PSCH" sections, big-endian) as some packs ship it.
Manifest read_manifest(std::span<const std::uint8_t> resource);

// .ybn (RSC7 phBound resource): what the static bounds store derives when it
// loads one. Legacy and Enhanced share this layout (FiveFury: only the bound vtable words differ), so a Legacy file and
// its conversion read the same.
enum class BoundEdition { unknown, legacy, enhanced };
struct Bounds {
    std::uint32_t version = 0;                     // RSC7 version; LoadResourceFile 0x9515E0 accepts only 43
    std::uint8_t type = 0;                         // root type byte +0x10 (10 = composite)
    BoundEdition edition = BoundEdition::unknown;  // from the root's file vtable word (+0)
    std::size_t children = 0;                      // composite: non-null children among the first (s16 +0xA2) slots
    // SetResource 0x93A450: a composite's slot extents are the union of its children's own boxes (+0x20/+0x30,
    // untransformed); any other root contributes its own box.
    Box box;
    // Box class CreatePhysicsInsts 0x93B0E0 returns from the children's type flags (+0x90, low word): 0 when one is
    // neither 0 nor 2, else 1 when one is 2 (high detail), else 2 when one is untyped, else 0.
    unsigned detail = 0;
    bool composite() const { return type == 10; }
};
inline constexpr std::uint32_t bounds_version = 43;
// Throws for anything but an RSC7 resource whose root bound and children resolve inside its system pages.
Bounds read_bounds(std::span<const std::uint8_t> resource);
// Reasons complete "Restart required: <file>: ..."; empty means the replacement can switch live. The game keeps each
// slot's streaming box (store +216) and box class from startup: current is the file being replaced (its class must be
// kept), extents the slot's box (nullopt while never initialised, which the next load then grows).
std::string bounds_refusal(const Bounds& next, const Bounds* current, const std::optional<Box>& extents);
}  // namespace sandloader::map_data
