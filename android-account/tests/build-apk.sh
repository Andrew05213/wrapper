#!/usr/bin/env bash
# Linux CI and local offline instrumentation builds. No production signing keys.
set -euo pipefail
cd "$(dirname "$0")/../.."
sdk="${ANDROID_HOME:-${ANDROID_SDK_ROOT:-}}"
: "${sdk:?Set ANDROID_HOME to the Android SDK directory}"
ndk="$sdk/ndk/27.2.12479018"
cmake="$sdk/cmake/3.22.1/bin"
tools="$sdk/build-tools/35.0.0"
android_jar="$sdk/platforms/android-34/android.jar"
readelf="$ndk/toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-readelf"
out="${1:-build/android-account}"
mkdir -p "$out"
out="$(cd "$out" && pwd)"
stage="$(mktemp -d "$out/.apk.XXXXXXXX")"
trap 'rm -rf "$stage"' EXIT

for abi in arm64-v8a x86_64; do
    build="$out/$abi"
    "$cmake/cmake" -S android-account -B "$build" -G Ninja \
        -DCMAKE_MAKE_PROGRAM="$cmake/ninja" \
        -DCMAKE_TOOLCHAIN_FILE="$ndk/build/cmake/android.toolchain.cmake" \
        -DANDROID_ABI="$abi" -DANDROID_PLATFORM=android-26 -DANDROID_STL=c++_static \
        -DANDROID_SUPPORT_FLEXIBLE_PAGE_SIZES=ON -DCMAKE_BUILD_TYPE=Release \
        -DWRAPPER_ANDROID_ACCOUNT=ON -DWRAPPER_ACCOUNT_TESTS=ON
    "$cmake/cmake" --build "$build" --parallel 2
    sha256sum "$build/libwrapper_android_account.a"
    so="$build/libaccount_test.so"
    "$readelf" -lW "$so" | awk '
        $1 == "LOAD" { count++; if ($NF != "0x4000" && $NF != "0x10000") exit 1 }
        END { if (!count) exit 1 }
    '
    echo "$abi ELF LOAD alignment supports 16 KiB"
    mkdir -p "$stage/lib/$abi"
    cp "$so" "$stage/lib/$abi/"
done

mkdir "$stage/classes"
mapfile -d '' sources < <(find android-account/{src/main,tests/app/src/androidTest}/java -name '*.java' -print0)
javac -encoding UTF-8 -source 8 -target 8 -bootclasspath "$android_jar:$tools/core-lambda-stubs.jar" \
    -d "$stage/classes" "${sources[@]}"
jar cf "$stage/app.jar" -C "$stage/classes" .
"$tools/d8" --release --min-api 26 --lib "$android_jar" --output "$stage" "$stage/app.jar"
"$tools/aapt2" link --manifest android-account/tests/app/src/main/AndroidManifest.xml \
    -I "$android_jar" -o "$stage/test.apk"
(cd "$stage" && zip -q -0 test.apk classes.dex lib/*/libaccount_test.so)
"$tools/zipalign" -P 16 4 "$stage/test.apk" "$stage/aligned.apk"

# Only the disposable test APK is signed. Discard the one-off key on exit.
export TEST_STORE_PASS
TEST_STORE_PASS="$(od -An -N16 -tx1 /dev/urandom | tr -d '[:space:]')"
keytool -genkeypair -noprompt -keystore "$stage/test.p12" -storetype PKCS12 \
    -storepass:env TEST_STORE_PASS -alias test -keyalg RSA -keysize 2048 \
    -dname 'CN=Offline Account Test' -validity 1
"$tools/apksigner" sign --ks "$stage/test.p12" --ks-pass env:TEST_STORE_PASS \
    --out "$out/account-test.apk" "$stage/aligned.apk"
"$tools/apksigner" verify "$out/account-test.apk"
"$tools/zipalign" -c -P 16 4 "$out/account-test.apk"
permissions="$("$tools/aapt2" dump permissions "$out/account-test.apk")"
if [[ "$permissions" == *android.permission.INTERNET* ]]; then
    echo 'The offline APK cannot request network access' >&2
    exit 1
fi
