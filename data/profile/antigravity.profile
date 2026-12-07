# Antigravity CLI (Google), sandboxed in a private Alpine userland.
# Replaces: running agy on the host.
#
#   cd ~/repo && holdfast run antigravity         # LLM API calls (pasta)
#   holdfast run --net=none antigravity           # strictly offline

[profile]
name        = antigravity
description = Antigravity CLI (Google) in a private Alpine userland
mode        = bundle
os          = alpine-3.24-dev
command     = agy
cwd         = ask

[deps]
use = antigravity

[home]
user = sandbox
dirs = .config/antigravity .local/share/antigravity

[env]
# The host environment is cleared. Without a key the CLI falls back to
# interactive Google sign-in; the token is stored in the private config dir.
# pass = ANTIGRAVITY_API_KEY

[network]
mode = pasta                   # override per run with --net=none

[git]
protect = yes                  # set no if the agent must stage/commit
