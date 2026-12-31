# ForgeCode AI coding agent, sandboxed in a private Alpine userland.
# Replaces: running forge on the host.
#
#   cd ~/repo && holdfast run forgecode           # LLM API calls (pasta)
#   holdfast run --net=none forgecode             # strictly offline

[profile]
name        = forgecode
description = ForgeCode AI agent in a private Alpine userland
mode        = bundle
os          = alpine-3.24-dev
command     = forge
cwd         = ask

[recipes]
use = forgecode

[home]
user = sandbox
dirs = .forge

[env]
# The host environment is cleared. Pass only the provider key(s) to expose:
# pass = ANTHROPIC_API_KEY
# pass = OPENAI_API_KEY
# pass = OPENROUTER_API_KEY

[network]
mode = pasta                   # override per run with --net=none

[git]
protect = yes                  # set no if the agent must stage/commit

[clipboard]
# mode = text: copying in the agent sets your host clipboard (needs wl-copy or xclip on the host). It cannot read it.
# WARNING: it can replace the clipboard at any time: check what you paste. Set to none to forbid.
mode = out
