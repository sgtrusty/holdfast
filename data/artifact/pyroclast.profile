# Pyroclast v0.7.4 (Rust + HIP browser GUI / OpenAI server) built in a clean sandbox, with its ROCm runtime libraries
# and the Pillow picture decoder provisioned as part of the artifact. Nothing Rust or ROCm-userland is needed on the
# host; the host only needs the amdgpu/amdkfd kernel driver and /dev/kfd + /dev/dri/renderD* (holdfast's [gpu] mode).
#
# The artifact is built for gfx1100 (RX 7900 XTX/XT/GRE, Radeon PRO W7900) because 21 kernels x 13 chips takes long;
# rebuild with PYROCLAST_CHIPS in this recipe if you need another RDNA chip. ROCm comes from AMD's TheRock wheels
# (7.10.0a20251120, the version Strata's Linux/HIP setup uses); Pyroclast documents ROCm 10.2 as tested, so if a newer
# compiler/API is required bump ROCM_VERSION/ROCM_INDEX here.
[artifact]
name = pyroclast
description = Pyroclast 0.7.4 binary for gfx1100 + ROCm 7.10 runtime libraries + Pillow (browser GUI; no host Rust/ROCm userland)
os = debian-13-python
needs = python3 curl tar gcc cc ld

[network]
mode = pasta

[build]
run = export PATH="$HOME/.cargo/bin:$HOME/venv/bin:$PATH"
run = python3 -m venv "$HOME/venv"
run = "$HOME/venv/bin/pip" install --disable-pip-version-check --no-cache-dir --index-url https://rocm.nightlies.amd.com/v2/gfx110X-dgpu/ "rocm[libraries,devel]==7.10.0a20251120"
run = curl -fsSL --proto =https --tlsv1.2 --retry 3 -o "$HOME/rustup-init.sh" https://sh.rustup.rs
run = sh "$HOME/rustup-init.sh" -y --profile minimal --default-toolchain 1.100.0
run = mkdir -p "$HOME/pyroclast"
run = curl -fsSL --proto =https --tlsv1.2 --retry 3 -o "$HOME/pyroclast.tar.gz" https://github.com/AlienTekOrigin/Pyroclast/archive/refs/tags/v0.7.4.tar.gz
run = tar -xzf "$HOME/pyroclast.tar.gz" -C "$HOME/pyroclast" --strip-components=1
run = SDK=$("$HOME/venv/bin/rocm-sdk" path --root)
run = test -x "$SDK/llvm/bin/clang++"
run = cd "$HOME/pyroclast" && PATH="$HOME/.cargo/bin:$PATH" PYROCLAST_ROCM="$SDK" PYROCLAST_CHIPS=gfx1100 cargo build --release
run = mkdir -p "$ARTIFACT_DIR/bin" "$ARTIFACT_DIR/rocm/lib"
run = cp "$HOME/pyroclast/target/release/pyroclast" "$ARTIFACT_DIR/bin/pyroclast"
run = chmod 0755 "$ARTIFACT_DIR/bin/pyroclast"
run = for n in libamdhip64.so libhsa-runtime64.so libamd_comgr.so libhsa-amd-aqlprofile64.so librocprofiler-register.so librocm_kpack.so; do find "$SDK" "$HOME/venv" -name "$n*" -exec cp -a {} "$ARTIFACT_DIR/rocm/lib/" \; 2>/dev/null || true; done
run = SYSDEPS=$(find "$SDK" "$HOME/venv" -type d -name rocm_sysdeps 2>/dev/null | head -n 1); if [ -n "$SYSDEPS" ]; then cp -a "$SYSDEPS" "$ARTIFACT_DIR/rocm/lib/"; fi
run = ls "$ARTIFACT_DIR/rocm/lib"/libamdhip64.so* >/dev/null
run = "$HOME/venv/bin/pip" install --disable-pip-version-check --no-cache-dir --target "$ARTIFACT_DIR/pylib" Pillow
run = printf '%s\n' '#!/bin/sh' 'set -eu' 'R="${HOME:?}/.local/share/pyroclast"' 'mkdir -p "$R/bin" "$R/models"' 'cp /artifacts/pyroclast/bin/pyroclast "$R/bin/pyroclast.new"' 'chmod 0755 "$R/bin/pyroclast.new"' 'mv "$R/bin/pyroclast.new" "$R/bin/pyroclast"' 'for d in /artifacts/*; do' '  [ -d "$d" ] || continue' '  [ "$d" = /artifacts/pyroclast ] && continue' '  for f in "$d"/*; do' '    [ -e "$f" ] || continue' '    ln -sfn "$f" "$R/models/"' '  done' 'done' 'exec "$R/bin/pyroclast" "$@"' > "$ARTIFACT_DIR/launch"
run = chmod 0755 "$ARTIFACT_DIR/launch"
run = "$ARTIFACT_DIR/bin/pyroclast" --version
