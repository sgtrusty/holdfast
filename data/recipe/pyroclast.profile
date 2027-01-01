# Pyroclast v0.7.4 (Rust + HIP browser GUI / OpenAI server) built in a clean sandbox, with its ROCm runtime libraries
# and the Pillow picture decoder provisioned as part of the artifact. Nothing Rust or ROCm-userland is needed on the
# host; the host only needs the amdgpu/amdkfd kernel driver and /dev/kfd + /dev/dri/renderD* (holdfast's [gpu] mode).
#
# The artifact is built for gfx1100 (RX 7900 XTX/XT/GRE, Radeon PRO W7900) because 21 kernels x 13 chips takes long;
# rebuild with PYROCLAST_CHIPS in this recipe if you need another RDNA chip. ROCm comes from AMD's TheRock wheels
# (7.10.0a20251120, the version Strata's Linux/HIP setup uses); Pyroclast documents ROCm 10.2 as tested, so if a newer
# compiler/API is required change data/recipe/pyroclast/rocm-requirements.txt.
#
# Everything downloaded is checked against a hash kept in this repository before it is used: the source, rustup-init, the
# ROCm wheels and the Python packages. The one link that is not: rustup takes the hashes of the (fixed) 1.100.0 toolchain
# from static.rust-lang.org itself. Pyroclast has no external crates, and --locked keeps it that way.
[recipe]
shared = yes
cache = yes
name = pyroclast
description = Pyroclast 0.7.4 binary for gfx1100 + ROCm 7.10 runtime libraries + Pillow (browser GUI; no host Rust/ROCm userland)
os = debian-13-python
needs = python3 curl tar gcc cc ld ldd awk grep sha256sum

[network]
mode = pasta

[build]
# Source files from data/recipe/pyroclast/ are copied into the build $HOME and hashed into the recipe stamp.
files = hf_rocm_gpu_filter.c rocm-requirements.txt python-requirements.txt
run = export PATH="$CARGO_HOME/bin:$HOME/venv/bin:$PATH"
run = python3 -m venv "$HOME/venv"
# --no-build-isolation: the rocm sdist is built with the setuptools installed here, not one pip fetches unchecked.
run = "$HOME/venv/bin/pip" install --disable-pip-version-check --require-hashes --no-deps --only-binary :all: -r "$HOME/python-requirements.txt"
run = "$HOME/venv/bin/pip" install --disable-pip-version-check --require-hashes --no-deps --no-build-isolation -r "$HOME/rocm-requirements.txt"
run = curl -fsSL --proto =https --tlsv1.2 --retry 3 -o "$HOME/rustup-init" https://static.rust-lang.org/rustup/archive/1.29.4/x86_64-unknown-linux-gnu/rustup-init
run = echo "dd881cd289f588cae10e098b675fe77e2dc66cba7246a2ef2381f33a0f363c13  $HOME/rustup-init" | sha256sum -c -
run = chmod 0755 "$HOME/rustup-init"
run = "$HOME/rustup-init" -y --profile minimal --default-toolchain 1.100.0
run = mkdir -p "$HOME/pyroclast"
run = curl -fsSL --proto =https --tlsv1.2 --retry 3 -o "$HOME/pyroclast.tar.gz" https://github.com/AlienTekOrigin/Pyroclast/archive/refs/tags/v0.7.4.tar.gz
run = echo "def5d54d47f1c38ed0dce0165c03d70d04f539bdb7b757771a0bc3cbeefa90cf  $HOME/pyroclast.tar.gz" | sha256sum -c -
run = tar -xzf "$HOME/pyroclast.tar.gz" -C "$HOME/pyroclast" --strip-components=1
run = SDK=$("$HOME/venv/bin/rocm-sdk" path --root)
run = test -x "$SDK/llvm/bin/clang++"
run = cd "$HOME/pyroclast" && PATH="$CARGO_HOME/bin:$PATH" PYROCLAST_ROCM="$SDK" PYROCLAST_CHIPS=gfx1100 cargo build --release --locked
run = mkdir -p "$ARTIFACT_DIR/bin" "$ARTIFACT_DIR/rocm/lib"
run = cp "$HOME/pyroclast/target/release/pyroclast" "$ARTIFACT_DIR/bin/pyroclast"
run = chmod 0755 "$ARTIFACT_DIR/bin/pyroclast"
# Copy the runtime package tree (_rocm_sdk_core/lib), not the devel tree: the devel wheel's libamdhip64.so*
# and friends are links back into core, and core also carries the private rocm_sysdeps/lib and host-math/lib
# dependency directories. Dereference (-L) so no relative symlink leaves a dangling library in /artifacts.
run = CORE=$(find "$HOME/venv" -type d -path '*/_rocm_sdk_core/lib' 2>/dev/null | head -n 1); test -n "$CORE"; cp -aL "$CORE/." "$ARTIFACT_DIR/rocm/lib/"
# Some comgr/CLR versions split a small loader library into the devel tree; pull any still-unresolved NEEDED
# library from the venv until ldd is clean, then fail the build instead of publishing a broken runtime.
run = LIB="$ARTIFACT_DIR/rocm/lib"; LP="$LIB:$LIB/rocm_sysdeps/lib:$LIB/host-math/lib"; for i in 1 2 3; do miss=$(LD_LIBRARY_PATH="$LP" ldd "$LIB/libamdhip64.so.7" 2>/dev/null | awk '/not found/ {print $1}'); [ -z "$miss" ] && break; for n in $miss; do find "$HOME/venv" -name "$n" -exec cp -Lf {} "$LIB/" \; -quit; done; done
run = LIB="$ARTIFACT_DIR/rocm/lib"; LP="$LIB:$LIB/rocm_sysdeps/lib:$LIB/host-math/lib"; test -f "$LIB/libamdhip64.so.7" -a -f "$LIB/libamd_comgr.so.3" -a -f "$LIB/libamd_comgr_loader.so.1"; LD_LIBRARY_PATH="$LP" ldd "$LIB/libamdhip64.so.7" > "$HOME/ldd.txt"; ! grep -q 'not found' "$HOME/ldd.txt"
# Multi-GPU hosts: libhsakmt builds SVM policy for every KFD process aperture returned by the kernel, including GPUs
# whose render node holdfast does not expose, and fails on the first one it cannot bind. Preload a tiny ioctl shim
# that drops unexposed GPUs from both the NEW and deprecated GET_PROCESS_APERTURES ioctls, preserving the single-GPU
# sandbox boundary. The shim source is data/recipe/pyroclast/hf_rocm_gpu_filter.c.
run = gcc -shared -fPIC -O2 -Wall -Wextra -Werror -o "$ARTIFACT_DIR/rocm/lib/libhf_rocm_gpu_filter.so" "$HOME/hf_rocm_gpu_filter.c"
run = chmod 0755 "$ARTIFACT_DIR/rocm/lib/libhf_rocm_gpu_filter.so"
run = grep '^Pillow==' "$HOME/python-requirements.txt" > "$HOME/pillow.txt"
run = "$HOME/venv/bin/pip" install --disable-pip-version-check --require-hashes --no-deps --only-binary :all: --target "$ARTIFACT_DIR/pylib" -r "$HOME/pillow.txt"
run = printf '%s\n' '#!/bin/sh' 'set -eu' 'R="${HOME:?}/.local/share/pyroclast"' 'mkdir -p "$R/bin" "$R/models"' 'cp /artifacts/pyroclast/bin/pyroclast "$R/bin/pyroclast.new"' 'chmod 0755 "$R/bin/pyroclast.new"' 'mv "$R/bin/pyroclast.new" "$R/bin/pyroclast"' 'for d in /artifacts/*; do' '  [ -d "$d" ] || continue' '  [ "$d" = /artifacts/pyroclast ] && continue' '  for f in "$d"/*; do' '    [ -e "$f" ] || continue' '    ln -sfn "$f" "$R/models/"' '  done' 'done' 'exec "$R/bin/pyroclast" "$@"' > "$ARTIFACT_DIR/launch"
run = chmod 0755 "$ARTIFACT_DIR/launch"
run = LIB="$ARTIFACT_DIR/rocm/lib"; LP="$LIB:$LIB/rocm_sysdeps/lib:$LIB/host-math/lib"; LD_LIBRARY_PATH="$LP" "$ARTIFACT_DIR/bin/pyroclast" --version
