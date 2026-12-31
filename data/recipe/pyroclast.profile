# Pyroclast v0.7.4 (Rust + HIP browser GUI / OpenAI server) built in a clean sandbox, with its ROCm runtime libraries
# and the Pillow picture decoder provisioned as part of the artifact. Nothing Rust or ROCm-userland is needed on the
# host; the host only needs the amdgpu/amdkfd kernel driver and /dev/kfd + /dev/dri/renderD* (holdfast's [gpu] mode).
#
# The artifact is built for gfx1100 (RX 7900 XTX/XT/GRE, Radeon PRO W7900) because 21 kernels x 13 chips takes long;
# rebuild with PYROCLAST_CHIPS in this recipe if you need another RDNA chip. ROCm comes from AMD's TheRock wheels
# (7.10.0a20251120, the version Strata's Linux/HIP setup uses); Pyroclast documents ROCm 10.2 as tested, so if a newer
# compiler/API is required bump ROCM_VERSION/ROCM_INDEX here.
[recipe]
shared = yes
cache = yes
name = pyroclast
description = Pyroclast 0.7.4 binary for gfx1100 + ROCm 7.10 runtime libraries + Pillow (browser GUI; no host Rust/ROCm userland)
os = debian-13-python
needs = python3 curl tar gcc cc ld ldd awk grep

[network]
mode = pasta

[build]
run = export PATH="$CARGO_HOME/bin:$HOME/venv/bin:$PATH"
run = python3 -m venv "$HOME/venv"
run = "$HOME/venv/bin/pip" install --disable-pip-version-check --index-url https://rocm.nightlies.amd.com/v2/gfx110X-dgpu/ "rocm[libraries,devel]==7.10.0a20251120"
run = curl -fsSL --proto =https --tlsv1.2 --retry 3 -o "$HOME/rustup-init.sh" https://sh.rustup.rs
run = sh "$HOME/rustup-init.sh" -y --profile minimal --default-toolchain 1.100.0
run = mkdir -p "$HOME/pyroclast"
run = curl -fsSL --proto =https --tlsv1.2 --retry 3 -o "$HOME/pyroclast.tar.gz" https://github.com/AlienTekOrigin/Pyroclast/archive/refs/tags/v0.7.4.tar.gz
run = tar -xzf "$HOME/pyroclast.tar.gz" -C "$HOME/pyroclast" --strip-components=1
run = SDK=$("$HOME/venv/bin/rocm-sdk" path --root)
run = test -x "$SDK/llvm/bin/clang++"
run = cd "$HOME/pyroclast" && PATH="$CARGO_HOME/bin:$PATH" PYROCLAST_ROCM="$SDK" PYROCLAST_CHIPS=gfx1100 cargo build --release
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
# sandbox boundary.
run = python3 -c 'import base64,sys; open(sys.argv[1],"wb").write(base64.b64decode(sys.argv[2]))' "$HOME/hf_rocm_gpu_filter.c" 'Ly8gQ29tcGF0aWJpbGl0eSBzaGltIGZvciBST0NtIG9uIGEgbXVsdGktR1BVIGhvc3Qgd2hlbiBob2xkZmFzdCBleHBvc2VzIG9ubHkgc2VsZWN0ZWQgcmVuZGVyIG5vZGVzLgovLyBsaWJoc2FrbXQncyBTVk0gc2V0dXAgaXRlcmF0ZXMgZXZlcnkgS0ZEIHByb2Nlc3MgYXBlcnR1cmUgcmV0dXJuZWQgYnkgdGhlIGtlcm5lbCAoaW5jbHVkaW5nIEdQVXMgd2hvc2UKLy8gL2Rldi9kcmkvcmVuZGVyRCogaXMgbm90IGluIHRoZSBzYW5kYm94KSBhbmQgZmFpbHMgb24gdGhlIGZpcnN0IG9uZSBpdCBjYW5ub3QgYmluZCB0byBhIERSTSByZW5kZXIgbm9kZS4KLy8gRmlsdGVyIGJvdGggdGhlIE5FVyBhbmQgZGVwcmVjYXRlZCBHRVRfUFJPQ0VTU19BUEVSVFVSRVMgaW9jdGxzIGRvd24gdG8gR1BVcyB3aG9zZSByZW5kZXIgbm9kZSBleGlzdHMgaGVyZS4KI2RlZmluZSBfR05VX1NPVVJDRQojaW5jbHVkZSA8ZGlyZW50Lmg+CiNpbmNsdWRlIDxzdGRhcmcuaD4KI2luY2x1ZGUgPHN0ZGludC5oPgojaW5jbHVkZSA8c3RkaW8uaD4KI2luY2x1ZGUgPHN0cmluZy5oPgojaW5jbHVkZSA8c3lzL3N5c2NhbGwuaD4KI2luY2x1ZGUgPHVuaXN0ZC5oPgoKc3RydWN0IGtmZF9wcm9jZXNzX2RldmljZV9hcGVydHVyZXMgewogICAgdWludDY0X3QgbGRzX2Jhc2UsIGxkc19saW1pdCwgc2NyYXRjaF9iYXNlLCBzY3JhdGNoX2xpbWl0LCBncHV2bV9iYXNlLCBncHV2bV9saW1pdDsKICAgIHVpbnQzMl90IGdwdV9pZCwgcGFkOwp9OwpzdHJ1Y3Qga2ZkX2lvY3RsX2dldF9wcm9jZXNzX2FwZXJ0dXJlc19uZXdfYXJncyB7CiAgICB1aW50NjRfdCBrZmRfcHJvY2Vzc19kZXZpY2VfYXBlcnR1cmVzX3B0cjsKICAgIHVpbnQzMl90IG51bV9vZl9ub2RlcywgcGFkOwp9OwpzdHJ1Y3Qga2ZkX2lvY3RsX2dldF9wcm9jZXNzX2FwZXJ0dXJlc19hcmdzIHsKICAgIHN0cnVjdCBrZmRfcHJvY2Vzc19kZXZpY2VfYXBlcnR1cmVzIHByb2Nlc3NfYXBlcnR1cmVzWzddOwogICAgdWludDMyX3QgbnVtX29mX25vZGVzLCBwYWQ7Cn07CiNkZWZpbmUgSEZfSU9DKGRpciwgdHlwZSwgbnIsIHNpemUpICgoKGRpcikgPDwgMzApIHwgKChzaXplKSA8PCAxNikgfCAoKHR5cGUpIDw8IDgpIHwgKG5yKSkKI2RlZmluZSBBTURLRkRfSU9DX0dFVF9QUk9DRVNTX0FQRVJUVVJFUyBcCiAgICBIRl9JT0MoMiwgJ0snLCAweDA2LCBzaXplb2Yoc3RydWN0IGtmZF9pb2N0bF9nZXRfcHJvY2Vzc19hcGVydHVyZXNfYXJncykpCiNkZWZpbmUgQU1ES0ZEX0lPQ19HRVRfUFJPQ0VTU19BUEVSVFVSRVNfTkVXIFwKICAgIEhGX0lPQygzLCAnSycsIDB4MTQsIHNpemVvZihzdHJ1Y3Qga2ZkX2lvY3RsX2dldF9wcm9jZXNzX2FwZXJ0dXJlc19uZXdfYXJncykpCgpzdGF0aWMgaW50IGV4cG9zZWQodWludDMyX3QgZ3B1X2lkKSB7CiAgICBESVIgKmQgPSBvcGVuZGlyKCIvc3lzL2RldmljZXMvdmlydHVhbC9rZmQva2ZkL3RvcG9sb2d5L25vZGVzIik7CiAgICBpZiAoIWQpIHJldHVybiAxOwogICAgaW50IGZvdW5kID0gMCwgb2sgPSAxOwogICAgc3RydWN0IGRpcmVudCAqZTsKICAgIHdoaWxlICgoZSA9IHJlYWRkaXIoZCkpKSB7CiAgICAgICAgaWYgKGUtPmRfbmFtZVswXSA8ICcwJyB8fCBlLT5kX25hbWVbMF0gPiAnOScpIGNvbnRpbnVlOwogICAgICAgIGNoYXIgcGF0aFs1MTJdOwogICAgICAgIHNucHJpbnRmKHBhdGgsIHNpemVvZiBwYXRoLCAiL3N5cy9kZXZpY2VzL3ZpcnR1YWwva2ZkL2tmZC90b3BvbG9neS9ub2Rlcy8lcy9ncHVfaWQiLCBlLT5kX25hbWUpOwogICAgICAgIEZJTEUgKmYgPSBmb3BlbihwYXRoLCAiciIpOwogICAgICAgIHVuc2lnbmVkIGdpZCA9IDA7CiAgICAgICAgaWYgKCFmKSBjb250aW51ZTsKICAgICAgICBpbnQgZ290ID0gZnNjYW5mKGYsICIldSIsICZnaWQpID09IDE7CiAgICAgICAgZmNsb3NlKGYpOwogICAgICAgIGlmICghZ290IHx8IGdpZCAhPSBncHVfaWQpIGNvbnRpbnVlOwogICAgICAgIGZvdW5kID0gMTsKICAgICAgICBvayA9IDA7CiAgICAgICAgc25wcmludGYocGF0aCwgc2l6ZW9mIHBhdGgsICIvc3lzL2RldmljZXMvdmlydHVhbC9rZmQva2ZkL3RvcG9sb2d5L25vZGVzLyVzL3Byb3BlcnRpZXMiLCBlLT5kX25hbWUpOwogICAgICAgIGYgPSBmb3BlbihwYXRoLCAiciIpOwogICAgICAgIGlmIChmKSB7CiAgICAgICAgICAgIGNoYXIgbGluZVsyNTZdOwogICAgICAgICAgICB1bnNpZ25lZCBtaW5vciA9IDA7CiAgICAgICAgICAgIHdoaWxlIChmZ2V0cyhsaW5lLCBzaXplb2YgbGluZSwgZikpCiAgICAgICAgICAgICAgICBpZiAoc3NjYW5mKGxpbmUsICJkcm1fcmVuZGVyX21pbm9yICV1IiwgJm1pbm9yKSA9PSAxKSBicmVhazsKICAgICAgICAgICAgZmNsb3NlKGYpOwogICAgICAgICAgICBpZiAobWlub3IpIHsKICAgICAgICAgICAgICAgIGNoYXIgZGV2WzY0XTsKICAgICAgICAgICAgICAgIHNucHJpbnRmKGRldiwgc2l6ZW9mIGRldiwgIi9kZXYvZHJpL3JlbmRlckQldSIsIG1pbm9yKTsKICAgICAgICAgICAgICAgIG9rID0gYWNjZXNzKGRldiwgUl9PSyB8IFdfT0spID09IDA7CiAgICAgICAgICAgIH0KICAgICAgICB9CiAgICAgICAgYnJlYWs7CiAgICB9CiAgICBjbG9zZWRpcihkKTsKICAgIHJldHVybiBmb3VuZCA/IG9rIDogMTsKfQoKc3RhdGljIHZvaWQgZmlsdGVyX2FwZXJ0dXJlcyhzdHJ1Y3Qga2ZkX3Byb2Nlc3NfZGV2aWNlX2FwZXJ0dXJlcyAqYXJyLCB1aW50MzJfdCAqbnVtKSB7CiAgICB1aW50MzJfdCBuID0gKm51bSwgb3V0ID0gMDsKICAgIGZvciAodWludDMyX3QgaSA9IDA7IGkgPCBuOyBpKyspIHsKICAgICAgICBpZiAoZXhwb3NlZChhcnJbaV0uZ3B1X2lkKSkgewogICAgICAgICAgICBpZiAob3V0ICE9IGkpIGFycltvdXRdID0gYXJyW2ldOwogICAgICAgICAgICBvdXQrKzsKICAgICAgICB9CiAgICB9CiAgICAqbnVtID0gb3V0Owp9CgppbnQgaW9jdGwoaW50IGZkLCB1bnNpZ25lZCBsb25nIHJlcSwgLi4uKSB7CiAgICB2YV9saXN0IGFwOwogICAgdmFfc3RhcnQoYXAsIHJlcSk7CiAgICB2b2lkICphcmcgPSB2YV9hcmcoYXAsIHZvaWQgKik7CiAgICB2YV9lbmQoYXApOwogICAgbG9uZyByID0gc3lzY2FsbChTWVNfaW9jdGwsIGZkLCByZXEsICh1bnNpZ25lZCBsb25nKWFyZyk7CiAgICBpZiAociA9PSAwICYmIGFyZyAmJiByZXEgPT0gQU1ES0ZEX0lPQ19HRVRfUFJPQ0VTU19BUEVSVFVSRVNfTkVXKSB7CiAgICAgICAgc3RydWN0IGtmZF9pb2N0bF9nZXRfcHJvY2Vzc19hcGVydHVyZXNfbmV3X2FyZ3MgKmEgPSBhcmc7CiAgICAgICAgaWYgKGEtPmtmZF9wcm9jZXNzX2RldmljZV9hcGVydHVyZXNfcHRyICYmIGEtPm51bV9vZl9ub2RlcyA+IDApIHsKICAgICAgICAgICAgc3RydWN0IGtmZF9wcm9jZXNzX2RldmljZV9hcGVydHVyZXMgKmFyciA9CiAgICAgICAgICAgICAgICAoc3RydWN0IGtmZF9wcm9jZXNzX2RldmljZV9hcGVydHVyZXMgKikodWludHB0cl90KWEtPmtmZF9wcm9jZXNzX2RldmljZV9hcGVydHVyZXNfcHRyOwogICAgICAgICAgICBmaWx0ZXJfYXBlcnR1cmVzKGFyciwgJmEtPm51bV9vZl9ub2Rlcyk7CiAgICAgICAgfQogICAgfSBlbHNlIGlmIChyID09IDAgJiYgYXJnICYmIHJlcSA9PSBBTURLRkRfSU9DX0dFVF9QUk9DRVNTX0FQRVJUVVJFUykgewogICAgICAgIHN0cnVjdCBrZmRfaW9jdGxfZ2V0X3Byb2Nlc3NfYXBlcnR1cmVzX2FyZ3MgKmEgPSBhcmc7CiAgICAgICAgaWYgKGEtPm51bV9vZl9ub2RlcyA+IDcpIGEtPm51bV9vZl9ub2RlcyA9IDc7CiAgICAgICAgZmlsdGVyX2FwZXJ0dXJlcyhhLT5wcm9jZXNzX2FwZXJ0dXJlcywgJmEtPm51bV9vZl9ub2Rlcyk7CiAgICB9CiAgICByZXR1cm4gKGludClyOwp9Cg=='
run = gcc -shared -fPIC -O2 -Wall -Wextra -Werror -o "$ARTIFACT_DIR/rocm/lib/libhf_rocm_gpu_filter.so" "$HOME/hf_rocm_gpu_filter.c"
run = chmod 0755 "$ARTIFACT_DIR/rocm/lib/libhf_rocm_gpu_filter.so"
run = "$HOME/venv/bin/pip" install --disable-pip-version-check --target "$ARTIFACT_DIR/pylib" Pillow
run = printf '%s\n' '#!/bin/sh' 'set -eu' 'R="${HOME:?}/.local/share/pyroclast"' 'mkdir -p "$R/bin" "$R/models"' 'cp /artifacts/pyroclast/bin/pyroclast "$R/bin/pyroclast.new"' 'chmod 0755 "$R/bin/pyroclast.new"' 'mv "$R/bin/pyroclast.new" "$R/bin/pyroclast"' 'for d in /artifacts/*; do' '  [ -d "$d" ] || continue' '  [ "$d" = /artifacts/pyroclast ] && continue' '  for f in "$d"/*; do' '    [ -e "$f" ] || continue' '    ln -sfn "$f" "$R/models/"' '  done' 'done' 'exec "$R/bin/pyroclast" "$@"' > "$ARTIFACT_DIR/launch"
run = chmod 0755 "$ARTIFACT_DIR/launch"
run = LIB="$ARTIFACT_DIR/rocm/lib"; LP="$LIB:$LIB/rocm_sysdeps/lib:$LIB/host-math/lib"; LD_LIBRARY_PATH="$LP" "$ARTIFACT_DIR/bin/pyroclast" --version
