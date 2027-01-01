#include "core/gpu.hpp"

#include "core/limits.hpp"

#include <grp.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdlib>
#include <regex>
#include <sstream>

namespace hf {

namespace {

// KFD has no fixed major: it calls register_chrdev(0, "kfd", ...) and the kernel lists the assigned major in
// /proc/devices. Read it from there (falling back to the traditional 234 only if /proc/devices is unreadable).
unsigned kfd_major() {
    try {
        std::istringstream in(read_file("/proc/devices", 1u << 20));
        std::string line;
        bool chars = false;
        while (std::getline(in, line)) {
            if (line.find("Character devices:") != std::string::npos) { chars = true; continue; }
            if (!chars) continue;
            if (line.find("Block devices:") != std::string::npos) break;
            std::istringstream ls(line);
            unsigned major_num = 0;
            std::string name;
            if (ls >> major_num >> name && name == "kfd") return major_num;
        }
    } catch (...) {
    }
    return 234;
}

bool is_char_major(const fs::path& p, unsigned major_num) {
    struct stat st{};
    return ::lstat(p.c_str(), &st) == 0 && S_ISCHR(st.st_mode) && major(st.st_rdev) == major_num;
}

std::string read_trimmed(const fs::path& p) {
    try { return trim(read_file(p, 1u << 20)); }
    catch (...) { return {}; }
}

std::string pci_id_for(const fs::path& sys, const std::string& render) {
    std::error_code ec;
    // /sys/class/drm/renderD128/device is a symlink to the PCI device; its basename is the BDF.
    const fs::path link = sys / "class" / "drm" / render / "device";
    const fs::path target = fs::read_symlink(link, ec);
    if (!ec) {
        const std::string base = target.filename().string();
        static const std::regex bdf(R"(^[0-9a-fA-F]{4}:[0-9a-fA-F]{2}:[0-9a-fA-F]{2}\.[0-7]$)");
        if (std::regex_match(base, bdf)) return lower(base);
    }
    // Some kernels expose PCI_SLOT_NAME in uevent instead.
    const std::string uevent = read_trimmed(link / "uevent");
    std::istringstream in(uevent);
    for (std::string line; std::getline(in, line);) {
        if (line.rfind("PCI_SLOT_NAME=", 0) == 0) {
            const std::string base = trim(line.substr(14));
            static const std::regex bdf(R"(^[0-9a-fA-F]{4}:[0-9a-fA-F]{2}:[0-9a-fA-F]{2}\.[0-7]$)");
            if (std::regex_match(base, bdf)) return lower(base);
        }
    }
    return {};
}

unsigned long long vram_for(const fs::path& sys, const std::string& render) {
    const std::string raw = read_trimmed(sys / "class" / "drm" / render / "device" / "mem_info_vram_total");
    if (raw.empty()) return 0;
    try {
        size_t used = 0;
        const unsigned long long v = std::stoull(raw, &used);
        return used == raw.size() ? v : 0;
    } catch (...) {
        return 0;
    }
}

}  // namespace

// Every vendor's render node has the DRM major, so the major alone would call an Intel or NVIDIA card an AMD GPU. ROCm
// needs the amdgpu driver; a node whose driver cannot be read is left out.
bool amdgpu_drives(const std::string& render, const fs::path& sys) {
    std::error_code ec;
    const fs::path driver = fs::read_symlink(sys / "class" / "drm" / render / "device" / "driver", ec);
    return !ec && driver.filename() == "amdgpu";
}

std::vector<fs::path> find_amd_gpu_devices(const fs::path& dev, const fs::path& sys) {
    static const std::regex render("^renderD[0-9]{1,3}$");
    constexpr unsigned kDrmMajor = 226;    // drivers/gpu/drm/drm_drv.c
    const unsigned kKfdMajor = kfd_major();
    std::vector<fs::path> out;
    const fs::path kfd = dev / "kfd";
    if (is_char_major(kfd, kKfdMajor)) out.push_back(kfd);
    const fs::path dri = dev / "dri";
    std::error_code ec;
    for (fs::directory_iterator it(dri, ec), end; !ec && it != end; it.increment(ec)) {
        if (!std::regex_match(it->path().filename().string(), render)) continue;
        if (is_char_major(it->path(), kDrmMajor) && amdgpu_drives(it->path().filename().string(), sys)) out.push_back(it->path());
    }
    std::sort(out.begin(), out.end());
    return out;
}

fs::path find_amd_kfd(const fs::path& dev) {
    const fs::path kfd = dev / "kfd";
    return is_char_major(kfd, kfd_major()) ? kfd : fs::path();
}

fs::path kfd_topology_sysfs(const fs::path& sys) {
    std::error_code ec;
    for (const char* rel : {"devices/virtual/kfd/kfd/topology", "class/kfd/kfd/topology"}) {
        const fs::path p = sys / rel;
        if (!fs::is_directory(p, ec) || ec) continue;
        const fs::path c = fs::canonical(p, ec);
        if (!ec) return c;
    }
    return {};
}

fs::path drm_pci_sysfs(const fs::path& render, const fs::path& sys) {
    const std::string name = render.filename().string();
    if (name.rfind("renderD", 0) != 0) return {};
    const std::string num = name.substr(7);
    if (num.empty() || num.find_first_not_of("0123456789") != std::string::npos) return {};
    std::error_code ec;
    const fs::path dev = sys / "dev" / "char" / ("226:" + num) / "device";
    if (!fs::is_directory(dev, ec) || ec) return {};
    const fs::path c = fs::canonical(dev, ec);
    return ec ? fs::path() : c;
}

std::vector<GpuInfo> discover_amd_gpus(const fs::path& dev, const fs::path& sys) {
    static const std::regex render_re("^renderD[0-9]{1,3}$");
    constexpr unsigned kDrmMajor = 226;
    std::vector<GpuInfo> out;
    std::error_code ec;
    for (fs::directory_iterator it(dev / "dri", ec), end; !ec && it != end; it.increment(ec)) {
        const std::string name = it->path().filename().string();
        if (!std::regex_match(name, render_re)) continue;
        if (!is_char_major(it->path(), kDrmMajor) || !amdgpu_drives(name, sys)) continue;
        GpuInfo g;
        g.node = it->path();
        g.render = name;
        g.id = pci_id_for(sys, name);
        if (g.id.empty()) g.id = name;
        g.vram_bytes = vram_for(sys, name);
        out.push_back(std::move(g));
    }
    std::sort(out.begin(), out.end(), [](const GpuInfo& a, const GpuInfo& b) { return a.node < b.node; });
    return out;
}

std::vector<GpuInfo> rank_amd_gpus(std::vector<GpuInfo> gpus) {
    std::sort(gpus.begin(), gpus.end(), [](const GpuInfo& a, const GpuInfo& b) {
        if (a.vram_bytes != b.vram_bytes) return a.vram_bytes > b.vram_bytes;   // highest capability first
        return a.node.filename().string() < b.node.filename().string();         // deterministic tie-break
    });
    return gpus;
}

bool select_amd_gpus(const std::vector<GpuInfo>& ranked, const Strings& spec, const Strings& preferred,
                     GpuSelection& out, std::string& err) {
    out = GpuSelection{};
    err.clear();
    const auto list = [&] {
        Strings names;
        for (size_t i = 0; i < ranked.size(); ++i) {
            const GpuInfo& g = ranked[i];
            names.push_back(cat(std::to_string(i), "=", g.render, g.id != g.render ? cat("(", g.id, ")") : std::string()));
        }
        return join(names, " ");
    };
    const auto by_token = [&](const std::string& tok, const GpuInfo*& found) -> bool {
        found = nullptr;
        if (!tok.empty() && tok.find_first_not_of("0123456789") == std::string::npos) {
            try {
                const size_t idx = static_cast<size_t>(std::stoull(tok));
                if (idx < ranked.size()) { found = &ranked[idx]; return true; }
            } catch (...) {}
            return false;
        }
        for (const auto& g : ranked)
            if (tok == g.id || tok == g.render) { found = &g; return true; }
        return false;
    };
    const auto resolve_tokens = [&](const Strings& tokens, bool allow_all, std::vector<const GpuInfo*>& picked) -> bool {
        if (tokens.empty()) { err = "empty GPU selection"; return false; }
        if (allow_all && tokens.size() == 1 && lower(tokens[0]) == "all") {
            for (const auto& g : ranked) picked.push_back(&g);
            return true;
        }
        for (const auto& tok : tokens) {
            const std::string t = lower(tok);
            if (t == "all" || t == "default") {
                err = cat("'", tok, "' cannot be combined with other GPU selections");
                return false;
            }
            const GpuInfo* g = nullptr;
            if (!by_token(tok, g)) {
                err = cat("GPU selection '", tok, "' is not available (use one of: ",
                          ranked.empty() ? std::string("none") : list(), ")");
                return false;
            }
            if (std::find(picked.begin(), picked.end(), g) == picked.end()) picked.push_back(g);
        }
        return true;
    };

    std::vector<const GpuInfo*> picked;
    Strings effective = spec;
    bool default_spec = effective.empty() || (effective.size() == 1 && lower(effective[0]) == "default");
    bool explicit_spec = !default_spec;
    if (!default_spec && effective.size() == 1 && lower(effective[0]) == "all") {
        if (!resolve_tokens(effective, true, picked)) return false;
    } else if (explicit_spec) {
        if (!resolve_tokens(effective, false, picked)) return false;
    } else if (!preferred.empty()) {
        out.used_preference = true;
        if (!resolve_tokens(preferred, true, picked)) return false;
    } else {
        if (ranked.empty()) return true;   // no GPU: leave empty; caller warns/errors as appropriate
        picked.push_back(&ranked.front());
        out.automatic = ranked.size() > 1;
    }
    // Keep the canonical rank order regardless of how they were named.
    for (const auto& g : ranked)
        if (std::find(picked.begin(), picked.end(), &g) != picked.end()) out.gpus.push_back(g);
    return true;
}

bool device_accessible_by(const User& u, const fs::path& dev) {
    struct stat st{};
    if (::lstat(dev.c_str(), &st) != 0 || !S_ISCHR(st.st_mode)) return false;
    const mode_t need = S_IRUSR | S_IWUSR;
    if (st.st_uid == u.uid) return (st.st_mode & need) == need;
    bool in_group = st.st_gid == u.gid;
    if (!in_group && !u.name.empty()) {
        int ng = 16;
        std::vector<gid_t> groups(static_cast<size_t>(ng));
        int rc = 0;
        for (;;) {
            rc = ::getgrouplist(u.name.c_str(), u.gid, groups.data(), &ng);
            if (rc >= 0) break;
            if (ng <= 0) break;
            groups.assign(static_cast<size_t>(ng), 0);
        }
        if (rc >= 0) {
            ng = std::min(ng, static_cast<int>(groups.size()));
            for (int i = 0; i < ng; ++i)
                if (groups[static_cast<size_t>(i)] == st.st_gid) { in_group = true; break; }
        }
    }
    if (in_group) return (st.st_mode & (S_IRGRP | S_IWGRP)) == (S_IRGRP | S_IWGRP);
    return (st.st_mode & (S_IROTH | S_IWOTH)) == (S_IROTH | S_IWOTH);
}

std::string gpu_host_limit_problem(unsigned long long memlock_bytes, unsigned long long memlock_soft,
                                   unsigned long long memlock_hard, const std::string& compact_unevictable,
                                   const std::string& compaction_proactiveness) {
    Strings notes;
    const std::string mproblem = memlock_host_problem(memlock_bytes, memlock_soft, memlock_hard);
    if (!mproblem.empty()) notes.push_back(mproblem);
    auto is_zero = [](const std::string& raw) { return trim(raw) == "0"; };
    if (!is_zero(compact_unevictable) || !is_zero(compaction_proactiveness)) {
        notes.push_back("vm.compact_unevictable_allowed=" + trim(compact_unevictable) +
                        " and vm.compaction_proactiveness=" + trim(compaction_proactiveness) +
                        " must both be 0 for Strata RDNA3. Set them for this boot with `sudo sysctl -w vm.compact_unevictable_allowed=0 vm.compaction_proactiveness=0` and persist them in /etc/sysctl.d/ (e.g. 99-strata.conf).");
    }
    if (notes.empty()) return {};
    return cat("[gpu] mode = amdgpu needs host kernel prerequisites that are not met:\n  - ", join(notes, "\n  - "));
}

}  // namespace hf
