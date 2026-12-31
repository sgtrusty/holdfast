# Qwen4-35B-A3B for Strata-rdna3's q4_lite build, prepared from the official Qwen/Qwen4-35B-A3B BF16 weights.
#
# Runs only inside a clean sandbox of debian-13-python (no Python or pip on the host). Downloads the pinned Hugging
# Face revision, converts it with Strata's vendored llama.cpp converter (Q8_0), cuts the PLE-free 40-layer trunk,
# builds the Strata native pack + tokenizer and the 40x256 expert profile, and writes the Strata server config.
# Plan for roughly 250 GiB of free space under the holdfast data directory during the build; only the outputs in
# $ARTIFACT_DIR are kept. The artifact is published read-only at /artifacts/qwen4-35b-a3b.
[recipe]
shared = yes
cache = yes
name = qwen4-35b-a3b
description = Qwen4-35B-A3B (official Qwen BF16 -> Q8_0 GGUF + Strata q4_lite pack, trunk, expert profile)
os = debian-13-python
needs = python3 curl tar sed

[network]
mode = pasta

[build]
run = export PATH="$HOME/venv/bin:$PATH"
run = python3 -m venv "$HOME/venv"
run = "$HOME/venv/bin/pip" install --disable-pip-version-check --index-url https://download.pytorch.org/whl/cpu torch
run = "$HOME/venv/bin/pip" install --disable-pip-version-check numpy transformers safetensors regex tqdm pyyaml requests huggingface_hub
run = mkdir -p "$HOME/fork" "$HOME/up" "$ARTIFACT_DIR"
run = curl -fsSL --proto =https --tlsv1.2 --retry 3 -o "$HOME/fork.tar.gz" https://github.com/nicejunjie/Strata-rdna3/archive/4d3b7d1a2e71ebc30d6ac26bdbaf5fced4d6183b.tar.gz
run = tar -xzf "$HOME/fork.tar.gz" -C "$HOME/fork" --strip-components=1
run = curl -fsSL --proto =https --tlsv1.2 --retry 3 -o "$HOME/up.tar.gz" https://github.com/Niko1221/Strata/archive/03bfd7fa6b43cb5cde8f060b01ffb526eda0d7b3.tar.gz
run = tar -xzf "$HOME/up.tar.gz" -C "$HOME/up" --strip-components=1
run = "$HOME/venv/bin/python" -c "from huggingface_hub import snapshot_download; print(snapshot_download('Qwen/Qwen4-35B-A3B', revision='c93e56b88723044caa5fb44d752795e41f7a0cc8', cache_dir='$HOLDFAST_CACHE/huggingface/hub', allow_patterns=['config.json','generation_config.json','model.safetensors.index.json','model-*-of-00033.safetensors','tokenizer-compat/*']))" > "$HOME/snapshot"
run = SNAP=$(cat "$HOME/snapshot"); mkdir -p "$HOME/hf"; cp -rL --reflink=auto "$SNAP/." "$HOME/hf/"
run = PYTHONPATH="$HOME/up/engine/third_party/strata-gguf-py" "$HOME/venv/bin/python" "$HOME/up/engine/third_party/strata-gguf-py/converter/convert_hf_to_gguf.py" "$HOME/hf" --outtype q8_0 --outfile "$ARTIFACT_DIR/Qwen4-35B-A3B-Q8_0.gguf"
run = STRATA_GGUF_PY="$HOME/up/engine/third_party/strata-gguf-py" "$HOME/venv/bin/python" "$HOME/fork/tools/qwen4_split_gguf.py" --gguf "$ARTIFACT_DIR/Qwen4-35B-A3B-Q8_0.gguf" --out "$ARTIFACT_DIR/qwen4-35b-a3b-trunk40.gguf"
run = "$HOME/venv/bin/python" "$HOME/fork/tools/iq_pack.py" --gguf "$ARTIFACT_DIR/qwen4-35b-a3b-trunk40.gguf" --out "$ARTIFACT_DIR/pack-trunk40" --compat-bf16
run = sed -i 's/^N_LAYER, N_EXPERT = 48, 512$/N_LAYER, N_EXPERT = 40, 256/' "$HOME/fork/tools/make_profile.py"
run = "$HOME/venv/bin/python" "$HOME/fork/tools/make_profile.py" --no-base --out "$ARTIFACT_DIR/expert-profile.bin"
run = printf '%s\n' '{"exe":"/opt/strata/build-q4lite/strata","args":["--pack","/artifacts/qwen4-35b-a3b/pack-trunk40","--native","/artifacts/qwen4-35b-a3b/qwen4-35b-a3b-trunk40.gguf","--native-dense-gguf","/artifacts/qwen4-35b-a3b/qwen4-35b-a3b-trunk40.gguf","--ple-gguf","/artifacts/qwen4-35b-a3b/Qwen4-35B-A3B-Q8_0.gguf","--expert-profile","/artifacts/qwen4-35b-a3b/expert-profile.bin","--expert-cache","auto","--prefill","8192","--max-context","1048576","--kv","int8","--vram-reserve-mib","512","--kv-grow"],"cwd":"/opt/strata","tokenizer":"/artifacts/qwen4-35b-a3b/pack-trunk40/tokenizer","env":{"STRATA_NO_ARENA_THP":"1"}}' > "$ARTIFACT_DIR/strata-qwen4.json"
run = test -s "$ARTIFACT_DIR/Qwen4-35B-A3B-Q8_0.gguf" -a -s "$ARTIFACT_DIR/qwen4-35b-a3b-trunk40.gguf" -a -s "$ARTIFACT_DIR/pack-trunk40/native_experts.txt" -a -s "$ARTIFACT_DIR/expert-profile.bin" -a -s "$ARTIFACT_DIR/strata-qwen4.json"
