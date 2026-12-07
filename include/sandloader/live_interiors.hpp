#pragma once
#include "loader.hpp"

// Live switching of NEW MLO interiors (docs/live-interiors.md): a package
// that is one unpacked new DLC pack holding only self-contained map content is mounted at every start,
// enabled or not; its YMAPs are served script-managed ("off by default") and the game's IPL functions show
// or hide them. Everything here inspects files only; the game side is src/native_interiors.cpp.
namespace sandloader::live_interiors {
// Every package with an MLO-placing YMAP inside an unpacked DLC pack; refusal is empty when it may switch
// live. Packages without interiors are absent (they keep the ordinary rules). Reads only the package's
// small files (XML, YMAP/YTYP/_manifest.ymf headers); runs during discovery, before Enabled is applied.
std::vector<LiveInteriorPackage> classify(const Discovery&);
// classify(), then ModPackage::live_interior for every qualifying package.
void apply(Discovery&);
const LiveInteriorPackage* find(const Discovery&, std::string_view mod_id);
// Interior proxies the qualifying packages add; SandLoader reserves them in gameconfig.xml.
std::size_t reserved_proxies(const Discovery&);
}  // namespace sandloader::live_interiors
