#include "cli/complete.hpp"

#include <algorithm>
#include <set>

#include "core/datadefs.hpp"
#include "core/gpu.hpp"

namespace hf {

namespace {

using Candidates = std::vector<Candidate>;

void add_gpus(Candidates& out) {
    const auto gpus = rank_amd_gpus(discover_amd_gpus());
    for (size_t i = 0; i < gpus.size(); ++i)
        out.push_back({std::to_string(i), cat(gpus[i].render, " ", gpus[i].id, " ", gpus[i].vram_bytes >> 30, " GiB")});
}

Candidates values(Word w, const User& u, const std::string& typed, const std::string& profile) {
    Candidates out;
    const std::string home = u.home.string();
    const auto plain = [&](std::initializer_list<Candidate> l) { out.insert(out.end(), l); };
    switch (w) {
        case Word::Net:
            plain({{"none", "offline"}, {"pasta", "internet, not your network"}, {"host", "your real network"}, {"wireguard", "only through the VPN"}});
            break;
        case Word::Gpu: case Word::GpuConfig:
            plain({{"default", w == Word::Gpu ? "saved preference, else the top GPU" : "forget the preference"}, {"all", "every AMD GPU"}});
            add_gpus(out);
            break;
        case Word::Profile: case Word::ProfileName: {
            const auto at = typed.find('@');
            if (w == Word::Profile && at != std::string::npos) {
                const std::string name = typed.substr(0, at);
                for (const auto& i : list_instances(make_paths(u, name).data, name)) out.push_back({name + "@" + i, "instance"});
                break;
            }
            for (const auto& n : profile_names(home)) {
                std::string help;
                try { help = load_profile_file(find_profile(n, home)).description; } catch (const Error&) { help = "INVALID"; }
                out.push_back({n, help});
            }
            break;
        }
        case Word::Instance:
            if (!profile.empty()) for (const auto& i : list_instances(make_paths(u, profile).data, profile)) out.push_back({i, "instance"});
            break;
        case Word::Bridge:
            for (const auto& n : profile_names(home)) {
                try {
                    const Profile p = load_profile_file(find_profile(n, home));
                    for (int port : p.net_expose_ports) out.push_back({cat(n, ":", port), p.description});
                } catch (const Error&) {}
            }
            break;
        case Word::SshKey:
            if (const auto dir = ssh_keys_dir(u.home)) {
                std::error_code ec;
                for (fs::directory_iterator it(*dir, ec), end; !ec && it != end; it.increment(ec))
                    if (it->path().extension() != ".pub" && it->is_regular_file(ec)) out.push_back({it->path().filename().string(), "key"});
            }
            break;
        case Word::ListKind:
            plain({{"host", "profiles using the host's programs"}, {"bundle", "profiles with their own userland"}, {"libs", "library sets"},
                   {"os", "userlands"}, {"recipes", "build recipes"}, {"displays", "display servers"}});
            break;
        case Word::Artifact:
            for (const auto& n : list_data(data_roots(home), "recipe")) {
                try { if (const Recipe r = load_recipe(n, data_roots(home)); r.shared) out.push_back({n, r.description}); } catch (const Error&) {}
            }
            break;
        case Word::ArtifactVerb: plain({{"adopt", "accept what is there"}, {"rebuild", "run the recipe again"}}); break;
        case Word::ConfigKey: plain({{"gpu", "which GPU to share"}}); break;
        case Word::DesktopVerb: plain({{"install", "write the menu entries"}, {"remove", "delete them"}}); break;
        case Word::Os: for (const auto& n : list_data(data_roots(home), "os")) out.push_back({n, ""}); break;
        case Word::Command: for (const auto& c : command_specs()) out.push_back({c.name, c.help}); break;
        case Word::None: case Word::File: case Word::Dir: break;
    }
    return out;
}

const OptionSpec* find_option(const std::string& name, const std::string& cmd) {
    for (const auto& o : option_specs()) if (name == o.name && option_applies(o, cmd)) return &o;
    return nullptr;
}

}  // namespace

Strings profile_names(const std::string& home) {
    std::set<std::string> names;
    for (const auto& d : profile_dirs(home)) {
        std::error_code ec;
        for (fs::directory_iterator it(d, ec), end; !ec && it != end; it.increment(ec))
            if (it->path().extension() == ".profile") names.insert(it->path().stem().string());
    }
    return {names.begin(), names.end()};
}

Completion complete(const Strings& words, const User& user) {
    Completion r;
    const std::string typed = words.empty() ? "" : words.back();
    const auto offer = [&](Word w, const std::string& prefix, const std::string& value, const std::string& profile) {
        if (w == Word::File) { r.fallback = Completion::Fallback::Files; r.prefix = prefix; }
        if (w == Word::Dir) { r.fallback = Completion::Fallback::Dirs; r.prefix = prefix; }
        try {
            for (auto& c : values(w, user, value, profile))
                if (c.text.rfind(value, 0) == 0) r.candidates.push_back({prefix + c.text, c.help});
        } catch (const std::exception&) {}                      // a broken file or name completes to nothing
    };
    if (words.size() <= 1) { offer(Word::Command, "", typed, ""); return r; }

    const std::string& cmd = words[0];
    const CommandSpec* spec = find_command(cmd);
    if (!spec) return r;
    // What the earlier words already said.
    Strings pos;
    const OptionSpec* pending = nullptr;                         // `--net ` waits for its value
    for (size_t i = 1; i + 1 < words.size(); ++i) {
        if (pending) { pending = nullptr; continue; }
        const std::string& w = words[i];
        if (w == "--") { r.fallback = Completion::Fallback::Command; return r; }
        if (w.rfind("--", 0) == 0) {
            const OptionSpec* o = find_option(w, cmd);           // with a '=' it has its value and is not found
            if (o && o->takes == Takes::Value) pending = o;
        } else if (w.empty() || w[0] != '-') {
            pos.push_back(w);
        }
    }
    const std::string profile = pos.empty() ? "" : pos[0].substr(0, pos[0].find('@'));
    if (pending) { offer(pending->word, "", typed, profile); return r; }
    if (typed.rfind("--", 0) == 0 || typed == "-") {
        if (const auto eq = typed.find('='); eq != std::string::npos) {
            if (const OptionSpec* o = find_option(typed.substr(0, eq), cmd); o && o->takes != Takes::Nothing)
                offer(o->word, typed.substr(0, eq + 1), typed.substr(eq + 1), profile);
            return r;
        }
        for (const auto& o : option_specs()) {
            if (!option_applies(o, cmd) || std::string(o.name).rfind(typed, 0) != 0) continue;
            if (o.takes != Takes::Value) r.candidates.push_back({o.name, o.help});
            if (o.takes != Takes::Nothing) r.candidates.push_back({cat(o.name, "="), o.help});
        }
        return r;
    }
    if (spec->words.empty() || pos.size() >= spec->max_args) return r;
    const Word w = spec->words[std::min(pos.size(), spec->words.size() - 1)];
    offer(w, "", typed, profile);
    // A profile may also be a path.
    if (w == Word::Profile && typed.find('/') != std::string::npos) r.fallback = Completion::Fallback::Files;
    return r;
}

int cmd_complete(const Strings& words) {
    User u;
    try { u = resolve_user(); } catch (const Error&) { return 0; }
    const Completion r = complete(words, u);
    for (const auto& c : r.candidates) {
        // One candidate per line, tab-separated: a name or description must not be able to break that up.
        if (std::any_of(c.text.begin(), c.text.end(), [](unsigned char ch) { return ch <= ' ' || ch == 0x7f; })) continue;
        std::string help = c.help;
        for (char& ch : help) if (static_cast<unsigned char>(ch) < ' ' || ch == 0x7f) ch = ' ';
        std::printf("%s\t%s\n", c.text.c_str(), help.c_str());
    }
    switch (r.fallback) {
        case Completion::Fallback::Files: std::printf(":files %s\n", r.prefix.c_str()); break;
        case Completion::Fallback::Dirs: std::printf(":dirs %s\n", r.prefix.c_str()); break;
        case Completion::Fallback::Command: std::printf(":command\n"); break;
        case Completion::Fallback::None: std::printf(":none\n"); break;
    }
    return 0;
}

}  // namespace hf
