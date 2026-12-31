# Qwen Code AI coding agent, sandboxed in a private Alpine userland.
# Replaces: running qwen on the host.
#
#   cd ~/repo && holdfast run qwencode            # LLM API calls (pasta)
#   holdfast run --net=none qwencode              # strictly offline

[profile]
name        = qwencode
description = Qwen Code AI agent in a private Alpine userland
mode        = bundle
os          = alpine-3.24-dev
command     = qwen
cwd         = ask

[recipes]
use = qwencode

[home]
user = sandbox
dirs = .config/qwen .local/share/qwen

[env]
# The host environment is cleared. Pass only what the agent should see; Qwen
# Code also supports its own OAuth login, stored in the private config dir.
# pass = OPENAI_API_KEY
# pass = OPENAI_BASE_URL
# pass = OPENAI_MODEL

[network]
mode = pasta                   # override per run with --net=none

[git]
protect = yes                  # set no if the agent must stage/commit

[clipboard]
# Copying in the agent sets your host clipboard (needs wl-copy or xclip on the host). It cannot read it.
# WARNING: it can replace the clipboard at any time: check what you paste. Set to none to forbid.
mode = out
