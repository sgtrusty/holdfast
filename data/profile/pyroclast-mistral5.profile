# Pyroclast browser GUI with Mistral 5 Nano / NemoChonk Nano 95B A7B (original ggml-org MXFP4 GGUF + MTP draft +
# picture reader), in a private Debian userland.
#
# The Pyroclast binary (built from Rust in a sandbox), its ROCm userland libraries, Pillow and the Mistral 5 Nano GGUF
# set are provisioned as artifacts; the host only needs the amdgpu/amdkfd kernel driver and the opt-in [gpu] devices.
# The first run builds the artifacts (~60 GiB model download plus the build); then open http://127.0.0.1:8090 on the
# host ([network] publish forwards that one port; the sandbox does not share the host's network).
[profile]
name        = pyroclast-mistral5
description = Pyroclast browser GUI + Mistral 5 Nano / NemoChonk 95B GGUF (AMD RDNA3 opt-in, sandboxed binary/ROCm)
mode        = bundle
os          = debian-13-python
command     = /artifacts/pyroclast/launch ui --port 8090 --browser off
cwd         = none
# Debugging GPU/ROCm (hipInit errors, "no ROCm-capable device is detected", amdgpu_get_auth):
#   holdfast run pyroclast-mistral5 -- env HSAKMT_DEBUG_LEVEL=7 AMD_LOG_LEVEL=3 \
#       /artifacts/pyroclast/launch ui --port 8090 --browser off
# Check which libdrm/libhsa the sandbox resolves:
#   holdfast run pyroclast-mistral5 -- sh -c \
#       'ldd /artifacts/pyroclast/rocm/lib/libhsa-runtime64.so.1 | grep -E "drm|hsa"'
# Check devices/sysfs visible inside the sandbox:
#   holdfast run pyroclast-mistral5 -- sh -c \
#       'ls -l /dev/kfd /dev/dri /sys/dev/char/226:*/device/drm; cat /sys/dev/char/226:*/device/uevent'
# Multi-GPU KFD aperture shim check (no artifact rebuild, prints nodes/decisions):
#   scripts/rocm-gpu-filter-check.sh pyroclast-mistral5
# "RLIMIT_MEMLOCK ... below [limits] memlock" is the kernel's locked-memory limit, not RAM usage; interactive
# `holdfast run` may offer the sudo -k prlimit/setpriv fallback, while `holdfast print`/dry-run fails closed.

[recipes]
use = pyroclast mistral5-nano-gguf

[home]
user = sandbox
dirs = .local/share/pyroclast

[env]
set = PYROCLAST_ROCM=/artifacts/pyroclast/rocm
set = PYTHONPATH=/artifacts/pyroclast/pylib
set = LD_LIBRARY_PATH=/artifacts/pyroclast/rocm/lib:/artifacts/pyroclast/rocm/lib/rocm_sysdeps/lib:/artifacts/pyroclast/rocm/lib/host-math/lib
# Drop unexposed GPUs from KFD process apertures so libhsakmt SVM setup works on multi-GPU hosts.
set = LD_PRELOAD=/artifacts/pyroclast/rocm/lib/libhf_rocm_gpu_filter.so
# Pyroclast chooses the discrete card over the integrated one, then the largest VRAM card (lowest index on ties).
# The page has no GPU picker; to force one, set HIP_VISIBLE_DEVICES=<HIP index> here (or pass --gpu N to `serve`).

[gpu]
mode = amdgpu
require_compaction_off = yes   # refuse to start unless the two vm.compact* sysctls are 0 (see docs/PROFILE_REFERENCE.md)

[limits]
memlock = 64G

[network]
# The page (8090) and the model server's OpenAI API (8083, /v1) listen on 127.0.0.1 inside a private pasta namespace.
# publish forwards only the page to the host's 127.0.0.1:8090; expose = 8083 lets another sandbox reach the API with
# `holdfast run opencode --bridge pyroclast-mistral5:8083` (only while this profile is running) without exposing the
# API to host processes. Add 8083 to publish if you explicitly want host access to the API.
# Do not point programs at 8090: that is the page server, which refuses non-page requests (HTTP 403).
# No internet/LAN access and no host network namespace/abstract sockets are shared. The model is pre-provisioned by the
# recipe artifact, so the page needs no downloads. Start the model from the page first.
mode = pasta
internet = no
publish = 8090
expose = 8083
