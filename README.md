<p align="center"><img src="data/icon/holdfast.svg" alt="holdfast" width="96" height="96"></p>

# holdfast

A small C++20 tool that launches programs inside a **bubblewrap** sandbox whose contents are *declared*, not
inherited: only the binaries, libraries and paths a profile lists exist inside. Offline by default, `.git` read-only,
a default seccomp filter, and a filtered terminal. It fails closed: an unknown key or a denied mount is an error, never a
warning.

```sh
# Work on a repo with an editor or git UI: only the current folder is mounted, .git is read-only (lazygit: writable)
holdfast run lazyvim                          # offline editor + toolchain
holdfast run --net=pasta lazyvim              # same, online ("sync" mode): internet, no LAN
holdfast run --cwd=~/code/app lazygit         # mount that folder instead of the current one
holdfast run --ssh-key=work lazygit           # push over SSH: one key via a private agent, passphrase asked on the host

# Let an AI agent loose on one repository
holdfast run claude                           # own persistent $HOME, sees only this repo, online through pasta
holdfast run --net=none goose                 # same idea, fully offline
holdfast run --allow=api.anthropic.com claude # online, but only to the hosts you list
holdfast run claude@work                      # a separate identity: own home, history and network namespace

# Browse and watch
holdfast run librewolf-vpn                   # amnesic browser: native Wayland, or a nested X window on X11; all traffic via WireGuard + kill switch
holdfast run waterfox@work                    # your real desktop session, own profile per instance; waterfox@fun stays apart
holdfast run freetube                         # video client in a private Debian userland
holdfast run transmission-vpn                # Transmission GTK in a private Alpine userland; all peer traffic via WireGuard + kill switch, downloads in its fake home

# Run something one-off, or build your own
holdfast run lazyvim -- nvim --version        # override the profile's command
holdfast run ./myproject.profile -- make test # your own .profile (start from a copy in data/profile/)
holdfast run lazygit-dev                      # first run builds a private Alpine userland (Go + Rust), then reuses it

# Look before you leap, debug, maintain
holdfast print claude                         # the exact bwrap command line, nothing is started
holdfast check ./myproject.profile            # validate a profile
holdfast run --debug claude                   # a shell inside that exact sandbox
holdfast help run                             # every option of a command; `man holdfast` has the full manual
holdfast run --refresh lazygit-dev            # rebuild a bundle userland after its data/os file changed
holdfast list -v                              # profiles and where they live
holdfast list bundle | fuzzel --dmenu         # only bundle profiles, e.g. for a launcher
holdfast instances waterfox                   # the identities that already exist: self, fun, work, ...
holdfast path waterfox@fun                    # its persistent home, for a backup or a look inside
holdfast doctor                               # what this host can do (optional tools), and where state is kept
holdfast config gpu                           # list GPUs; set a saved preferred GPU (or `all`/`default`)
```

Coding agents run in a private userland (Alpine; Debian for `antigravity`, which needs glibc) with their own persistent
`$HOME`, and see only the current repository (`.git` read-only): `holdfast run goose`, `claude`, `opencode`, `crush`,
`forgecode`, `kilocode`, `qwencode`, `antigravity`. They are online by default (`pasta`: internet, no LAN); pass
`--net=none` to cut them off, and
`pass = <KEY>` in the profile's `[env]` to give one provider key. The first run installs the agent into the
profile's `$HOME`, so it survives across runs without touching your real config.

## What it can do

Everything is **off until a profile turns it on**: network, display, sound, camera, GPU, clipboard, your SSH key.

- **Contain what you run.** Editors, git tools, build commands or AI agents see only the project folder you start them in
  (with `.git` read-only unless the profile needs to write it), never your `$HOME`, SSH keys or credentials.
- **Choose how much network.** None (default), a private internet-only namespace (`pasta`, optionally limited to listed
  hosts), or everything forced through a WireGuard tunnel with a kill switch (`wireguard`).
- **Run GUI apps** on your real Wayland/X11 session or in a private nested X server, with opt-in sound, webcam and
  portal screen sharing.
- **Share prepared data between sandboxes.** `data/recipe` recipes build read-only artifacts (for example an LLM
  converted from official weights) once in a clean sandbox and mount them at `/artifacts/NAME`; no build tooling is
  needed on the host. `[gpu] mode = amdgpu` opts into `/dev/kfd` + selected `/dev/dri/renderD*` nodes (with
  render-group, memlock and sysctl checks) for GPU workloads such as Strata on RDNA3. GPU profiles are trusted-code
  only: VRAM/reset cannot be bounded, and host networking is rejected unless the profile opts in. `[limits] memory = ...`
  / `cpus = ...` / `pids = ...` caps host resources through a delegated cgroup v2 tree or `systemd-run --user --scope`
  (fail closed when neither is available), and `[limits] memlock = SIZE` (or the host config default) applies a finite
  child `RLIMIT_MEMLOCK` after checking the host hard limit; no `unlimited` requirement. By default only the highest-GPU
  is shared, with a warning when others exist; select more with `[gpu] select = ...`, `--gpu=...`, or save a host
  preference with `holdfast config gpu`. `--gpu` also shares a GPU for one run with a profile that has no `[gpu]`.
- **Keep identities apart.** `claude@work` and `claude@personal` get separate homes and network namespaces.
- **Hand over only what you decide.** A single SSH key through a private agent (limited to named servers, so it never
  touches the key file), and the clipboard as `none`, `text` (sandbox → host) or `image` (also lets a terminal agent read
  a pasted screenshot). See `examples/ssh/` for the key setup.

## Profiles included

| Kind | Profiles |
|---|---|
| AI coding agents (private userland, online by default; `antigravity` is Debian/glibc, the rest Alpine/musl) | `claude`, `goose`, `opencode`, `crush`, `forgecode`, `kilocode`, `qwencode`, `antigravity` |
| Editors and git | `lazyvim`, `lapce`, `lazygit`, `lazygit-dev` |
| Office | `libreoffice` (host install, offline) |
| Databases | `dbeaver` (GUI client, with psql, mariadb/mysql, redis-cli and sqlite3) |
| Browsers | `librewolf-vpn` (amnesic, VPN-only), `waterfox` (per-identity instances), `palemoon` |
| Media | `freetube`, `pipeline`, `transmission-vpn` (VPN-only torrent client) |
| Local LLM | `strata-qwen4` (Qwen4-35B-A3B on Strata-rdna3, RDNA3 AMD GPU opt-in, model from official weights via artifact) · `pyroclast-qwen4` / `pyroclast-mistral5` (Pyroclast browser GUI + model GGUF, with the Rust binary and ROCm userland provisioned as artifacts) |

`holdfast list -v` shows them and where they live; `holdfast list host` or `holdfast list bundle` shows just one userland
kind. To make your own, copy the closest one from `data/profile/`, adjust it and run `holdfast check`; the keys are in
`docs/PROFILE_REFERENCE.md`.

## Build

```sh
predep                # build -> bin/holdfast       (needs premake5 + predep, bwrap, libseccomp headers)
predep check          # build + unit tests          (zero warnings is the bar)
# or: premake5 gmake && make config=release -j$(nproc) && ./bin/holdfast_tests
holdfast doctor       # which optional features this host supports
```

Install steps, requirements, optional tools and the Ubuntu AppArmor note: `docs/BUILD.md`.

## How it works

- A **profile** (`.profile`, INI) declares one sandbox; unknown keys are errors.
- **Instances**: `holdfast run claude` is the `default` one; `holdfast run claude@work` gets its own `$HOME` and network
  namespace from the same profile. Every instance, including `default`, keeps its state in
  `<data>/profiles/<name>/instances/<instance>/`. The recipe-installed tool is packed once into a shared read-only squashfs
  image that named instances bind from (the recipe's declared `[recipe] tool` dirs; a compile-time option, on by
  default; `HOLDFAST_SQUASHFS=OFF` keeps a copy per instance). A new instance starts with empty state of its own;
  nothing is ever copied from another identity.
- **Host mode** binds only the listed binaries and library files; **bundle mode** uses a private, hash-pinned Alpine or Debian userland.
- Reusable pieces live in `data/`: `profile/`, `lib/` (what a tool needs) and `os/` (an OS setup).
- **Network** is `none` by default; `pasta` is a private namespace with internet but no LAN (`allow` narrows it to listed hosts); `wireguard` forces a WireGuard tunnel.
- Every host path goes through a symlink-safe **policy** (`~/.ssh`, credentials, sockets, `$HOME`, `/` are refused).

## Documentation

| | |
|---|---|
| `docs/CONCEPTS.md` | profiles, userland modes, network, display, working tree, policy |
| `docs/PROFILE_REFERENCE.md` | every profile key |
| `docs/DATA.md` | `data/lib` and `data/os`, the per-OS library file lists, shared bundles |
| `docs/INTEGRATION.md` | using holdfast from another project or from an agent |
| `examples/` | ready-to-copy setups (SSH keys for sandboxes) |
| `docs/SAFETY.md` · `docs/THREAT_MODEL.md` | what it protects, what it does not, exit codes |
| `docs/NETWORK.md` | the WireGuard VPN namespace and its kill switch |
| `docs/DEFERRED.md` | known limitations and untested areas |
| `docs/SPEC.md` · `docs/HISTORY.md` | technical design; where it came from |

## AGENTS

You are an AI agent (or a human in a hurry) who just landed on this repository. Two different jobs, two different entry points:

- **Changing holdfast itself** (code, profiles, data files, docs): read **`AGENTS.md`** first. It has the build and test
  commands, the invariants you must not break (no shell strings, fail closed, restrictive defaults, RAII cleanup) and a
  table of which files to touch for each kind of change.
- **Using holdfast from another project** (to sandbox a command, an editor, an AI agent, a build): read
  **`docs/INTEGRATION.md`**. In short:
  - Run the `holdfast` binary as a **subprocess** with an argv vector: `holdfast run -y --cwd=DIR ./your.profile -- cmd args...`.
    **Do not link it** as a library: `bin/holdfast_core.a` is an internal convenience with no stable API or ABI, no `.so`
    exists, and the process boundary is part of the security design.
  - stdout is the program's output and data (`print`, `list`, `init`); logs go to stderr; exit `3` means refused by policy.
  - Keep a small `.profile` in your repository (copy one from `data/profile/` as a start; `holdfast list -v` shows where the shipped ones live), and `holdfast check`
    it. Do not weaken defaults (network, seccomp, terminal filter, `.git` protection) unless the user asked.
