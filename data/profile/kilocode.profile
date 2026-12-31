# Kilo Code AI coding agent, sandboxed in a private Alpine userland.
# Replaces: running kilo on the host.
#
#   cd ~/repo && holdfast run kilocode            # LLM API calls (pasta)
#   holdfast run --net=none kilocode              # strictly offline

[profile]
name        = kilocode
description = Kilo Code AI agent in a private Alpine userland
mode        = bundle
os          = alpine-3.24-dev
command     = kilo
cwd         = ask

[recipes]
use = kilocode

[home]
user = sandbox
dirs = .config/kilo .local/share/kilo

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
# Copying in the agent sets your host clipboard (needs wl-copy or xclip on the host). It cannot read it.
# WARNING: it can replace the clipboard at any time: check what you paste. Set to none to forbid.
mode = out
