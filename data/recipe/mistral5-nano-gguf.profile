# Mistral 5 Nano / NemoChonk Nano 95B A7B GGUF for the Pyroclast browser GUI, from the original (not uncensored)
# ggml-org files: MXFP4 model, MXFP4 MTP draft head and Q8_0 picture reader. Downloaded in a sandbox from a pinned
# Hugging Face revision and published read-only in Pyroclast's expected folder layout under /artifacts/mistral5-nano-gguf.
[recipe]
shared = yes
cache = yes
name = mistral5-nano-gguf
description = Mistral 5 Nano / NemoChonk Nano 95B MXFP4 GGUF + MTP draft + mmproj for Pyroclast (ggml-org, pinned)
os = debian-13-python
needs = python3

[network]
mode = pasta

[build]
run = python3 -m venv "$HOME/venv"
run = "$HOME/venv/bin/pip" install --disable-pip-version-check huggingface_hub
# Keep the Hugging Face blob cache under the persistent artifact cache /cache, then materialize only the pinned
# files into $ARTIFACT_DIR. A rebuild/refresh with the same revision reuses the cache instead of downloading 58 GB.
run = "$HOME/venv/bin/python" -c "from huggingface_hub import snapshot_download; print(snapshot_download('ggml-org/NemoChonk-Nano-95B-A7B-Preview-GGUF', revision='f3fb9c7ea5b4f026692ac12c81666e7692a6ed2b', cache_dir='$HOLDFAST_CACHE/huggingface/hub', allow_patterns=['NemoChonk-Nano-95B-A7B-Preview-MXFP4.gguf','mtp-NemoChonk-Nano-95B-A7B-Preview-MXFP4.gguf','mmproj-NemoChonk-Nano-95B-A7B-Preview-Q8_0.gguf']))" > "$HOME/snapshot"
run = SNAP=$(cat "$HOME/snapshot"); mkdir -p "$ARTIFACT_DIR/NemoChonk-Nano-95B-A7B-Preview-MXFP4" "$ARTIFACT_DIR/NemoChonk-MTP" "$ARTIFACT_DIR/NemoChonk-llama"; cp -L --reflink=auto "$SNAP/NemoChonk-Nano-95B-A7B-Preview-MXFP4.gguf" "$ARTIFACT_DIR/NemoChonk-Nano-95B-A7B-Preview-MXFP4/"; cp -L --reflink=auto "$SNAP/mtp-NemoChonk-Nano-95B-A7B-Preview-MXFP4.gguf" "$ARTIFACT_DIR/NemoChonk-MTP/"; cp -L --reflink=auto "$SNAP/mmproj-NemoChonk-Nano-95B-A7B-Preview-Q8_0.gguf" "$ARTIFACT_DIR/NemoChonk-llama/"
run = test -s "$ARTIFACT_DIR/NemoChonk-Nano-95B-A7B-Preview-MXFP4/NemoChonk-Nano-95B-A7B-Preview-MXFP4.gguf" -a -s "$ARTIFACT_DIR/NemoChonk-MTP/mtp-NemoChonk-Nano-95B-A7B-Preview-MXFP4.gguf" -a -s "$ARTIFACT_DIR/NemoChonk-llama/mmproj-NemoChonk-Nano-95B-A7B-Preview-Q8_0.gguf"
