# Qwen4-35B-A3B GGUF for the Pyroclast browser GUI (Unsloth UD-Q4_K_XL, 4-bit, with its picture reader).
# Downloaded in a sandbox from a pinned Hugging Face revision and published read-only in Pyroclast's expected folder
# layout under /artifacts/pyroclast-qwen4/Qwen4-35B-A3B-GGUF.
[recipe]
shared = yes
cache = yes
name = pyroclast-qwen4
description = Qwen4-35B-A3B UD-Q4_K_XL + mmproj GGUF for Pyroclast (Unsloth, pinned)
os = debian-13-python
needs = curl sha256sum

[network]
mode = pasta

[build]
# fetch FILE SHA256 DEST: the download is kept in the artifact cache under its hash (the layout the Hugging Face tools use,
# so files they fetched earlier are found), which lets a rebuild skip it and an interrupted one resume. What is published
# is checked against the hash written here; a file that does not match is dropped and the build fails.
run = BLOBS="$HOLDFAST_CACHE/huggingface/hub/models--unsloth--Qwen4-35B-A3B-GGUF/blobs"; mkdir -p "$BLOBS"
run = URL=https://huggingface.co/unsloth/Qwen4-35B-A3B-GGUF/resolve/e1bd2361e113c6445bcacb4f1f9c8b99e46a2dda
run = fetch() { mkdir -p "$(dirname "$3")"; [ -f "$BLOBS/$2" ] || { curl -fL --no-progress-meter --proto =https --tlsv1.2 --retry 5 -C - -o "$BLOBS/$2.part" "$URL/$1" && mv "$BLOBS/$2.part" "$BLOBS/$2"; } || return 1; cp -L --reflink=auto "$BLOBS/$2" "$3" || return 1; echo "$2  $3" | sha256sum -c - || { rm -f "$BLOBS/$2"; return 1; }; }
run = fetch UD-Q4_K_XL/Qwen4-35B-A3B-UD-Q4_K_XL-00001-of-00002.gguf a890a0e126b81d9718d67d35f848c6e92d63d25e34984d4d2d663cedb40fd9ce "$ARTIFACT_DIR/Qwen4-35B-A3B-GGUF/UD-Q4_K_XL/Qwen4-35B-A3B-UD-Q4_K_XL-00001-of-00002.gguf"
run = fetch UD-Q4_K_XL/Qwen4-35B-A3B-UD-Q4_K_XL-00002-of-00002.gguf 419b93856e79a6f2338160d98d3b6b75042c57786af92c3010405b7b808dc4b4 "$ARTIFACT_DIR/Qwen4-35B-A3B-GGUF/UD-Q4_K_XL/Qwen4-35B-A3B-UD-Q4_K_XL-00002-of-00002.gguf"
run = fetch mmproj-BF16.gguf db3ccef727493272bd338ca87a3e186caaf5fe442118de1c561f7e07ac15a70e "$ARTIFACT_DIR/Qwen4-35B-A3B-GGUF/mmproj-BF16.gguf"
