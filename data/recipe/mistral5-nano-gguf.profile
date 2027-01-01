# Mistral 5 Nano / NemoChonk Nano 95B A7B GGUF for the Pyroclast browser GUI, from the original (not uncensored)
# ggml-org files: MXFP4 model, MXFP4 MTP draft head and Q8_0 picture reader. Downloaded in a sandbox from a pinned
# Hugging Face revision and published read-only in Pyroclast's expected folder layout under /artifacts/mistral5-nano-gguf.
[recipe]
shared = yes
cache = yes
name = mistral5-nano-gguf
description = Mistral 5 Nano / NemoChonk Nano 95B MXFP4 GGUF + MTP draft + mmproj for Pyroclast (ggml-org, pinned)
os = debian-13-python
needs = curl sha256sum

[network]
mode = pasta

[build]
# fetch FILE SHA256 DEST: the download is kept in the artifact cache under its hash (the layout the Hugging Face tools use,
# so files they fetched earlier are found), which lets a rebuild skip it and an interrupted one resume. What is published
# is checked against the hash written here; a file that does not match is dropped and the build fails.
run = BLOBS="$HOLDFAST_CACHE/huggingface/hub/models--ggml-org--NemoChonk-Nano-95B-A7B-Preview-GGUF/blobs"; mkdir -p "$BLOBS"
run = URL=https://huggingface.co/ggml-org/NemoChonk-Nano-95B-A7B-Preview-GGUF/resolve/f3fb9c7ea5b4f026692ac12c81666e7692a6ed2b
run = fetch() { mkdir -p "$(dirname "$3")"; [ -f "$BLOBS/$2" ] || { curl -fL --no-progress-meter --proto =https --tlsv1.2 --retry 5 -C - -o "$BLOBS/$2.part" "$URL/$1" && mv "$BLOBS/$2.part" "$BLOBS/$2"; } || return 1; cp -L --reflink=auto "$BLOBS/$2" "$3" || return 1; echo "$2  $3" | sha256sum -c - || { rm -f "$BLOBS/$2"; return 1; }; }
run = fetch NemoChonk-Nano-95B-A7B-Preview-MXFP4.gguf ddd9c24d20d8d7b0d7c0a0f20a57f547eb09296ad45817645e0c3a2baa1d6347 "$ARTIFACT_DIR/NemoChonk-Nano-95B-A7B-Preview-MXFP4/NemoChonk-Nano-95B-A7B-Preview-MXFP4.gguf"
run = fetch mtp-NemoChonk-Nano-95B-A7B-Preview-MXFP4.gguf 36ce093d088dd22895b633231b15a126de621ebe18b4b9d68d5d222734b51b19 "$ARTIFACT_DIR/NemoChonk-MTP/mtp-NemoChonk-Nano-95B-A7B-Preview-MXFP4.gguf"
run = fetch mmproj-NemoChonk-Nano-95B-A7B-Preview-Q8_0.gguf 8684b6ce25ab0206fb4fdcf61d491ad9ae9d685c5f0282b580aee67778061345 "$ARTIFACT_DIR/NemoChonk-llama/mmproj-NemoChonk-Nano-95B-A7B-Preview-Q8_0.gguf"
