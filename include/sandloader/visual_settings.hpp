#pragma once
#include "loader.hpp"

namespace sandloader {
// Atomically saves [Mod:<folder>] Enabled (staged copy, verified, then replaced); also drops the obsolete key.
void persist_mod_enabled(const fs::path& ini, const ModPackage& package);
}  // namespace sandloader
