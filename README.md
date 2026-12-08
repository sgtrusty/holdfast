# holdfast

A small C++20 tool that launches programs inside a **bubblewrap** sandbox whose contents are *declared*, not
inherited: only the binaries, libraries and paths a profile lists exist inside. Offline by default, `.git` read-only,
a default seccomp filter, and a filtered terminal. It fails closed: an unknown key or a denied mount is an error, never a
warning.

```
holdfast run lazyvim              # offline editor, current dir mounted at /shared, .git read-only
holdfast run --net=pasta lazyvim  # same, online ("sync" mode) through a private pasta netns
holdfast run librewolf-ivpn       # amnesic browser, nested X, all traffic via a WireGuard netns
holdfast run waterfox@work        # browser in a private Debian userland; waterfox@fun is a separate identity
holdfast run lazygit-dev          # first run sets up its private Alpine userland (in sandboxes), then runs in it
holdfast run lazygit              # host lazygit: only the current repo is mounted, .git stays writable
holdfast run --debug lazyvim      # a shell (bash, else sh) inside that exact sandbox, to test or configure
holdfast print lazyvim            # show the exact bwrap command line, change nothing
holdfast doctor                   # what this host can do, and where holdfast keeps its files
```

Coding agents run in a private Alpine userland with their own persistent `$HOME`, and see only the current
repository (`.git` read-only): `holdfast run goose`, `claude`, `opencode`, `crush`, `forgecode`, `kilocode`,
`qwencode`, `antigravity`. They are online by default (`pasta`: internet, no LAN); pass `--net=none` to cut them off, and
`pass = <KEY>` in the profile's `[env]` to give one provider key. The first run installs the agent into the
profile's `$HOME`, so it survives across runs without touching your real config.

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
  namespace from the same profile. The dep-installed tool is packed once into a shared read-only squashfs image that
  named instances bind from (the recipe's declared `[install] tool` dirs; a compile-time option, on by default;
  `HOLDFAST_SQUASHFS=OFF` keeps a copy per instance). A new instance starts with empty state of its own; nothing is
  ever copied from another identity.
- **Host mode** binds only the listed binaries and library files; **bundle mode** uses a private, hash-pinned Alpine or Debian userland.
- Reusable pieces live in `data/`: `profile/`, `lib/` (what a tool needs) and `os/` (an OS setup).
- **Network** is `none` by default; `pasta` is a private namespace with internet but no LAN (`allow` narrows it to listed hosts); `ivpn` forces a WireGuard tunnel.
- Every host path goes through a symlink-safe **policy** (`~/.ssh`, credentials, sockets, `$HOME`, `/` are refused).

## Documentation

| | |
|---|---|
| `docs/CONCEPTS.md` | profiles, userland modes, network, display, working tree, policy |
| `docs/PROFILE_REFERENCE.md` | every profile key |
| `docs/DATA.md` | `data/lib` and `data/os`, the per-OS library file lists, shared bundles |
| `docs/INTEGRATION.md` | using holdfast from another project or from an agent |
| `docs/SAFETY.md` · `docs/THREAT_MODEL.md` | what it protects, what it does not, exit codes |
| `docs/NETWORK.md` | the IVPN/WireGuard namespace and its kill switch |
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
