# Deferred work and known limitations

Things we know about and chose not to solve yet. Keep this honest: if something here gets fixed, delete it;
if a new gap is found, add it. Nothing here is a secret, and none of it should be claimed as done in the README.

## Not yet run (written and type-checked only)

The pasta mode, default seccomp filter, `libs = minimal` / `holdfast libs`, shared bundles, and the terminal
filter + pty proxy were written in an environment without a linker or `bwrap`. They need a real run:
`make config=release && ./bin/holdfast_tests`, `sh tests/e2e.sh`, `sh tests/e2e_tty.sh`, then interactive
checks (resize, Ctrl-C, mouse, exit) with `lazyvim` and `lazygit-dev`. Specific assumptions to confirm:

- pasta: the option set (`--config-net --no-map-gw -t/-u/-T/-U none --dns-forward`), that DNS works through the
  forwarder address (`192.0.2.53`), and that bwrap's `--unshare-user --uid/--gid` works nested inside pasta's user namespace.
- seccomp: example profiles that use a browser (`librewolf-vpn`) have not been checked against the default denylist.
- the terminal filter may drop a sequence some program legitimately needs; widen the allowlist in `src/ui/termfilter.cpp`
  only after checking the reply/side effects of that sequence.
- `--bridge` / `expose` against a real pasta: the tests stand in for it with a listener that hides itself the same way.
- `predep install` putting the man page and shell completions under `/usr/local/share`, and `predep uninstall` removing them.
- a rebuild of the three pyroclast recipes with their pinned hashes, and `--gpu` on a real card.

## Terminal

- **Hard kill of holdfast.** The pty proxy puts your terminal in raw mode and restores it on every normal and
  SIGTERM/SIGHUP exit. If holdfast itself is killed with `SIGKILL` (or crashes hard) nothing can restore it:
  the terminal stays raw and may keep mouse reporting or the alternate screen on. Fix it with `reset`
  (or `stty sane`). The sandbox dies with holdfast (`--die-with-parent`), so only the terminal state is affected.
- **Bidi controls in terminal output are not stripped.** Unicode has invisible "bidirectional" control characters
  (U+202A..U+202E and U+2066..U+2069, e.g. RIGHT-TO-LEFT OVERRIDE) that change the order in which text is *displayed*
  without changing the bytes. A hostile program could print a file name or command whose bytes are one thing but
  which looks like something else ("Trojan Source"). The clipboard bridge already strips them. The terminal filter does
  not, because most terminal emulators do not implement bidi at all, so the practical risk is low and stripping could
  mangle genuine right-to-left text. Revisit if a bidi-aware terminal is a target.
- **Misleading drawn text.** The filter controls escape sequences, not meaning: a sandboxed program can still print
  "Password:" or fake prompts.
- **Late replies.** The terminal's answers to allowed queries (DA, cursor position, ...) go to the sandboxed program.
  A reply that arrives after the program exited can still land in your shell; pending input is flushed on exit but
  cannot catch what is still in flight.

## Sandbox hardening

- **seccomp is a denylist**, not a syscall allowlist. It removes known-dangerous calls (`bpf`, `io_uring_*`, `mount`, ...)
  but the rest of the syscall surface stays reachable. `clone`, `clone3`, `unshare`, `setns`, `ptrace` are deliberately
  allowed. A real allowlist per profile class would be a separate project.
- **The sudo ticket is live for the whole VPN session.** holdfast revokes the ticket it created when it exits (`sudo -k`), but
  while the sandbox runs it keeps refreshing it, because teardown needs root. Other processes of yours in the same terminal
  session can use it during that time. Closing that window would need a small privileged helper that holds the rules and
  cleans up by itself, which is a bigger design than this.
- **VPN mode on hosts with their own nftables forward policy.** holdfast's host rules are `iptables` (the nft shim on most
  distros). Another table with `policy drop` on the forward hook can win over them; if the packets die on the host, the
  failure prints the exact `nft` rules to add (`docs/NETWORK.md`, "No handshake"), but holdfast does not add them itself. A
  native nftables backend (roadmap) would remove the guesswork. On one real host (Arch, whose stock config has such a chain)
  the packet counters showed the forwarding working anyway, so this is a diagnosis aid, not a known failure.
- **VPN mode has only been seen working on one host.** A failed run there turned out to be a stale WireGuard config (the server
  answered, WireGuard discarded the answers); with a fresh config the tunnel came up and the browser started. holdfast now says
  "config probably wrong or stale" and keeps the packet counters and kernel view behind `-v`. The sudo/pty fix and the DISPLAY fix
  that followed have not been re-run end to end.
- **Wayland is host-socket only.** `server = host` connects the sandbox to your real compositor when `WAYLAND_DISPLAY` is set (with consent), and `server = auto` does the same but keeps the X11 branch private (Xephyr). Still open: a nested
  private compositor (cage/weston/sway, a new `server =` value, the Xephyr equivalent), the `wp_security_context_v1` protocol so a compositor can mark the sandbox as
  restricted, and GPU access (`/dev/dri`, so software rendering is all a Wayland client gets today). The Wayland backend has only been
  seen starting a sandbox on a real compositor; the X11 one was only moved, not changed.
- **Camera and screen sharing are untested on real hardware.** The proxy rules were checked against the xdg-dbus-proxy source and
  the start/stop logic against a stand-in, not a live bus or portal. Without `/dev/dri` capture has to use shared memory.
- **pipeline video**: the importer package and `LD_LIBRARY_PATH` fix come from the package contents and a musl loading test;
  playback has not been seen working.
- **`net=host`** shares the host network namespace, including abstract unix sockets (X11, some D-Bus), whatever
  `display = none` says. Prefer `net=pasta`. pasta (and host) still reach the LAN.
- **GPU VRAM and reset cannot be bounded by cgroups.** `[gpu] mode = amdgpu` only shares the selected device nodes, but
  every process in the sandbox can use GPU memory/queues, exhaust VRAM, or hang the selected GPU (and the host
  amdgpu/amdkfd kernel driver remains in the trust boundary). `[limits]` caps host memory/CPU/pids only; there is no
  portable cgroup VRAM controller, so holdfast does not offer a fake `vram` key. Use a dedicated card or the planned
  microVM/VFIO path (`plans/microvm-gpu.md`) if GPU access must be contained.
- **Whitelisted binaries are a PATH allowlist, not an exec allowlist.** With `libs = full`, anything executable under
  `/usr/lib` can still be run by absolute path. `libs = minimal` narrows this; it does not prevent running a bound
  library directory's executables.
- **Policy deny-list is a deny-list.** It protects known credential paths and sockets; unknown ones are only protected
  by not being mounted. Extend with `[fs] deny`.
- **Clipboard.** Sanitised text still lands in your clipboard; a harmless-looking multi-line command is still a paste hazard.
- **`.git` guard** only covers repositories present at launch.

## Libraries and bundles

- **No per-OS file lists are shipped.** `data/os` has the Alpine bundle definition but no host file lists: the first
  minimal-libs run on a distro tells you to create one (`HOLDFAST_DATA=./data holdfast libs --refresh`). A list must be
  created on each supported distro/architecture and committed; CI should run `holdfast libs --check` per supported OS.
  Until then the shipped example profiles use `libs = full`.
- **The file list can still go stale, just in one place instead of in every profile.** After an upgrade
  `holdfast libs --check` shows a `+`/`-` diff and a run fails closed on a listed file that no longer exists. Open
  follow-up: a way to mark hand-added entries as intentional (today `libs --refresh` rescans and drops them; add the file
  to a lib's `paths`/`sonames` instead).
- Dependency analysis is `DT_NEEDED` only; anything loaded with `dlopen` must be declared in the lib's `paths`/`sonames`
  (see `data/lib/*.profile`). Toolchains (`gcc`, `rustc`, `cargo`, ...) need `libs = full`.
- The lib/os/profile files use the INI-style syntax; TOML is a later rename, not a redesign.
- Bundles are Alpine or Debian. Debian is x86_64 only, and its rootfs is pinned by URL and hash only (no signature check;
  apt verifies the packages). The `apt-get` install and its ownership-faking filter have not been run under a real bwrap yet.
- The Alpine tarball hash comes from the same mirror unless you pin `alpine_sha256` in the `data/os` file; GPG verification is not implemented.
- Dep recipes install into `$HOME`: the userland is read-only for them, so a write elsewhere fails (packages go in the
  `data/os` file). A recipe that needs a tool whose cache or output is not under `$HOME` or `/tmp` will fail until it is
  pointed there; this has not been tried with `go`, `cargo` or `git` under a real bwrap yet.
- A dep's stamp covers its recipe, not the userland it was built against: after `--refresh` rebuilds the userland (a new Go,
  say), already-installed deps are kept until their own recipe changes or you delete their stamp. `needs` only checks that
  a command exists, not its version.
- The `apk add` sandbox (writable userland, userns-root, network) runs without the default seccomp filter (the Debian
  install sandbox has it, plus ownership faking). Dep recipes do
  get the profile's filter, since they are ordinary runs. Adding it to `apk` needs a real run to see what it needs.
- The fetch/extract sandbox still uses host binaries (`curl tar gzip sha256sum`) with the host's `/usr/lib` mounted read-only.
  It sees none of your files, but it is not a minimal-libs sandbox.
- No bundle or purge command: to remove a userland or a profile's saved `$HOME`, delete its folder (`holdfast doctor`
  prints the data dir). Bundles are shared by `os`, so deleting `bundles/<os>/` affects every profile naming it.
- A changed `data/os` definition makes runs fail until `--refresh`; there is no incremental update (it re-extracts and
  reinstalls everything).
- Bundles installed by the earlier `bundle setup` layout (`profiles/<name>/rootfs`) are not migrated: the next run sets
  up a new one. A bundle profile needs `os = NAME` (the inline `[bundle]` version/packages keys are rejected), and
  `alpine_version` must be an exact release.

## Instances

- The tool image is built with `mksquashfs` and mounted with `squashfuse` (host-side FUSE) once per named-instance run;
  a host without `/dev/fuse` must rebuild with `HOLDFAST_SQUASHFS=OFF`. The feature is a compile-time option
  (`premake5 gmake --no-squashfs`), so the tools are only required by builds that use the image. The first run of any
  instance installs the tool and packs the image; only one such install happens per profile.
- A named instance's declared tool dirs (`[recipe] tool = …`) are read-only (the shared image). A tool that
  self-updates there (e.g. `claude update`) must be updated via `holdfast run --refresh PROFILE` (any instance:
  it reinstalls the tool and re-packs the image); there is no per-instance tool refresh. Each instance
  still owns its writable config/history state. Every shipped recipe installs into one or two `tool` dirs; a custom
  recipe that scatters its install into XDG dirs should either do the same or stay a per-instance install (no `tool`).
- Instances never copy state from another identity: each one starts empty (with squashfs the tool comes from the
  shared image). Creating an identity is just `holdfast run PROFILE@NAME` at any time, while others keep running; the
  per-home `flock` is the only limit (one sandbox per instance).
- The lock is `flock` on `<state>/lock`, so it assumes all instances live on a local filesystem that honours `flock`. It
  keeps two holdfast processes off one home, not a program started outside holdfast.
- `PROFILE@INSTANCE` is only split for `run`, `print`, `check`, `net-test` and `path`; `holdfast libs debian@12` keeps its `@`.

## Network allow list: why not a proxy (yet)

Decided December 2026. `[network] allow` is an nftables filter on **addresses** inside pasta's namespace. Rejected:

- **Routes only to the allowed addresses.** Not a boundary: a socket bound with `SO_BINDTODEVICE` (unprivileged) is sent
  "on link" when no route matches, and pasta carries it.
- **A filtering proxy** (sandbox with no network, a host-side CONNECT/SOCKS proxy on a unix socket). Stronger, but much
  more code in the trusted path, and git may need a relay inside the sandbox (the musl bundles cannot run a host binary).

Build the proxy if one of these starts to matter:

- **Raw host names**: wildcards (`*.githubusercontent.com`), or names whose addresses change within a session.
- **CDN limitation**: sites sharing an address with an allowed host are reachable.
- **TLS only**: `ports` limits TCP ports, not protocol; nothing checks that port 443 carries TLS or which name (SNI) it asks for.

A proxy would not stop uploads to an attacker's account on an allowed host either.

The default (no `allow`) is the internet minus private ranges and the host's subnets as they were at start: a network
joined later with public addresses is not covered. Userland setup (rootfs download, `apk`/`apt-get`) is not filtered yet.

Untested: the nft filter has only been unit-tested as text. It still needs a real run with `pasta` and `bwrap`,
including that pasta's child may load nftables rules on the host kernel (it fails closed if not).

## Recipes: what is not pinned

- `qwen4-35b-a3b` (Strata) installs unpinned Python packages (torch, transformers, ...), so a rebuild can bring in code nobody
  checked. Pinning needs one `pip-compile --generate-hashes` run on a machine with Python.
- The ROCm wheel hashes in `data/recipe/pyroclast/rocm-requirements.txt` were computed by us, because AMD publishes none: they
  prove "unchanged since 2027-01-01", not origin.
- `opencode` follows the latest release on purpose: a forced rebuild is how it is upgraded.

## Roadmap items still open

nftables backend, Wayland socket passthrough with security-context, TOML profiles,
overlayfs bundles, a CI pipeline that runs `predep check` / `predep e2e` (those stages are commented out in `predep.toml` for now).
