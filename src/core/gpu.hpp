// holdfast - opt-in host GPU device nodes (AMD KFD + DRM render nodes), ranking and selection
#pragma once
#include <vector>

#include "util/sys.hpp"

namespace hf {

// One AMD GPU as seen by holdfast: its DRM render node plus host-side identity/capability hints from sysfs.
struct GpuInfo {
    fs::path node;                  // /dev/dri/renderD128
    std::string render;             // renderD128
    std::string id;                 // stable PCI BDF (e.g. 0000:03:00.0) if known, else the render name
    unsigned long long vram_bytes = 0;   // mem_info_vram_total if sysfs exposes it, else 0
};

// The AMD compute device nodes under `dev`: /dev/kfd (KFD char major from /proc/devices) and
// /dev/dri/renderD* (DRM char major 226, amdgpu driver). Symlinks and regular files are ignored. /dev/dri/card* is never included.
// This is the discovery list used by doctor and tests; selection normally uses discover_amd_gpus().
std::vector<fs::path> find_amd_gpu_devices(const fs::path& dev = "/dev", const fs::path& sys = "/sys");

// Whether the kernel's amdgpu driver is behind this render node (from sysfs; false when unknown). Both lists use it.
bool amdgpu_drives(const std::string& render, const fs::path& sys = "/sys");

// The KFD node (/dev/kfd), or empty when absent/not a KFD char device.
fs::path find_amd_kfd(const fs::path& dev = "/dev");

// The KFD driver's sysfs topology directory (the only sysfs subtree a ROCm sandbox needs), canonicalized, or empty
// when the amdkfd driver is not loaded. libhsakmt enumerates GPUs by reading nodes/*/properties here.
fs::path kfd_topology_sysfs(const fs::path& sys = "/sys");

// The PCI device sysfs directory backing a /dev/dri/renderD<N> node (canonical), or empty when absent. Modern libdrm
// stats/lstats /sys/dev/char/226:<N>/device/drm to recognise a DRM char device and reads uevent/vendor/device from it.
fs::path drm_pci_sysfs(const fs::path& render, const fs::path& sys = "/sys");

// All AMD render nodes with best-effort sysfs metadata (vram_bytes, PCI BDF from `sys`). Order is discovery order;
// pass through rank_amd_gpus() first.
std::vector<GpuInfo> discover_amd_gpus(const fs::path& dev = "/dev", const fs::path& sys = "/sys");

// Highest capability first: VRAM descending, then render-node name ascending (stable, deterministic). No benchmark
// is run; sysfs VRAM is the only capability hint, so a discrete card normally wins over an integrated one.
std::vector<GpuInfo> rank_amd_gpus(std::vector<GpuInfo> gpus);

// Which GPUs a profile/CLI/config selection exposes. `ranked` must be rank_amd_gpus() output.
// `spec` (profile [gpu] select or --gpu=) tokens: empty -> default; "default"; "all"; ranked indices (0 = highest);
// or render/PCI ids (CLI/config convenience). `preferred` is the host config list, used only when spec is default.
// Returns false and fills `err` for an invalid/unavailable selection (fail closed; never falls back to another GPU
// after an explicit choice was named). `automatic` is true when no explicit choice existed and only the top GPU was
// taken from a multi-GPU list (for the warning).
struct GpuSelection {
    std::vector<GpuInfo> gpus;
    bool automatic = false;
    bool used_preference = false;
};
bool select_amd_gpus(const std::vector<GpuInfo>& ranked, const Strings& spec, const Strings& preferred,
                     GpuSelection& out, std::string& err);

// Whether the target user can open `dev` read-write (owner/group/other bits and the user's primary + supplementary
// groups; supplementary groups survive bubblewrap's user namespace).
bool device_accessible_by(const User& u, const fs::path& dev);

// Empty when the host meets Strata RDNA3's kernel prerequisites: when `memlock_bytes` is non-zero the host hard
// RLIMIT_MEMLOCK must be >= it (0 = no memlock policy configured), and both compaction sysctls must be 0.
// Otherwise an actionable message (with the exact commands / setting to change).
std::string gpu_host_limit_problem(unsigned long long memlock_bytes, unsigned long long memlock_soft,
                                   unsigned long long memlock_hard, const std::string& compact_unevictable,
                                   const std::string& compaction_proactiveness);

}  // namespace hf
