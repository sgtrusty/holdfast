# Qwen4-35B-A3B GGUF for the Pyroclast browser GUI (Unsloth UD-Q4_K_XL, 4-bit, with its picture reader).
# Downloaded in a sandbox from a pinned Hugging Face revision and published read-only in Pyroclast's expected folder
# layout under /artifacts/pyroclast-qwen4/Qwen4-35B-A3B-GGUF.
[recipe]
shared = yes
cache = yes
name = pyroclast-qwen4
description = Qwen4-35B-A3B UD-Q4_K_XL + mmproj GGUF for Pyroclast (Unsloth, pinned)
os = debian-13-python
needs = python3

[network]
mode = pasta

[build]
run = python3 -m venv "$HOME/venv"
run = "$HOME/venv/bin/pip" install --disable-pip-version-check huggingface_hub
run = "$HOME/venv/bin/python" -c "from huggingface_hub import snapshot_download; print(snapshot_download('unsloth/Qwen4-35B-A3B-GGUF', revision='e1bd2361e113c6445bcacb4f1f9c8b99e46a2dda', cache_dir='$HOLDFAST_CACHE/huggingface/hub', allow_patterns=['UD-Q4_K_XL/*.gguf','mmproj-BF16.gguf']))" > "$HOME/snapshot"
run = SNAP=$(cat "$HOME/snapshot"); DEST="$ARTIFACT_DIR/Qwen4-35B-A3B-GGUF"; mkdir -p "$DEST/UD-Q4_K_XL"; cp -L --reflink=auto "$SNAP/UD-Q4_K_XL/"*.gguf "$DEST/UD-Q4_K_XL/"; cp -L --reflink=auto "$SNAP/mmproj-BF16.gguf" "$DEST/"
run = test -s "$ARTIFACT_DIR/Qwen4-35B-A3B-GGUF/UD-Q4_K_XL/Qwen4-35B-A3B-UD-Q4_K_XL-00001-of-00002.gguf" -a -s "$ARTIFACT_DIR/Qwen4-35B-A3B-GGUF/UD-Q4_K_XL/Qwen4-35B-A3B-UD-Q4_K_XL-00002-of-00002.gguf" -a -s "$ARTIFACT_DIR/Qwen4-35B-A3B-GGUF/mmproj-BF16.gguf"
