# File tree monitor architecture

A search service owns an index of filenames beneath one root. Monitor
translates the initial tree and subsequent efsw notifications into requests
to synchronize individual file paths. It owns the watch, inventory, rules,
timers, and ready queue. The service owns file reads, document formats,
transactions, and recovery from indexing errors. The interface and an
example for library users are in the [component README](../monitor/README.md).

## Inventory and startup

The caller seeds Monitor with filenames from its index. Monitor normalizes
relative names to `./sub/file` and rejects absolute or escaping paths.
Directories only organize traversal. A missing tracked file, including one
replaced by a directory or symlink, still has a name the consumer can erase.

The recursive watcher is installed before the initial walk. Callbacks and
the walk update the inventory under the same mutex. New eligible files and
missing tracked names enter the debounce queue regardless of age. Present
tracked files enter it when their mtime is at least the caller's cutoff.
At runtime, events drive reconciliation independently of file timestamps.
A missed-event notification requests a fresh walk of the affected subtree.
An ignore rule never makes an existing tracked file disappear by itself.

## Pattern resolution

The in-memory matcher accepts a rule line and tests paths relative to the
rule's directory. It distinguishes exclusion, explicit inclusion, and no
match. Ordinary glob components use POSIX filename matching. Recursive
`**` advances over pathname components. Rules retain source order.

For discovery, explicit patterns have the highest precedence. For patterns
from files, filename priority comes next, then directory depth, then line
order. An excluded ancestor prevents admission beneath it. The sorted
inventory allows the walker to visit an otherwise excluded branch when it
still contains a tracked file. Directory descriptors and no-follow opens
keep the scan and ignore-file reads beneath the watched root.

Rule files have two roles. A notification for one refreshes its directory's
rules and reconciles the subtree. Independently, the rule file can be a
tracked document or qualify for admission itself. Its sync uses the normal
debounce timer. A rename reconciles the destination before the former name.

## Delivery

Each path has at most one pending deadline and one ready-queue entry. A
pending event resets the path's quiet period. The initial delay is one
second. Once the consumer catches up, another event for a recently queued
path doubles that delay, up to 256 seconds. History expires after five
minutes. A path already in the FIFO absorbs duplicates until popped.

A single consumer can inspect the front without blocking and pop when it
is ready. A stop wakes waiters, ends watching and scheduling, and leaves
the ready FIFO available to drain. Delivery ends at pop. The consumer must
handle failures that occur after that point.

## Meadowlark integration

The server takes a Warren snapshot, reads the `/` filename inventory, and
seeds the monitor with workspace-relative entries. The server excludes its
active meadow and any path component named `.git` from both the seed and
discovery. This covers Git directories and worktree pointer files. The stored
name and the queue name use the same spelling. The server supplies `.gitignore` and `.ignore`
in increasing priority. The generic library has no dependency on Warren,
Meadowlark metadata, or either particular filename.

On startup the server passes the maximum cutoff to Monitor. The initial walk
queues newly discovered and missing paths. With the watch installed, the
server checks tracked regular files against the
`/#mtime` and `/#size` values on their `/` intervals in the startup snapshot.
A newer source mtime or a different byte size schedules a replacement. Each
check applies only when its annotation exists. An unchanged file keeps its
addresses and foraging annotations across restarts. Live events still drive
syncs directly.

The worker holds the server's forage mutex while processing startup changes
and draining ready paths. It releases the mutex before waiting on an empty
queue. A deletion reported during a forage is processed after the forage.

The server runs in the meadow's parent directory. The worker checks each
queued path for removal, symlinks, or replacement by a non-regular file. In
those cases it erases the indexed file. For a regular file, Meadowlark's
`classify` skips known unwanted extensions, then samples up to 8 KiB to
check format signatures and consistency with UTF-8. The sample may end in
the middle of a character. Embedded NUL is accepted.

Among files that pass, `.json` selects one complete JSON value and `.jsonl`
selects one value per line. TSV and code extensions select their respective
appenders, with plain text as the default. Suffix matching ignores case.
A skipped regular file leaves the index alone. The worker logs the path and
reason for each skip, read error, or append error and continues. A failed
replacement retains the previous committed version until a later sync succeeds.
The component tests cover
rule matching in memory and queue behavior in temporary trees. The server
integration tests cover synchronization into an actual meadow.
