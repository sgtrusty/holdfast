# One Debian (glibc) userland for artifact builds that need Python and a compiler (the official Qwen4 HF -> GGUF
# conversion, the sandboxed Pyroclast/Rust+HIP build with ROCm runtime libraries, etc.). It is deliberately separate
# from debian-13-cli so the plain CLI platform stays small. Artifact recipes install their Python packages into their
# ephemeral build $HOME/venv; this userland provides Python, venv/pip, build tools and the common runtime libraries.
[os]
kind = bundle
description = Debian 13 slim with Python 3 and build tools (artifact builder userland, glibc, x86_64)
debian_url = https://raw.githubusercontent.com/debuerreotype/docker-debian-artifacts/865e49bb5782df1fa4b4c4d8d474e3583b67bfda/trixie/slim/oci/blobs/rootfs.tar.gz
debian_sha256 = 40748add9f4f6f944f334cbfc286590d6e93f60fb06f6ee7ffa1b894080ad861
packages = ca-certificates curl git xz-utils python3 python3-venv python3-pip build-essential libelf1 libnuma1 libpciaccess0 libdrm2 libzstd1 zlib1g libgomp1
