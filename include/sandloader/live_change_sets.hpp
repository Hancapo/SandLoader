#pragma once
#include "loader.hpp"

// Live on/off of DLC map packs made of story-mode map change sets (docs/live-dlc-maps.md):
// a package that is one unpacked new DLC pack whose content.xml
// registers disabled RPF_FILE map archives and whose setup2.xml GROUP_MAP_SP change sets only enable them (the_goat).
// Such a pack is mounted at every start, enabled or not; the game's per-pack change-set functions apply or revert
// it. Everything here inspects files only; the game side is src/native_change_sets.cpp.
namespace sandloader::live_change_sets {
inline constexpr std::uint32_t group_map_sp = 0x578f99e2, group_map = 0xbcc89179, group_startup = 0x5bf6578f;
// Every package with map change sets in an unpacked DLC pack; refusal is empty when it may switch live. Packages
// without map change sets and qualifying live-interior packages are absent (they keep their own rules). Reads only
// the pack's small files (XML, YMAP/YTYP/_manifest.ymf headers); runs during discovery, before Enabled is applied.
std::vector<LiveChangeSetPackage> classify(const Discovery&);
// classify(), then ModPackage::live_change_set for every qualifying package.
void apply(Discovery&);
const LiveChangeSetPackage* find(const Discovery&, std::string_view mod_id);
// Interior proxies the qualifying packages may create on their first switch on; SandLoader reserves them.
std::size_t reserved_proxies(const Discovery&);
}  // namespace sandloader::live_change_sets
