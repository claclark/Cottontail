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
for ((i = 0; i < 100; i++)); do
  "$fluffy" --burrow "$workspace" <<< '(<< : ./note.txt)' > "$root/result"
  if grep -Fq 'fresh managed text' "$root/result"; then
    exit 0
  fi
  sleep 0.1
done
echo "file added after --manage did not appear in the workspace index" >&2
exit 1
