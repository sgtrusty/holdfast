# Plan: stop `--refresh` and stamps rebuilding more than they need to

Status: idea, nothing started.

Found while iterating on `inb4doc` (a GUI dep set on `alpine-3.24-gui`). Nothing is wrong, but it is slow and noisy.

What happens today (`bundle_ensure`, `dep_stamp`, `bundle_spec` in `src/core/bundle.cpp`):

- `--refresh PROFILE` puts **every** dep of the profile in the install list (`if (refresh || have.empty())`), even a dep
  whose stamp still matches. Fixing a one-line `run` dep therefore also re-downloads and re-installs a ~1 GB `packages` layer
  (the Qt WebEngine layer, 284 packages) that did not change.
- A `packages` layer's stamp includes `bundle_spec(os)`. Any edit to a `data/os` file (a package added, then removed again)
  changes that hash, so the shared userland is rebuilt and the layers of **every** profile on that os go stale and must be
  re-taken, even when the layer's own package list is identical and the files in the userland it diffs against are
  unchanged for it.
- Without `--refresh` a changed recipe is a hard error ("changed since it was installed"), so `--refresh` is the only way
  forward, and it is the all-or-nothing form above.

Ideas, smallest first (none started):

1. **Refresh only what is stale.** `--refresh` keeps its meaning for the userland, but a dep is reinstalled only if its
   stamp differs, or if it is named (`--refresh=inb4doc`, or `--refresh-dep=NAME`). A bare `--refresh` stays "rebuild
   everything" for people who want that. A matching stamp means the recipe text, os spec and format are byte-identical,
   so skipping is safe.
2. **Re-take a `packages` layer only when its inputs change.** Stamp it on the package list plus the os *source* (release
   and pinned hash) and the os packages it depends on, not the whole os file. Needs care: a layer is a diff against the
   userland, so a changed os package that the layer also touches must still invalidate it.
3. **Do not rebuild the userland for an os edit that cannot change it** (comments, ordering). `bundle_spec` already hashes
   parsed values, so this already holds for comments; ordering of `packages` does not.
4. **Let `run` deps see earlier layers** (`dep_profile()` clears `dep_use`/`deps`, so a recipe cannot use a tool from a
   `packages` layer, and `needs` is checked against the base only). Today a recipe's tools must be in the shared os file,
   which is what invalidates every profile on it. Mounting the already-installed layers read-only for a `run` dep removes
   that coupling. Decide the ordering rule first: layers declared before the run dep in `[deps] use`.
5. **`data/lib` for bundles.** A lib file could carry `alpine_packages` / `debian_packages`, so `[libs] use` provides a
   tool for a bundle as it does for a host profile. Only worth it together with 4: otherwise those packages would have to
   go into the shared os file again. Not done: `data/lib` is host-mode only today (`docs/DATA.md`, "How a minimal profile
   resolves").

Not a bug but a trap: a profile edited in this tree is only seen when holdfast reads this `data/` directory. Run with
`HOLDFAST_DATA=/path/to/holdfast/data`, or `predep install` again, or an older copy under `~/.config/holdfast/data` or
`/opt/holdfast` wins (the first match wins, see `docs/DATA.md`).
