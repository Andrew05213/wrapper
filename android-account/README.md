# Android account provider

This optional source set embeds an account provider in an Android app's JNI
library. It requires API 26 or later. It has no dependency on the Lite executable,
Android system images, a local server, root, the playback SDK or another process
running Wrapper. The existing desktop build does not enable it.

## Authorization prerequisites

The production flow uses [MusicKit for Android](https://developer.apple.com/musickit/)
and [MusicKit user authorization](https://developer.apple.com/documentation/applemusicapi/user-authentication-for-musickit).
The host must supply all of the following.

* A licensed Apple MusicKit **authentication** AAR and its documented dependencies,
  app configuration and supported Apple authorization UI. Follow the requirements
  of the installed SDK for the Apple Music app and package visibility. Verify
  the installed SDK version, ABI support and any native dependencies on a device.
  This repository does not distribute that SDK.
* A developer account with the [Media ID and MusicKit key](https://developer.apple.com/help/account/capabilities/create-a-media-identifier-and-private-key/)
  and a trusted service issuing [developer tokens](https://developer.apple.com/documentation/applemusicapi/generating-developer-tokens).
  Keep the private key on that service. Supply a valid developer token on each
  login or restore. Do not ship a signing key or a shared token in the APK.
* A foreground Activity and a normal, network-enabled APK. Only the developer
  token goes to the SDK. Apple handles supported email, phone and verification
  challenges. There is no documented credential entry API in this authorization
  interface. The provider never requests an Apple password or verification code.
* For definitive membership, a separate authoritative entitlement source for
  this user and app is required. Leave the callback null when unavailable.
  The authentication result, tokens, storefront and library access cannot
  establish an active or inactive subscription.

The SDK-specific adapter in `src/musickit/java` targets Apple's
`AuthenticationFactory`, `AuthenticationManager` and `TokenResult` API.
Its compilation and real authorization require the licensed AAR. Neither is
covered by the offline build. Do not enable a production login button solely
because the JNI library loaded.

## Build the account-only target

Install Android NDK 27.2.12479018 and Android CMake 3.22.1. The following runs
from the repository root and produces one C++17 static archive per ABI.

```bash
sdkmanager "ndk;27.2.12479018" "cmake;3.22.1"
CMAKE="$ANDROID_HOME/cmake/3.22.1/bin"
NDK="$ANDROID_HOME/ndk/27.2.12479018"
for ABI in arm64-v8a x86_64; do
  OUT="build/account/$ABI"
  "$CMAKE/cmake" -S android-account -B "$OUT" -G Ninja \
    -DCMAKE_MAKE_PROGRAM="$CMAKE/ninja" \
    -DCMAKE_TOOLCHAIN_FILE="$NDK/build/cmake/android.toolchain.cmake" \
    -DANDROID_PLATFORM=android-26 -DANDROID_ABI="$ABI" \
    -DANDROID_STL=c++_static -DANDROID_SUPPORT_FLEXIBLE_PAGE_SIZES=ON \
    -DCMAKE_BUILD_TYPE=Release -DWRAPPER_ANDROID_ACCOUNT=ON
  "$CMAKE/cmake" --build "$OUT" --target wrapper_android_account
  sha256sum "$OUT/libwrapper_android_account.a"
done
sha256sum -c android-account/SHA256SUMS
```

`WRAPPER_ANDROID_ACCOUNT` and `WRAPPER_ACCOUNT_TESTS` default to OFF.
The archive intentionally leaves the interaction runtime to its host. The
standalone ABI declaration is in `contract/provider.h`. For an exact match
with an embedding app, set `WRAPPER_PROVIDER_INCLUDE` to its header directory
or add [provider.cpp](provider.cpp) directly to the existing JNI target.

## Integrate in a host APK

1. Compile the single provider source with the host's matching `provider.h`,
   the three `lite/auth_interaction{.cpp,.h,_internal.h}` files and the existing
   JNI bridge. Use **one** copy of `auth_interaction.cpp` in the same shared
   library. The source and archive routes are alternatives. With the usual
   provider file option, pass `-DAMDL_ACCOUNT_PROVIDER=/absolute/path/to/android-account/provider.cpp`.
   Keep C++17, `c++_static` and 16 KiB flexible page support on the final link.
   Check every bundled ELF and use AGP 8.5.1+ for APK alignment.
2. Add `src/main/java` to the Android main sources. Include `consumer-rules.pro`
   in R8 rules. For MusicKit, add `src/musickit/java` and the licensed authentication
   library to the production variant. Never add `tests/` to production.
3. Include the internet permission and the private result Activity. Keep all
   account components in the same app process. Add any SDK-specific manifest
   entries required by Apple.

```xml
<uses-permission android:name="android.permission.INTERNET" />
<!-- Inside application -->
<activity android:name="dev.amdl.wrapper.ActivityAuthorizer$ResultActivity"
          android:exported="false" />
```

4. After loading the host JNI library, bind an app-scoped instance before the
   first operation. For example, the host's token service supplies
   `fetchFreshDeveloperToken()` on a background worker. Do not retain an Activity
   in the service. Call `ui.attach(this)` in subsequent Activity creations.

```java
MusicKitAuthorization ui = new MusicKitAuthorization(this);
AccountProvider provider = new AccountProvider(
    getApplicationContext(), tokenService::fetchFreshDeveloperToken, ui, null);
boolean bound = provider.bind();
```

   The optional second constructor argument of `MusicKitAuthorization` accepts
   only a documented explicit refusal value for that SDK version. Other SDK
   errors remain failures. If the SDK is absent, exclude its source set and
   pass null as authorizer. This permits local logout and, with a token service,
   silent restore. Missing authorization dependencies return `Unavailable`.
   The default provider checks a bounded storefront response over system TLS
   with redirects disabled. Keep HTTP debugging and credential logging off.

5. Register [AuthInteraction v1](../docs/authentication.md) once in the host
   JNI bridge and call `amdl::account(action, privateDir, owner, cancelled, session)`
   on an attached Java IO thread. The directory must already exist under
   `filesDir` or `noBackupFilesDir`. Use a nonzero owner per operation. The UI
   polls and answers the v1 account choice. Only explicit consent starts
   MusicKit. SDK results stay in a private Activity, outside AndroidX saved
   result state. A result belongs to just one pending call and is discarded
   after cancellation, timeout, process death or completion.
6. Return tokens to the in-memory cloud library client only on `Authorized`.
   Both must be 1–16384 bytes of printable, non-space ASCII. Clear the
   client on logout or switch. Reauthorize or restore when the developer
   token expires. Never put either value in saved state, logs or analytics.

## Lifetime and outcomes

Only one operation is admitted. Rebinding the same instance succeeds. A
different registration or release during an operation fails. After the worker
has exited, call `release()` to remove the JNI reference. Rebind after process
restart. Do not hold a UI lock while waiting on account work.

When cancelling, set the operation's atomic flag and call
`cancel_auth_interaction(current_auth_interaction_attempt())` for the current
owner, then drain the worker. The flag must outlive the call. The shared
interaction timeout defaults to 120 seconds. The SDK has a separate 120 second
limit. Each network operation is limited to 15 seconds of waiting. Long-running
suppliers must also enforce their own I/O deadlines. They cannot commit results
from a retired call.

Only the Music User Token is persisted. Android Keystore protects an AES-GCM
key and generates the IV. Encrypted records are written to an app-private
no-backup directory with an atomic replacement. Only the synchronous worker
can commit, after validation and a final cancellation check before rename.
A cancellation after that commit point cannot roll back an already committed
session. Use logout to remove it. A failed attempt before commit preserves the
previous account. Logout clears the record, staging file and key, even without
a network or developer token. This is local sign-out. It does not revoke the
Apple account or sign the user out of another app.

| Result | Meaning |
|---|---|
| Unavailable (0) | Missing registration, busy provider, unavailable SDK/UI, missing developer token or HTTP 401 on validation |
| Authorized (1) | Valid token pair and successful authorization check. Membership defaults to Unknown |
| SignedOut (2) | Successful logout, no stored grant, invalid local record or lost key on restore |
| Denied (3) | Explicit SDK refusal or HTTP 403. Preserve the local record |
| Failed (4) | Network or storage failure, malformed data, unclassified SDK error or other HTTP failure |
| Cancelled (5) | User cancellation or cancelled operation |
| Timeout (6) | UI, SDK or required network deadline elapsed |
| Unsupported (7) | Unsupported v1 interaction |

Restore never prompts. A temporary failure does not remove the record.
[Apple's HTTP error codes](https://developer.apple.com/documentation/applemusicapi/handling-requests-and-responses)
alone do not reliably distinguish an expired user grant from every other
refusal. A 403 cannot prove expiration or membership loss. Offer explicit
reauthorization or logout. An absent or failed optional entitlement lookup
returns Unknown.

## Offline validation

Install JDK 21, zip, Android SDK platform 34, build-tools 35.0.0, platform-tools
and the NDK and CMake versions above. Use Linux x86_64 and a clean, running
Android 14 x86_64 emulator. The runner refuses to replace an existing test app.

```bash
bash android-account/tests/build-apk.sh
bash android-account/tests/run-apk.sh
```

The disposable instrumentation APK has no INTERNET permission. It links the
same provider and interaction runtime, runs synthetic login and code challenges,
exercises the private Activity route, checks real Keystore storage, restarts
the app process, restores and signs out. It checks logcat for private sentinels.
Synthetic credential prompts exist only in the test harness. The ARM64 check
covers compilation and ELF alignment. A real Apple sign-in, real subscription,
physical device and 16 KiB kernel still require separate validation.
