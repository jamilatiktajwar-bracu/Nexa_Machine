#!/usr/bin/env bash
set -euo pipefail

repo_root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
tmp_dir="$(mktemp -d)"
trap 'rm -rf "$tmp_dir"' EXIT
mkdir -p "$tmp_dir/bin"

cat > "$tmp_dir/bin/gradle" <<'FAKE_GRADLE'
#!/usr/bin/env bash
set -euo pipefail
count=0
if [[ -f "$GRADLE_STUB_STATE" ]]; then
  count="$(cat "$GRADLE_STUB_STATE")"
fi
count=$((count + 1))
printf '%s' "$count" > "$GRADLE_STUB_STATE"

case "$GRADLE_STUB_MODE" in
  transient)
    if ((count < 3)); then
      echo "Received status code 429 from server: Too Many Requests" >&2
      exit 1
    fi
    echo "BUILD SUCCESSFUL"
    ;;
  permanent)
    echo "Compilation failed: unresolved reference" >&2
    exit 23
    ;;
  *)
    echo "Unexpected stub mode: $GRADLE_STUB_MODE" >&2
    exit 99
    ;;
esac
FAKE_GRADLE
chmod +x "$tmp_dir/bin/gradle"

# Keep the retry test fast while still exercising the helper's wait path.
cat > "$tmp_dir/bin/sleep" <<'FAKE_SLEEP'
#!/usr/bin/env bash
exit 0
FAKE_SLEEP
chmod +x "$tmp_dir/bin/sleep"

export PATH="$tmp_dir/bin:$PATH"
export RUNNER_TEMP="$tmp_dir"
export GRADLE_STUB_STATE="$tmp_dir/gradle-attempts"

# Transient repository throttling must be retried and eventually succeed.
export GRADLE_STUB_MODE=transient
bash "$repo_root/.github/scripts/gradle-retry.sh" assembleDebug
[[ "$(cat "$GRADLE_STUB_STATE")" == "3" ]]

# Source/configuration failures must be returned immediately, not retried.
rm -f "$GRADLE_STUB_STATE"
export GRADLE_STUB_MODE=permanent
status=0
bash "$repo_root/.github/scripts/gradle-retry.sh" assembleDebug >"$tmp_dir/permanent.log" 2>&1 || status=$?
[[ "$status" == "23" ]]
[[ "$(cat "$GRADLE_STUB_STATE")" == "1" ]]
grep -q "not retrying" "$tmp_dir/permanent.log"

# Missing tasks are a usage error and must not invoke Gradle.
rm -f "$GRADLE_STUB_STATE"
status=0
bash "$repo_root/.github/scripts/gradle-retry.sh" >"$tmp_dir/usage.log" 2>&1 || status=$?
[[ "$status" == "2" ]]
[[ ! -f "$GRADLE_STUB_STATE" ]]

echo "Gradle retry helper tests passed (429 retry, permanent failure, usage guard)."
