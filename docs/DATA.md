# Data files: `data/profile`, `data/lib`, `data/os`, `data/dep`, `data/display`, `data/artifact`

Profiles say **what** a sandbox needs. Other kinds of file say **where** it lives, **what an OS setup is**, **how an
extra tool gets installed** or **what shared data can be built once**, so that nothing host-specific is copied into
profiles and nothing is declared twice.

```
data/
  profile/NAME.profile   intent: mounts, network, display, [bin] allow, [libs] use, [deps] use, [profile] os
  lib/NAME.profile       what one tool/library family needs (hand-written, distro-neutral)
  os/NAME.profile        one OS setup: a bundle's pinned Alpine or Debian + packages, or a host distro's resolved library files
  dep/NAME.profile       one install step for a bundle profile (build or fetch a tool into its $HOME)
  display/NAME.profile   one kind of display: a private Xephyr (+ window manager) or your real session
  artifact/NAME.profile  one reusable read-only data directory (e.g. a converted LLM model), built once in a sandbox
  icon/NAME.png          an application-menu icon a profile names with `[desktop] icon = NAME` (.svg also works)
```

Every file is a `.profile` in the same INI-style syntax (TOML is a roadmap item; the files will be converted, not
redesigned). The **directory** says what a file describes: a sandbox (`profile/`), a tool (`lib/`), an OS setup (`os/`) or
an install step (`dep/`).
Names are `[a-z0-9][a-z0-9._-]{0,63}` and become file names.

## The per-OS file list (plain words)

A minimal sandbox must bind exactly the library files a program needs, and those file names differ per distro
(Debian 12: `/usr/lib/x86_64-linux-gnu/libpython3.11.so.1.0`, Arch: `/usr/lib/libpython3.14.so.1.0`). holdfast does not
work them out while you run a sandbox (no ELF parsing at run time). Instead `holdfast libs` scans your machine **once,
ahead of time** and saves "python3 needs these exact files on this distro" in the `os/` file for that distro, as a
`[files.ARCH.LIB]` section. That saved list is all a sandbox reads at run time. You never edit it by hand:

- `holdfast libs --refresh` scans this machine and creates or updates the list,
- `holdfast libs --check` compares the saved list with this machine and tells you when an OS upgrade made it out of date.

The same word, **refresh**, is used for bundles: `holdfast run --refresh PROFILE` rebuilds the userland from the current
`data/os` file (re-extract, reinstall packages) after you changed it.

## Search order

First match wins: `$HOLDFAST_DATA`, `$HOLDFAST_SHARE/data`, `~/.config/holdfast/data`, `/etc/holdfast/data`,
`<share dir>/data` (installed by `predep install`). A user file therefore overrides a shipped one of the same name.
Profiles are also still found in `$HOLDFAST_PROFILES`, `~/.config/holdfast/profiles`, `/etc/holdfast/profiles`.
`holdfast list`, `holdfast list libs`, `holdfast list os` show what is visible; `holdfast list host` / `holdfast list
bundle` narrows the profile list by userland kind.

## `data/lib/NAME.profile`

```ini
[lib]
description = python3 interpreter with its standard library and extension modules
commands = python3 python pip pip3          # binaries this lib provides (a profile's [bin] allow must be covered)
sonames  = libfoo.so.*                       # shared libraries to bind, globs, searched in the loader's lib dirs
paths    = /usr/lib/python3* /usr/local/lib/python3*   # data/plugin dirs loaded at run time (dlopen, imports); globs
needs    = otherlib                          # other libs, followed transitively
```

`base` (loader, libc, NSS/resolver, iconv, locales) is implicit in every minimal profile. You do not list it.
Toolchain commands (`gcc cc g++ c++ ld lld clang rustc cargo`) are refused: they need crt files and static
archives, which no minimal set provides. Profiles that need them say `libs = full`.
A `commands`/`sonames` entry that cannot be resolved is an error. A plugin found inside a `paths` directory whose own
dependency is not installed on the host (a Python `_tkinter` without `tk`, say) has that dependency skipped with a
warning: it cannot load on the host either, so it must not stop the file list from being written for the whole OS. A
lib that resolves to no files at all (none of its commands installed) is not recorded; a profile that `use`s it then
fails with the "scan this system" message instead of an empty section.

## `data/os/NAME.profile`

**Bundle** (a shared userland, Alpine or Debian; replaces the old inline `[bundle]` keys):

```ini
[os]
kind = bundle
alpine_version = 3.24.3            # an exact release is required (fetched by name; latest-stable / v3.24 / edge are rejected)
alpine_sha256  = f8e1caf...        # pin the tarball (strongly recommended; without it only the mirror's own .sha256 is checked)
packages = ca-certificates build-base git bash curl go rust cargo
```

**Debian bundle** (glibc, for apps that only publish glibc builds, which cannot run on Alpine's musl):

```ini
[os]
kind = bundle
debian_url    = https://.../<commit>/trixie/slim/oci/blobs/rootfs.tar.gz   # one exact rootfs .tar.gz, https only
debian_sha256 = 40748add...                                                # required: there is no other check
packages = ca-certificates curl libgtk-3-0t64
```

`debian_*` and `alpine_*` keys cannot be mixed. x86_64 only. Packages are installed with `apt-get install
--no-install-recommends`. That one install sandbox also gets a seccomp filter (the default denylist plus ownership and
identity calls that do nothing and report success), because it maps a single uid and Debian maintainer scripts `chown`
to system users. No profile run ever uses that filter. Shipped: `debian-13-cli` (minimal glibc base) and
`debian-13-gui` (GTK3/audio/fonts/i3).

Every profile with `[profile] os = NAME` shares `<data>/bundles/NAME/rootfs`; the fake `$HOME` and the deps installed into
it stay per profile. The first `holdfast run` of any of them creates the userland (inside sandboxes), and
each later run verifies it was built from this file's current release or URL, sha256 and packages, refusing otherwise. After
editing the file, `holdfast run --refresh PROFILE` rebuilds it for every profile sharing it (changes made inside are discarded).

**Host** (the saved file list: which concrete files each lib needs on one distro and architecture):

```ini
[os]
kind = host
id = debian                         # /etc/os-release ID
version = 12                        # optional VERSION_ID prefix; the most specific match wins
[files.x86_64.python3]               # one section per architecture and lib
bind = /usr/lib/x86_64-linux-gnu/libpython3.11.so.1.0
...
```

File lists are **generated, never hand-written**:

```sh
HOLDFAST_DATA=./data holdfast libs --refresh          # on a debian 12 box: creates/updates data/os/debian-12.profile
HOLDFAST_DATA=./data holdfast libs --check            # CI / after upgrades: exit 1 and a `+`/`-` diff if this host drifted
holdfast libs                                          # print instead of saving (do not redirect onto the file it reads)
```

`holdfast libs` reads ELF headers of every lib's commands and sonames on THIS host (nothing is executed) and keeps the
`[files.*]` sections of other architectures already in the file.

## `data/dep/NAME.profile`

An install step for a **bundle** profile: a tool you want in its userland that the package list does not give you (a
branch built from source, a single script, a plugin). It replaces the old inline `provision` lines.

```ini
[dep]
description = lazygit (sh-integration branch), built with Go
os = alpine-3.24-dev                # the userland it is built for; the profile using it must name the same os
needs = go                          # commands that must already exist in the userland; add their package to the data/os file
[network]
mode = pasta                        # none (the default) | pasta
[install]
run = go install github.com/jesseduffield/lazygit@sh-integration      # one shell line per `run`, in order
```

The `run` lines are a **shell script** (the userland's `/bin/sh -c`), so `$HOME`, `$ver`, `${x#v}`, `$(uname -m)` belong to
that shell and are **not** expanded by holdfast. In particular `$HOME` is the profile's fake home, not your host home.
The `$VAR` expansion in `docs/PROFILE_REFERENCE.md` applies to profile values (`[fs]`, `[home]`, `[env]`, `command`, ...),
not to a dep's install lines.

A profile opts in with `[deps] use = lazygit delta ...`. A dep is **an ordinary run of that profile**, produced by the same
code that runs it day to day, so nothing about the sandbox is special-cased for installs:

| | where it comes from |
|---|---|
| userland | the profile's `os`, mounted **read-only** like every other run (installs go to `$HOME`, not into the userland) |
| identity, `$HOME` | the profile's: your uid (not root), the fake user's persistent home |
| seccomp, terminal filter, `[home]`, `[env]`, `hostname` | the profile's |
| network | **the recipe**: `[network] mode`, `none` if it says nothing (the profile's own network is not inherited) |
| command | **the recipe**: its `run` lines, after the `needs` check |
| working tree, display, audio, clipboard, `wm`, nested deps | switched off: an install step needs none of them |

The last two rows are the complete list of differences (`dep_profile()` in `src/core/bundle.cpp`, covered by a test).
`[dep] os` is required and must equal the profile's: a tool built on Alpine (musl) will not run on another userland.

What happens, per dep:

- Install into `$HOME` (`go install` already does; `cargo install --root "$HOME/go"`). The userland is read-only for a dep,
  so anything written elsewhere simply fails instead of silently landing in the shared rootfs.

### `packages = ...`: a package layer instead of a $HOME install

`[dep] packages = foo bar` installs those packages (apk or apt, by the userland) into a **throwaway copy** of the profile's os userland (the same
writable, userns-root, pasta sandbox that installs the os packages — still no host root, no `sudo`), then keeps **only the
files that changed** as the dep's artifact:

- the shared userland is never modified and stays `bundle_verify`-verified;
- the diff is stored under `<data>/profiles/<name>/instances/<instance>/deps/<dep>/root/` as an overlayfs upper directory (new and changed
  entries, and a 0:0 character device, a "whiteout", for each entry the install removed). On every run it is stacked
  **read-only over** the shared userland with `bwrap --ro-overlay`, so the app sees "shared base + this layer" and
  nothing else. Several `packages` deps stack in `[deps]` order, later ones winning;
- this needs bubblewrap 0.11.0 or newer (not setuid) and Linux 5.11 or newer;
- the dep's stamp covers the recipe *and* the os spec it was diffed against, so a change to the os packages or the
  recipe forces `holdfast run --refresh` to re-take the diff;
- holdfast's synthetic `/etc` files (identity, network) are never taken from a layer;
- an install that changes something a layer cannot express (a special file, a top-level entry, anything outside
  `bin sbin lib lib64 usr etc var opt srv`) fails the dep: add that package to the os file instead.

`packages = ...` and `[install] run = ...` are mutually exclusive, and `packages` requires `[network] mode = pasta`.
- `needs` is checked first, inside the userland, so a missing `go` is one clear sentence instead of a half-run build.
- Each dep has its own stamp (`<data>/profiles/<name>/instances/<instance>/deps/<dep>.stamp`; a hash of the recipe,
  including its os and network, plus the home path). A dep you
  add later installs on the next run; an edited recipe is refused until `holdfast run --refresh PROFILE`, which runs the
  recipes again. Delete a stamp, or the folder, to force one.
- With the default squashfs build, a `run` dep that declares `[install] tool = DIR …` is installed on the first run
  of any instance and packed once into `<data>/profiles/<name>/tool.squashfs`; every instance binds exactly those
  dirs read-only. The image is re-packed by `holdfast run --refresh PROFILE`. `HOLDFAST_SQUASHFS=OFF` (or
  `premake5 gmake --no-squashfs`) restores per-instance installs. A recipe that declares no `tool` always installs
  per instance; the shipped recipes all install into clean `tool` dirs (e.g. `qwencode` installs the Node runtime and
  npm prefix under `$HOME/.local/node` and symlinks into `$HOME/.local/bin`).
- Recipes are trusted shell like any profile's `wm` line: read one before you use it. Deps are only for bundle mode.

`holdfast list deps` shows what is available.

**The one special step is not a dep:** installing the `data/os` file's `packages` with `apk add` or `apt-get`. A package manager must own
the whole userland, so that sandbox is deliberately different: the rootfs is writable, `--uid 0` makes it userns-root (your
uid mapped to 0, no real privilege), and the network is pasta's. holdfast says so when it runs; it lives in
`install_os_packages()` in `src/core/bundle.cpp`.

## `data/artifact/NAME.profile`

A reusable **read-only data directory** shared between profiles: for example a converted LLM model that one sandbox
prepares once and several sandboxed applications mount. The recipe is trusted shell, like a dep, but runs in its own
clean sandbox and its output is mounted, never copied into any profile home.

```ini
[artifact]
description = Qwen4-35B-A3B model for Strata
os = debian-13-python              # the bundle userland the build runs in (kind = bundle; required)
needs = python3 curl tar           # commands that must exist in that userland
[network]
mode = pasta                       # none (the default) | pasta
[build]
run = python3 -m venv "$HOME/venv"
run = ...                          # shell lines in order; write outputs under $ARTIFACT_DIR
```

A profile opts in with `[artifacts] use = qwen4-35b-a3b` (repeatable; host and bundle profiles may both use artifacts).
On its first real run, holdfast builds the artifact in a clean sandbox of the recipe's OS:

- the userland is the recipe's `os`, read-only; identity, seccomp and terminal filter are the normal bundle settings;
- the sandbox gets a temporary writable `$HOME` (scratch; kept across failed attempts and removed after success) and
  `$ARTIFACT_DIR` (`$HOME/artifact`). The consumer's `[env]`, mounts, home binds, display, clipboard, GPU and network
  settings are never inherited: only the recipe's `[network] mode` applies;
- `needs` is checked inside the userland first; the recipe's `run` lines then execute in order. They are shell, so
  `$ARTIFACT_DIR`, `$HOME` and `$ver` belong to that shell, not holdfast's `$VAR` expansion;
- when the recipe finishes, $ARTIFACT_DIR (and only that directory) is published atomically under
  `<data>/artifacts/<name>/` together with a stamp covering the recipe and its build OS definition (release, URL,
  sha256, packages). Consumers mount it **read-only at `/artifacts/<name>`**;
- an edited recipe or build OS is refused on later runs until `holdfast run --refresh PROFILE`; `--refresh` rebuilds
  the artifact (and any changed build userland) and reuses the same shared directory for every profile;
- a failed build keeps its scratch directory at `<data>/artifacts/.build/<name>/` (partial Hugging Face downloads,
  venvs, pip/cargo/ROCm build caches); the next attempt with the same recipe reuses it, so transient network errors do
  not restart from zero. `--refresh` or a changed recipe/OS discards the scratch; a completed build removes it;
- `print`/`check`/dry-run never build and fail closed when the artifact is missing or its stamp is stale;
- builds are serialized per artifact with a lock, so two profiles cannot build the same one at once.

`holdfast list artifacts` shows the available recipes. Shipped examples:

- `qwen4-35b-a3b`: official `Qwen/Qwen4-35B-A3B` BF16 -> Q8_0 GGUF, PLE-free trunk, Strata pack/tokenizer, 40x256 expert
  profile and config (uses `data/os/debian-13-python.profile`; needs roughly 250 GiB of scratch space during the build).
- `pyroclast`: Pyroclast 0.7.4 (Rust + HIP browser GUI/server, gfx1100) built inside the sandbox, plus the ROCm 7.10
  userspace runtime libraries and Pillow. No Rust or ROCm userland is needed on the host; only the `amdgpu`/`amdkfd`
  kernel driver and the opt-in `[gpu]` device nodes.
- `pyroclast-qwen4`: Unsloth `Qwen4-35B-A3B-GGUF` `UD-Q4_K_XL` + `mmproj-BF16.gguf` in Pyroclast's folder layout.
- `mistral5-nano-gguf`: Mistral 5 Nano / NemoChonk Nano 95B A7B `MXFP4` GGUF + MTP draft + Q8_0 picture reader from
  the original `ggml-org` files in Pyroclast's folder layout.

**ROCm is two things:** the kernel driver (`amdgpu`/`amdkfd`, exposing `/dev/kfd` and `/dev/dri/renderD*`) comes from
the host kernel and is only passed through by holdfast's `[gpu] mode = amdgpu`. The HIP/ROCm **userspace** libraries
(`libamdhip64.so`, HSA runtime, comgr, ...) are ordinary userland libraries and are provisioned inside the `pyroclast`
artifact, together with the compiler/bitcode used to build Pyroclast's GPU kernels at artifact-build time.

## `data/display/NAME.profile`

A sandbox profile says `[display] use = NAME`; this file says what that display is.

```ini
[display]
description = private X11 server (Xephyr) with the i3 window manager
server = xephyr          # xephyr | host | auto   (required)
size   = 1920x1280       # xephyr and auto, default 1280x800
xauth  = yes             # xephyr and auto, default yes: private cookie file
wm     = i3              # xephyr and auto: shell snippet started in the sandbox; needs `sh` in [bin] allow on host-root profiles
```

- `server = xephyr` is a private X11 server. X needs a separate window manager, hence `wm`.
- `server = host` is your real session: Wayland when `WAYLAND_DISPLAY` is set, otherwise X11. It takes no other keys (Wayland
  needs no window manager, cookie or size). The sandbox profile must also say `[display] allow_host = yes`; consent is never in the shared file.
- `server = auto` follows the session like `host`, but the X11 branch is a **private** Xephyr server instead of your real X
  server: Wayland when `WAYLAND_DISPLAY` is set (the sandbox profile needs `allow_host = yes`, because that branch shares your
  compositor), otherwise `xephyr` with the `size`, `xauth` and `wm` keys above. This is the one display to use for a profile that
  should work on both kinds of session without two copies.
- Keys that do not apply are errors. Shipped: `x11-xephyr`, `x11-xephyr-i3`, `auto`, `host`. `holdfast list displays` shows
  what is visible.

## How a minimal profile resolves (run time, no ELF parsing)

1. `[libs] use = ...` plus implicit `base`, expanded through `needs`.
2. Every `[bin] allow` command must appear in some used lib's `commands`, else the profile is rejected.
3. The OS file is `[profile] os` if set, else the host's `/etc/os-release` ID/VERSION_ID is matched against `data/os`.
4. For each lib the saved file list for this architecture is read; a missing one is an error naming `holdfast libs --refresh`.
5. The files are bound read-only through `Policy::check_bind`. A listed file that no longer exists is an error
   (the list is out of date after an upgrade) telling you to run `holdfast libs --check`.

Why this cannot go stale per profile: profiles contain no paths at all. The only host-specific data is the saved file
list, one file per OS, refreshed with one command and verified in CI.
