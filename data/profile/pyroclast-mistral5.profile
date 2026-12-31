# Pyroclast browser GUI with Mistral 5 Nano / NemoChonk Nano 95B A7B (original ggml-org MXFP4 GGUF + MTP draft +
# picture reader), in a private Debian userland.
#
# The Pyroclast binary (built from Rust in a sandbox), its ROCm userland libraries, Pillow and the Mistral 5 Nano GGUF
# set are provisioned as artifacts; the host only needs the amdgpu/amdkfd kernel driver and the opt-in [gpu] devices.
# The first run builds the artifacts (~60 GiB model download plus the build); then open http://127.0.0.1:8090 on the
# host. network = host lets your host browser reach the loopback page; holdfast warns about host abstract sockets.
[profile]
name        = pyroclast-mistral5
description = Pyroclast browser GUI + Mistral 5 Nano / NemoChonk 95B GGUF (AMD RDNA3 opt-in, sandboxed binary/ROCm)
mode        = bundle
os          = debian-13-python
command     = /artifacts/pyroclast/launch ui --port 8090 --browser off
cwd         = none

[artifacts]
use = pyroclast mistral5-nano-gguf

[home]
user = sandbox
dirs = .local/share/pyroclast

[env]
set = PYROCLAST_ROCM=/artifacts/pyroclast/rocm
set = PYTHONPATH=/artifacts/pyroclast/pylib
set = LD_LIBRARY_PATH=/artifacts/pyroclast/rocm/lib:/artifacts/pyroclast/rocm/lib/rocm_sysdeps
# Pyroclast chooses the discrete card over the integrated one, then the largest VRAM card (lowest index on ties).
# The page has no GPU picker; to force one, set HIP_VISIBLE_DEVICES=<HIP index> here (or pass --gpu N to `serve`).

[gpu]
mode = amdgpu

[limits]
memlock = 64G

[network]
# The page and model server listen on 127.0.0.1:8090 inside a private pasta namespace; only that one loopback
# port is forwarded to the host's 127.0.0.1:8090. No internet/LAN access and no host network namespace/abstract
# sockets are shared. The model is pre-provisioned by the artifact, so the page needs no downloads.
mode = pasta
internet = no
publish = 8090
