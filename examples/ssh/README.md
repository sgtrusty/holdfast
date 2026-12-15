# SSH keys for sandboxes (lazygit and other `[ssh] allow_key = yes` profiles)

There is no init command. Set it up once:

```sh
# 1. Where your private keys live. Any directory outside the holdfast data dir; keep it out of your projects.
#    Add to your shell profile (~/.bashrc, ~/.zshrc, ~/.config/fish/config.fish):
export HOLDFAST_SSH_KEYS=~/keys

# 2. (optional) Pick a key per project folder instead of passing --ssh-key every time.
mkdir -p ~/.config/holdfast
cp examples/ssh/ssh-keys.example ~/.config/holdfast/ssh-keys && $EDITOR ~/.config/holdfast/ssh-keys

# 3. Run. The passphrase is asked on the host; the key file is never mounted.
holdfast run --ssh-key=work lazygit       # or just `holdfast run lazygit` inside a folder with a rule
```

`~/.config/holdfast/known_hosts` is created for you: the first time a profile's `[ssh] hosts` lists a server you have not
trusted yet, `run` shows its fingerprint and asks `y/N`. Compare it with the one the forge publishes.

Notes: `--no-ssh-key` skips the key for one run. The `ssh-keys` rules file is read from your home only, never from the
project. Full reference: `docs/PROFILE_REFERENCE.md`, section `[ssh]`.
