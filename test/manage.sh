#!/usr/bin/env bash

set -euo pipefail
meadowlark="${TEST_SRCDIR}/${TEST_WORKSPACE}/apps/meadowlark"
fluffy="${TEST_SRCDIR}/${TEST_WORKSPACE}/apps/fluffy"
# Keep the Unix socket path short, including when Bazel's TEST_TMPDIR is long.
root=$(mktemp -d /tmp/meadowlark-manage-XXXXXX)
workspace="$root/work space"
meadow="$workspace/.meadow"
server_pid=
cleanup() {
  if [[ -n "$server_pid" ]]; then
    kill "$server_pid" || true
  fi
  rm -rf "$root"
}
trap cleanup EXIT

reject_manage() {
  if "$meadowlark" --manage "$1"; then
    echo "unexpectedly managed $1" >&2
    exit 1
  fi
}

mkdir -p "$root/empty/.meadow" "$root/file" "$root/link"
echo original > "$root/file/.meadow"
ln -s missing "$root/link/.meadow"
for name in empty file link; do
  reject_manage "$root/$name"
done
[[ -z "$(ls -A "$root/empty/.meadow")" ]]
[[ "$(<"$root/file/.meadow")" == original ]]
[[ -L "$root/link/.meadow" ]]

mkdir "$root/local workspace"
echo "persisted text" > "$root/source.txt"
"$meadowlark" --meadow "$root/local workspace/.meadow" --create --text "$root/source.txt"
"$fluffy" --burrow "$root/local workspace" <<< ':' > "$root/local-result"
grep -Fq 'persisted text' "$root/local-result"

"$meadowlark" --manage "$workspace"
owner=$(<"$meadow/burrow.pid")
server_pid=${owner##*/}
[[ -S "$meadow/meadowlark.sock" ]]
echo "fresh managed text" > "$workspace/note.txt"
reject_manage "$workspace"
wait_for_hit() {
  for ((i = 0; i < 100; i++)); do
    "$fluffy" --burrow "$workspace" <<< "$1" > "$root/result"
    if grep -Fq "$2" "$root/result"; then
      return 0
    fi
    sleep 0.1
  done
  echo "missing workspace hit for $1" >&2
  return 1
}
wait_for_hit '(<< : ./note.txt)' 'fresh managed text'

mkdir "$workspace/sub"
echo '{"answer":"rabbit"}' > "$workspace/sub/record.jsonl"
printf 'first\tsecond\n' > "$workspace/sub/rows.tsv"
echo 'int counter;' > "$workspace/sub/sample.cc"
wait_for_hit '(<< :answer: ./sub/record.jsonl)' rabbit
wait_for_hit '(<< :1: ./sub/rows.tsv)' second
wait_for_hit '(<< :line: ./sub/sample.cc)' counter

# The second row fails. The first row must not replace the committed version.
printf '{"answer":"partial"}\n{"answer":\n' > "$workspace/sub/record.jsonl"
for ((i = 0; i < 100; i++)); do
  if grep -Fq 'Meadowlark monitor: ./sub/record.jsonl:' "$meadow/meadowlark.log"; then
    break
  fi
  sleep 0.1
done
grep -Fq 'Meadowlark monitor: ./sub/record.jsonl:' "$meadow/meadowlark.log"
wait_for_hit '(<< :answer: ./sub/record.jsonl)' rabbit
echo '{"answer":"recovered"}' > "$workspace/sub/record.jsonl"
wait_for_hit '(<< :answer: ./sub/record.jsonl)' recovered
