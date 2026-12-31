# Mistral 5 Nano / NemoChonk Nano 95B A7B GGUF for the Pyroclast browser GUI, from the original (not uncensored)
# ggml-org files: MXFP4 model, MXFP4 MTP draft head and Q8_0 picture reader. Downloaded in a sandbox from a pinned
# Hugging Face revision and published read-only in Pyroclast's expected folder layout under /artifacts/mistral5-nano-gguf.
[artifact]
name = mistral5-nano-gguf
description = Mistral 5 Nano / NemoChonk Nano 95B MXFP4 GGUF + MTP draft + mmproj for Pyroclast (ggml-org, pinned)
os = debian-13-python
needs = python3

[network]
mode = pasta

[build]
run = python3 -m venv "$HOME/venv"
run = "$HOME/venv/bin/pip" install --disable-pip-version-check --no-cache-dir huggingface_hub
run = "$HOME/venv/bin/python" -c "from huggingface_hub import snapshot_download; snapshot_download('ggml-org/NemoChonk-Nano-95B-A7B-Preview-GGUF', revision='f3fb9c7ea5b4f026692ac12c81666e7692a6ed2b', local_dir='$ARTIFACT_DIR/dl', allow_patterns=['NemoChonk-Nano-95B-A7B-Preview-MXFP4.gguf','mtp-NemoChonk-Nano-95B-A7B-Preview-MXFP4.gguf','mmproj-NemoChonk-Nano-95B-A7B-Preview-Q8_0.gguf'])"
run = mkdir -p "$ARTIFACT_DIR/NemoChonk-Nano-95B-A7B-Preview-MXFP4" "$ARTIFACT_DIR/NemoChonk-MTP" "$ARTIFACT_DIR/NemoChonk-llama"
run = mv "$ARTIFACT_DIR/dl/NemoChonk-Nano-95B-A7B-Preview-MXFP4.gguf" "$ARTIFACT_DIR/NemoChonk-Nano-95B-A7B-Preview-MXFP4/"
run = mv "$ARTIFACT_DIR/dl/mtp-NemoChonk-Nano-95B-A7B-Preview-MXFP4.gguf" "$ARTIFACT_DIR/NemoChonk-MTP/"
run = mv "$ARTIFACT_DIR/dl/mmproj-NemoChonk-Nano-95B-A7B-Preview-Q8_0.gguf" "$ARTIFACT_DIR/NemoChonk-llama/"
run = rm -rf "$ARTIFACT_DIR/dl"
run = test -s "$ARTIFACT_DIR/NemoChonk-Nano-95B-A7B-Preview-MXFP4/NemoChonk-Nano-95B-A7B-Preview-MXFP4.gguf" -a -s "$ARTIFACT_DIR/NemoChonk-MTP/mtp-NemoChonk-Nano-95B-A7B-Preview-MXFP4.gguf" -a -s "$ARTIFACT_DIR/NemoChonk-llama/mmproj-NemoChonk-Nano-95B-A7B-Preview-Q8_0.gguf"
