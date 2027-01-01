# Threat model

**Protected asset:** your user's files, credentials, session (X/Wayland/D-Bus/keyring), network position and
clipboard — from the program inside the sandbox.

**Adversary:** the sandboxed program (supply-chain-compromised tool, hostile web page, LLM agent, curious
plugin) running as your uid, able to execute arbitrary code *inside* the sandbox.

| Threat | Mitigation | Residual risk |
|---|---|---|
| Read `~/.ssh`, tokens, browser profiles | Host mode: nothing is mounted unless listed; bundle: private fs. Policy deny-list on every user mount, symlink-resolved | A path you explicitly allow is readable |
| Mount `$HOME`, `/`, media roots by accident/trick | Sensitive-root + ancestor-exposure rules, exit 3 | |
| Run host binaries / find setuid helpers | Only whitelisted binaries exist; `--cap-drop ALL`; nested userns disabled (bwrap ≥ 0.8) | Allowed binaries and libs are real host code |
| Tamper with git history/hooks | `.git` entries re-bound read-only, un-renameable | Repos created *after* launch; hostile build files you later execute |
| Keystroke injection to the launching tty (TIOCSTI) | The sandbox gets its own pty as controlling terminal (`terminal = filter`, default); seccomp blocks `TIOCSTI`/`TIOCLINUX`; `--new-session` when not proxied | `terminal = passthrough` with `new_session = no` |
| Terminal escape sequences: clipboard write (OSC 52), title/hyperlink spoofing, reply injection (title reports), modes left on | Output filtered through an allowlist parser; modes reset on exit (see PROFILE_REFERENCE "Terminal filter") | Misleading *text* the program draws; bidi controls; `terminal = passthrough`; replies to allowed queries that arrive after exit |
| Network exfiltration | Default fresh empty netns | `host`/`wireguard` give network by design |
| A bridge (`expose` / `--bridge`) reaching the wrong service | A target is published only once its port is a listening socket of your user; the source checks the target's lease and that exact socket on every connection, so a reused port is refused | The endpoints are unauthenticated on 127.0.0.1: any local process can connect while they are up. A process of your own user is trusted, since it could write the bridge state itself |
| IP / DNS leak when VPN drops | Default-DROP firewall armed before tunnel, endpoint-only host NAT, tunnel DNS, IPv6 policy DROP | Needs correct host `iptables`; nft-only hosts rely on the iptables-nft shim; Docker's FORWARD chain ordering is handled by inserting at position 1 |
| Privilege escalation via VPN config | `PostUp`/hooks rejected; config copied; names validated before `rm -rf` | You still run wg-quick as root on a config you chose |
| Snoop/inject via X11 | Private Xephyr + random cookie (no host X) | `server = host` on X11 is full exposure (needs `allow_host = yes`); `server = auto` keeps the X11 branch private |
| Abuse of the host Wayland compositor | Wayland clients cannot read each other's windows or input by design; `server = host` (and the Wayland branch of `server = auto`) needs `allow_host = yes` | The compositor may offer privileged extensions (screen capture, virtual input) to any client; `wp_security_context_v1` is not used yet |
| Steal microphone | Off by default | `audio=pulse` / `audio=pipewire` exposes it to all processes |
| Clipboard sniffing | Without a display: one-way bridge by default; `mode = image` serves image/png only (text is never readable). Private Xephyr: its own clipboard | `[display] use = host` shares your real clipboard (read and write, every type), regardless of `[clipboard]`; with `mode = text` the sandbox can overwrite it; with `image` it can read a clipboard image |
| Fingerprinting | Fake identity/hostname, no machine-id, restricted fonts | Browser-level fingerprints remain |
| Tampered bundle download | HTTPS-only, sha256 verify, optional pin | Unpinned hash is same-origin; no GPG yet |
| Stale network state / leaked rules | Lock + tag sweep + RAII teardown + `net-cleanup` | `SIGKILL` of holdfast leaves state until next run/`net-cleanup` |
| Kernel / syscall-surface exploits | userns + caps dropped + pid/ipc/uts/cgroup ns + default seccomp denylist | seccomp is a denylist, not an allowlist; kernel 0-days are out of scope |
| GPU driver / kernel attack from `[gpu] mode = amdgpu` or `--gpu` | only `/dev/kfd` + selected render nodes + read-only KFD topology, CPU/cache system topology and selected GPUs' PCI sysfs dirs (never card* or the rest of /sys); GPU + host net rejected unless `allow_host_network = yes`; explicit trusted-code warning | No kernel boundary: the host amdgpu/amdkfd driver is reachable. Needs microVM/VFIO (planned) |
| GPU / workload resource exhaustion | `[limits] memory/cpus/pids` via delegated cgroup v2 or `systemd-run --user --scope`, fail closed when unavailable; GPU profiles warn when uncapped. `[limits] memlock` / host config default sets a finite child `RLIMIT_MEMLOCK` (never unlimited by default), requires host hard limit >= policy (or an explicit one-run `sudo prlimit` fallback that drops to the user before the sandbox), and bounds what the sandbox can lock | VRAM and GPU reset cannot be bounded by cgroups: a workload can exhaust VRAM or hang the GPU |
| Host network abstract sockets beside GPU | `[gpu] mode = amdgpu` + `[network] mode = host` is an error unless `[gpu] allow_host_network = yes` | Explicit override still shares the host network namespace |

**Out of scope:** a compromised host, malicious root, kernel 0-days, hardware attacks, covert timing channels.
