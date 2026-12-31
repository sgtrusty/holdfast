// holdfast - host-side user configuration (~/.config/holdfast/config)
//
// This is a host preference file, never mounted into a sandbox (~/.config/holdfast is denied to every profile). It can
// only narrow/select which GPUs an already opt-in `[gpu] mode = amdgpu` profile uses and set the host-wide default
// memlock limit; it can never enable GPU access for a profile that did not ask for it, and it is not shared with any
// profile or instance state directory.
#pragma once
#include "util/sys.hpp"

namespace hf {

struct HostConfig {
    Strings gpu_preferred;                 // GPU ids (PCI BDF / renderD name), indices, or the single word "all"; empty = default
    unsigned long long memlock_bytes = 0;  // [limits] memlock default cap; 0 = no host default configured
};

fs::path host_config_path(const fs::path& home);   // ~/.config/holdfast/config
// Missing file = defaults. A malformed file is an error (fail closed), never silently ignored.
HostConfig load_host_config(const fs::path& home);
// 0600, written via a temp file + rename in the user's own config dir.
void save_host_config(const User& user, const HostConfig& config);

}  // namespace hf
