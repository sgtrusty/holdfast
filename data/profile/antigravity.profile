# Antigravity CLI (Google), sandboxed in a private Debian (glibc) userland.
# Replaces: running agy on the host. The CLI refuses to run on Alpine's musl.
#
#   cd ~/repo && holdfast run antigravity         # LLM API calls (pasta)
#   holdfast run --net=none antigravity           # strictly offline

[profile]
name        = antigravity
description = Antigravity CLI (Google) in a private Debian CLI userland
mode        = bundle
os          = debian-13-cli
command     = agy
cwd         = ask

[recipes]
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

[clipboard]
# Copying in the agent sets your host clipboard (needs wl-copy or xclip on the host). It cannot read it.
# WARNING: it can replace the clipboard at any time: check what you paste. Set to none to forbid.
mode = out
