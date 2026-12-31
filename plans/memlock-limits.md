# Plan: finite configurable memlock policy (do soon)

Status: **implemented** (profile `[limits] memlock`, host config default, child pre-exec RLIMIT_MEMLOCK, finite GPU
checks/doctor, docs and tests). Kept here as the design record; separate from the Phase 4 VM/VFIO plan.

## Problem

`gpu_host_limit_problem()` currently requires `RLIMIT_MEMLOCK` to be unlimited on every GPU run and tells the user
to run `ulimit -l unlimited`. Two things are wrong with that:

- Unlimited memlock is not least privilege: a process in the session can lock all RAM.
- On many hosts soft = hard = 8 MiB. An unprivileged process cannot raise its hard limit, so
  `ulimit -l unlimited` fails; the real prerequisite is a finite hard limit configured by PAM/`limits.conf` or the
  service manager, or by a trusted launcher before dropping privileges.

The sandbox process should inherit its resource limits from its parent and never try to raise them after creation.

## Design

- **Host config default:** add `[limits] memlock = SIZE` to `~/.config/holdfast/config` (host-only, 0600, denied to
  sandboxes, same protection as `[gpu] preferred`). This is the default cap/requirement for sandboxes on this host.
- **Profile override:** add optional `[limits] memlock = SIZE` to profile files. It can narrow the host default or
  declare a requirement, but can never exceed the host config default; an explicit profile value above the host
  default fails closed with an actionable message.
- **Host hard limit:** PAM/`limits.conf` or the service manager must provide a hard `RLIMIT_MEMLOCK` at least the
  selected value. holdfast cannot raise a hard limit itself when running unprivileged.
- **Launcher applies the child limit:** before exec, the trusted launcher sets the child's `RLIMIT_MEMLOCK`
  (soft and hard) to the selected <= host-hard value. The sandbox is never run as root; privilege drop stays in
  `setpriv`. If the host hard limit is below the selected value, fail before starting the sandbox with exact
  instructions for raising the hard limit (PAM/`limits.conf`/service manager), not `ulimit -l unlimited`.
- **Per-run fallback (decided):** on a real interactive `holdfast run`, when the host hard limit is too low, print the
  permanent guidance and ask a y/N to use `sudo prlimit --memlock=BYTES:BYTES -- setpriv --reuid=...` around only that
  sandbox. This sets the child soft+hard, drops to the user before exec (never root), revokes the sudo ticket when done,
  and leaves the rest of the login session unchanged. `print`/`check`, non-interactive runs, and `-y` do not auto-answer;
  they fail closed. Requires `sudo`, `prlimit`, and `setpriv`.
- **No silent unlimited default:** when neither host config nor profile sets a value, do not demand infinity. GPU
  profiles that need pinned memory should declare a finite value (and the docs should show a sensible example, e.g.
  64 GiB, to tune to VRAM/host RAM). `doctor` should report the host hard limit and whether the policy is satisfied.

## Implementation notes

- `select_memlock(host_default, profile_value)`: 0 = unset. With only a profile value, that finite requirement is used
  and still checked against the host hard limit. If the host config default is set, a profile value may narrow it but a
  higher profile value fails closed. Both unset means no memlock requirement and no rlimit change.

## Touch points

- `src/core/limits.{hpp,cpp}`: add `memlock_bytes` to `ResourceLimits`, parse via existing `parse_memory_size`,
  select effective value from host config/profile, expose child `setrlimit` helper.
- `src/core/profile.{hpp,cpp}`: parse `[limits] memlock = SIZE` strictly (once, finite > 0).
- `src/core/config.{hpp,cpp}`: add `[limits] memlock` to host config parser/writer (currently only `[gpu] preferred`).
- `src/util/sys.{hpp,cpp}` / `src/core/launch.cpp`: apply RLIMIT_MEMLOCK in the child before exec (same pre-exec hook
  area as cgroup membership); the parent's limits must not change.
- `src/core/session.cpp`, `src/core/gpu.cpp`, `src/cli/doctor.cpp`: replace the unlimited check with the finite policy
  check; update warning/error text and `doctor` rows.
- `docs/PROFILE_REFERENCE.md`, `docs/SAFETY.md`, `docs/THREAT_MODEL.md`, `README.md`: remove "unlimited" requirement
  and document `[limits] memlock`, host default, and PAM/service-manager setup.
- `tests/test_main.cpp`: parse/reject sizes and duplicates, host-config round-trip (0600), profile vs host precedence
  and fail-closed above host default, child rlimit applied while parent unchanged, error text no longer suggests
  `ulimit -l unlimited` when hard is finite, plus the privileged fallback argv builders (sudo/prlimit/setpriv and
  netns ordering).

## Acceptance

- A GPU run with a finite host hard limit (e.g. 64 GiB) succeeds without `ulimit -l unlimited`.
- A sandbox trying to raise memlock above the selected child limit cannot do so.
- Requesting a value above the host hard/config default fails before launch with exact remediation.
- Host config remains host-only and is never mounted into any sandbox.
