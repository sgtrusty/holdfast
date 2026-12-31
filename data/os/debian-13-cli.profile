# One Debian (glibc) userland for console tools that only ship glibc builds, shared by every profile with
# `os = debian-13-cli` (<data>/bundles/debian-13-cli/rootfs). The tools themselves are not here: each is a data/recipe
# recipe that installs the official build into the profile's $HOME (antigravity).
# Use an alpine-* os for what Alpine packages and can run on musl; this minimal glibc base exists for what it cannot.
# The GUI/GTK platform is debian-13-gui; do not make CLI-only profiles pull that in.
#
# Updates: `holdfast run --refresh PROFILE` rebuilds only when this file changed. To pick up Debian security updates
# for the libraries without editing it, delete <data>/bundles/debian-13-cli and run any of its profiles.
[os]
kind = bundle
description = Debian 13 slim CLI platform (glibc, git and fetch tools; x86_64)
# The official debian:trixie-slim root filesystem (debuerreotype), addressed by git commit and pinned by hash.
# x86_64 only. About 30 MB to download; the packages below add only the fetch/VCS tools.
debian_url = https://raw.githubusercontent.com/debuerreotype/docker-debian-artifacts/865e49bb5782df1fa4b4c4d8d474e3583b67bfda/trixie/slim/oci/blobs/rootfs.tar.gz
debian_sha256 = 40748add9f4f6f944f334cbfc286590d6e93f60fb06f6ee7ffa1b894080ad861
# Fetching, unpacking and versioning the recipes' downloads. bash and tar are already in the slim base.
packages = ca-certificates curl git
