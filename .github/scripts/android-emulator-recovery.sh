#!/usr/bin/env bash
set -euo pipefail

capture_android_diagnostics() {
  local status=$?
  trap - EXIT
  if [ "$status" -ne 0 ]; then
    local output="mobile/android/app/build/nexa-ci-diagnostics"
    mkdir -p "$output"
    adb devices -l > "$output/adb-devices.txt" 2>&1 || true
    adb logcat -d -v threadtime > "$output/logcat.txt" 2>&1 || true
    adb shell dumpsys activity activities > "$output/activity.txt" 2>&1 || true
    adb shell dumpsys window windows > "$output/windows.txt" 2>&1 || true
    adb shell dumpsys meminfo com.nexa.machine > "$output/meminfo.txt" 2>&1 || true
    if [ -d mobile/android/app/build/reports/androidTests/connected ]; then
      cp -R mobile/android/app/build/reports/androidTests/connected "$output/android-test-reports" || true
    fi
    if [ -d mobile/android/app/build/outputs/androidTest-results/connected ]; then
      cp -R mobile/android/app/build/outputs/androidTest-results/connected "$output/android-test-results" || true
    fi
    echo "Android recovery job failed with status $status; diagnostics saved to $output" >&2
  fi
  exit "$status"
}
trap capture_android_diagnostics EXIT

adb wait-for-device
BOOTED=""
for attempt in $(seq 1 120); do
  DEVICE_STATE="$(adb get-state 2>/dev/null || true)"
  if [ "$DEVICE_STATE" = "device" ]; then
    BOOTED="$(adb shell getprop sys.boot_completed 2>/dev/null | tr -d '\r' || true)"
    [ "$BOOTED" = "1" ] && break
  fi
  if [ "$((attempt % 15))" -eq 0 ]; then
    adb reconnect offline >/dev/null 2>&1 || true
  fi
  sleep 2
done
if [ "$BOOTED" != "1" ]; then
  adb devices -l >&2
  echo 'Android emulator did not become online and finish booting' >&2
  exit 1
fi

gradle -p mobile/android connectedDebugAndroidTest

# Install and exercise the real launcher app after instrumentation.
# Sending HOME allows the Activity's ON_STOP observer to persist the
# coordinated VM+disk bundle before force-stop kills the process.
gradle -p mobile/android installDebug
dismiss_system_ui_anr() {
  if ! grep -Fq "isn't responding" /tmp/nexa-window.xml; then
    return 1
  fi
  local tap
  tap="$(python3 - <<'PY'
import re
xml=open('/tmp/nexa-window.xml', encoding='utf-8', errors='ignore').read()
match=re.search(r'text="Wait"[^>]*bounds="\[(\d+),(\d+)\]\[(\d+),(\d+)\]"', xml)
if not match:
    match=re.search(r'bounds="\[(\d+),(\d+)\]\[(\d+),(\d+)\]"[^>]*text="Wait"', xml)
if match:
    x1,y1,x2,y2=map(int,match.groups())
    print((x1+x2)//2,(y1+y2)//2)
PY
)"
  if [ -n "$tap" ]; then
    adb shell input tap $tap >/dev/null 2>&1 || true
    sleep 2
    return 0
  fi
  return 1
}
dump_nexa_ui() {
  adb shell rm -f /sdcard/nexa-window.xml
  adb shell uiautomator dump --compressed /sdcard/nexa-window.xml >/dev/null 2>&1 || true
  adb exec-out cat /sdcard/nexa-window.xml 2>/dev/null | tr -d '\r' > /tmp/nexa-window.xml || true
}
wait_for_activity_focus() {
  for attempt in $(seq 1 120); do
    local resumed
    resumed="$(adb shell dumpsys activity activities 2>/dev/null | grep -E 'topResumedActivity=|ResumedActivity:' | tr -d '\\r' || true)"
    if printf '%s' "$resumed" | grep -Fq 'com.nexa.machine/.MainActivity'; then
      echo "Nexa MainActivity is resumed: $resumed"
      return 0
    fi
    if [ "$((attempt % 12))" -eq 0 ]; then
      # Re-launch to bring app back to front if HOME wins during cold start.
      adb shell am start -n com.nexa.machine/.MainActivity >/tmp/nexa-am-start.txt 2>&1 || true
      local focused
      focused="$(adb shell dumpsys activity activities 2>/dev/null | grep 'mFocusedApp=' | tr -d '\\r' || true)"
      if printf '%s' "$focused" | grep -Fq 'com.nexa.machine/.MainActivity'; then
        echo "Nexa MainActivity owns the focused app record: $focused"
        return 0
      fi
    fi
    sleep 2
  done
  echo 'Nexa MainActivity did not become resumed after relaunch attempts' >&2
  adb shell dumpsys activity activities >&2 || true
  adb shell dumpsys window windows >&2 || true
  return 1
}
launch_and_capture_ui() {
  adb shell am start -n com.nexa.machine/.MainActivity >/tmp/nexa-am-start.txt 2>&1 || true
  wait_for_activity_focus
  for attempt in $(seq 1 36); do
    dump_nexa_ui
    if grep -Fq 'Nexa Machine' /tmp/nexa-window.xml; then
      return 0
    fi
    if dismiss_system_ui_anr; then
      continue
    fi
    if [ "$((attempt % 6))" -eq 0 ]; then
      adb shell am start -n com.nexa.machine/.MainActivity >/tmp/nexa-am-start.txt 2>&1 || true
    fi
    sleep 4
  done
  echo 'Nexa launcher UI did not become visible after Activity focus' >&2
  cat /tmp/nexa-window.xml >&2 || true
  cat /tmp/nexa-am-start.txt >&2 || true
  return 1
}
wait_for_status() {
  local expected="$1"
  for attempt in $(seq 1 120); do
    if [ "$((attempt % 3))" -eq 1 ]; then
      dump_nexa_ui
      if grep -Fq "$expected" /tmp/nexa-window.xml; then
        return 0
      fi
    fi
    if [ "$((attempt % 15))" -eq 0 ]; then
      if dismiss_system_ui_anr; then
        continue
      fi
    fi
    sleep 2
  done
  echo "Expected app status not found: $expected" >&2
  cat /tmp/nexa-window.xml >&2 || true
  adb logcat -d -t 400 | tail -n 160 >&2
  return 1
}
wait_for_snapshot_manifest() {
  local manifest="files/nexa/snapshot/disks/manifest.txt"
  for attempt in $(seq 1 90); do
    if adb shell run-as com.nexa.machine test -s "$manifest" >/dev/null 2>&1; then
      local header lifecycle_log
      header="$(adb shell run-as com.nexa.machine head -n 1 "$manifest" 2>/dev/null | tr -d '\r' || true)"
      lifecycle_log="$(adb logcat -d -s NexaMachine:I NexaMachine:E 2>/dev/null || true)"
      case "$header" in
        "NEXA_BUNDLE 1"|"NEXA_BUNDLE 2") valid_manifest_version=1 ;;
        *) valid_manifest_version=0 ;;
      esac
      if [ "$valid_manifest_version" -eq 1 ] && printf '%s\n' "$lifecycle_log" | grep -Eq 'Background snapshot committed; manifestBytes=[1-9][0-9]*'; then
        echo "Fresh Android ON_STOP bundle commit and manifest verified after $((attempt * 2)) seconds."
        return 0
      fi
    fi
    sleep 2
  done
  echo 'Fresh Android ON_STOP snapshot commit was not confirmed' >&2
  echo 'Snapshot directory listing:' >&2
  adb shell run-as com.nexa.machine ls -lR files/nexa/snapshot >&2 || true
  echo 'Observed bundle manifest:' >&2
  adb shell run-as com.nexa.machine cat "$manifest" >&2 || true
  echo 'Nexa lifecycle log:' >&2
  adb logcat -d -v threadtime -s NexaMachine:I NexaMachine:E AndroidRuntime:E >&2 || true
  return 1
}
for cycle in 1 2; do
  echo "Android cold/recovery launch cycle $cycle starting."
  adb shell am force-stop com.nexa.machine || true
  launch_and_capture_ui
  if [ "$cycle" -eq 1 ]; then
    # Instrumentation may already have produced a checkpoint,
    # so accept either a clean first boot or a recovered startup.
    if ! wait_for_status 'Ready'; then
      wait_for_status 'Workspace restored'
    fi
  else
    wait_for_status 'Workspace restored'
  fi
  adb logcat -c >/dev/null 2>&1 || true
  adb shell input keyevent KEYCODE_HOME
  wait_for_snapshot_manifest
  adb shell am force-stop com.nexa.machine
done
launch_and_capture_ui
wait_for_status 'Workspace restored'
