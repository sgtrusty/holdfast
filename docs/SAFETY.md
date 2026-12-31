# Safety notes (read these)

holdfast narrows what a program can reach; it is not a VM. Scope and assumptions are in `docs/THREAT_MODEL.md`, known
gaps in `docs/DEFERRED.md`. The things most worth knowing before you rely on it:

- `audio = pulse` or `audio = pipewire` exposes the **microphone** to every process in the sandbox.
- `[camera] mode = v4l2` lets every process in the sandbox switch your **webcam** on, with no prompt from the host.
- `[screencast] mode = portal` lets the sandbox *ask* to see your screen. Your desktop portal's picker is the gate: read it before you accept, and check that your portal backend does ask. Only the ScreenCast calls pass a filtering proxy (`xdg-dbus-proxy`); your session bus itself never enters the sandbox. The filter has not yet been tested against a live bus.
- `terminal = filter` (default): the sandbox runs on its own pty and its output is filtered, so it cannot write your clipboard (OSC 52; unless `[clipboard] mode = text`), forge titles/hyperlinks, or make your terminal type replies into your shell. TTY programs get a real controlling terminal and Ctrl-C works. `terminal = passthrough` falls back to `new_session` (blocks TIOCSTI, but Ctrl-C then reaches holdfast, not the program).
- `[clipboard] mode = text` lets the sandbox *set* your host clipboard (not read it). Control characters are stripped by default (`sanitize = yes`).
- `[clipboard] mode = image` additionally lets it *read an image* (PNG only, never text) from your host clipboard, on demand.
- The `.git` guard protects history and hooks of repos that exist at launch. It does not stop the sandbox from writing a hostile `Makefile`/`.envrc`/IDE task that *you* later run outside.
- Installing a bundle's packages (`apk add` or `apt-get`, writable userland, userns-root) and its `data/recipe` recipes (ordinary runs of the profile, with the network each recipe declares, usually `pasta`) trusts the packages in the `data/os` file and every command in the recipes you `use`.
- The Alpine hash comes from the same mirror as the tarball (integrity, not authenticity). Pin `alpine_sha256` in the `data/os` file for real supply-chain assurance.
- bwrap is not a VM: kernel bugs reachable through the syscall surface apply. A default seccomp denylist (`bpf`, `io_uring`, `mount`, `keyctl`, `userfaultfd`, `TIOCSTI`, ...) is on unless the profile says `seccomp = none` or supplies its own `.bpf`. It is a denylist, not a full syscall allowlist.
- `net = wireguard` uses `sudo` for the network setup only (see `docs/NETWORK.md`): the sandboxed program never has root, and holdfast revokes the sudo ticket it created when it exits. The ticket is live while the sandbox runs, because teardown needs it.
- There is deliberately **no `/etc/machine-id`** in the sandbox: it is a stable identifier for your install that sites and logs could use to recognise you. The cost is that GLib/DBus cannot start the session or accessibility bus (browsers log `Failed to create DBus proxy for org.a11y.Bus ... without a machine-id`), so **accessibility / screen-reader support is off** inside sandboxed GUI apps. If an app really needs one, bind a random fake: `[fs] ro = /path/to/random-id-file => /etc/machine-id`.
- A `server = host` display under Wayland makes the sandbox a client of your real compositor: other clients' windows and keystrokes stay out of reach by protocol design, but the compositor may offer privileged extensions (screen capture, virtual input) to it. the same under X11 is worse (every X client can see every other one). Prefer a nested display (`server = xephyr`) where it exists (X11 today), or `server = auto`, which uses the Wayland compositor when there is one and stays private on X11.
- `net = host` shares the host network namespace, including abstract unix sockets (e.g. X11). Prefer `net = pasta`.
  `[gpu] mode = amdgpu` rejects `mode = host` unless the profile explicitly sets `[gpu] allow_host_network = yes`.
- `[gpu] mode = amdgpu` passes real GPU compute devices to the sandbox: every process can use GPU memory/queues and
  reach the host `amdgpu`/`amdkfd` kernel driver. Treat such profiles as trusted code only; VRAM/reset cannot be bounded
  by cgroups, and a malicious workload can exhaust VRAM or hang the selected GPU. `[limits] memory/cpus/pids` caps the
  host CPU/RAM/process count through cgroup v2; `[limits] memlock = SIZE` (or the host config default) applies a finite
  `RLIMIT_MEMLOCK` to the sandbox child and requires the host hard limit to be at least that value (PAM/`limits.conf`
  or service manager; never "unlimited" by default, and `ulimit -l` cannot raise a finite hard limit). On a real
  interactive run below that hard limit, holdfast can offer a one-run `sudo -k prlimit`/`setpriv` fallback (asked only
  for the final sandbox, after builds; no cached sudo ticket is created or kept) that changes only the sandbox process
  tree; non-interactive runs still fail closed. `print`/`check`/`run`
  fail closed if cgroup limits are requested and neither a delegated cgroup v2 tree nor `systemd-run --user` is
  available. Full GPU isolation needs a microVM/VFIO profile (planned).
- Profiles and `data/recipe` recipes are trusted code: `wm` lines and recipe `run` lines are shell run for you. Never use one you did not read.

## Exit codes

`0` ok · `1` error · `2` usage · `3` refused by policy · `70` internal · otherwise the sandboxed command's exit code (`128+n` if killed by signal `n`).
