# Concepts

**Profile**: an INI file describing one sandbox (`docs/PROFILE_REFERENCE.md`). It is found by name in
`$HOLDFAST_PROFILES`, `~/.config/holdfast/profiles/`, `/etc/holdfast/profiles/`, then the `profile/` directory of each
data dir (`docs/DATA.md`), or passed as a path. Unknown sections and keys are errors. The data that ships with holdfast
(`data/profile`, `data/lib`, `data/os`) is found next to the binary: in a checkout, or under `/opt/holdfast` after
`predep install`, so the example profiles run by name with nothing to copy. `holdfast list -v` shows what is visible and
where it came from; to customise one, copy its file into `~/.config/holdfast/profiles/` and edit it. For a launcher,
`holdfast list bundle | awk '{print $1}' | fuzzel --dmenu` lists only the bundle profile names (any dmenu works); then
run the pick with `holdfast run "$profile"` or pick an instance first with `holdfast instances "$profile"`.

## Instances

One profile can hold more than one identity. `holdfast run claude` uses the instance `default`, whose state is
`<data>/profiles/claude/instances/default/`. `holdfast run claude@work` (or `--instance=work`) uses
`<data>/profiles/claude/instances/work/`: its own `$HOME`, its own lock, its own network namespace. The profile and the
userland stay shared; the profile folder itself holds only what the instances share (the tool image).

`holdfast instances PROFILE` lists the identities that already have state (`default` included only once it has run);
`holdfast path PROFILE[@INSTANCE]` prints one instance's persistent home, e.g.
`~/.local/share/holdfast/profiles/waterfox/instances/fun/home`, so a script can enter or back it up. Both only look at
the disk and create nothing.

The recipe-installed tool is packed once into a shared read-only **squashfs image**
(`<data>/profiles/<name>/tool.squashfs`, needs `squashfs-tools` + `squashfuse` on the host; a compile-time option, on
by default, `HOLDFAST_SQUASHFS=OFF`/`premake5 gmake --no-squashfs` restores a per-instance copy). The **first run of
any instance** installs the tool (into that instance's home) and packs the image; from then on every instance binds
the recipe's declared tool dirs read-only from it. Everything else in `$HOME` (`.config`, `.cache`, `.local/share`,
`.local/state`, `~/.claude`, …) stays writable and private per instance, so a second identity costs state, not a
second tool copy. Updating the tool means `holdfast run --refresh PROFILE` (the run reinstalls and re-packs). With
squashfs off, each instance installs its own copy.

A new instance starts with an empty `$HOME`: writable state of its own. The tool comes from the shared image, packed
by the first run of any instance (so a cold `holdfast run claude@work` just installs it and packs it). Nothing is
ever copied from another identity — each instance's config and history are its own. Only one sandbox per instance
runs at a time. The
instance is a choice made per run, not a profile key: one file describes the app once. `holdfast print`/`check` name
the instance in their output (`claude@work`) and create nothing.

## Userland modes

- **`mode = host`**: a tmpfs root is assembled from
  - the library files of the profile's `[libs] use` set, taken from the saved per-OS file list in `data/os`
    (`libs = minimal`, the default; create/verify the lists with `holdfast libs`), or `/usr/lib*` read-only with `libs = full`,
  - each binary in `[bin] allow`, bound individually at `/usr/bin/<name>`,
  - the files you list in `[fs]`.

  Anything not listed does not exist.
- **`mode = bundle`**: the userland is a private Alpine or Debian rootfs, `~/.local/share/holdfast/bundles/<os>/rootfs`,
  shared by every profile that names the same `os`. There is no setup command: the first `holdfast run` creates it.
  Everything that touches the downloaded bytes runs inside sandboxes (no host process handles the tarball): a throwaway
  network-restricted sandbox downloads it over HTTPS, checks the sha256 (pin it in the `data/os` file) and extracts it,
  then another runs `apk add` or `apt-get` for the os packages (the one step that needs a writable userland and userns-root), and each
  `[recipes] use` recipe (`data/recipe`) runs as an ordinary run of the profile itself, with the recipe's own network, to install
  extra tools into its persistent `$HOME`. Day-to-day runs mount the userland read-only.
  Changing the `data/os` file makes the next run refuse until you `holdfast run --refresh PROFILE` (rebuild; changes made
  inside the userland are discarded); an edited recipe is refused the same way and re-run by `--refresh`. It is all plain folders: `holdfast doctor` prints the data directory; to remove a
  userland or a profile's saved `$HOME`, delete its folder (`bundles/<os>/`, `profiles/<name>/`, or one instance's
  `profiles/<name>/instances/<instance>/`).

## Network

| mode | what the sandbox gets |
|---|---|
| `none` (default) | a fresh empty network namespace |
| `pasta` | a private namespace via `pasta` with internet but no LAN (`lan = yes` opens it; `allow` narrows it to listed hosts; `internet = no` blocks internet and LAN, leaving only `connect_ports` on host loopback); host loopback services (unless listed in `connect_ports`) and inbound ports are unreachable, and host abstract sockets are not shared. `expose = PORT` + `holdfast run SOURCE --bridge TARGET:PORT` lets another sandbox reach that port while the target runs; a source-side guard rejects forwarding as soon as that target generation exits, even if the host port is reused |
| `host` | the host's network namespace, **including abstract unix sockets such as the X11 server's**: avoid |
| `wireguard` | WireGuard inside `hf-<profile>` with a kill switch, see `docs/NETWORK.md` |

## Display

A profile only names one: `[display] use = auto`. The file in `data/display/` says what it is, with one choice, `server`:

| `server` | what happens |
|---|---|
| `xephyr` | X11. A private X server (Xephyr) with a random cookie; only its socket enters the sandbox. X needs a separate window manager, so the file can set `wm` (e.g. `i3`), plus `size` and `xauth` |
| `host` | your real session: the Wayland compositor socket if `WAYLAND_DISPLAY` is set, otherwise your X server. Nothing else to configure (Wayland has no window-manager/server split). The sandbox profile must say `allow_host = yes`, because it hands over your screen and input |
| `auto` | follow the session like `host`, but keep X11 private: the Wayland compositor socket when `WAYLAND_DISPLAY` is set (needs `allow_host = yes`), otherwise a private Xephyr server described by `size`, `xauth` and `wm`. One profile then works on both sessions |

Each protocol is a backend in `src/protocol/display/` that turns the choice into plain data (files to bind, environment variables,
an optional background command), so the rest of holdfast does not know which protocol is in use. A private Wayland compositor
(cage, weston) would be a new `server` value; it is not implemented yet.

## Working tree

`cwd = ask|yes|none`: the current directory is bound read-write at `/shared`; every `.git` (directory *or*
worktree/submodule file) inside is re-bound read-only. A symlinked `.git` is refused.

## Policy

Before any host path is bound it is canonicalised (symlinks resolved) and checked against a deny-list (`~/.ssh`,
`~/.gnupg`, cloud/browser credentials, `/etc/shadow`, docker/libvirt sockets, session bus, ...) and a sensitive-root list
(`/`, `$HOME`, `/home`, removable-media roots, `/usr`, `/etc`, ...). A mount is refused if it *is*, is *inside*, or would
*contain* a denied path. Extend with `[fs] deny = ...`.

## Terminal and syscalls

The sandbox runs on its own pty with its output filtered (`terminal = filter`), and a default seccomp denylist is applied
(`seccomp = default`). Details: `docs/PROFILE_REFERENCE.md` ("Terminal filter", "Default seccomp filter").
