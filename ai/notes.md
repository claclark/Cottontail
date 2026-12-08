# Cottontail Repository Notes

## Top-Level Layout

- `src/`: core Cottontail library. Public umbrella header is
  `src/cottontail.h`.
- `gcl/`: GCL query operators, S-expression parsing, legacy MT parser, and
  GCL-specific optimizer/hopper helpers. Built into the core Cottontail
  library.
- `meadowlark/`: Meadowlark layer built on top of the core library.
- `monitor/`: standalone file tree monitoring library and its tests. See
  [monitor.md](monitor.md) for the architecture.
- `apps/`: currently useful CLI binaries and dataset utilities.
- `expr/`: historical TREC/SPLADE programs, benchmarks, and scratch tools.
- `iirj/`: the paper's TREC collection-update and JSON-table experiments,
  with the TREC report script and JSON collection builder.
- `src/collection.*` and `src/walk.*`: shared collection-ingestion and
  filesystem-walking helpers, built into `//src:cottontail`.
- `test/`: Bazel C++ tests. `//test:tests` is the aggregate target;
  focused targets cover Hazel, the optimizer, NFA, cgrep, SPLADE, and CLI cases.
- `ai/`: agent-facing architecture notes, plans, logs, and progress notes.
  `ai/completed.md` records completed milestones and their verification.
  `ai/consolidation.md` is the completed Bigwig/Hazel consolidation checkpoint;
  `ai/memory.md` is the deferred Warren memory-trimming design checkpoint.
  `ai/splade.md` records user-run SPLADE performance and effectiveness baselines.
- Local `*.burrow` and `*.meadow` directories are working indexes/examples and
  are ignored by Git.

## Core Architecture

- `Warren` (`src/warren.h`) is the central query/mutation interface. It owns or
  exposes `Working`, `Featurizer`, `Tokenizer`, `Idx`, `Txt`, `Annotator`, and
  `Appender`. Query access to `idx()` and `txt()` requires `start()`/`end()`.
- A clone of a started Warren should preserve the same read snapshot and come
  back started. Cloning does not clone an active write transaction; writers must
  call `transaction()` on their own clone.
- `Working` (`src/working.h`) abstracts filesystem storage, naming, temp files,
  readers/writers, and preload hints.
  Its constructor shell-quotes directory names for mkdir and `temp.*` cleanup,
  including literal single quotes; only the cleanup suffix is glob-expanded.
- `WLock` (`src/wlock.*`) supplies `obtain`, `create`, and `recreate` factories
  for directory burrows. It owns a Working and a nonblocking exclusive flock
  descriptor, closing the descriptor on destruction. Simple remains unlocked;
  recreating Simple is refused. `name()` exposes the type discovered from DNA
  on obtain or supplied to create/recreate; a lock-only burrow without valid
  DNA has an empty discovered name. `status()` tracks preparation and the
  single activation attempt. A failed handle retains its activation error.
  Warren's directory factories, Bigwig's path factories, and consolidation
  use WLock. Warren opens standalone Hazels directly.
- Warren's named opener accepts `"simple"`. Its recipe-based creation overload
  builds Bigwigs, with optional recreation of an existing recognized burrow.
  `Warren::local(wlock, error)` activates with a caller-held lock.
- `SimpleWarren` is the flat-file Warren implementation reconstructed from DNA
  metadata in a burrow.
- `Bigwig` is the dynamic Warren backed by `Fiver` shards and `Fluffle` state.
  Meadowlark creation goes through Bigwig.
  Its private WLock overloads activate an existing burrow or initialize an
  empty one with a recipe. Warren and Bigwig's public path factories delegate
  to them. Clones and merge workers share the Fluffle and its lock.
  Public in-memory creation uses `Bigwig::make_in_memory(recipe, error)`.
  Hazel merges use the Working owned by WLock. `Bigwig.LockedFactories`
  covers the factory paths and ownership lifetime.
- `Fiver` is the mutable/transaction shard format used by Bigwig. Readying a
  working-backed Fiver always serializes a commit artifact, including for a
  write-free transaction or physical text that tokenizes to no annotations.
- `Hazel` is the immutable single-file shard format produced from Fivers and
  opened as a standalone Warren.
- Major objects are intended to be safe for concurrent use unless documented
  otherwise. Hoppers are the important exception: they are stateful cursors
  and should be created and owned independently by each thread.

## Main Component Families

- Storage/indexing: `idx.*`, `simple_idx.*`, `simple_posting.*`, `txt.*`,
  `simple_txt*`, `fastid_txt.*`, `hazel.*`, `fiver.*`, `bigwig.*`.
- Ingestion/mutation: `builder.*`, `simple_builder.*`, `appender.*`,
  `annotator.*`, `scribe.*`.
- Query execution: `gcl/*`, `hopper.*`, `array_hopper.*`, `eval.*`,
  `ranking.*`, `ranker.*`.
- Text/feature processing: `tokenizer.*`, `ascii_tokenizer.*`,
  `utf8_tokenizer.*`, `featurizer.*`, `hashing_featurizer.*`,
  `json_featurizer.*`, `tagging_featurizer.*`, `vocab_featurizer.*`,
  `stemmer.*`, `porter.*`.
- Compression/stats/support: `compressor.*`, `post_compressor.*`,
  `tfdf_compressor.*`, `zlib_compressor.*`, `bad_compressor.h`, `stats.*`,
  `df_stats.*`, `idf_stats.*`, `field_stats.*`, `read_gate.h`.

## Failure Reporting

- `safe_error(error)` records a recoverable error with a source-file/line
  suffix. `affirm(condition, message)` in `src/core.*` is always evaluated,
  including under `NDEBUG`; failure prints `cottontail: message [file:line]`
  to stderr and aborts. The default message is `internal failure`. Both use
  the existing `__FILE__`/`__LINE__` convention.
- Fiver's commit link and four `SimpleTxtIO` recovery truncations use `affirm`
  so their system calls are not compiled out. Stats tokenizer setup also runs
  under `NDEBUG`, but a missing tokenizer returns `nullptr` through the normal
  error mechanism rather than aborting.
- `open_meadow` checks `Warren::make` before starting the Warren and preserves
  its open error on failure.

## Current GCL Optimization Notes

- GCL query code lives in `gcl/` and remains part of the core Cottontail
  library through `//src:cottontail`.
- `gcl/optimizer.*` is on by default. `Optimizer::disable()` remains available
  for explicit comparisons, and `apps/ssr-server` exposes this through the
  `set_optimizer` protocol command.
- `Optimizer::estimate_memory(...)` accepts either a GCL string or an
  `SExpression`. It expands phrases, deduplicates term features, sums their
  index counts, and estimates decoded posting payload as three `addr` values
  per posting. Invalid strings, null expressions, and null Warrens estimate
  zero. It uses only the generic Warren tokenizer, featurizer, and index
  interfaces. The estimate does not include operator objects, materialized
  results, allocator overhead, or Warren-specific secondary caches.
- The old estimated-count rewrite for top-level
  `(<< (^ a b c ...) Q)` was removed. The current optimizer rule is narrower:
  entering `+` turns on a materialization context for its children; the first
  containment operator under that context (`<<`, `>>`, `!<`, or `!>`) is wrapped
  as `(materialize X)` and then treated atomically for further optimization.
  A nested `+` below that materialized node can start a new context.
- Phrase expansion produces containment (`>> (# n) (... ...))`, so a phrase
  branch under `+` is materialized at the phrase containment, not at the
  internal ordered-window node.
- Active `Materialize` fully enumerates the child hopper once with repeated
  `tau(p + 1)`. It preserves empty and singleton fast paths; for two or more
  postings it now pushes directly into `SimplePosting` and returns an
  `ArrayHopper` over that storage, avoiding the previous temporary vector plus
  shared-array copy. `SimplePosting` omits `q` storage when `q == p` and omits
  `v` storage while all values are `0.0`; those are semantic defaults restored
  by the hopper path.
- The sparse lazy-materialization map experiment remains behind disabled
  `COTTONTAIL_GCL_MATERIALIZE_LAZY` preprocessor branches for reference.
- `Hopper` accessor memoization now reuses cached answers across semantic
  intervals, not just exact keys: `tau` reuses when `p >= k >= cached-k`,
  `rho` when `q >= k >= cached-k`, `uat` when `q <= k <= cached-k`, and `ohr`
  when `p <= k <= cached-k`.
- `apps/ssr-server` serves JSON-line SSR requests over localhost for one or
  more burrows, and `apps/ssr-client` is the interactive client for
  query/next/full-document use. `apps/ssr-client.py` is the standard-library
  Python example client for the same protocol.
- On Linux, each new SSR query checks `/proc/meminfo`. If `MemAvailable` is
  below one third of `MemTotal`, the server trims every persistent collection
  Warren. It rejects the query through the normal JSON error response when the
  summed Warren estimates exceed one eighth of `MemTotal`. Both checks fail
  open on non-Linux systems or unreadable memory information.
- `expr/ssr-timing` is a batch timing client for an existing `ssr-server`.
  Usage is `ssr-timing port timing.queries [seconds]`. Each query file row has
  a qid and a query. The client runs each query as `c/opt`, `w/not`, then
  `w/opt`, checks that returned docnos match, prints each timing as it arrives,
  appends flushed records to `timing.log`, and stops after a returned query
  exceeds the optional/default slow-query threshold.
- Informal reweighting of the stratified SSR timing sample suggested roughly a
  one-quarter reduction in average query time and removal of the extreme tail.
  Full materialization can still make some common phrases, notably
  `united states`, slower. See `ai/gcl-optimizer.md` for the measurement context.
- `SimpleIdx` posting-cache eviction is currently compiled out with
  `COTTONTAIL_SIMPLE_IDX_CACHE_EJECTION` set to `0`; cached postings remain for
  the life of the `SimpleIdx` unless the idx is reset or destroyed.

## Meadowlark Map

- `meadowlark/meadowlark.*` owns Meadowlark creation and format-specific file
  ingestion; `meadowlark/metadata.*` owns typed metadata creation and forager
  metadata parsing.
- `meadowlark/meadow.*` exposes tagging, foraging, pipeline ranking, and SSR
  over a local or remote Warren. `Meadow::warren()` gives direct access to the
  underlying index. See the [server architecture](server-architecture.md).
- `meadowlark::append_all(...)`, declared in `meadowlark/meadowlark.h`, owns the
  typed input plan and dispatch used by `apps/meadowlark`. Batch append and
  managed startup use `FileFreshness` to compare the source with the indexed
  mtime and size. Foraging uses indexed filenames and completion records.
- `meadowlark/forager.*`: transaction-neutral workers for pluggable annotation
  passes over file-scoped GCL query results.
- Current foragers include `tf-idf_forager.*` and `null_forager.h`.
- The durable format, metadata, provenance, and restart conventions are in
  `ai/meadowlark.md`. The concise model bootstrap is
  `ai/exploring-meadowlark.md`. The implemented file-oriented foraging model is
  recorded in `ai/forager.md`.
- The normalized pathname marks the canonical `/` entry, each file-specific
  `@` record, and each whole `/.` chunk with its leading `//`. File metadata
  sits outside the chunks. Shared forager definitions carry no pathname.
- New `/` and `//` filename text uses internal JSON string delimiters so display
  preserves leading punctuation. Tokenless files publish `/`, `@`, and `//`,
  all marked with the pathname, without a `/.` chunk or `:` object. Restart
  accepts historical raw filename text as well as framed text.
- New source and file-specific metadata uses top-level `filename`; readers
  accept historical source metadata using `file`.
- `json_translate(...)` is a lossy arbitrary-interval display operation;
  `json_convert(...)` validates and produces external JSON from one complete
  internal value. `meadowlark::json2forager(...)` uses the latter.
- Display translation handles CR and LF lazily: they become one pending space
  when later content follows and disappear at interval end. This prevents token
  splices without exposing trailing text-store fluff.
- The unused public `Txt::raw(...)` operation has been removed.
- The user verified this format adjustment against indices dating from 2022,
  newer Hazel/Fiver indices, a build from scratch, and the 1.3 TB ClimbMix
  index. Historical indices remain in their historical layout; compatibility
  is read-side rather than an implicit migration.

## CLI Surfaces

- `apps/meadowlark.cc`: create, recreate, or open a meadow. The CLI parses
  `--tsv`, `--jsonl` (one value per line), `--json` (one whole value),
  `--text`, and `--code` inputs and calls
  `meadowlark::append_all(...)` with the typed input list. Each path may be a
  regular file or a recursively walked directory; every discovered file keeps
  the type of its introducing option. With `--create` or `--recreate`,
  `parameter:value` assignments may precede the first input flag. The app
  applies them through `set_parameter(...)` before ingestion. For a managed
  directory, `meadowlark --manage DIR` creates `DIR/.meadow` and starts
  its monitoring server.
- `apps/forage.cc`: run `query name[:tag] [file ...]`; supports `--key value`
  and `--key=value` parameters and passes file selectors to the shared
  `forage_all(...)` library path. Server clients use `Meadow::forage` to
  run the whole operation on the server.
- `apps/fluffy.cc`: interactive GCL query shell over a burrow or Hazel. The
  Bazel build also emits the professional command name `inspect` as a symlink
  to `fluffy`. It uses Linenoise for editing and session-only history; no
  history is loaded from or saved to disk.
- `apps/rank.cc`: ranking CLI.
- `apps/ssr-server.cc`: localhost JSON-line SSR server over one or more
  burrows. It takes `[--fields fields] container content docno burrow...`,
  binds an automatic localhost port, and reports `listening on port N` for
  clients. Query results rank within `content`; `container` is used to find
  docno/document identity.
  Snippets stay within the ranked content interval, highlight with
  `<cover>...</cover>`, clip oversized covers to the first 512 tokens, and keep
  up to 1000 covers available through `next`. The optional `--fields` value is
  a comma-separated list of field GCL queries used only to assemble full
  `document` responses in caller-specified order, with outer quotes stripped
  from each translated field piece and pieces joined by ` ... `.
- `apps/ssr-client.cc`: interactive Linenoise client for `ssr-server`;
  non-empty input sends a query, empty input or `@next` requests the next
  result, and `@full` requests the full document for the last returned result.
- `apps/ssr-client.py`: no-dependency Python example client for the same
  JSON-line protocol and interactive `@next`/`@full` commands.
- `apps/ssr-web.py`: standard-library web demo, run directly as
  `./apps/ssr-web.py [web_port] ssr_port [--info text] [--ssr-host host]`.
  Shows one complete JSON response at a time with literal cover tags and bold
  covered text. Search, Full document, and Next result share one persistent
  SSR connection; the current server accepts one active client at a time.
  Launch, SSH forwarding, and restart instructions are in `ssr-demo/README.md`.
- `ssr-demo/climbix.sh`: builds twelve ClimbMix meadows from source and target
  directory arguments, using `meadowlark` and `consolidate` from `PATH`.
  Consolidation completes after each ingestion before the next shard starts.
  Original corpus file groupings are preserved. All missing meadows are
  created before ingestion; reruns reopen existing meadows and rely on
  ingestion and consolidation recovery with the same source files and directories.
- `apps/simple.cc`: build a simple burrow from TREC/MARCO-style corpora.
- `apps/consolidate.cc`: invoke offline `Bigwig::consolidate(...)` for each
  directory argument, skip regular-file arguments, and stop at the first
  failure. `--verbose` enables timestamped phase descriptions and timings from
  the consolidation operation. The Bazel build emits `finish-merging` as a
  compatibility symlink to `consolidate`.
- `expr/scratch.cc`: scratch utility for creating no-merge Bigwig/Fiver shards
  from small text files with `line:` and `file:` annotations.

## Build And Verification

- `.bazelrc` selects C++20 for target and host compilation.
- `MODULE.bazel` defines the Bazel module with `nlohmann_json`, `googletest`,
  and `rules_cc`. Linenoise is vendored under `third_party/linenoise` with its
  BSD license, avoiding a system Readline dependency and external Bazel
  packaging compatibility patches.
- `src/BUILD` exports `//src:cottontail`, including `src/*`, `gcl/*`, and the
  Meadowlark library.
- `apps/BUILD`, `expr/BUILD`, and `iirj/BUILD` contain standalone
  `cc_binary` targets. Moved programs keep their names under the new package;
  for example, `//iirj:trec-example` and `//expr:splade`.
- The shared application filesystem walker uses C++17 `std::filesystem`; its
  consumers require no Boost installation or `/usr/local` include/link flags.
  It does not follow symlinked files or directories, including a symlink given
  as the top-level input path.
- `test/BUILD` contains aggregate `//test:tests` and focused targets including
  erasures, Hazel, the optimizer, NFA, cgrep, SPLADE, remote Warren sessions,
  file watching, and the managed-workspace CLI. Monitor's ignore and queue
  tests live under `monitor/`.
- On 2026-08-23 the user reported that the complete regression suite and
  additional tests pass after the file-oriented forager and empty/tokenless
  Fiver work.
- Repository rule: agents should run compile/build checks only. Do not run test
  cases, including `bazel test`, unless the user explicitly asks for that
  specific test run.

## Memory Trimming Direction

- The original query caches assume that an index generally fits in memory and
  behave as lazy-load-and-retain structures. Long-lived servers over larger
  ClimbMix indexes can therefore grow without bound.
- `Warren::trim_memory()` is a public operation with a default no-op. Hazel's
  implementation clears its shared decoded-posting `OwslaCache`; other Warren
  implementations currently do nothing. Broader trimming should release a
  substantial amount of reconstructible memory without changing semantics or
  durable state; roughly half remains an aspiration rather than a total-memory
  guarantee.
- Process measurement, high-water admission control, polling, and restart
  policy belong to the surrounding service. It should pause new queries and
  trim every active Warren and clone before deciding whether to escalate.
- Bigwig trimming must cover both current Fluffle state and the historical
  cache/Owsla snapshot held by the particular started view. Current Fluffle
  population is not the same as all live query state.
- `OwslaCache::clear()` clears in place under its own lock. Active hoppers and
  fill workers retain shared posting ownership, later lookups refill the
  cache, and repeated calls through shallow Hazel clones are harmless.
- Hazel text chunks are not trimmed. They need a separate safe lifetime design
  because translation currently borrows raw pointers while copying
  decompressed bytes. Detailed reasoning and deferred work are in
  `ai/memory.md`.

## Current Hazel Status

- Hazel v1 writer, activation, merge, and regression coverage are in place.
- Standalone Hazel files can be opened by `Warren::make(...)`, parse idx/txt
  blobs, construct hoppers from posting blobs, translate text through cached
  decompressed text chunks, and shallow-clone the Hazel Warren.
- Hazel sequence metadata is optional for standalone Hazel files. Activation
  validates it when present and caches `-1, -1` for `get_sequence(...)` when it
  is absent.
- Hazel idx activation uses `OwslaCache`-backed waitable `SimplePosting` cache
  entries. Non-inline posting hoppers share cached postings; query-time cache
  fills use a 16-reader `ReadGate`, run in a background thread, and publish
  completion through `SimplePosting::release()`. Hazel's concrete
  `posting(feature)` method fills synchronously on the caller's thread and
  returns a ready posting.
- Hazel txt activation loads the text map, uses a 16-reader `ReadGate`, keeps a
  mutex-protected `text_chunk_tag` hopper, and caches decompressed chunks
  without eviction.
- Fiver-to-Hazel conversion always begins the first stored raw-text chunk at
  byte zero, even when leading tokenless Fivers place the first token-chunk
  anchor later. The anchor is not rebased, so leading dust remains physically
  stored without acquiring a token address.
- Started Hazel clones share the source `HazelIdx` and `HazelTxt` objects and
  therefore share both caches. Ending a clone does not release those components;
  cache memory remains until every owning Hazel Warren is destroyed.
- Calling `trim_memory()` on any sharing Hazel Warren clears the common decoded
  posting cache. It does not disturb active hoppers and does not clear the
  decompressed text chunks.
- `Hazel::merge(...)` requires compatible compressors/DNA and increasing,
  non-overlapping input sequence ranges; gaps are allowed. It writes and
  publishes an activated but unstarted output Hazel. Working/name adapters
  preserve the existing bool-returning command surfaces.
- The canonical merge uses restartable
  `merge.<segment>.<sequence-start>.<sequence-end>` posting logs. Exactly two
  Hazels use one posting worker; three or more use `allowed_threads(0)`, capped
  by feature work. The durable segment count does not change on recovery.
- `null_feature` and adjusted text-chunk postings are prepared before ordinary
  workers. Workers dynamically claim features, merge source postings in
  chronological shard order, and append complete `SimplePosting` records.
- Recovery validates complete record prefixes, truncates a partial tail, and
  resumes missing features. Final assembly k-way merges the logs, omits empty
  completion markers, inlines eligible singletons, and copies other compressed
  records without recompression. Text chunks retain their compressed-copy
  merge.
- The final Hazel is assembled in its ordinary `.tmp` file and published
  before source or segment cleanup. No `mrg.*` marker is created. Legacy
  `mrg.*`, `pst.*`, and `dct.*` files are removed rather than resumed.
- Hazel merge async read-ahead was tried and measured on HDD, but the gain was
  only about 1%; the recommendation is not to carry that complexity forward
  without stronger evidence of an I/O bottleneck.
- `test/hazel.cc` is the completed Hazel regression test. It builds a no-merge
  Bigwig from small text files, converts each Fiver to Hazel, compares
  Fiver-vs-Hazel shard behavior, merges Hazels, and compares the merged Hazel
  against the source Bigwig with null, real, and bad compressor profiles. It
  also checks that started Hazel clones stay started and remain readable after
  the source Hazel is ended. Recovery coverage includes truncated/incomplete
  segment sets, aborted-transaction gaps, conflicting recoveries, legacy
  cleanup, and valid resume.
- The user reports that the full `make testing` regression run passes.
- Consolidated Hazel format, activation, merge, Bigwig integration, and
  performance-shape notes live in `ai/hazel.md`.

## Current Bigwig Status

- Fluffle owns the Bigwig merged-posting cache generation as an `OwslaCache`.
  `OwslaCache::get(feature, posting_factory, &fill)` atomically returns an
  existing waitable `SimplePosting` or installs a closed one and marks the
  caller as the fill owner.
- A started Bigwig read view captures both the visible shard vector and the
  current Fluffle cache pointer. Existing started readers keep their cache
  generation by `shared_ptr` lifetime.
- The cache generation is replaced when a kitten becomes a committed visible
  Fiver, inside `Bigwig::commit_()` while `fluffle_->lock` is held. Do not
  invalidate the cache in `ready()`: the shard is still a kitten there and is
  not part of the visible read snapshot.
- Background merge publication also replaces the Fluffle cache when the visible
  population reaches one Owsla. The Bigwig merged-posting path is bypassed for
  a one-Owsla view, so retaining that cache in the Fluffle would only prolong
  its lifetime. Already-started views keep their prior cache by shared
  ownership.
- Static indexes reuse the same cache generation across `end()` -> `start()`
  cycles until a visible commit changes the logical snapshot.
- Constructing a `Working` object now removes generic `temp.*` files, covering
  both new and existing burrows.
- Bigwig directory startup now runs `sanitize(...)` in `src/bigwig.cc`.
  Communication records `OwslaShard` and `HazelMergeRecovery` live in
  `src/owsla.h`. `Fiver::sanitize(...)` owns strict Fiver parsing,
  same-type contained-shard cleanup, and `kitten*` removal.
  `Hazel::sanitize(...)` owns strict Hazel parsing, same-type contained-shard
  cleanup, legacy sidecar cleanup, merge-segment grouping, and production of
  logical restartable Hazel merge records.
- Bigwig's sanitizer coordinator allows sequence gaps and mixed Hazel/Fiver
  order. A Fiver fully covered by one Hazel is deleted so the Hazel wins;
  Fivers containing Hazels, partial mixed overlaps, and same-type overlaps that
  cannot be explained by publication are rejected.
- A partial Hazel merge remains coherent only when its recorded sources match
  a consecutive set of sanitized Hazel shards. Invalid groups are removed. If
  recoveries overlap, every conflicting group is removed rather than choosing
  one.
- Bigwig startup activates sanitized shards in sequence order, adds them to the
  Fluffle visible list, and captures started read snapshots as
  `std::vector<std::shared_ptr<Owsla>>`.
- Fluffle owns the sanitized pending Hazel merge recovery list as
  `hazel_merges`; startup copies it from `SanitizedInventory`. Each recovery
  carries its target, source Hazel sequence, and durable segment count.
  Background selection prefers recovered Hazel work; worker preparation
  removes the accepted record and any conflicting segment groups before
  performing the action.
- `merge` and `convert` are live Fluffle parameters. Lock-held merge policy
  reads them directly and treats either as enabled when absent.
- `find_merge_action(...)` first checks `merge`, asks
  `find_fiver_action(...)`, and then falls back to
  `find_hazel_action(...)`. `merge:no` prevents selection of new work but does
  not interrupt an action already running.
- `convert:no` gates the three Fiver-to-Hazel selectors. Fiver/Fiver merging
  continues and ignores the normal 256 MiB per-input cap, allowing a burrow to
  converge to one large in-memory Fiver.
- `Bigwig::merge()` enables merging and conversion;
  `Bigwig::merge(false)` disables merging without changing `convert`; and
  `Bigwig::merge(true, false)` enables Fiver-only consolidation. Enabling
  merging calls `try_merge()` so the parameter change actively triggers work.
- Fiver policy order is: lone-Fiver cleanup; merge a run of at least three tiny
  eligible Fivers anywhere in the visible vector; convert the oldest eligible
  Fiver stranded between Hazels; convert the oldest eligible Fiver whose own
  estimate is at least `medium_shard`; merge the smallest adjacent eligible
  Fiver pair where each side is below `medium_shard`.
- Hazel policy continues recovered Hazel merges first, otherwise merges the
  smallest eligible adjacent Hazel pair. Hazel throttling applies only to Hazel
  actions.
- `BigwigIdx` composes postings from visible `Owsla` children. Its multi-shard
  path handles empty and single-shard cases directly, merges `text_chunk_tag`
  postings fresh without caching, and uses the captured `OwslaCache` only for
  true normal multi-shard posting merges.
- When deletions exist, `BigwigIdx` caches raw feature and `null_feature`
  merges separately and composes their hoppers with `NotContainedIn`.
- Hazel construction reclaims compressed text blocks wholly covered by byte
  ranges derived from fully erased text-chunk intervals in the completed
  index. Logical offsets, index anchors, raw length, and directory entries
  stay intact; a repeated compressed end records an absent payload. Conversion
  skips compression; merging skips copying, including existing holes. Boundary
  blocks and unindexed tokenless bytes are retained conservatively. This
  preserves allocation high-water marks through full deletion and reopening.
  Complete as of 2026-11-13: the user's TREC insertion/deletion demo, compressed
  and uncompressed consolidation, and ranking/evaluation validate the full
  path. Reclaimed storage and map-hole measurements are in `ai/hazel.md`.
- HazelTxt and BigwigTxt each hold a persistent null-feature hopper, naturally
  empty when erasures are absent. Translation checks the original requested
  range with `rho(p)` and returns empty on any deletion intersection, including
  endpoint contact. `minfinity` is advanced by one for this seek to avoid the
  virtual sentinel. Existing clamping is preserved. Hazel checks local erasures
  under its existing hopper mutex; Bigwig checks snapshot-wide erasures under
  a per-wrapper mutex before translating any shards. FiverTxt does not check
  erasures; it now normalizes an upper `maxfinity` bound to `maxfinity - 1`,
  matching SimpleTxt and avoiding a virtual-sentinel result from `ohr`.
  Bigwig start/clone creates a new wrapper and erasure hopper; shard Txt objects
  and Hazel text caches remain shared. The deletion-aware translation work is
  complete; the user's subsequent TREC demo exercises deletion, merging, text
  reclamation, and docid retrieval together. All 50,000 ranked docids match
  expected patterns; the compressed and uncompressed consolidated runs both
  reach 0.2515 MAP.
- `CacheGate` is a one-way completion gate. `CacheRecord` starts closed and
  SimpleIdx cache-fill paths call `release()` after storage is filled.
  `SimplePosting` also carries a completion gate; normal postings are
  default-open, and deferred cache postings can be created closed and released
  after their vectors are filled.
- `ArrayHopper` supports raw-array, `CacheRecord`-backed, and
  `SimplePosting`-backed construction. Deferred backings are waited on and
  bound in out-of-line `ArrayHopper::bind()`; hopper-local `ready_` is plain
  because hoppers are thread-local cursors.
- `SimplePosting` is storage-only. It no longer has `hopper()` and no longer
  inherits from `enable_shared_from_this`; callers construct `ArrayHopper`s
  explicitly from known non-empty or deferred-known-non-empty postings.
- `Owsla` is the narrow Warren subclass for shards that expose
  `posting(feature)`, a cheap cached `estimated_size()`, sequence-range access,
  and `discard(...)`. Fiver and Hazel both subclass `Owsla`.
- Fiver's `estimated_size()` returns its existing logical storage estimate.
  Hazel caches its estimate at activation from loaded Hazel idx/txt directory
  metadata, avoiding filesystem access under the Fluffle lock.
- The old feature-level `Fiver::merge(...)` hopper helper has been removed.
  `Fiver::merge(...)` now refers only to physical Fiver-to-Fiver shard merge;
  BigwigIdx owns visible-read feature posting composition and caching.
- `FiverIdx::hopper_()` returns `SingletonHopper` directly for in-memory
  one-entry postings. Hazel still relies on `ArrayHopper` being correct for
  one-entry waitable `SimplePosting`s.
- Bigwig multi-Fiver cache misses now install the closed `OwslaCache` posting,
  start a detached fill thread, and return an `ArrayHopper` over the waitable
  posting. The fill thread captures the posting, factory, and contributing
  Fivers rather than the `BigwigIdx` object.
- Started Bigwig clones preserve the source read view without cloning an active
  write transaction; a clone that wants to write must call `transaction()`
  itself. Focused regression coverage checks that a started Bigwig clone stays
  readable after the parent ends and after the parent commits new content.
- `Bigwig::consolidate(...)` is the offline foreground path used by
  `consolidate`. It shares DNA/component/sanitization setup with
  `Bigwig::make(...)` and allows aborted-commit gaps. It greedily splits each
  consecutive Fiver run when the estimated group size reaches `medium_shard`,
  merges and converts the groups in parallel, and performs at most one final
  Hazel merge.
- Each converted group removes its source Fivers only after publication. The
  final merge similarly removes source Hazels after its replacement is
  published. Consolidation reuses only a partial merge that exactly matches
  the final Hazel input and removes other recoveries.
- Final sanitization requires one Hazel spanning the first through last living
  sequence bounds. Timestamped progress is internal to
  `Bigwig::consolidate(...)` and is silent unless `verbose` is true.

## Current Posting And Compression Status

- `ZlibCompressor` keeps one lazily initialized deflater and inflater per
  thread and resets them between independent blobs. The compressor object
  remains stateless and safe for concurrent use, output remains compatible
  with fresh best-compression zlib streams, and capacity uses
  `compressBound(...)`.
- `SimplePosting` decodes compressed fields directly into sized vectors,
  reuses thread-local output buffers, and bulk-appends in the ordered merge
  case while preserving compact point/no-value representations.
- `SimplePostingFactory::posting_from_merge(...)` keeps innermost intervals for
  ordinary features and outermost intervals for `null_feature`. Outer merging
  does not coalesce crossing or adjacent intervals. Exact `(p, q)` duplicates
  keep the newest source value, including zero. Callers supply sources from
  oldest to newest; Fiver and Hazel shard merges do so in sequence order.
- `sort_annotations(vector*)` groups by feature, then sorts null by start
  ascending/end descending and ordinary features by end ascending/start
  descending. `posting_from_annotations` requires this order and selects
  strictly increasing ends/starts respectively. Raw duplicate values within a
  batch have no guaranteed winner. The four construction sites use this helper;
  SimpleBuilder's external file sorter and ordered cross-batch assembly retain
  their existing contracts. Diff 1 coverage is `//test:erasures_test`. On
  2026-11-07, the user reports `make testing` and `build.sh` followed by `rank.sh`
  passing. The subsequent translation and physical text GC steps are also
  complete, with end-to-end TREC update/deletion verification recorded in
  `ai/hazel.md`.
- Hazel's posting-log merge advances through sequential source directories,
  reads source postings without populating the query cache, and writes merged
  compressed records once before final assembly.
- On the user's large `build.sh` run, these posting/Hazel-loop changes reduced
  foreground consolidation from 1,259,340 ms to 1,231,490 ms. Hazel merge fell
  from 661,538 ms to 639,682 ms, while Fiver-to-Hazel conversion remained about
  501 seconds.
- The completed parallel pipeline then reduced consolidation to 317,915 ms:
  29 Fiver groups merged and converted in 32,002 ms and 37 Hazels merged in
  260,583 ms. The full history is in `ai/consolidation.md`.

## Current Ranking Notes

- `Forager` owns worker construction, per-interval annotation, and worker-local
  finalization. Meadowlark's coordinator owns metadata, file selection,
  transactions, and publication; `TfIdfStats` consumes the metadata parser
  directly.
- `TfIdfStats::make(...)` owns its ranking-view stemmer/tokenizer through
  private base `Stats` state initialized by constructor.
- Current foragers canonicalize omitted names to `tf-idf` and omitted tags to
  `none`, and their metadata is selected through `@`, `:type:`, `:name:`, and
  `:tag:`. An empty Stats recipe first checks the legacy `@tf-idf:` feature,
  then falls back to the new literal `none` tag.
- A no-filename forager primary stores the layer's immutable query at top-level
  `query` and its implementation settings in `parameters`. Filename-bearing
  completion records contain only `type`, `filename`, `name`, and `tag`.
  `TfIdfStats` reads the primary and falls back through historical
  `parameters.contents`, `gcl`, and then `container`; `id` has no default and
  is only required by consumers such as TREC output.
- The base forager dispatcher rejects metadata-envelope keys in `parameters`.
  TF-IDF additionally rejects historical writer keys `start`, `end`, `gcl`,
  and `contents`, while its read compatibility remains intact.
- User verified the current compatibility path against older `b.meadow` and
  `c.meadow` indexes with pre-current metadata field names; both remained
  usable.
- Per-file foraging uses coordinated worker and completion transactions. Worker
  transactions are readied in parallel and the completion marker is ordered
  last in `commit_all(...)`. A newly starting reader can still observe a
  proper subset during the short sequential publication window; the possible
  publication gate is recorded in `ai/improvements.md`.
- Meadowlark ranking uses forager metadata defaults (`stemmer=porter`,
  `tokenizer=ascii`) rather than Warren-global DNA stemmer settings.
- New Meadowlark creation no longer writes a Warren-global `container`
  parameter. `container` remains valid for non-Meadowlark/older Warren-style
  uses and for ranking-view metadata.
- Bigwig direct DNA activation honors `parameters:[ stemmer:"..." ]`.
- User reported removing `container` from `a.meadow/dna` still worked.
- User reported post-fix ranking: `MRR @10: 0.18975923272843034`,
  `QueriesRanked: 6980`.
- Batch TREC ranking now builds per-thread local Warren/Stats/Ranker views from
  an unstarted source Warren plus explicit statistics name/recipe; `Stats` no
  longer owns a clone operation.
- `apps/rank` accepts `--statistics`, `--stats`, and `-s` with `name[:recipe]`.
  It leaves Warren start/clone/statistics lifecycle to `trec(...)`.
- `trec(..., threads=0)` selects the internal thread cap. Explicit thread
  counts are still capped by `2 * hardware_concurrency()` and query count.
- `trec(..., addr *time = nullptr)` reports the maximum per-worker ranking-loop
  time in milliseconds when provided. On failure, the output time remains `0`.
  `apps/rank --verbose` reports this timing, not outer wall time around setup
  and result printing.
- The refactor removes the old serialized `Stats::clone()` setup bottleneck.
  With the started-Warren clone invariant, per-thread Warren clones are expected
  to bind to the same read snapshot when cloned from an already-started source
  Warren.
- SSR-derived ranking results use `p/q` for the best/shortest matching passage
  and `container_p/container_q` for the interval passed to SSR as its ranking
  container. Wrappers such as `tiered_ranking(...)` must preserve both ranges.
- In `apps/ssr-server`, the command-line `content` query is the rankable
  interval query passed to SSR, so `RankingResult::container_p/q` should be
  read as ranked content bounds. The command-line `container` query is the
  outer document/item unit used for full-document lookup and docno identity.
- `apps/ssr-server` emits qids as zero-based `qN` strings and normalizes JSON or
  TREC-style docno text before returning it. The `document` operation is
  stateless: for each request it runs
  `(>> {container} (>> {docno} "{requested-docno}"))` against every collection,
  errors on zero or multiple matching containers, and translates either the
  whole outer container or the optional comma-separated `--fields` intervals
  inside that container. Field-assembled documents preserve the caller's field
  order, strip outer quotes from each translated piece, and join pieces with
  ` ... `.

## Ranking Measurements

- Consolidated historical performance-shape notes live in `ai/hazel.md`.
- `apps/rank --verbose` reports the max per-worker ranking-loop time, not outer
  `trec(...)` wall time.
- On 2026-07-04, user reran `make testing`: `//test:hazel_test`,
  `//test:optimizer_test`, and `//test:tests` all passed.
- On 2026-07-04, user reran MARCO dev-small `rank.sh` checks with
  `bm25:b=0.68`, `bm25:k1=0.82`, `bm25:depth=10`, `stop`, `stem`, and `bm25`.
  `a.meadow/` reported `Ranking took: 12136 ms`, `0:13.73` wall,
  `5958648` KB max RSS, `MRR @10: 0.1897873743575748`, and
  `QueriesRanked: 6980`. `b.meadow/` reported `Ranking took: 6720 ms`,
  `1:23.37` wall, `21597860` KB max RSS, `MRR @10: 0.1896242666120888`, and
  `QueriesRanked: 6980`.
- Both MARCO runs emitted the known fake-result topics `645252` and `970152`.
  The small MRR difference was inspected via local `temp` diff output: most
  differences were same `(topic, docid)` rows with only rank changed, plus
  small top-10 boundary swaps. This is consistent with tie/order differences
  from highly parallel database build order, not a broad semantic change.
- On 2026-07-21, a newly built `a.meadow/` reported `Ranking took: 14863 ms`,
  `0:16.47` wall, `6165964` KB max RSS, MRR@10 of
  `0.18971858370855488`, and `QueriesRanked: 6980`. It emitted the same two
  known fake-result topics; the MRR remains within historical build-order
  variation.
- On 2026-07-26, the user reports that `make testing` passes after the
  posting-log recovery and consolidation changes. The user also repeatedly
  interrupted and resumed background merging with `fluffy`, ranking between
  activations, without observing a semantic failure.
- The final parallel-consolidation build `a.meadow/` reported
  `MRR @10: 0.18948731068358557`; an independently built `d.meadow/` reported
  `0.1895927707281574`. Each result was stable across repeated ranking runs.
  Both ranked 6,980 topics and emitted only the two established fake-result
  topics.
- On 2026-08-10, the same 2026-07-26 parallel-consolidation database, now named
  `e.meadow/`, again reported exactly `0.18948731068358557`. The current
  independently built `a.meadow/` reported `0.1898843634875152`; both ranked
  6,980 topics and emitted the same two fake-result topics. The old database's
  digit-for-digit stability alongside the new build's upward swing confirms
  that the observed MRR movement is normal between-build tie/order churn, not
  a permanent quality drop.
- On 2026-08-23, the first file-oriented MS MARCO run exposed serialized
  forager readiness: ingestion took 1:01.49, foraging 11:23.76, consolidation
  5:08.87, and ranking reported MRR@10 `0.18987253831809695`. Readying each
  worker in its own thread restored foraging to 3:12.44; the repeated build
  took 1:02.37 for ingestion and 5:13.65 for consolidation, and ranking
  reported MRR@10 `0.18977896029471947`. Both ranked 6,980 topics and emitted
  the same two established fake-result topics.
- Comparing the saved top tens found 883 changed topics: 724 retained the same
  top-10 set in a different order, 159 changed at the cutoff, 39 changed the
  first-ranked document, and 40 changed reciprocal rank. Those 40 changes
  exactly account for the MRR delta.
- Ranking sorts by score without a document-id tie-break, while `apps/rank`
  writes synthetic descending output scores rather than the underlying BM25
  values. The stable-per-index, different-between-index pattern and dominance
  of reorderings are consistent with equal-score traversal-order churn caused
  by different physical merge layouts, not a partially incorrect merge.

## Indexed Strings and Regular Expressions

- N-gram collection creation uses `--create ngram[:n]` or `--recreate ngram[:n]`.
  The default width is five, and supported widths are one through seven.
  Token positions are literal bytes except for atomic reserved structural
  noncharacters. Boundary
  suffix grams are stored without padding. Existing phrase expansion supplies
  exact positional queries when complete-gram evidence is available.
- Dictionary-backed short queries, Warren-level phrase/regexp entry points,
  cross-line code ingestion, and exhaustive indexed literal testing remain
  deferred. [regex.md](regex.md) records the foundations and open design.
- regexp/nfa.h exports a lambda-free byte NFA and reference shortest-substring
  matcher. Labels are explicit sets of 16-bit symbols: bytes plus START/END.
  Anchors denote complete input; dot includes newline. Syntax and semantics
  are documented in regex.md, with focused tests in //test:nfa_test.
- regexp/machine.h holds an explicit shared compilation record and lazily
  cached immutable HaystackMachine/BufferMachine representations, initialized
  under a mutex. Buffer storage remains a one-element vector; no follow
  decomposition is implemented.
- Cgrep factories select owned buffers for small regular files and Haystacks
  for streams/larger files. BufferCgrep recognizes literal-chain NFAs and uses
  forward seeks/backward tightening; other expressions delegate through a
  zero-copy buffer Haystack to bytewise dispatch. Concrete Haystacks still
  materialize complete inputs, so source selection is not a memory cap.
- LineCgrep selects BufferLineCgrep for buffer literals and HaystackLineCgrep
  otherwise. Reports contain the enclosing lines, not surrounding context.
  apps/cgrep defaults to --lines 4; ordered --lines/--raw policies use zero
  for unlimited output. Invalid UTF-8 result text is omitted with binary:true;
  only malformed filenames use Base64. Retired springy/no-match flags are gone.
- CGREP_LOG optionally appends shell-quoted arguments for agent workload
  collection, silently ignoring logging failures. It is not advertised in
  user-facing docs and is inactive when unset. See [cgrep.md](cgrep.md) for
  source/translation contracts, command behavior, and verification status.
- Regexp development is paused while the active plan returns to shipping
  Meadowlark. Later work starts with indexed execution and uses collected
  searches to prioritize follow/union optimizations in both engines.

## Current Local Worktree Notes

- Do not rely on this section as durable truth without checking `git status`.
- No durable local worktree state is recorded here. Check `git status` after
  every restart.
