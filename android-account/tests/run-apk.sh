#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../.."
apk="${1:-build/android-account/account-test.apk}"
package=dev.amdl.wrapper.test
[[ "$(adb shell getprop ro.kernel.qemu | tr -d '\r')" == 1 ||
   "$(adb shell getprop ro.boot.qemu | tr -d '\r')" == 1 ]]
[[ "$(adb shell getprop ro.build.version.sdk | tr -d '\r')" == 34 ]]
[[ "$(adb shell getprop ro.product.cpu.abi | tr -d '\r')" == x86_64 ]]

# Never replace an existing app. Remove only this temporary installation.
installed="$(adb shell cmd package list packages "$package" | tr -d '\r')"
if grep -Fxq "package:$package" <<<"$installed"; then
    echo 'Use a clean test emulator' >&2
    exit 1
fi
adb install "$apk"
trap 'adb uninstall "$package" >/dev/null 2>&1 || true' EXIT
uid="$(adb shell cmd package list packages -U "$package" | tr -d '\r' |
    awk -v p="package:$package" '$1==p { sub(/^uid:/, "", $2); print $2 }')"
[[ "$uid" =~ ^1[0-9]{4}$ ]] || { echo 'Expected an ordinary app UID' >&2; exit 1; }

# Keep the result frame and logcat private even if an assertion fails.
for phase in login restore; do
    adb shell am force-stop "$package"
    rc=0
    result="$(timeout 180 adb shell am instrument -w -r -e phase "$phase" \
        "$package/dev.amdl.wrapper.AccountInstrumentation" 2>&1 | tr -d '\r')" || rc=$?
    if [[ "$result" == *ACCOUNT_SENTINEL* ]] || ! adb logcat -b all -d --uid="$uid" 2>/dev/null |
        LC_ALL=C awk '/ACCOUNT_SENTINEL/ { leaked=1 } END { exit leaked }'; then
        echo 'Account log privacy check failed' >&2
        exit 1
    fi
    if [[ "$rc" != 0 || "$result" != *ACCOUNT_CHECKS_PASSED* ]] ||
       ! grep -qx 'INSTRUMENTATION_CODE: -1' <<<"$result"; then
        echo "Offline account instrumentation failed ($phase)" >&2
        grep -E '^INSTRUMENTATION_RESULT: line=[0-9]+$' <<<"$result" || true
        exit 1
    fi
    echo "ACCOUNT_CHECKS_PASSED Android 14 x86_64 uid=$uid phase=$phase"
done
