#include "core/config.hpp"

#include <algorithm>
#include <regex>

#include "core/ini.hpp"
#include "core/limits.hpp"
#include "util/log.hpp"
#include "util/sys.hpp"

namespace hf {

fs::path host_config_path(const fs::path& home) {
    return home / ".config" / "holdfast" / "config";
}

namespace {

bool valid_gpu_token(const std::string& t) {
    static const std::regex ok("^[A-Za-z0-9:._-]{1,64}$");
    return std::regex_match(t, ok);
}

}  // namespace

HostConfig load_host_config(const fs::path& home) {
    HostConfig c;
    const fs::path file = host_config_path(home);
    std::error_code ec;
    if (fs::symlink_status(file, ec).type() == fs::file_type::not_found) return c;
    if (ec) throw Error(cat("cannot read ", file.string(), ": ", ec.message()));
    const std::string text = read_file(file, 1u << 20);
    bool seen_memlock = false;
    for (const IniLine& l : parse_ini(text, file.string())) {
        if (l.section == "gpu") {
            if (l.key != "preferred") throw ProfileError(cat(file.string(), ":", l.no, ": [gpu] ", l.key, ": unknown key (expected preferred)"));
            for (const auto& tok : split_ws(l.value)) {
                if (!valid_gpu_token(tok))
                    throw ProfileError(cat(file.string(), ":", l.no, ": invalid GPU identifier '", tok, "'"));
                c.gpu_preferred.push_back(tok);
            }
        } else if (l.section == "limits") {
            if (l.key != "memlock") throw ProfileError(cat(file.string(), ":", l.no, ": [limits] ", l.key, ": unknown key (expected memlock)"));
            if (seen_memlock) throw ProfileError(cat(file.string(), ":", l.no, ": [limits] memlock: give it once"));
            seen_memlock = true;
            std::string err;
            if (!parse_memory_size(l.value, c.memlock_bytes, err))
                throw ProfileError(cat(file.string(), ":", l.no, ": [limits] memlock: ", err));
        } else {
            throw ProfileError(cat(file.string(), ":", l.no, ": unknown section [", l.section, "]"));
        }
    }
    if (c.gpu_preferred.size() > 1 &&
        std::any_of(c.gpu_preferred.begin(), c.gpu_preferred.end(), [](const std::string& t) { return lower(t) == "all" || lower(t) == "default"; }))
        throw ProfileError(cat(file.string(), ": 'all' / 'default' cannot be combined with other GPU identifiers"));
    return c;
}

void save_host_config(const User& user, const HostConfig& config) {
    const fs::path file = host_config_path(user.home);
    make_private_dir(file.parent_path());
    std::string text = "[gpu]\npreferred =";
    for (const auto& t : config.gpu_preferred) text += " " + t;
    text += "\n";
    if (config.memlock_bytes)
        text += cat("[limits]\nmemlock = ", config.memlock_bytes, "\n");
    const fs::path tmp = file.string() + ".new";
    std::error_code ec;
    fs::remove(tmp, ec);
    write_file(tmp, text, 0600);
    fs::rename(tmp, file, ec);
    if (ec) {
        fs::remove(tmp, ec);
        throw Error(cat("cannot save ", file.string(), ": ", ec.message()));
    }
}

}  // namespace hf
