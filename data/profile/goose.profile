# Goose AI Agent, sandboxed with a whitelisted toolchain, fake identity,
# and its own network namespace. Replaces running goose directly on the host.
#
#   cd ~/Projects/foo && holdfast run goose     # pasta: cloud LLM API calls work
#   holdfast run --net=none goose               # strictly offline (local LLM only)
#   holdfast run --net=host goose               # share the host network (not recommended)
#
# The working tree is mounted read-write, but every .git inside it is re-bound
# READ-ONLY: the agent can change files, but cannot alter history or hooks.

[profile]
name        = goose
description = Goose AI agent with restricted host access and protected .git directories
mode        = bundle
os          = alpine-3.24-dev
command     = goose
cwd         = ask             # confirm before mounting the current directory

[recipes]
use = goose

[home]
user = sandbox
# Share the host's goose state, so providers, extensions and session history
# survive the sandbox and are the same ones you see when running goose outside
# it. `bind_try` skips a source that does not exist yet, so the first run (and
# the dep install above) works on a machine that never ran goose.
bind_try = .config/goose
bind_try = .local/share/goose
# Private to the sandbox but still persistent, at <data>/profiles/goose/home
# (HOLDFAST_HOME, default ~/.local/share/holdfast): cache and logs are cheap to
# recreate and do not need to be shared.
dirs = .cache .local/state
#
# WARNING: .config/goose holds secrets.yaml (provider API keys) and config.yaml
# (extension/MCP commands). Binding it read-write means a prompt-injected agent
# can read those keys and edit your host goose config -- including adding an
# extension that runs on the host next time you launch goose unsandboxed.
# Stricter alternatives:
#   ro_bind_try = .config/goose                                 # read-only; `goose configure`/token refresh fail
#   bind_try = .goose-sandbox/config => .config/goose           # dedicated config; seed these dirs once
#   bind_try = .goose-sandbox/data   => .local/share/goose
#
# Denied host paths (.ssh, .gnupg, .docker, .config/gcloud, ...) cannot be bound.
# Do not run host goose and this sandbox at the same time: the session DB and
# secrets file are shared. To keep goose fully isolated, drop the binds and add
# .config/goose to `dirs`: the fake home persists across runs, it is just not
# the host's config.

[env]
# set  = EDITOR=nvim
# set  = LANG=en_US.UTF-8
# If you must pass an API key, do so explicitly. Prefer external secret managers.
# pass = GOOSE_API_KEY

[network]
# pasta: private network namespace with outbound internet, so cloud LLM calls
# work while host loopback ports, services and your LAN stay unreachable (`lan = yes`
# opens the LAN). Override per run with --net=none or --net=host.
mode = pasta

[git]
protect = yes

[clipboard]
# Copying in the agent sets your host clipboard (needs wl-copy or xclip on the host). It cannot read it.
# WARNING: it can replace the clipboard at any time: check what you paste. Set to none to forbid.
mode = out
