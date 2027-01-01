# Pyroclast browser GUI with Qwen4-35B-A3B (Unsloth UD-Q4_K_XL GGUF), in a private Debian userland.
#
# The Pyroclast binary (built from Rust in a sandbox), its ROCm userland libraries, Pillow and the model GGUF are
# provisioned as artifacts; the host only needs the amdgpu/amdkfd kernel driver and the opt-in [gpu] devices.
# The first run builds the artifacts; then open http://127.0.0.1:8090 on the host (the page is not opened in the
# sandbox). The page and the model server run on 127.0.0.1; network = host is needed so your host browser can reach
# the page (holdfast warns about host abstract sockets; use --net=none for a strictly offline run of another command).
[profile]
name        = pyroclast-qwen4
description = Pyroclast browser GUI + Qwen4-35B-A3B GGUF (AMD RDNA3 opt-in, sandboxed binary/ROCm)
mode        = bundle
os          = debian-13-python
command     = /artifacts/pyroclast/launch ui --port 8090 --browser off
cwd         = none

[recipes]
use = pyroclast pyroclast-qwen4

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
# `holdfast run opencode --bridge pyroclast-qwen4:8083` (only while this profile is running) without exposing the API
# to host processes. Add 8083 to publish if you explicitly want host access to the API.
# Do not point programs at 8090: that is the page server, which refuses non-page requests (HTTP 403).
# No internet/LAN access and no host network namespace/abstract sockets are shared. The model is pre-provisioned by the
# recipe artifact, so the page needs no downloads. Start the model from the page first.
mode = pasta
internet = no
publish = 8090
expose = 8083
