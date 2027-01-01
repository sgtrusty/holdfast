# Qwen4-35B-A3B on Strata-rdna3 (RDNA3 / gfx1100), in a host-mode sandbox with opt-in AMD GPU access.
#
# Prepare the model once (in a sandbox, no host Python) by running any profile that uses the artifact, e.g.:
#   holdfast run strata-qwen4 -- --help        # (or run this profile directly; the first run builds the artifact)
# The model artifact is built from the official Qwen/Qwen4-35B-A3B weights and mounted read-only at
# /artifacts/qwen4-35b-a3b.
#
# The Strata-rdna3 checkout is expected at ~/Strata-rdna3 with its build at build-q4lite/strata and its Python
# server environment in .venv (see docs/rdna3/QWEN4.md in the fork). It is mounted read-only at /opt/strata.
# Adjust the two [fs]/[env] paths if your checkout or Python version lives elsewhere.
#
# GPU access is opt-in and also requires the user to be in the render group plus the host kernel prerequisites:
# a finite RLIMIT_MEMLOCK hard limit at least the [limits] memlock value below (the launcher sets the child's
# soft+hard limit) and the two vm.* compaction sysctls at 0; holdfast checks and explains them on run.
[profile]
name        = strata-qwen4
description = Qwen4-35B-A3B on Strata-rdna3 (RDNA3, AMD GPU opt-in)
mode        = host
command     = /opt/strata/.venv/bin/python /opt/strata/serve/server.py --engine strata --config /artifacts/qwen4-35b-a3b/strata-qwen4.json --host 127.0.0.1 --port 8080
cwd         = none

[bin]
# The venv's python is a symlink to the host interpreter; bind its real target under the name the symlink uses.
allow = python3.13=$HOME/Strata-rdna3/.venv/bin/python

[fs]
libs = full
ro = $HOME/Strata-rdna3 => /opt/strata

[recipes]
use = qwen4-35b-a3b

[gpu]
mode = amdgpu
require_compaction_off = yes   # Strata on RDNA3 needs the vm.compact* sysctls at 0

[limits]
# Finite RLIMIT_MEMLOCK requested for the sandbox child; tune to VRAM/host RAM and keep the host hard limit (PAM
# limits.conf or service manager) at least this large. A host config default may narrow it, never a profile raise it.
memlock = 64G

[env]
set = PYTHONPATH=/opt/strata
set = STRATA_NO_ARENA_THP=1
# ROCm libraries from TheRock wheels in the fork's .venv (as in docs/rdna3/QWEN4.md).
set = LD_LIBRARY_PATH=/opt/strata/.venv/lib/python3.13/site-packages/_rocm_sdk_libraries_gfx110X_dgpu/lib:/opt/strata/.venv/lib/python3.13/site-packages/_rocm_sdk_core/lib

[network]
# The server listens on 127.0.0.1:8080 inside a private pasta namespace; only that one loopback port is forwarded
# to the host's 127.0.0.1:8080. No internet/LAN access and no host network namespace/abstract sockets are shared.
mode = pasta
internet = no
publish = 8080
