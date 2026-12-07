# Qwen Code is a Node CLI. Its own Linux release bundles a glibc Node, which
# does not run in the Alpine/musl bundle, so install a musl Node runtime and the
# npm package instead. --omit=optional keeps glibc-only native helpers out;
# Qwen falls back to its JS implementation.
#
# Node: nodejs.org publishes musl builds for x64 only, so arm64 takes the same
# official build from the Node project's unofficial-builds mirror. Both are
# checksum-listed by the Node project; bump NODE once and re-run the profile.
[dep]
description = Qwen Code AI coding agent
os = alpine-3.24-dev
needs = curl tar

[network]
mode = pasta

[install]
run = NODE=v24.23.0
run = case "$(uname -m)" in x86_64) a=x64; base=https://nodejs.org/dist ;; aarch64) a=arm64; base=https://unofficial-builds.nodejs.org/download/release ;; *) echo "qwen: unsupported arch $(uname -m)" >&2; exit 6 ;; esac
run = mkdir -p "$HOME/.local"
run = curl -fsSL --proto =https --tlsv1.2 -o /tmp/node.tar.gz "$base/$NODE/node-$NODE-linux-${a}-musl.tar.gz"
run = tar -xzf /tmp/node.tar.gz -C "$HOME/.local" --strip-components=1
run = rm -f /tmp/node.tar.gz
run = PATH="$HOME/.local/bin:$PATH" npm install -g --prefix "$HOME/.local" --omit=optional @qwen-code/qwen-code
run = test -x "$HOME/.local/bin/qwen"
