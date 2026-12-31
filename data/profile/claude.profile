# Claude Code (Anthropic), sandboxed in a private Alpine userland.
# Replaces: running claude on the host.
#
#   cd ~/repo && holdfast run claude              # LLM API calls (pasta)
#   holdfast run --net=none claude                # strictly offline

[profile]
name        = claude
description = Claude Code (Anthropic) in a private Alpine userland
mode        = bundle
os          = alpine-3.24-dev
command     = claude
cwd         = ask
concurrent  = yes

[recipes]
use = claude

[home]
user = sandbox
# Claude keeps its config, credentials and project history here; it is the
# profile's persistent fake home, not your host ~/.claude.
dirs = .claude

[env]
# The host environment is cleared. Without a key the CLI falls back to
# interactive login; the credentials stay in the private config dir.
# pass = ANTHROPIC_API_KEY

[network]
mode = pasta                   # override per run with --net=none

[git]
protect = yes                  # set no if the agent must stage/commit

[clipboard]
# Copying in the agent sets your host clipboard (needs wl-copy or xclip on the host). It cannot read it.
# WARNING: it can replace the clipboard at any time: check what you paste. Set to none to forbid.
mode = out
