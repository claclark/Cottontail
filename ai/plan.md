# Current Plan

## Working Rule

No coding without a concrete reason, discussion, and explicit confirmation
from the user. Documentation review or approval of one narrow change does not
authorize adjacent source changes.

Work on one agreed step at a time. Approval for one step does not authorize
starting a later step. Entries in `ai/improvements.md` are possibilities, not
active work, until the user promotes one into this plan.

If an agreed change appears to require a broader abstraction or materially
different design, stop and discuss it. Proposals for cleanup and refactoring
are welcome, but they also require discussion before implementation.

For the current Meadowlark push, the user makes all commits and runs the
regression tests. Agent verification is compile/build-only unless the user
explicitly requests a runtime experiment or test run.

When an agreed step is complete, move its checkpoint to
[completed.md](completed.md). Keep verification status with the checkpoint.

## Active Direction: Ship Meadowlark

The next step is to exercise the managed workspace through the Python wrapper
in the sibling Meadowlark repository. Repeat the collection test across a
server restart. An unchanged `./collection.tsv` should keep its original
`/` interval and its TF-IDF completion record, and BM25 should still find
its passages. Wheel packaging and the alpha release belong to that repository.

The managed tree is an agent's workspace. A downloader, converter, or script
can read and write ordinary files without knowing about Meadowlark. The live
index gives agents a memory they can query across those files and across
sessions. A Git pull that changes the working tree feeds the same monitor.
An independent watchdog could periodically run `git pull --ff-only` in a
GitHub checkout. Meadowlark excludes `.git` from indexing. Keep `.meadow/`
out of version control.

### Python workflow

`Meadow.manage(directory)` creates and opens a managed workspace.
`Meadow.open()` opens the current directory by default. Within
`with meadow:`, `meadow.hopper(gcl)` and `meadow.translate(p, q)` use the
same read snapshot. The wrapper also exposes `bm25`, `ssr`, and `forage`.

Tagged JSON insertion is available through the native Meadow API and RPC.
Its Python binding is still outstanding. Agents can write large inputs into
the managed tree and query them once the monitor commits them. When the
wrapper settles, give the workspace a short
`README.md` for a newly arrived agent. Show how to open it, discover files
with `/`, discover tag shapes with `#`, and retrieve a result. The meadow
itself supplies the current inventory.

Use [completed.md](completed.md) for the milestones behind this release and
[improvements.md](improvements.md) for possible follow-ups. See
[meadowlark.md](meadowlark.md) for the current ingestion and restart contracts
and [memory.md](memory.md) for deferred server memory work.

## Parked Regexp Work

- Continue normal dogfooding during Meadowlark work. Once the collection is
  useful, return to indexed regexp execution, then add useful follow/union
  special cases to both the index and scanner.
- Keep the existing matcher and runner design while collecting workloads.
- Dictionary-backed short matching, Warren phrase/regexp entry points,
  cross-line code ingestion, and exhaustive indexed literal testing remain
  unfinished. Their place in the regexp return plan is in regex.md.
- The frontier-based seeking discussion is preliminary, not a proved general
  algorithm. No follow decomposition or general springy-NFA runner was added.

Current implementation: [cgrep.md](cgrep.md).
Indexed foundations, return plan, and design questions: [regex.md](regex.md).
Search-tool limitations: [cgrep-improvements.md](cgrep-improvements.md).
Historical changes: [log.md](log.md).
