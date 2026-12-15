# Host lazygit in an isolated environment: the binary and its libraries come
# from the host read-only, nothing of your $HOME is mounted, and the only
# writable tree is the current repository.
# Replaces: running lazygit directly on the host.
#
#   cd ~/repo && holdfast run lazygit                 # fetch/pull/push work (private netns)
#   holdfast run --net=none lazygit                   # strictly offline
#
# .git stays writable on purpose: lazygit stages, commits and rewrites refs.

[profile]
name        = lazygit
description = Host lazygit, isolated environment, only the current repository mounted
mode        = host
command     = lazygit
cwd         = ask             # confirm before mounting the current directory
concurrent  = yes             # several lazygits at once, sharing this home, like on the host

[bin]
allow = lazygit git sh bash ssh
# Commands that git hooks / lazygit custom commands typically call (libs: coreutils, text):
allow = sha256sum cut tr head tail sort uniq wc cat ls mkdir rm cp mv dirname basename env expr xargs find
allow = sed grep awk
# lazygit starts $EDITOR for commit messages and custom commands. Add the tool
# and a lib that provides it (data/lib/*.profile), e.g.:
# allow = nvim
# [libs] use = git shell nvim
# (a tool with no data/lib entry needs `libs = full` in [fs] or a new lib file)

[fs]
libs = minimal                # bind only lazygit/git/sh and their locked library files

[libs]
use = git shell ssh coreutils text         # `git` provides lazygit and git; `shell` provides sh; `ssh` the client
# `libs = minimal` reads the saved file list for this OS. On a new host (and
# after an OS upgrade) generate it once, else use `libs = full`:
#   holdfast libs --refresh        # writes <data dir>/os/<os>.profile
#   holdfast libs --check          # exit 1 if it drifted

[home]
user = lazygit
# lazygit's config and state live in the persistent fake home, not in
# ~/.config/lazygit on the host:
#   <data>/profiles/lazygit/home   (HOLDFAST_HOME or ~/.local/share/holdfast)
dirs = .config/lazygit .local/state/lazygit .ssh   # .ssh holds known_hosts, never a key
# No host binds: your host config, shell history and credentials stay outside.
# For git identity/aliases without copying a file, read-only is enough:
# ro_bind_try = .gitconfig

[env]
# The environment is cleared; TERM/LANG/COLORTERM are passed through.
# The fake home has no ~/.gitconfig, so commits need an identity. Either copy
# your config once into the profile's fake home, or set it here:
# set = GIT_AUTHOR_NAME=Your Name
# set = GIT_AUTHOR_EMAIL=you@example.com
# set = GIT_COMMITTER_NAME=Your Name
# set = GIT_COMMITTER_EMAIL=you@example.com

[network]
# HTTPS remotes work. SSH remotes need --ssh-key=NAME (see [ssh] below).
# Only the hosts in `allow` are reachable, on tcp 22 and 443 (needs nftables on the host).
# WARNING: anything run in here (git hooks, custom commands) can still send the
# mounted repository to an account on one of those hosts.
mode = pasta                  # override per run with --net=none
allow = github.com codeberg.org gitlab.com git.sr.ht
ports = 22 443

[ssh]
# holdfast run --ssh-key=NAME lazygit   uses $HOLDFAST_SSH_KEYS/NAME (or a path) through a private agent on the host.
# Or pick keys by folder in ~/.config/holdfast/ssh-keys, e.g.  ~/code/work/ = work
# WARNING: while it runs, anything in the sandbox can sign in as you with that key (it cannot read the key).
allow_key = yes
# The key works only for these servers. For one not yet in ~/.config/holdfast/known_hosts, run asks y/N.
hosts = github.com codeberg.org gitlab.com git.sr.ht

[git]
protect = no                  # lazygit must write .git (index, refs, objects)
