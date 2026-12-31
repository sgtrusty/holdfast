# inb4doc, the prebuilt musl image (github.com/10per5/inb4doc/releases). Alpine's musl cannot run the glibc build, so
# take the `linux-musl` asset. It always installs the LATEST release: re-run with `holdfast run --refresh inb4doc` to
# update. The tarball is checked against the release's own SHASUMS256.txt (integrity of the download, not a pinned
# signature: a compromised release would ship matching sums, so read the release if that matters to you).
#
# The image (inb4doc-gui, editor/, icon.png) lands in $HOME/.local/opt/inb4doc and is linked into $HOME/.local/bin.
# Only x86_64 is published; other arches fail closed.
[recipe]
shared = no
tool = .local/opt .local/bin
description = inb4doc (latest musl release image)
os = alpine-3.24-gui
needs = wget tar sha256sum

[network]
mode = pasta

[build]
run = case "$(uname -m)" in x86_64) a=x86_64 ;; *) echo "inb4doc: no musl image for $(uname -m)" >&2; exit 6 ;; esac
run = base=https://github.com/10per5/inb4doc/releases/latest/download; f=inb4doc-linux-musl-$a.tar.gz
run = mkdir -p /tmp/inb4doc "$HOME/.local/bin" "$HOME/.local/opt/inb4doc"
run = wget -q -O /tmp/inb4doc/$f "$base/$f"
run = wget -q -O /tmp/inb4doc/SHASUMS256.txt "$base/SHASUMS256.txt"
run = cd /tmp/inb4doc && grep " $f\$" SHASUMS256.txt | sha256sum -c -
run = rm -rf "$HOME/.local/opt/inb4doc" && mkdir -p "$HOME/.local/opt/inb4doc"
run = tar -xzf /tmp/inb4doc/$f -C "$HOME/.local/opt/inb4doc"
run = ln -sf ../opt/inb4doc/inb4doc-gui "$HOME/.local/bin/inb4doc"
run = rm -rf /tmp/inb4doc
run = test -x "$HOME/.local/bin/inb4doc"
