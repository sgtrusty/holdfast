# Security audit — branch `v0.0.3`

Date: 2027-01-01
Scope: branch `v0.0.3`, with focused review of the 2026-12-31 commits and the 2027-01-01 bridge commit
`36ed4f9` (`feat(bridge): allow 2 apps to comm.`).

## Summary

The main risks were in the new sandbox-to-sandbox bridge: source-side forwarding outlived the target, state
publication raced target teardown/port reuse, and a custom `HOLDFAST_HOME` escaped the default policy deny list.
The bridge was redesigned around a persistent owner lock, an exclusive per-generation lease, atomically published
state containing verified listener inodes, and a source-side guard listener that remains bound for the whole source
run. Policy, profile validation, ownership, profile exposure, and stale documentation were also corrected.

| # | Severity | Finding | Status |
|---|----------|---------|--------|
| 1 | High | Source-side `pasta -T` bridge forwarding outlived the target. If the target exited and its host loopback port was reused, the source could connect to an unrelated loopback service. | Fixed |
| 2 | High | `Policy` denied the default `$HOME/.local/share/holdfast` tree only. With `HOLDFAST_HOME` overridden, a profile could mount `$DATA`/`$STATE` writable and forge `bridge.live` or access other state. | Fixed |
| 3 | Medium | Bridge live state was rewritten in place and read without a stable snapshot; a target could publish stale/incomplete mappings during restart. | Fixed |
| 4 | Medium | `BridgeExpose` unlinked `bridge.live` before releasing its flock, allowing an unlink/lock race against a replacement target. | Fixed |
| 5 | Medium | Exposed host ports were chosen with a bind/close TOCTOU and published before pasta's listeners existed. | Fixed |
| 6 | Medium | `[network]` parsing allowed `connect_ports` to collide with `publish`/`expose` on the same namespace-side port. | Fixed |
| 7 | Low | Exposed host-loopback listeners are unauthenticated and reachable by any local process; Pyroclast profiles also unnecessarily published the model API to the host. | Mitigated/documented |
| 8 | Low | Bridge state/lock/lease files created while running via sudo were not chowned to the target user. | Fixed |
| 9 | Low | Stale `data/artifact`, `data/dep`, and `[deps]` references remained in docs, doctor output, and a test name. | Fixed |

## Details and fixes

### 1. Bridge lifetime and port-reuse race (High) — fixed

Redesigned `src/core/bridge.cpp` / `src/core/bridge.hpp` and updated `src/core/session.cpp`:

- `bridge.lock` is now persistent and never unlinked. The live target holds it exclusively for its lifetime, so
  ownership serialization no longer depends on unlinking the lock/state file.
- Each target run creates a random generation token and an exclusive generation-specific lease file
  (`bridge.<generation>.lock`). The source opens and retains that lease fd for its entire run.
- `bridge.live` is published atomically (temp file + `rename`) as v2 state containing profile, instance, pid,
  generation, and `{target port, host port, listener inode}` mappings.
- Before publishing, the target verifies each host-loopback listener exists and is owned by a process in its process
  tree (`/proc/net/tcp` inode + `/proc/<pid>/fd`).
- A source `--bridge` no longer forwards directly to the target's host endpoint. It starts a RAII `BridgeGuards`
  listener bound to its own host loopback port for the source's whole lifetime and proxies through it. The guard
  verifies both the generation lease and the exact listener inode before forwarding. After the target exits, the
  source guard keeps its port bound and rejects connections rather than falling back to a reused unrelated port.

### 2. `HOLDFAST_HOME` policy bypass (High) — fixed

`src/core/paths.cpp`: `Policy` now denies the resolved `make_paths(...).data` and `.run_root` roots in addition to
the fixed home paths. Explicit internal `allow_ro` exemptions for generated deps and artifacts and `allow_rw` for an
internal artifact build cache still work. Added a regression test in `tests/test_main.cpp` covering overridden
`HOLDFAST_HOME`, state/live-file writable refusal, read-only deps/artifacts exceptions, and `run_root` denial.

### 3. In-place live state race (Medium) — fixed

Bridge v2 state is written to a private temp file, fsynced, and renamed into place while the owner lock is held.
Readers open the state file and parse a complete snapshot; incomplete/unknown/stale formats fail closed.

### 4. Unlink-before-unlock race (Medium) — fixed

`BridgeExpose` removes `bridge.live` and its lease while still holding the persistent owner lock; the lease is
closed/released before its file is unlinked, and `bridge.lock` is closed last. The persistent lock itself is never
unlinked.

### 5. Port allocation / publication TOCTOU (Medium) — fixed

Port allocation still uses the OS to choose a free loopback port, but `bridge.live` is not published until the
actual listeners exist and are verified as listening sockets owned by the target process tree. If another process
steals a chosen port or pasta fails to bind, state is not published (fail closed).

### 6. Conflicting network forwards (Medium) — fixed

`src/core/profile.cpp` now rejects `connect_ports` sharing a port with `publish` or `expose`, because pasta's
namespace-side `-T` forward would collide with the sandbox's listener. Intentional `publish` + `expose` on the same
port remains allowed (two host endpoints to the same sandbox service). Parser regression cases were added.

### 7. Local loopback exposure (Low) — mitigated and documented

The bridge endpoints remain unauthenticated host-loopback listeners for the duration of their owning process, so
any local process that can reach/guess the random port can connect. This is now explicitly documented in
`docs/PROFILE_REFERENCE.md` for both the target endpoint and the source guard listener. `docs/CONCEPTS.md` was
updated for the generation guard behavior. The Pyroclast profiles (`pyroclast-mistral5`, `pyroclast-qwen4`) now
publish only the page port `8090`; the model API remains available to other sandboxes via `expose = 8083` without
being exposed to host processes. Add `8083` to `publish` explicitly if host access to the API is desired.

### 8. Sudo ownership for bridge files (Low) — fixed

Added `own_fd()` in `src/util/sys.cpp` / `src/util/sys.hpp` (chowns to the resolved sudo target user, no-op for
normal users, throws on failure). `BridgeExpose` uses it for `bridge.lock`, the generation lease, and published
state temp files.

### 9. Stale data-layout references (Low) — fixed

- `plans/microvm-gpu.md` (split from `plans/enhanced-security.md`): completed phases removed and stale
  `data/artifact/...` references changed to `data/recipe/...`.
- `AGENTS.md`: old `data/dep`/`[deps]` guidance → `data/recipe`/`[recipes]`.
- `src/cli/doctor.cpp`: data-root help now says `recipe/`.
- `tests/test_main.cpp`: renamed stale `data/dep` test title to recipe-layer wording.

## Verification

Run in this environment:

- `g++ -std=c++20 -Isrc -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Werror -fsyntax-only` over all modified
  translation units and `tests/test_main.cpp`: **passed**.
- Manual full binary compile/link with the premake warning flags and shared defines (all `src/*.cpp`):
  **passed**.
- Manual full unit-test binary compile/link (all `src/*.cpp` except `main.cpp`, linked with `tests/test_main.cpp`):
  **passed**.
- Unit test run: **983 checks executed, 0 `CHECK` failures**. The bridge lifecycle/guard test, the
  `HOLDFAST_HOME` policy test, profile conflict tests, and recipe-layer tests all passed. Eleven unrelated tests
  that exercise the real libseccomp filter threw at runtime because this container has no `seccomp.h` /
  `libseccomp`; those are pre-existing environment limitations, not failures from these changes.
- `git diff --check`: **passed**.

Not run here because the build/test toolchain is incomplete in this container: `predep check` / `predep e2e`
(`premake5`, `libseccomp`, runtime libraries unavailable). Run those in the normal development environment before
merging.

## Residual notes

- Bridge setup fails closed if `/proc` listener/inode inspection is unavailable (for example a locked-down
  container without `/proc` access): the target still runs, but `--bridge` will not resolve/publish. No fallback to
  unverified host ports is attempted.
- `BridgeExpose`'s publisher thread keeps checking for target-owned listeners until they appear or the target exits;
  there is no timeout because the target sandbox may take an arbitrary time to start its service.
- `BridgeGuards` keeps one guard TCP listener open per `--bridge` for the source run and rejects all traffic once
  the target generation is gone. This is intentional to prevent port-reuse leakage.
