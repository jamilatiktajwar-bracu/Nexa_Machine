#!/usr/bin/env bash
set -euo pipefail

if (($# == 0)); then
  echo "Usage: $0 <gradle-task> [<gradle-task> ...]" >&2
  exit 2
fi

repo_root="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
project_dir="$repo_root/mobile/android"
log_dir="${RUNNER_TEMP:-${TMPDIR:-/tmp}}"
log_file="$log_dir/nexa-gradle-retry.log"
mkdir -p "$log_dir"

for attempt in 1 2 3; do
  echo "Gradle attempt $attempt/3: $*"
  status=0
  if gradle -p "$project_dir" --no-daemon "$@" >"$log_file" 2>&1; then
    cat "$log_file"
    exit 0
  else
    status=$?
  fi

  cat "$log_file"
  if ! grep -Eqi 'status code 429|HTTP[ /]429|too many requests|status code 50[234]|HTTP[ /]50[234]|timed out|connection reset|unknownhostexception|temporary failure in name resolution' "$log_file"; then
    echo "Gradle failed for a non-transient reason; not retrying." >&2
    exit "$status"
  fi

  if ((attempt == 3)); then
    echo "Gradle dependency resolution still failed after three transient-error attempts." >&2
    exit "$status"
  fi

  delay=$((attempt * 20))
  echo "Transient repository/network failure detected; retrying in ${delay}s." >&2
  sleep "$delay"
done
