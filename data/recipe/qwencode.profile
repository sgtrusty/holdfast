# Qwen Code is a Node CLI. Its own Linux release bundles a glibc Node, which
# does not run in the Alpine/musl bundle, so install a musl Node runtime and the
# npm package instead. --omit=optional keeps glibc-only native helpers out;
# Qwen falls back to its JS implementation.
#
# Node: nodejs.org publishes musl builds for x64 only, so arm64 takes the same
# official build from the Node project's unofficial-builds mirror. Both are
# checksum-listed by the Node project; bump NODE once and re-run the profile.
#
# Everything lands in $HOME/.local/node (the runtime + the npm prefix), with only
# two symlinks in $HOME/.local/bin on PATH, so the whole tool is one dir and can
# live in the shared squashfs image; $HOME/.local/share stays writable per
# instance (it is never part of the install).
[recipe]
shared = no
tool = .local/node .local/bin
description = Qwen Code AI coding agent
os = alpine-3.24-dev
needs = curl tar

[network]
mode = pasta

[build]
run = NODE=v24.23.0
run = case "$(uname -m)" in x86_64) a=x64; base=https://nodejs.org/dist ;; aarch64) a=arm64; base=https://unofficial-builds.nodejs.org/download/release ;; *) echo "qwen: unsupported arch $(uname -m)" >&2; exit 6 ;; esac
run = rm -rf "$HOME/.local/node"
run = mkdir -p "$HOME/.local/node" "$HOME/.local/bin"
run = curl -fsSL --proto =https --tlsv1.2 -o /tmp/node.tar.gz "$base/$NODE/node-$NODE-linux-${a}-musl.tar.gz"
run = tar -xzf /tmp/node.tar.gz -C "$HOME/.local/node" --strip-components=1
run = rm -f /tmp/node.tar.gz
run = PATH="$HOME/.local/node/bin:$PATH" npm install -g --prefix "$HOME/.local/node" --omit=optional @qwen-code/qwen-code
run = ln -sf ../node/bin/qwen "$HOME/.local/bin/qwen"
run = ln -sf ../node/bin/node "$HOME/.local/bin/node"
run = test -x "$HOME/.local/node/bin/qwen" -a -x "$HOME/.local/node/bin/node" -a -x "$HOME/.local/bin/qwen"
