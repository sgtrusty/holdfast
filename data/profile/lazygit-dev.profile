# Self-contained Alpine userland (NOT your host's /usr, /etc, /bin) with Go + Rust,
# used to build and run the lazygit "stage hunks" test build.
# Replaces: develbox.sh
#
#   cd ~/some/repo && holdfast run lazygit-dev    # first run downloads + verifies Alpine and installs the tools (in sandboxes)
#   holdfast run --refresh lazygit-dev            # rebuild the userland after editing data/os/alpine-3.24-dev.profile

[profile]
name        = lazygit-dev
description = lazygit test build in a private Alpine bundle
mode        = bundle
# The userland (Alpine release, pinned hash, package list) is declared once in data/os/alpine-3.24-dev.profile and
# shared by every profile that names it; holdfast refuses to run a bundle built from a different version of that file.
os          = alpine-3.24-dev
command     = lazygit
cwd         = ask
concurrent  = yes             # several lazygits at once, sharing this home, like on the host
new_session = no

[recipes]
# Install steps (data/recipe/NAME.profile), run once into this profile's persistent $HOME with network via pasta. Each
# recipe is stamped on its own: a new dep installs on the next run, an edited recipe asks for --refresh.
use = lazygit delta difftastic diff-so-fancy

[home]
user = sandbox

[network]
# Only the hosts in `allow` are reachable, on tcp 443 (needs nftables on the host).
# WARNING: anything run in here (git hooks, custom commands) can still send the
# mounted repository to an account on one of those hosts.
mode = pasta                  # override per run with --net=none
allow = github.com codeberg.org gitlab.com git.sr.ht

[git]
protect = yes                 # lazygit has to write .git (stage/commit); you opted into that
