# OpenCode AI coding agent, sandboxed in a private Alpine userland.
# Replaces: running opencode on the host.
#
#   cd ~/repo && holdfast run opencode            # LLM API calls (pasta)
#   holdfast run --net=none opencode              # strictly offline
#
# The working tree is mounted read-write; every .git is read-only, so the agent
# can change files but not history or hooks. Set `protect = no` if it must commit.

[profile]
name        = opencode
description = OpenCode AI agent in a private Alpine userland
mode        = bundle
os          = alpine-3.24-dev
command     = opencode --standalone
cwd         = ask

[recipes]
use = opencode

[home]
user = sandbox
# Agent state lives in this profile's persistent fake home, not your ~/.config:
#   <data>/profiles/opencode/home
dirs = .config/opencode .local/share/opencode .local/state/opencode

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
