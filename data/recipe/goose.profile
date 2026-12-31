# An install step for bundle profiles. It runs as an ORDINARY run of the profile that lists it under [recipes].
# Uses the same userland (read-only), same persistent $HOME, same identity (your uid, not root),
# same seccomp and terminal filter. Only what is written below differs from that profile.
[recipe]
shared = no
tool = .local/bin
description = goose CLI, an open-source extensible AI agent built with Rust
os = alpine-3.24-dev        # The userland this is built for; the profile using it must name the same os
needs = curl bash           # must already exist in that userland (see data/os/<os>.profile)

[network]
mode = pasta                # Downloading the release needs the internet; omit for offline runs

[build]
# Download first, then run: in a `curl ... | bash` pipeline `set -e` cannot see a failed download.
run = curl -fsSL --proto =https --tlsv1.2 -o /tmp/goose-install.sh https://github.com/aaif-goose/goose/releases/download/stable/download_cli.sh
# For a reproducible install, pin a release: GOOSE_VERSION=vX.Y.Z CONFIGURE=false bash /tmp/goose-install.sh
run = CONFIGURE=false bash /tmp/goose-install.sh
