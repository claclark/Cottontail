# Exploring A Meadowlark Database

This guide is intended for a model or program connecting to an unfamiliar
Meadowlark database. Do not assume a schema from filenames or extensions. Let
the database describe itself.

## Start With Metadata

Run:

```text
@
```

Each result is a JSON metadata record. Read every record before deciding what
the database contains. Current records have a top-level `type`. To list the
explicit type values directly, run:

```text
(<< :type: @)
```

An older `@` record may have no `type`. Treat that record as if it contained
`"type":"forager"`.

Known current types are:

- `json`, `tsv`, `text`, and `code`: describe an ingested file.
- `forager`: describes a derived annotation pass, such as TF-IDF statistics.
- `tag` records give a tag name and an example JSON value.

The type vocabulary can grow. Preserve and inspect unknown records rather than
discarding them merely because their type is unfamiliar.

Run `#` to discover tags. For instance, a record with `"tag":"#note"`
and `"example":{"text":"hello"}` tells you to query `#note` for entries
or `(<< :text: #note)` for their text fields. Each entry can have its own
shape. In a meadow with historical code-line annotations, use `(<< # @)`
to select just the discovery records.

## Inventory The Sources

Run:

```text
/
```

This returns each canonical source filename. Current file metadata repeats
that identity in its `filename` field. To select metadata for a particular
source:

```text
(<< @ src/foo.cc)
```

Do not infer the format from `.cc`, `.tsv`, or another suffix; use the metadata
record's `type`.

In older meadows the pathname may label only data. Find metadata there with
`(>> @ (>> :filename: "src/foo.cc"))`. Some older records use `:file:`.

Current filename text is internally framed as a JSON string, so display tools
show names with quotes and preserve leading `./` or `/`. The corresponding
filename feature is still the unquoted normalized path. Historical databases
may display their raw filename text without quotes.

On a disk-backed source, inspect `(<< /#mtime ./collection.tsv)` and
`(<< /#size ./collection.tsv)` using the actual indexed filename. Both
queries return the canonical filename interval. Read its integer annotation
value for the source mtime in nanoseconds since the Unix epoch or the size
in bytes. The file's `@` record also presents these attributes as `mtime`
(a decimal string) and `size`. Older entries and text supplied directly
by a caller can lack both.

## Learn The Data Shape

In Meadowlark, `:` marks a data object in a file and `@` marks a JSON metadata
record. JSON member and TSV column annotations use
colon-path features. A TSV metadata record's `columns` array is the authoritative
mapping from source columns to those features. If `header` is true, the header
record itself uses `::`.

Whole-file JSON and JSONL both report `"type":"json"`. A whole JSON file
contributes one `:` object, even for a top-level array. JSONL contributes
one `:` object per record.

Token-bearing text and code files are each one `:` object. Token-bearing
physical code lines use `:line:` with the one-based physical line number as
the annotation value. Older code files may use `#` for the same purpose. Blank or otherwise tokenless lines still count but have no `:line:`
interval. A completely tokenless file has no `:` object.

To restrict ordinary objects to a source, use its filename as a feature:

```text
(<< : src/foo.cc)
```

A bare filename query returns every interval owned by the file. These include
its inventory entry, file-specific metadata, and whole chunks. Each chunk
covers its local filename and data. For a tokenless file the pathname still
finds the inventory entry, metadata, and standalone local filename. The
containment query above returns only the individual data objects.

## Recover Provenance

Given a query `Q` that returns file data, recover the source filename with:

```text
(<< // (>> /. Q))
```

For example:

```text
(<< // (>> /. (>> :line: hazel)))
```

returns the source files containing code lines that match `hazel`. The `:line:`
results themselves carry physical line-number values.

## Understand Derived Annotations

A no-filename `forager` metadata record defines an annotation layer. Read its:

- `name`, which identifies the annotation family;
- `tag`, which selects a particular view;
- top-level `query`, which identifies the intervals processed; and
- `parameters`, which describe the forager-specific interpretation.

Other parameters are forager-specific. For a current TF-IDF record, inspect:

- `parameters.container`, which identifies enclosing result objects; and
- optional `parameters.id`, which supplies external identifiers when needed.

Current writers use the literal tag `none` when no tag was supplied. Older
TF-IDF records may omit `type`, put the query in `parameters.contents` or
`parameters.gcl`, include `start` and `end`, or use the legacy `@tf-idf:`
lookup annotation.

Current file-oriented foraging also writes one completion record per processed
file. It has `type`, `filename`, `name`, and `tag`, but no `query` or
`parameters`; those come from the matching primary definition. All forager
metadata sits outside `/.` file segments.

File `@` records also sit outside `/.`. A `/.` interval is specifically a
nonempty data segment containing its local `//` filename and data. A tokenless
source still appears under `/` and `@` and has one `//`, but has no `/.` or `:`
interval. Older databases may instead place file metadata inside `/.` and may
put `//` on the canonical `/` filename; consumers should tolerate both layouts.

## Minimal Exploration Sequence

For a fresh connection, use this order:

1. Run `@` and inspect the full metadata records.
2. Run `(<< :type: @)` to summarize explicit metadata types.
3. Run `/` to inventory sources.
4. Use each file record's `type`, `filename`, and type-specific fields to
   construct data queries; accept historical `file` as a reader.
5. Use no-filename forager definitions to discover ranking or
   derived-annotation views; treat filename-bearing records as completion
   provenance.
6. For file data, use `(<< // (>> /. Q))` to identify its source.
7. Run `#` to find tagged JSON and use each record's `tag` to retrieve its entries.

The complete format contract and compatibility rules are in
`ai/meadowlark.md`.
