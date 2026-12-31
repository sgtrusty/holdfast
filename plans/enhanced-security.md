# Plan: enhanced security for network-published and GPU workloads

Status: **Phase 1 (network leak), Phase 2 (same-host GPU hardening) and the Phase 3 loopback-only service
publishing are implemented. Phase 3's optional Unix-socket publishing is not started (not needed by the current
server profiles). Phase 4 (microVM/VFIO) is still a design plan, nothing started.**

Phase 2 added `[limits] memory/cpus/pids` (cgroup v2 direct-delegation or `systemd-run --user --scope`, fail closed),
the `[gpu] allow_host_network` requirement, expanded `doctor` GPU checks, and trusted-code/VRAM warnings. This does not
create a kernel boundary; Phase 4 remains the only design that does.

The goal is to stop treating a sandbox that receives `/dev/kfd` (and a browser-reachable server) as if it were still
as isolated as a normal holdfast profile, and to give high-risk workloads a real kernel boundary instead of only
user-namespace/seccomp isolation.

## What is already true / already fixed

- GPU access is opt-in per profile (`[gpu] mode = amdgpu`) and never auto-enabled by config or `--gpu`.
- Only selected render nodes + `/dev/kfd` are bound; never `/dev/dri/card*` or `/sys`.
- Default selection exposes only one GPU; rank by sysfs VRAM, tie-break by render node; explicit selection fails
  closed; host preference lives in `~/.config/holdfast/config` (host-only, 0600, denied to sandboxes).
- **Network leak fixed (this change):** `network = host` is gone from the Pyroclast and Strata profiles. They now use
  `mode = pasta`, `internet = no`, and the new `[network] publish = PORT`, which maps **host `127.0.0.1:PORT` ->
  sandbox `127.0.0.1:PORT`** through pasta (`-t 127.0.0.1/PORT:127.0.0.1/PORT`) without sharing the host network
  namespace or host abstract sockets (X11, D-Bus, etc.). `--net=host` cannot be combined with `publish`.

This does **not** make GPU sharing safe against a GPU-driver/kernel exploit. That is Phase 4 (microVM/VFIO).

## Threat model

| Threat | Normal profile | `[gpu] amdgpu` same-host | Future VM/VFIO profile |
|---|---|---|---|
| Host files/process isolation | namespaces + mounts + policy | same | guest kernel + VM boundary |
| Host kernel compromised by GPU driver bug | no GPU exposed | **yes** (trusted code only) | guest kernel compromised; host VMM/IOMMU only |
| GPU DoS / VRAM exhaustion / reset | none | yes; needs resource limits | contained in VM |
| Host abstract sockets via network | `none`/`pasta` isolated | fixed by no `network = host` | guest has no host network |
| Side channels between GPU clients | n/a | possible | separate card or VM isolation |
| Pyroclast/model parser exploit | still sandboxed outside GPU | host GPU stack + host kernel reachable | contained in guest |

Non-goal: making direct `/dev/kfd` access safe for hostile code on the host kernel. There is no user-space sandbox
that can mediate the kernel driver safely.

## Phase 1 — Fix network exposure (done here)

1. Add `[network] publish = PORT ...` (pasta only, 1..65535, no address/wildcard syntax). Each entry becomes
   `-t 127.0.0.1/PORT:127.0.0.1/PORT`; default remains `-t none`; UDP remains `-u none`.
2. Keep `internet = no` on the server profiles (their models are pre-provisioned artifacts, so the page does not need
   to reach Hugging Face).
3. Remove `[network] mode = host` from `strata-qwen4`, `pyroclast-qwen4`, `pyroclast-mistral5`.
4. Tests: parse/reject `publish`, check pasta argv contains only loopback-forward specs, check dep_profile clears
   publish ports, shipped profiles resolve.
5. Docs: profile reference and README describe the loopback-only forward and the no-host-network default.

Residual risk: the page itself has no authentication; every local process on the host that can connect to
`127.0.0.1:PORT` can use it (same as any loopback service). If needed, a later option can bind a Unix socket or a
random loopback port, but it must not weaken to `0.0.0.0` by default.

## Phase 2 — Same-host GPU hardening (`[gpu]` mode, best effort) — implemented

These reduce accidental exposure and DoS; they are not a kernel boundary.

1. **Resource caps** around the sandbox process (implemented as `[limits]`):
   - `memory = SIZE`, `cpus = N`, `pids = N` are applied to the whole launch in a host-side cgroup v2 scope: a
     directly delegated child cgroup when the current cgroup exposes the needed controllers, otherwise
     `systemd-run --user --scope` with `MemoryMax=`/`CPUQuota=`/`TasksMax=`. If neither backend is available,
     `run`/`print`/`check` fail closed. Dep/artifact builds do not inherit the consumer's limits.
   - **VRAM check result:** standard kernels expose no usable DRM/VRAM cgroup controller; no fake `vram` profile key
     was added. Every GPU run warns that VRAM/device reset cannot be bounded and that a malicious workload can
     exhaust VRAM or hang the selected GPU; `doctor` reports this too.
   - GPU profiles warn when `[limits]` is empty, and document that host RAM/CPU/pids are then uncapped.
2. **GPU-only minimisation**:
   - `/sys`, `/dev/dri/card*`, display devices are not bound (covered by tests);
   - `[gpu] select` stays a narrowing choice and explicit selections fail closed; `/dev/kfd` access is verified with
     the user's primary/supplementary groups;
   - network defaults remain `none`; `pasta` + `publish = PORT` is the loopback path;
   - `[gpu] mode = amdgpu` + `[network] mode = host` is now a profile/validation error unless
     `[gpu] allow_host_network = yes` is explicitly set.
3. **Same-host profile defaults**:
   - `seccomp = default`, `disable_userns = yes`, `--cap-drop ALL` unchanged;
   - every GPU run warns trusted-code-only + unbounded VRAM; a host display alongside GPU also gets a warning;
   - shipped GPU profiles keep display/clipboard/SSH off and use pasta loopback publishing.
4. **Host prerequisites**: `doctor` now reports amdgpu driver / `/dev/kfd` / amdkfd visibility, per-device render-group
   access, memlock + compaction sysctls, IOMMU status (informational for future VFIO), cgroup-limit backend availability
   and the VRAM-limit limitation. Kernel/firmware/IOMMU update guidance is in `docs/PROFILE_REFERENCE.md` and
   `docs/SAFETY.md`.

Leave this mode available for trusted local use; it is the default fast path for Pyroclast/Strata because it avoids
a VM.

## Phase 3 — Narrow service exposure (done for loopback; Unix socket optional)

- Current `publish` only binds loopback; no host network namespace.
- Optional future: `publish = unix:/path` (or a session socket) for services that can speak HTTP over a Unix socket;
  requires a small in-sandbox proxy because Pyroclast/Strata listen on TCP. Not needed for the current fix.
- Never add `0.0.0.0`/LAN publishing implicitly; non-loopback publishing must be a separate explicit option with a
  warning and authentication guidance.

## Phase 4 — Real GPU isolation: microVM + VFIO passthrough

**This is the only design that removes the host's amdgpu/amdkfd kernel from the untrusted GPU workload's trust
boundary.** Consumer RX 7900 XTX has no usable SR-IOV, so the entire card is passed through. Host desktop stays on
the integrated GPU.

### VMM choice / “can we vendor a microVM?”

Evaluated options (Linux x86_64, KVM, VFIO GPU):

| Candidate | License | VFIO PCI passthrough | Footprint / notes | Verdict |
|---|---|---|---|---|
| **Cloud Hypervisor** | Apache-2.0 / BSD-3-Clause (dual, permissive) | **yes** (`--device path=/sys/bus/pci/devices/...`, VFIO cdev/iommufd by default; `--platform iommufd=off` fallback) | Rust, minimal cloud-focused VMM, 7.7 MB static x86_64 release `v55.0`, no host runtime deps; needs `/dev/kvm`, VFIO group/cdev | **Primary target** |
| QEMU `-M microvm` | GPLv2 | yes, mature `vfio-pci` | much larger device model/attack surface; available as distro package or artifact; more knobs | Fallback if Cloud Hypervisor misses a device/reset quirk |
| Firecracker | Apache-2.0 | **no** (virtio-only, no PCI device passthrough) | tiny, but cannot pass a GPU | Reject for GPU; could be used for CPU-only VMs later |
| libkrun/krunvm | Apache-2.0 | no VFIO GPU passthrough | container-oriented microVM | Reject |
| gVisor/user-space kernel | Apache-2.0 | no GPU driver support | syscall shim does not isolate host amdgpu | Reject |

Recommendation: **vendor Cloud Hypervisor as a pinned static artifact, not as source in git and not as a committed
binary**. Add `data/artifact/cloud-hypervisor.profile` that downloads the pinned release binary, verifies a pinned
SHA-256, and publishes it under `<data>/artifacts/cloud-hypervisor/`. Reasons:

- Cloud Hypervisor is permissively licensed and the x86_64 static binary is only ~7.7 MB; source contains many Rust
  crates and building/vendoring all of them in git is large and makes updates painful;
- a pinned artifact gives checksummed provisioning, no host Rust/C toolchain, and the same offline model as the
  Pyroclast/ROCm artifact;
- if reproducible source builds are required, add an alternative artifact recipe building from a pinned source
  tarball in the sandbox with `cargo`; keep the release-binary artifact as the default fast path;
- never silently fall back to an unverified binary or host-installed VMM.

VMM attack surface stays: Cloud Hypervisor is a host process parsing guest I/O. Minimise devices (no network, no
virtiofs, minimal disk/serial/vsock), run it as the unprivileged target user with no host files, keep it updated,
and treat a VM escape as a high-severity bug.

### Host setup and privilege scoping

VFIO setup needs host root, but only for a narrow, explicit step:

1. Preflight: `/dev/kvm` accessible to target user, IOMMU enabled, target GPU in an IOMMU group, `vfio_pci` loaded,
   all devices in the GPU's IOMMU group (GPU + HDMI audio) identified.
2. Bind the whole IOMMU group to `vfio-pci` and unbind `amdgpu` from that card. Prefer a persistent boot-time VFIO
   binding for the dedicated dGPU; optional helper via existing `sudo` path if bind/unbind is dynamic. iGPU remains
   on `amdgpu` for the desktop.
3. Do **not** give the VMM root. It receives only `/dev/kvm` and the VFIO group/cdev nodes (plus read-only guest
   image/artifact paths). No host network namespace; no host `/home`; no host GPU render nodes.
4. `doctor` reports VFIO/IOMMU readiness and refuses VM profiles when setup is incomplete. Guest driver/firmware stays
   inside the guest rootfs.

### Guest image and artifacts

- `data/artifact/guest-linux-...`: guest kernel + initramfs/minimal rootfs with the needed AMD firmware, `amdgpu`/
  `amdkfd`, ROCm userspace, and the workload (Pyroclast or Strata). Built in a sandbox from pinned sources/packages;
  no host Python/Rust/ROCm build tooling.
- Model files: mounted read-only into the guest as a block device or virtio-fs/9p **only** if the threat model accepts
  a shared filesystem implementation; safer is a read-only virtio-blk image or copied model files. No host home,
  no writeable host shares.
- Guest networking: none by default. The model server listens on guest loopback; expose it only through a virtual
  serial/vsock/Unix-socket bridge that holdfast starts and forwards to host `127.0.0.1` (reuse the Phase 1
  loopback-only policy; never host networking).

### VM profile / implementation shape

Proposed schema (names to settle during implementation):

```ini
[profile]
mode = vm                     # or [gpu] isolation = vm; VM profiles are their own launch path
command = ...                 # command inside the guest (or artifact-defined service)
[artifact]
# guest kernel/rootfs and workload image (data/artifact/...)
[gpu]
mode = amdgpu                 # selects the host PCI function(s) to pass through
# maybe pci = 0000:03:00.0  or use host GPU preference/select
[vm]
memory = 60G
cpus = 8
```

Implementation pieces:

1. `core/vm.{hpp,cpp}`: preflight and launch Cloud Hypervisor (argv only, no shell); RAII destructor kills/reaps the
   VMM, removes API sockets, and optionally restores VFIO binding if holdfast performed the bind.
2. Guest artifact resolution reuses `artifact_ensure` and the mounts must be read-only.
3. Service bridge: holdfast opens a host loopback listener (or accepts a Unix socket) and forwards to the guest's
   serial/vsock channel only when the profile asks for a published port; no host network namespace.
4. `doctor` / `check` fail closed if `/dev/kvm`, IOMMU/VFIO or guest artifacts are missing; never silently fall back
   to direct host GPU access.
5. Tests:
   - unit: profile parsing, VMM argv construction, no-network/no-host-path invariants, artifact stamping, cleanup
     RAII, refusal when VFIO is unavailable;
   - host e2e (gated, root/IOMMU/KVM/GPU): bind dGPU to vfio-pci, boot minimal guest, run `pyroclast probe`/Strata
     smoke, show host `amdgpu` is not bound to the dGPU, confirm guest has only the passed PCI function, confirm host
     browser reaches only the published loopback port, verify no host network/abstract sockets, kill VM mid-run and
     verify cleanup/GPU reset recovery;
   - negative: no GPU in guest unless VFIO passed; guest losing GPU cannot touch host `/dev/kfd`.
6. Documentation: `docs/SAFETY.md`/`docs/THREAT_MODEL.md` distinction between direct GPU and VM/VFIO; `docs/DATA.md`
   for vendored VMM/guest artifacts; migration of `pyroclast-*`/`strata-qwen4` to optional VM variants while keeping
   the trusted host-GPU variants explicit.

### Risks / open questions

- Cloud Hypervisor `iommufd` availability on the target kernel; fallback `--platform iommufd=off` / QEMU.
- GPU reset and HDMI audio functions in the same IOMMU group; VFIO group binding must include all and pass them
  together.
- Cloud Hypervisor static release SHA-256 pin/update policy (and whether to also offer source-build artifact).
- Guest boot time/overhead vs direct host GPU; keep model artifacts large and read-only; avoid double-copying tens of
  GB every start (read-once block image / share host page cache only if threat model permits).
- VMM itself is a host attack surface; minimal device set, no network/fs where possible, regular updates.

### Decisions recorded for the target host (working notes)

Target host context: **Artix Linux + dinit**, kernel `7.3.7-hardened1-1-hardened`, Wayland, no systemd/logind, no
Xorg/Xwayland. GPUs seen by the host (both on `amdgpu`):

- `0000:03:00.0` — Navi 31 Radeon RX 7900 XTX/XT/GRE (`1002:744c`, discrete dGPU, target for passthrough)
- `0000:14:00.0` — Granite Ridge Radeon 610M (`1002:13c0`, CPU iGPU, intended to stay on the host desktop)

`/dev/kvm` (mode `0666`, group `kvm`) and `/dev/vfio/vfio` are present. Confirmed first VM workload: **Pyroclast**
(self-contained Debian artifact, headless `--browser off`); Strata follows later. Guest base progression: **minimal
Debian 13 (glibc) with Debian kernel/firmware packages** first; an Artix guest can be considered next; a custom
minimal kernel built from source is far future only if needed. Artix guest/kernel work is deferred because Artix
rolling/musl/glibc, kernel/module packaging and ROCm compatibility would add pinning work for no first-step benefit.

- **Guest display/network:** the guest is headless; no host display socket, X11, or display device enters it. The host
  Wayland browser reaches only a loopback-published port through the guest bridge.
- **Guest storage layout (decided):** small base (~0.5–1.5 GiB: Debian kernel/firmware + modules, minimal
  Debian/glibc rootfs, initramfs/init) + **read-only block payloads (squashfs/EROFS images) attached as virtio-blk**
  mounted in the guest at `/artifacts/...` in the same layout the direct profiles use, so Pyroclast's existing launch
  script works unchanged. Artifacts stay directory-based for host direct profiles; VM profiles build separate
  read-only squashfs guest payload images (no host squashfuse/FUSE, no image-first artifact rewrite, no virtio-fs in
  the initial design). Read-only virtio-fs remains only a future opt-in if the duplicate model image later becomes
  too expensive. `$HOME` stays inside the guest on an ephemeral guest tmpfs by default (no host RAM image, no extra
  virtio-blk device); a disk-backed writable virtio-blk session file is only a future option if a workload needs more
  space than guest RAM. Passing a separate physical disk to the guest is not planned: it adds a second device/IOMMU
  attachment and does not reduce the guest-kernel compromise surface.
- **Host memlock policy (implementation pending):** do not require `RLIMIT_MEMLOCK = unlimited`. Add a host config
  default `[limits] memlock = SIZE` in `~/.config/holdfast/config` and an optional profile `[limits] memlock = SIZE`
  that can narrow/require the value. The host hard limit (PAM/limits.conf or service manager) must be >= the selected
  value; the launcher checks it and sets the child's `RLIMIT_MEMLOCK` before exec (soft+hard, without running the
  sandbox as root; privilege drop stays in `setpriv`). If the host hard limit is too low, fail with instructions for
  raising the hard limit via PAM/limits.conf/service manager, not the current incorrect `ulimit -l unlimited` advice
  (which cannot raise a finite hard limit). This supersedes the earlier "unlimited" requirement in Phase 2.
- **GPU/IOMMU selection (adaptive, not a user question):** discover from sysfs PCI class/vendor, `boot_vga`, and
  `iommu_group` symlinks. Prefer a non-`boot_vga` AMD dGPU when a `boot_vga` iGPU exists; pass the **whole IOMMU
  group** (GPU + HDMI audio and any other functions), never guess a BDF or partial group. A profile's `[gpu] select`
  can narrow to a specific PCI BDF but cannot make an unsafe topology safe. Refuse (fail closed) if the selected GPU
  is the only `boot_vga` display device unless dynamic bind/unbind is allowed for that session.
- **VFIO binding without systemd:** support both, installer/user preference:
  1. **Boot-time persistent** (recommended when the dGPU is not the host display): kernel cmdline
     `vfio-pci.ids=<all device IDs in the GPU IOMMU group>` (or modprobe `options vfio-pci ids=...` with the
     distro's initramfs ordering). No dinit participation is strictly needed for the cmdline approach; a dinit
     boot hook can replace the modprobe/initramfs route if desired. Ship `docs/` instructions + a check script/hook;
     holdfast itself never needs root for VFIO then.
  2. **Dynamic bind/unbind fallback** (default fallback when #1 is not configured): before launch, the launcher must
     say that persistent VFIO is not configured and explain how to set it up permanently (kernel cmdline / modprobe /
     initramfs / optional dinit hook) or for this session, then ask an interactive **y/N** before asking for root
     escalation (`sudo`) to bind the whole group to `vfio-pci`; non-interactive runs fail closed with instructions.
     A narrow privileged helper unbinds the whole group from `amdgpu`, restores it on RAII teardown, and refuses if
     the group contains the host's active display (`boot_vga`) device. VMM still runs unprivileged with only
     `/dev/kvm`, VFIO nodes, read-only guest/payload files; udev/group permissions replace logind.
- **cgroup limits on this host:** `systemd-run --user` is unavailable. `[limits]` works only with a directly
  delegated cgroup v2 subtree; otherwise it still fails closed when requested. Document the optional dinit cgroup v2
  delegation setup (no automatic hook required); do not silently bypass a requested limit.

### Trust boundary notes (to keep explicit)

- **Direct `[gpu]`:** workload syscalls + GPU ioctls reach the host kernel (`amdgpu`/`amdkfd`, seccomp is a denylist).
  A driver/kernel exploit compromises the host.
- **VM/VFIO:** workload syscalls hit the **guest** kernel; guest filesystem mounts (rootfs/squashfs/ext4 payloads) are
  parsed by the guest kernel, never mounted on the host. The host VMM opens payload files read-only and exposes them
  as virtio-blk; the guest supplies block sectors, not host mount/filesystem metadata.
- **Root and privileges:** root is needed only for one-time host setup (IOMMU/VFIO binding or udev permissions) or for
  the optional dynamic bind/unbind helper per run. Boot-time persistent VFIO needs no runtime root; the VMM and
  holdfast run as the user with `/dev/kvm` + VFIO nodes. Guest root stays inside the VM.
- **What still crosses the host boundary:** KVM, VFIO/IOMMU (`iommufd`/vfio-pci) and the VMM's device emulation
  (virtio-blk, virtio-vsock, serial). Keep the device set minimal, no NIC, no API socket where possible, no host `/home`
  or writable shares, run VMM unprivileged, and update the VMM/kernel. GPU firmware and device-reset behavior remain
  in the boundary; full IOMMU-group isolation is mandatory. Virtio-fs (if ever enabled) would add host `virtiofsd`
  parsing guest requests and is therefore opt-in, not the default.

### Steps to implement Phase 4 (recorded; not started)

0. Phase 2 follow-up before/alongside VM work: implement finite configurable memlock policy (host config default +
   profile `[limits] memlock = SIZE`; launcher sets child RLIMIT_MEMLOCK before exec; correct error/guidance; no
   runtime root for sandbox; update tests/docs).
1. Add pinned Cloud Hypervisor artifact recipe (`data/artifact/cloud-hypervisor.profile`, SHA-256 verified, no
   unverified fallback) and the minimal Debian guest base artifact (kernel/initramfs/base rootfs/firmware).
2. Add guest payload image build (runtime/ROCm squashfs/EROFS + model image) in the read-only `/artifacts/...` layout;
   prove a headless guest boots with no GPU passed through and only read-only payload inputs.
3. Add adaptive sysfs VFIO/IOMMU preflight + `doctor` checks (whole IOMMU group, `boot_vga`/display safety, `/dev/kvm`,
   `vfio-pci`, existing binding) and document both boot-time persistent setup (kernel cmdline/modprobe/dinit hook)
   and the default dynamic bind/unbind fallback helper.
4. Add unprivileged Cloud Hypervisor argv construction (`--device path=/sys/bus/pci/devices/...`, minimal devices,
   no NIC, no host fs, no API socket) with unit tests for no-network/no-host-path invariants and cleanup RAII.
5. Add the host `127.0.0.1` → vsock → guest loopback publish bridge with RAII cleanup.
6. Add `mode = vm` profile parsing/launch for Pyroclast, gated hardware e2e (boot, guest sees only the passed PCI
   function, no host `/dev/kfd`/network, loopback publish, kill/reset cleanup), docs/migration; keep direct `[gpu]`
   profiles as the explicit trusted fast path.

## Suggested order

1. Phase 1 network leak fix (done) + docs/tests.
2. Phase 2 same-host hardening and clear warnings; keep trusted direct-GPU profiles (done).
3. Build `cloud-hypervisor` pinned artifact and guest kernel/rootfs artifact; prove boot + VFIO passthrough on a
   dedicated 7900 XTX with iGPU desktop.
4. Add `mode = vm` profile path, loopback/vsock bridge, doctor checks, e2e; then document migration.
