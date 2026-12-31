# Data files: `data/profile`, `data/lib`, `data/os`, `data/recipe`, `data/display`

Profiles say **what** a sandbox needs. Other kinds of file say **where** it lives, **what an OS setup is**, **how
extra data or tools get built/installed**, so that nothing host-specific is copied into profiles and nothing is
declared twice.

```
data/
  profile/NAME.profile   intent: mounts, network, display, [bin] allow, [libs] use, [recipes] use, [profile] os
  lib/NAME.profile       what one tool/library family needs (hand-written, distro-neutral)
  os/NAME.profile        one OS setup: a bundle's pinned Alpine or Debian + packages, or a host distro's resolved library files
  recipe/NAME.profile    one recipe: a per-profile install/package layer or a shared read-only /artifacts/NAME output
  recipe/NAME/           optional regular files copied into a shared recipe's build $HOME via [build] files = ...
  display/NAME.profile   one kind of display: a private Xephyr (+ window manager) or your real session
  icon/NAME.png          an application-menu icon a profile names with `[desktop] icon = NAME` (.svg also works)
```

Every file is a `.profile` in the same INI-style syntax (TOML is a roadmap item; the files will be converted, not
redesigned). The **directory** says what a file describes: a sandbox (`profile/`), a tool (`lib/`), an OS setup (`os/`),
a recipe (`recipe/`) or a display (`display/`).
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

Every profile with `[profile] os = NAME` shares `<data>/bundles/NAME/rootfs`; the fake `$HOME` and the local recipes installed into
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

## `data/recipe/NAME.profile`

One recipe format for everything a profile needs beyond its OS packages. `shared = yes|no` is the explicit scope flag:
**no** installs into each profile instance (`$HOME` or a userland package layer); **yes** builds a read-only directory
once in a clean sandbox and mounts it at `/artifacts/NAME`.

```ini
[recipe]
description = lazygit (sh-integration branch), built with Go
os = alpine-3.24-dev                # bundle userland the recipe runs in; required
shared = no                         # yes: /artifacts/NAME; no: profile-local install
needs = go                          # commands checked in the userland first
# cache = yes                       # shared only: persistent <data>/cache/artifacts/NAME mounted at /cache
# packages = foo bar                # local userland layer instead of a $HOME install (needs [network] mode = pasta)
# tool = .local/bin go              # local $HOME installs: dirs packed into the shared squashfs tool image
[network]
mode = pasta                        # none (the default) | pasta
[build]
# files = patch.diff               # shared only: regular files in data/recipe/NAME/ copied into the build $HOME
run = go install github.com/jesseduffield/lazygit@sh-integration
```

`run` lines are a **shell script** (`/bin/sh -c`), so `$HOME`, `$ARTIFACT_DIR`, `$ver`, `${x#v}`, `$(uname -m)` belong
to that shell and are not expanded by holdfast. `$HOME` is the profile's fake home (or the build sandbox's scratch home
for shared recipes), never your host home. Shared recipes can also list small source/config files with
`[build] files = name ...`: each plain filename (no `/`, and not `.` or `..`) is read from the regular file `data/recipe/NAME/name`
(symlinks and directories are refused), copied into the build scratch `$HOME/name` before the first `run` line, and its
exact bytes are part of the recipe digest, so editing an asset requires `holdfast run --refresh PROFILE` just like editing
the recipe. The scratch copy is ordinary writable `$HOME` content. A profile opts in with `[recipes] use = lazygit model ...` (repeatable, in
order); shared and local recipes can appear in the same list and must have unique names. `holdfast list recipes` shows
what is available, with `shared` or `local` in the kind column.

Recipes are trusted shell like any profile's `wm` line: read one before you use it. Every recipe requires an `os` that is
a bundle definition (see `data/os/`); shared recipes may build in an OS different from the consuming profile's, while
local recipes must match the consuming profile's `os` and need `mode = bundle`.

### `shared = no`: profile-local install

A local recipe is **an ordinary run of the profile**, produced by the same code that runs it day to day, so nothing
about the sandbox is special-cased for installs:

| | where it comes from |
|---|---|
| userland | the profile's `os`, mounted **read-only** like every other run (installs go to `$HOME`, not into the userland) |
| identity, `$HOME` | the profile's: your uid (not root), the fake user's persistent home |
| seccomp, terminal filter, `[home]`, `[env]`, `hostname` | the profile's |
| network | **the recipe**: `[network] mode`, `none` if it says nothing (the profile's own network is not inherited) |
| command | **the recipe**: its `run` lines, after the `needs` check |
| working tree, display, audio, clipboard, `wm`, nested recipes | switched off: an install step needs none of them |

The last rows are the complete list of differences (`local_recipe_profile()` in `src/core/bundle.cpp`, covered by a test).

- Install into `$HOME` (`go install` already does; `cargo install --root "$HOME/go"`). The userland is read-only, so
  anything written elsewhere fails instead of silently landing in the shared rootfs.
- Each local recipe has its own stamp (`<data>/profiles/<name>/instances/<instance>/deps/<recipe>.stamp`; a hash of the
  recipe, including its os and network, plus the home path). Add a recipe later and it installs on the next run; edit one
  and later runs refuse until `holdfast run --refresh PROFILE`, which runs changed recipes again. Delete a stamp or the
  folder to force one.
- With the default squashfs build, a local `run` recipe that declares `tool = DIR …` is installed on the first run of
  any instance and packed once into `<data>/profiles/<name>/tool.squashfs`; every instance binds exactly those dirs
  read-only. The image is re-packed by `holdfast run --refresh PROFILE`. `HOLDFAST_SQUASHFS=OFF` (or
  `premake5 gmake --no-squashfs`) restores per-instance installs. A recipe without `tool` always installs per instance.
- **`packages = foo bar`** installs those apk/apt packages into a **throwaway copy** of the userland (writable,
  userns-root, pasta; never host root or the shared rootfs), then keeps only what changed as an overlayfs upper layer
  under `<data>/profiles/<name>/instances/<instance>/deps/<recipe>/root/` (new/changed entries plus whiteouts for
  removals). It is stacked read-only over the shared userland with `bwrap --ro-overlay`; several layers stack in
  `[recipes] use` order, later ones winning. This needs bubblewrap 0.11.0+ and Linux 5.11+. The stamp also covers the OS
  spec and layer format. `packages = ...` and `[build] run = ...` are mutually exclusive, and `packages` requires
  `[network] mode = pasta`. Special files and changes outside `bin sbin lib lib64 usr etc var opt srv` are refused;
  put those packages in `data/os` instead.

### `shared = yes`: read-only `/artifacts/NAME`

A shared recipe builds a reusable read-only output once in its own clean sandbox (for example a converted LLM model or
ROCm runtime), then mounts it at `/artifacts/NAME` in every profile that lists it. Host and bundle profiles may both use
shared recipes. On its first real run holdfast:

- builds in a clean sandbox of the recipe's `os`: read-only userland, normal bundle identity/seccomp/terminal settings,
  and a temporary writable `$HOME` plus `$ARTIFACT_DIR` (`$HOME/artifact`). The consumer's `[env]`, mounts, home binds,
  display, clipboard, GPU and network are never inherited; only the recipe's `[network] mode` applies;
- checks `needs` first, then runs `[build] run` lines in order;
- publishes only `$ARTIFACT_DIR` atomically under `<data>/artifacts/<name>/` with a stamp covering the recipe and its
  build OS definition (release/URL/sha256/packages); consumers mount it read-only at `/artifacts/<name>`;
- refuses an edited recipe or build OS on later runs until `holdfast run --refresh PROFILE`. `--refresh` reconciles
  changed/missing shared outputs and leaves unchanged ones alone. `holdfast artifact rebuild NAME` force-runs one recipe
  (also overrides an adopted stamp). `holdfast artifact adopt NAME` rewrites the stamp of an existing directory for the
  current recipe/OS without rebuilding (manual/restore escape hatch; it refuses an empty directory or live build and does
  not verify hashes, so check the contents yourself). A later recipe change makes an adopted output stale again;
- with `cache = yes`, mounts `<data>/cache/artifacts/<name>/` read-write at `/cache` in the build sandbox and exports
  `$HOLDFAST_CACHE`, `PIP_CACHE_DIR`, `XDG_CACHE_HOME`, `CARGO_HOME`, `RUSTUP_HOME`, `HF_HOME`/`HF_HUB_CACHE` (recipes
  can cache direct `curl` downloads there too). It survives `--refresh` and recipe edits; unused caches are pruned after
  30 days. Without `cache = yes`, no `/cache` mount or cache env vars are added;
- on failure keeps its build scratch at `<data>/artifacts/.build/<name>/` for the next attempt; `--refresh` or a changed
  recipe/OS discards it, and a completed build removes it;
- `print`/`check`/dry-run never build and fail closed when a shared output is missing or stale; builds are serialized per
  output with a lock, so two profiles cannot build the same one at once.

**The one special step is not a recipe:** installing the `data/os` file's `packages` with `apk add` or `apt-get`. A package manager must own
the whole userland, so that sandbox is deliberately different: the rootfs is writable, `--uid 0` makes it userns-root (your
uid mapped to 0, no real privilege), and the network is pasta's. holdfast says so when it runs; it lives in
`install_os_packages()` in `src/core/bundle.cpp`.


Shipped examples:

- `qwen4-35b-a3b`: official `Qwen/Qwen4-35B-A3B` BF16 -> Q8_0 GGUF, PLE-free trunk, Strata pack/tokenizer, 40x256 expert
  profile and config (uses `data/os/debian-13-python.profile`; needs roughly 250 GiB of scratch space during the build).
- `pyroclast`: Pyroclast 0.7.4 (Rust + HIP browser GUI/server, gfx1100) built inside the sandbox, plus the ROCm 7.10
  userspace runtime libraries and Pillow. No Rust or ROCm userland is needed on the host; only the `amdgpu`/`amdkfd`
  kernel driver and the opt-in `[gpu]` device nodes. The artifact also builds `libhf_rocm_gpu_filter.so` from
  `data/recipe/pyroclast/hf_rocm_gpu_filter.c`, a tiny `LD_PRELOAD` shim (used by the shipped profiles) that removes
  GPUs without an exposed `/dev/dri/renderD*` from the kernel's KFD process-aperture list; without it libhsakmt's SVM
  setup fails when a multi-GPU host exposes only the selected render node.
- `pyroclast-qwen4`: Unsloth `Qwen4-35B-A3B-GGUF` `UD-Q4_K_XL` + `mmproj-BF16.gguf` in Pyroclast's folder layout.
- `mistral5-nano-gguf`: Mistral 5 Nano / NemoChonk Nano 95B A7B `MXFP4` GGUF + MTP draft + Q8_0 picture reader from
  the original `ggml-org` files in Pyroclast's folder layout.

**ROCm is two things:** the kernel driver (`amdgpu`/`amdkfd`, exposing `/dev/kfd` and `/dev/dri/renderD*`) comes from
the host kernel and is only passed through by holdfast's `[gpu] mode = amdgpu`. The HIP/ROCm **userspace** libraries
(`libamdhip64.so`, HSA runtime, comgr, ...) are ordinary userland libraries and are provisioned inside the `pyroclast`
artifact, together with the compiler/bitcode used to build Pyroclast's GPU kernels at artifact-build time.

For multi-GPU/`hipInit` troubleshooting, `scripts/rocm-gpu-filter-check.sh PROFILE` runs inside the profile sandbox
without rebuilding the artifact: it compiles a debug copy of the filter shim in `/tmp`, prints the KFD topology nodes,
exposed render nodes and aperture filtering decisions, then runs the HSA/HIP smoke test (exit 0 when a device
initializes). It writes nothing to the host and is useful when changing GPU selection, host drivers or the shim.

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
