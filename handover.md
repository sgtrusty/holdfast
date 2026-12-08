# Handover — fixing the `pipeline` package layer

Date: 2026-12-08
Repo: `/shared` (holdfast)

## Objective

Make the `pipeline` profile (a `packages` dep, `data/dep/pipeline.profile`) install and run inside its
Alpine bundle userland (`data/os/alpine-3.24-gui.profile`). Fix errors as they surface. Preserve the
fail-closed security posture described in `AGENTS.md`.

## Constraints / invariants that matter here

- bwrap **0.9.0** is the reference version (`AGENTS.md`); do not rely on newer-only features.
- Every host path entering the sandbox from user/profile input goes through `Policy::check_bind`.
- No shell strings for programs (`hf::run/capture/spawn`, argv vectors).
- Fail closed: unknown/invalid input throws; never downgrade an error to a warning to make it work.
- Defaults stay restrictive; a new capability is opt-in.
- stdout is data; logs on stderr.
- Zero warnings (`-Wall -Wextra -Wpedantic -Wshadow -Wconversion`, `-Werror` on by default).

## Work already done (uncommitted)

All of the following is in the working tree, compiled warning-free, and covered by unit tests.

### Earlier fixes

- Removed the unused `const Profile& p` parameter from `mount_dep_delta`.
- `src/ui/clipboard.cpp`: include `<poll.h>` instead of `<sys/poll.h>`.
- `packages` dep deletions supported as **tombstones** (`X` lines: empty file / empty dir).
- `Policy::allow_ro(<state>/deps)`: the generated layer may be read-bound; write binds and the rest of
  the data dir stay denied.
- New symlinks are emitted as `L <path>\t<target>` and recreated inside the sandbox with `--symlink`,
  never as bind sources (bwrap resolves a bind *source* on the host: `bin/arch -> /bin/busybox` was
  reading the host's `/bin/busybox`).
- `resolve_within()` simulates sandbox link resolution: absolute targets re-rooted at the copied
  userland, `..` clamps at the root (never escapes).
- Changes a per-entry bind cannot express — removed symlink, retargeted symlink, file↔dir kind change —
  **promote the parent directory** to an opaque whole-dir `D` bind copied from the installed tree.
  Top-level promotions and promotions directly under `/etc` are refused.
- The dep layer may not override holdfast's synthetic `/etc` entries (`etc_skip` filtering).
- `dep_stamp` includes a layer-format tag `pkg-delta-2` plus the os spec, forcing a retake of layers
  built by older holdfast.
- Docs updated: `docs/DATA.md`, comments in `src/core/bundle.hpp`, `src/core/bundle.cpp`,
  `src/core/plan.cpp`.
- Unit tests: **445 checks, 0 failed** (built locally with the libseccomp stub, see below).
- Build artifacts were removed after the last test run.

### Files touched

```
MM docs/DATA.md
MM src/core/bundle.cpp
MM src/core/bundle.hpp
 M src/core/paths.cpp
 M src/core/paths.hpp
MM src/core/plan.cpp
 M src/core/session.cpp
M  src/ui/clipboard.cpp
MM tests/test_main.cpp
```

No commits made.

## Current blocker

After `holdfast run --refresh pipeline`, the userland is rebuilt and the layer is taken, then the final
sandbox fails:

```
bwrap: Can't create file /usr/include: Read-only file system
```

### Diagnosis

- The message is **not** from `--file`. holdfast never emits `--file` (`grep -rn -- '--file' src`).
- The user's bwrap is a newer/main build where *all* destination-node creation (including `--dir` and
  bind mount points) uses `die_with_error("Can't create file %s", ...)`. Older bwrap said
  `Can't mkdir` / `Can't create file at`. So bwrap is failing to create a **mount point** at
  `/usr/include` under a read-only mount.
- `mount_bundle_rootfs()` (`src/core/plan.cpp`) binds `bin`, `sbin`, `lib`, `lib64`, `usr` from the
  rootfs **read-only**.
- The delta now almost certainly contains `D usr/include` (or an equivalent entry). `mount_dep_delta()`
  emits `--dir /usr/include` (and/or a bind whose destination does not exist), which bwrap cannot
  create inside the read-only `/usr` bind → `EROFS`.
- `/usr/include` is just the first such entry. Any **new name** the install adds under a read-only base
  subtree (new `/usr/share/pipeline`, new `/usr/bin/...`, new symlink, etc.) hits the same wall. The
  per-entry-bind design only works for **overwriting existing** paths; it cannot add new names under a
  read-only bind.

### Why it surfaced only now

The previous run died earlier, on `bin/arch` (symlink used as a bind source). That is fixed. The next
op in the plan is a `--dir` for a directory the installed copy gained, and it fails on the read-only
`/usr`.

## Options for the structural fix (none implemented yet)

1. **Writable spine (bwrap 0.9-compatible).**
   For every base directory that contains a new delta entry, `--tmpfs` that directory and re-bind its
   base children read-only, recursing only along affected paths. New entries are then created in the
   tmpfs and bound from the delta. Correct, no data duplication, works on 0.9. Downside: more plan ops
   (potentially thousands for `/usr/bin`, since Alpine's `/bin` is a link into it); needs care to keep
   permissions/order and to avoid hiding unchanged children.

2. **Hardlink-merged upper tree.**
   Build a complete merged tree for the affected roots (or the whole userland) using hardlinks for
   unchanged files and real copies for changed/new ones, then bind whole `/usr`, `/bin`, etc. Simple
   mount model, correct, data stays shared on the same filesystem. Downside: duplicates the directory
   tree/inodes and changes the layer format again (stamp bump); larger apparent layer.

3. **bwrap overlay (`--overlay-src`, `--overlay`).**
   Cleanest conceptually, but **not available in bwrap 0.9.0** (the user's newer bwrap has it). Using it
   would conflict with the reference-version rule in `AGENTS.md` unless the project deliberately raises
   the minimum bwrap version.

4. **Promote the nearest existing ancestor with a full copy.**
   Fits the current `D` model and works on 0.9, but for `usr/include` the nearest existing ancestor is
   `/usr`, so the layer would contain a copy of all of `/usr` (hundreds of MB). Not attractive.

**Recommendation:** option 1 if bwrap 0.9 compatibility is mandatory; option 2 if robustness/simplicity
matters more than inode/disk overhead. A decision is needed before rewriting the layer mounting model.

## Local build / test (this container)

`premake5` is absent and `libseccomp-dev` is missing, so use the premake-generated makefiles with
overrides and a stub libseccomp:

```
CFGDEFS='-DHOLDFAST_VERSION="0.1.0" -DHOLDFAST_SHARE_DIR="/opt/holdfast" \
  -DHOLDFAST_HAVE_SECCOMP=1 -DNDEBUG -D_FORTIFY_SOURCE=2'

make -f holdfast_core.make config=release CPPFLAGS='-I/tmp/opencode/shim' \
  DEFINES="$CFGDEFS" LIBS='-lpthread' -j"$(nproc)"

make -f holdfast_tests.make config=release CPPFLAGS='-I/tmp/opencode/shim' \
  DEFINES="$CFGDEFS" LIBS='bin/libholdfast_core.a -lpthread /tmp/opencode/shim/libseccomp_shim.a' \
  -j"$(nproc)"

./bin/holdfast_tests
```

- `/tmp/opencode/shim/` holds the local libseccomp stub (`seccomp.h`, `shim.c`,
  `libseccomp_shim.a`). Keep or recreate it for test builds in this container.
- After building, remove `obj/`, `bin/holdfast`, `bin/holdfast_tests`, `bin/libholdfast_core.a` to leave
  the repo artifact-free.
- On a normal machine run the canonical gates: `predep check` and `predep e2e`.

## Key file map

| Area | File |
|---|---|
| Delta computation / install / stamp | `src/core/bundle.cpp` (`write_delta`, `resolve_within`, `copy_tree`, `same_entry`, `entry_exists`, `install_package_dep`, `dep_stamp`) |
| Delta manifest parse + mounts | `src/core/plan.cpp` (`mount_dep_delta`, `mount_bundle_rootfs`, `build_plan`) |
| Layer contract / manifest format | `src/core/bundle.hpp` |
| Policy / bind checks | `src/core/paths.cpp`, `src/core/paths.hpp`, `src/core/session.cpp` |
| Tests | `tests/test_main.cpp` |
| Docs | `docs/DATA.md` |
| Profile | `data/dep/pipeline.profile` |
| OS spec | `data/os/alpine-3.24-gui.profile` |

## Next steps

1. Decide on the structural fix (option 1 or 2 above, most likely).
2. Implement it in `src/core/bundle.cpp` and/or `src/core/plan.cpp`; bump the layer-format tag in
   `dep_stamp` if the manifest/layout changes.
3. Add unit tests for the new mount construction (new dir/file/symlink under a read-only base subtree,
   unchanged children still visible, `/etc` and top-level guards intact).
4. Re-run the local build/tests; if on a real host, `predep check` and `predep e2e`.
5. Ask the user to run `holdfast run --refresh pipeline` so the layer is retaken with the new format;
   `--refresh` re-runs the deps but does not refetch the rootfs unless its spec changed.
6. Investigate separately which package creates `/usr/include` if curious — it explains the first
   failing entry but **not** the underlying mount-point limitation.
