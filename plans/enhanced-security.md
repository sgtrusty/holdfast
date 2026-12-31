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

## Suggested order

1. Phase 1 network leak fix (done) + docs/tests.
2. Phase 2 same-host hardening and clear warnings; keep trusted direct-GPU profiles (done).
3. Build `cloud-hypervisor` pinned artifact and guest kernel/rootfs artifact; prove boot + VFIO passthrough on a
   dedicated 7900 XTX with iGPU desktop.
4. Add `mode = vm` profile path, loopback/vsock bridge, doctor checks, e2e; then document migration.
