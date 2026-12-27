# Lite authentication diagnostics and AMDL handoff

## Native interaction protocol v1 (shared wrapper/downloader contract)

This protocol is independent of `AuthEvent`; its existing event IDs and numeric,
redacted payload are unchanged. UI text and answers must never be appended to
diagnostic events, logs, stderr, exception text or persistent caches. It adds
interaction capability, not a fix for Apple's real-account `-5000` rejection.

The public C++ value types and functions live in `lite/auth_interaction.h`:

* `set_auth_interaction_handler(handler, timeout_ms)` installs an owned
  `std::function<void(AuthInteractionRequest)>`. Capture a `shared_ptr` to an
  adapter/session when its lifetime needs extending. An empty handler unregisters.
  Timeout defaults to 120000 ms; valid values are 10..300000 ms.
* `submit_auth_interaction_response(response)` accepts a value response and
  returns a fixed validation result. `cancel_auth_interaction(attempt_id)` cancels
  the current wrapper attempt, including while it is between UI requests.
  `current_auth_interaction_attempt()` returns its ID (zero when inactive), so an
  adapter can sample it on Started and cancel before the first prompt.
* `login(ctx, downstream_attempt_id)` associates a caller-supplied numeric attempt
  token with the new wrapper attempt. The original `login(ctx)` remains available
  and supplies token zero. No new field is added to diagnostic events.

A request contains `protocol_version=1`, `attempt_id`, `downstream_attempt_id`,
`request_id`, a fixed interaction kind, title/message, buttons and input fields.
`expires_after_ms` is the remaining monotonic deadline when dispatch starts;
transport/UI delays consume it and never extend the server deadline.
Kinds are AccountChoice, AuthenticationFailure, ProtocolDialog, Credentials,
VerificationCode and Unsupported. Each button has an opaque numeric ID, label,
role and enabled flag. Each field has an opaque numeric ID, a supported native
input type, label, required flag and byte-length/digit constraints. No request
contains SDK pointers, addresses, callable actions or URLs to execute. Wrapper
never adds passwords, previous answers, tokens or default secret values to these
requests; server-provided display text can itself be private. Text containing a URL is
inert display text; adapters must not turn it into an automatic navigation or
system action.

A response echoes version, attempt ID and request ID and chooses Submit, Cancel
or Unsupported. Submit contains exactly one offered, enabled button ID and only
offered field IDs, each at most once. Non-cancel submissions must satisfy the
offered constraints; cancel buttons require no inputs. Cancel/Unsupported carry
no button or input values. Wrong IDs, extra/duplicate fields, disabled buttons,
invalid lengths, embedded NUL, unknown protocol versions and malformed responses
are rejected without completing or extending the pending request. A valid answer
is accepted once. Subsequent, late and expired answers are rejected. Unsupported
requests can only be acknowledged/cancelled and never perform an SDK action.
Accepted means validated and queued, not authentication success: the answer is
used only after the dispatch function has returned normally. An exception,
unregistration or blocked dispatch after submitting can still fail/timeout it.

Wrapper attempt IDs and all request/item IDs are monotonically allocated,
nonzero and never reused within a process. They are identifiers, not capabilities
for accessing SDK memory. An attempt begins at an accepted `login` and ends
before its Completed event. Request IDs are valid only while that attempt's one
pending interaction is waiting; no response can be applied to the next dialog
or next attempt. Downstream must additionally scope messages to its owned login
child/session: counters can restart in a different process or after a fork.
The echoed `downstream_attempt_id` in requests lets its adapter correlate UI with
the parent attempt; the parent must never route answers into another child's IPC
stream. Do not compare IDs across sessions or infer button roles from numbers.

All input/labels are UTF-8. Limits in bytes: title 1024, message 8192, button/field
labels 512, account 512, ordinary/secret field 4096, six-digit verification code
6. At most 16 buttons and 16 fields are offered; combined request display text
is capped at 24576 bytes and combined response input at 16384 bytes. Oversized,
invalid UTF-8 or incomplete SDK metadata yields an Unsupported notice with
bounded available display text, not truncated actionable inputs. Numeric IDs
are fixed-width integers; adapters serializing to JavaScript must preserve uint64
exactly (for example, decimal strings on their private transport).

Supported SDK adaptations are:

* The pinned native local account chooser: only existing-account and cancel
  choices are enabled. Account creation needs an unsupported external flow.
* The pinned Cancel/Retry failure prompt: Retry runs only after that exact button
  was explicitly selected. Cancel terminates the attempt; server rejection is
  not relabelled as an incorrect password or a verification challenge.
* Generic ProtocolDialog kind 0 with ordinary/secure text, email keyboard or numeric keyboard
  fields and inert/authentication-only buttons. Field types come from SDK flags
  and verified keyboard enums, never English labels. Protocol fields are required
  by this native adapter because the SDK exposes no server required/optional
  metadata. The UI must show that constraint rather than silently omit a field.
* CredentialsRequest: account/password for a normal request; only a fresh code
  when `requiresHSA2VerificationCode` is set and original credentials are present.
  Original passwords remain separate; only the current code is appended for one
  SDK submission. Raw credentials are not prefilled into interaction requests.

Unknown keyboard/field types, biometric/web-only steps, unsafe/default actions
(including open URL, purchase, reset or create account), invalid SDK shapes and
over-limit payloads are Unsupported. Preserve bounded available title/message
for UI display and acknowledge the unsupported result explicitly. No browser,
shell, arbitrary URL handler or action execution API is provided.

The SDK callback keeps its original request and completion handler alive on the
authentication thread until it returns. Wrapper retains owning references where
needed and completes exactly once on that thread, with the selected SDK button,
text-field response map or CredentialsResponse. Only copied UI values cross into
the downstream worker; no SDK object/completion runs there. The wrapper/SDK's
response setters copy submitted strings. Wrapper-owned answer and temporary
credential buffers are overwritten when consumed or retired; adapters must also
clear their controls/queues and discard copied text/answers after completion.
The closed SDK may retain its own in-flight copies; wrapper adds no answer cache.

No wrapper mutex is held when invoking downstream code or waiting for an answer.
Dispatch uses bounded detached workers (maximum eight outstanding invocations).
This also bounds SDK waiting if a handler fails to return. Replacement or
unregistration retires the old pending request immediately; cancellation,
deadline expiry and handler exceptions wake the authentication thread and submit
one SDK cancellation. A stuck handler cannot be forcibly killed in portable C++:
its owned function/session and copied UI request can outlive the deadline, but
never hold SDK references. Adapters must return promptly after enqueueing UI work,
honor invalidation by attempt/request ID and release their copies. At the worker
limit, fail explicitly rather than create unbounded threads. Destruction of old
handler captures also occurs outside wrapper mutexes and may reenter registration.
Timed-out invocations can overlap later attempts; protect the adapter's queue
and use per-request owned state rather than unsynchronized mutable captures.

After an attempt is cancelled/retired, later SDK callbacks cannot resume it.
Timeout and handler disappearance produce distinct final outcomes; an unsupported
step remains Unsupported rather than a generic login rejection. These failures
override any later native success. Invalid unsolicited responses do not cancel a
legitimate pending request; its original finite deadline still applies.
`AuthOutcome::InteractionTimedOut=11` and `InteractionUnavailable=12` are appended;
existing outcome/event IDs retain their values. Handler exceptions are InternalError,
explicit cancellation is Cancelled and unsupported steps are UnsupportedDialog.
Cancellation immediately wakes a pending UI wait; between prompts it marks the
attempt terminal. It cannot retract an SDK completion/network operation already
committed; subsequent SDK callbacks are cancelled and final success is suppressed.
This API does not replace the SDK's own network transport timeout/cancellation.

When no interaction handler was registered for the attempt, existing CLI account
selection and code-provider/file/terminal behavior is retained. Once a UI handler
has taken ownership of an attempt, its loss never silently falls back to CLI or
auto-selection. AuthEvent observers remain independent and receive no UI text.

Downloader integration (in its own repository):

1. Rebuild/re-pin this wrapper and its guest, retaining the existing device
   binding/identity setup and strict TLS configuration.
2. Register an owned interaction handler before `login`, forwarding copied
   requests over the private child/session transport to the native UI. Use
   `login(ctx, parent_attempt_token)` for correlation.
3. Display title/message in native **plain-text** mode (disable rich-text guessing,
   automatic links/image loading), enabled buttons and typed inputs; show
   Unsupported notices clearly. Never auto-select Retry/terms or infer types
   from labels. Keep the diagnostic event stream separate.
4. On a user action, submit the exact request/attempt IDs and offered button/field
   IDs. Handle fixed validation results; never retry stale responses into a new
   prompt. On window/attempt closure, cancel it and discard its queued UI.
5. Unregister on adapter shutdown. Keep session ownership in handler captures so
   any already-started dispatch remains safe. Do not persist or log UI requests
   or responses, even for debugging.

Example integration (the adapter/session and UI queue belong to the downloader):

```cpp
// Register in the authentication process before login (after any fork).
// An owned session can outlive an invalidated callback.
set_auth_interaction_handler([session](AuthInteractionRequest request) {
    session->postToNativeUI(std::move(request)); // Queue a value, then return.
}, 120000);
bool authenticated = login(ctx, session->attemptToken());
set_auth_interaction_handler({});
```

On an explicit UI action, on any thread:

```cpp
AuthInteractionResponse response;
response.attempt_id = displayed.attempt_id;
response.request_id = displayed.request_id;
response.disposition = AuthInteractionDisposition::Submit;
response.button_id = explicitly_selected.id;
for (const auto& field : displayed.fields) {
    AuthInteractionValue value;
    value.field_id = field.id;
    value.value = native_controls.read(field.id); // Preserve bytes; never trim passwords.
    response.values.push_back(std::move(value));
}
auto accepted = submit_auth_interaction_response(std::move(response));
// Accepted only acknowledges validation. Await Completed(AuthOutcome), not SDK enums.
```

For a cancel button or window closure, use disposition Cancel with no button ID
or values (or `cancel_auth_interaction(displayed.attempt_id)` for the whole attempt).
For Unsupported, show bounded available text and submit disposition Unsupported
without fields/buttons. Close stale UI on attempt completion/cancellation; reject
transport messages from a different child/session. Clear native input controls and
discard retained request/response copies after use. Move responses into the API
to avoid unnecessary plaintext copies; each owned response value is wiped on
destruction. The registration captures and their destructors must obey ordinary
C++ exception/lifetime rules; never unload their code while invocations remain.

The native interaction interface is based on `work` at
`a131c66457cea72c9f12a9ee6aacd1edd902143c`; the earlier diagnostic audit below
started at `15fe0cb75b866e7460bf8d28d155e813a870e076`. These changes fix local
credential handling, response classification and the UI handoff. They do not
establish why Apple's server rejected a particular account, and does not claim
that successful Windows/web authentication guarantees this Android Store flow
will accept the same exchange.

## Diagnostic fields

All authentication log values are numeric; event names come from a fixed list.
Library log text, server messages, dialog titles/buttons, credentials, codes,
tokens, cookies and response bodies are not forwarded, including in debug mode.

| Event field | Source | Meaning |
| --- | --- | --- |
| `auth_store_error` | `StoreErrorCondition::errorCode()` | Store's internal error enum; e.g. `10` |
| `auth_failure_type` | `StoreErrorCondition::externalErrorCode()` | Store protocol `failureType`; e.g. `-5000` |
| `auth_protocol_error` | URLResponse protocol dictionary's **`errorCode`** | Independent protocol value; e.g. `-22947` |
| `auth_response_type` | `AuthenticateResponse::responseType()` | Authentication response enum |
| `auth_status` | `AuthenticateResponse::status()` | Authentication status enum, returned by reference |
| `auth_http_status` | Underlying `mediaplatform::HTTPResponse` | Actual HTTP response status |

Missing protocol/HTTP values produce `auth_protocol_error_unavailable` or
`auth_http_status_unavailable`. Missing is not logged as zero or inferred from
an authentication enum. Responses generated locally may have no HTTP response.
The observation hook runs after the original AuthenticateResponse constructor;
it does not change the request or response. Hook installation failure produces
`auth_response_observer_unavailable`.

The bundled library maps `failureType=-5000` to response type `1` only when the
separate protocol `errorCode` is `-22947`; otherwise it maps to `0`. In both
offline fixtures the authentication `status` was `6` and HTTP status was `200`.
Therefore neither `-5000`, nor `status=6`, nor HTTP 200 alone means success or a
verification challenge. A generic rejection is `auth_rejected`, without making
an incorrect-password diagnosis. An observed type `1` with both matching
protocol codes is `auth_verification_required`.

Other final classifications are `auth_authenticated`, `auth_cancelled`,
`auth_unsupported_dialog`, `auth_invalid_credentials`,
`auth_invalid_verification_code`, `auth_transport_failed`,
`auth_missing_response`, `auth_unexpected_response` and `auth_internal_error`.
`last_auth_outcome()` exposes the result to a C++ adapter. `login()` remains a
boolean API for compatibility. An unsupported/failed callback overrides a later
native success response. A native success combined with an HTTP rejection or
Store/protocol error is a failure.

`auth_authenticated` describes the Store authentication exchange. The CLI emits
`login_complete` only after the child succeeds, usable token/region files are
read, and the token cache is successfully saved. Token persistence failure is
`login_token_cache_failed` and a nonzero exit. Callers must wait for process
completion rather than infer login completion from an intermediate event.

## Login token diagnostics

Wrapper Lite emits a separate line on login stdout with the prefix
`WRAPPER_TOKEN_EVENT:` followed by a JSON object of type `login_token_diagnostic`.
At the applicable log level it also writes the same payload to the normal log.
AMDL 1.0.4 skips the new prefix. Its existing
`AMDL_NATIVE_EVENT:{"type":"login_failure","reason":"token_cache_failed"}`
record and exit code 1 remain the terminal failure signal.

New AMDL readers can add a decoder for the separate prefix. The field whitelist
is `type`, `stage`, `reason`, `attempt`, `usedCache`, and optional
`httpStatus`. `attempt` is 1 through 5 for a child refresh, or 0 for parent
readback or the final JSON write. `usedCache` is true only when a Music User
Token fetch failed and the existing raw `MUSIC_TOKEN` was accepted as a fallback.
`httpStatus` is an integer from 100 through 599, present only when a response
for the corresponding token request was observed. It is independent of the
earlier Store authentication HTTP status.

| Stage | Reason codes |
| --- | --- |
| `storefront` | `storefront_fetch_failed` |
| `developer_token` | `developer_token_fetch_failed` |
| `music_user_token` | `music_user_token_fetch_failed` |
| `music_token_fallback` | `cache_read_failed`, `cache_invalid`, `cache_fallback_used` |
| `storefront_file`, `developer_token_file`, `music_token_file` | `cache_read_failed`, `cache_invalid`, `cache_write_failed`, `cache_replace_failed` |
| `token_cache_json` | `cache_write_failed`, `cache_replace_failed` |
| `refresh` | `retry_succeeded`, `retry_exhausted` |

```text
WRAPPER_TOKEN_EVENT:{"type":"login_token_diagnostic","stage":"music_user_token","reason":"music_user_token_fetch_failed","attempt":1,"usedCache":false,"httpStatus":200}
WRAPPER_TOKEN_EVENT:{"type":"login_token_diagnostic","stage":"music_token_fallback","reason":"cache_fallback_used","attempt":1,"usedCache":true,"httpStatus":200}
```

Here the HTTP request returned a response without a usable new token. The child
used the existing token and the parent still had to read back and save the cache.
A missing or unreadable fallback reports `cache_read_failed`, while unusable
contents report `cache_invalid`. Those failures can be followed by a retry.
On an actual HTTP 401 from the first Music User Token request, Lite fetches
the developer token once more before cache fallback. It retries that request
only if the assertion changed. Both calls keep `attempt=1`. A 403, an empty
HTTP 200 result or a missing status does not trigger this extra fetch.
`retry_succeeded` includes this recovery, and `retry_exhausted` reports
that all five attempts failed. Raw file write failures are reported at the
point of failure. The parent still decides whether the resulting files are
usable. Use the original terminal event or process exit to decide final outcome.

## Legacy CLI dialog and code handling (no interaction handler)

The local initial dialog in this library is kind `2`, has no input fields, and
has three actionless buttons in this order: existing account, create account,
cancel. The native callback maps the first button to existing-account result
`2`. The guest ABI test exercises this callback, without starting authentication.
This signature works with localized titles. An account-choice dialog with one
unambiguous `authenticate` action is also supported. Only dialogs from the
identified native `_resolveEmptyAccount` flow can be selected automatically.
Failure type and input
fields must allow account selection; other dialogs are left unselected and
default actions are disabled. No Retry, terms, URL or validation dialog is
automatically accepted. A type `0` response's subsequent Cancel/Retry prompt is
recorded as `dialog_auth_failure_prompt` and remains a rejection.

The bundled default ProtocolDialog constructor does not initialize its
`failureType` member. Hooks identify the native account-choice and failure-prompt
flows; their dialog callbacks initialize this field to zero. Server-supplied
protocol dialogs retain their original values. This
prevents stale allocation contents from influencing classification or logs.
Hook failure is `auth_dialog_classifier_unavailable` or
`auth_failure_prompt_classifier_unavailable`. The host fixture starts the
field with poisoned bytes; the native fixture exercises the real local dialog
and Cancel/Retry callbacks, verifying that the latter returns false without
retrying. The default constructor itself is not intercepted.

`amPassword` now always holds the original input. Each code challenge creates a
temporary `original_password + current_code` for that one CredentialsResponse.
Invalid/missing credentials or codes submit cancellation, not incomplete
credentials. Temporary code/password buffers are wiped after the native
setters copy them. Repeated challenges and ordinary retries cannot accumulate
old codes. Response and flow owning references are released after use.

For downstream stdin transports, register
`set_verification_code_provider(bool (*)(std::string&))` before `login()`.
Return a fresh six-digit code, or false to cancel. The provider must not modify
`amPassword`, terminate the process, or log its input.

## Input and request audit

* `--login user:password` splits only the first colon. Password bytes are not
  trimmed or escaped. `LITE_ARGS_FILE` is **LF-delimited**, one argument per
  line, with whitespace preserved. NUL is rejected instead of removed. Use stdin
  JSON for passwords containing line breaks; CRLF argument files are not the
  transport format.
* `--login-stdin` reads a JSON line with `appleEmail` and `applePassword`, and
  subsequent `{"code":"123456"}` lines on code challenges. Combining it with
  `--code-from-file` keeps credentials on stdin and reads codes from
  `<base-dir>/2fa.txt`, as used by Docker. JSON is decoded
  once. Limits are 512 UTF-8 bytes for the account, 4096 for the password and
  32768 for the JSON record. Truncated records, duplicate fields, escaped NUL
  and trailing data are rejected. This generic transport accepts only those
  credential fields: downstream `storeBinding` is rejected rather than silently
  discarded. AMDL should retain its own binding-aware transport.
* With `--code-from-file`, each challenge waits up to 600 seconds for a
  regular file. Publish a complete six-digit code by renaming a private
  temporary file into place. Lite checks every three seconds and removes the
  file after reading, even if the code is invalid. The wait does not extend
  the server's code validity period. Without this flag, `--login` uses a TTY
  when available and otherwise keeps its 60-second file wait. Stdin JSON,
  registered code providers and AuthInteraction v1 keep their own input and
  timeout rules.
* The native AuthenticateRequest obtains the `authenticateAccount` URL from
  its URL bag and builds an XML plist POST. The guest fixture passes a synthetic
  URL directly to `_makeMessage`, then decodes the generated plist to compare
  the exact account and special/4096-byte passwords, attempt numbers `0`/`1`,
  method and URL. It never sends this fixture to Apple.
* Native AuthenticateFlow initializes the attempt counter to zero and sets it
  on each AuthenticateRequest. RequestContext creates and retains its cookie
  storage; wrapper does not clear/replace it between challenges. The guest
  fixture verifies that requests retain the same cookie-storage object.
* RequestContext builds its User-Agent from configured device information. The
  fixture verifies Music/5.0.2, Android/10 and Pixel 8, and compares each request's
  GUID with RequestContext's device identifier. Account-derived/persisted
  Android IDs and explicit `--device-info` values are retained. No IDs are
  randomly changed to try to pass authentication.
* URLRequest's native send path calls `_adjustedRequest`,
  `_applyMachineDataHeaders`, and the native redirection handler. Wrapper does
  not replace this authentication transport with its separate CurlEasy web API
  client. Redirect behavior and acceptance of real device-authentication
  material have been reviewed statically, **not tested against a live Store**.
* The later `createMusicToken` request previously sent `g_base_dir` as
  `X-Apple-Store-Front` and a hardcoded Music/4.9 Samsung device string as
  `X-Apple-Requesting-Bundle-Version`. It now uses the fetched account storefront
  and current RequestContext User-Agent. These were separate token-exchange
  bugs; fixing them does not explain an earlier `-5000` authentication rejection.
* Debug builds and `--debug` now keep certificate and hostname verification
  enabled. `--debug` only changes logging. Existing CA-bundle support remains.

AMDL's current `native_login.h` / `lite-session.patch` were compared read-only.
That adapter decodes JSON once and preserves ordinary non-NUL password bytes,
but its old credential callback still appends codes to `amPassword`. Rebase it
to the code-provider API above instead of restoring that hunk. Retain AMDL's
private events and its binding-aware credential parser. Its current
`native_store_bridge.h` adds an identity token and an allowlisted set of device
authentication headers to the native authenticate endpoint. This repository
does not manufacture those values. Preserve that bridge and its endpoint
restrictions when repinning; do not replace binding-aware login with the
generic stdin mode. A local format/initialization check cannot establish that
a supplied PET/device-authentication tuple is valid for Apple's Store service.

No AMDL source files, manifests or locks were changed by this work.

## Structured events for desktop adapters

Include `lite/auth_events.h` (also included by `lite/lite.h`) and register
`set_auth_event_handler(handler, user_data)` before `login()`. If the adapter
forks a login child, register before the fork or in that child. Registration
does not provide cross-process IPC: the adapter should serialize the event to
its existing stdout/private transport or queue a copy for its UI. No parsing
of stderr or edits to `auth.cpp` are needed. For example, with an adapter-owned
`publish(const AuthEvent&)` transport:

```cpp
set_auth_event_handler([](const AuthEvent& event, void* context) {
    static_cast<DesktopAdapter*>(context)->publish(event);
}, &adapter);
```

`AuthEvent` contains only value fields:

* `type`: stable `AuthEventType` values for Started, AccountChoice,
  ExistingAccountSelected, CredentialsRequested, VerificationCodeRequested,
  Response, AuthenticationFailurePrompt, UnsupportedDialog and Completed.
* `diagnostics`: all six `AuthDiagnostics` numeric fields, each with its
  independent `present` flag. Response events contain that exact response;
  subsequent events during the attempt carry the latest observed diagnostics.
  Local responses without HTTP retain missing HTTP/protocol flags.
* `dialog_kind` and `dialog_failure_type`: optional numbers for dialog events,
  kept separate from the Store response's protocol failure type.
* `outcome_present` and `outcome`: the final AuthOutcome on Completed. All other
  events have `outcome_present=false`; their default outcome is not a result.

No event contains dialog text, an account, password, verification code, token,
cookie, SDK pointer or response body. Event and outcome enums have explicit
numeric values. A Started/Completed pair is emitted for each accepted `login()`
attempt, including missing responses and native exceptions. Callback failures
cannot convert authentication failure into success. Authentication completion
still describes the Store exchange, not subsequent token-cache persistence.

Dispatch is synchronous on the emitting thread, with all wrapper mutexes
released. Handlers can query `last_auth_outcome()`, replace/unregister themselves
and copy the event. Exceptions from a handler are contained and logged only as
`auth_event_handler_failed`. Keep handlers short; a verification code is still
supplied through the separate code-provider API, after its request event.
An atomic single-attempt gate prevents concurrent/nested active flows: `login()`
called during an attempt returns false immediately, does not change the active
attempt's state and emits no recursive event. The gate and native owners are
released before Completed dispatch, so a handler may start the next attempt
there. Its new result does not overwrite the previous event or return value.

`set_auth_event_handler(nullptr)` unregisters. Handler/context pairs are copied
under the state mutex, then called outside it; a dispatch already in flight
can still use the old pair. The adapter owns `user_data` and must keep it alive
until such callbacks finish. There is no blocking unregister operation that
could deadlock a handler unregistering itself. Synchronize an adapter's queue
if native callbacks can arrive on different threads.

## Verification and ABI boundary

Run host checks with `ASAN_OPTIONS=detect_leaks=0 bash tests/run_checks.sh` when
the sandbox prevents LeakSanitizer inspection. ASan/UBSan still run. Fixtures
cover protocol-code distinctions, reference-return ABI mocks, actual HTTP
status separation, unknown/non-English dialogs, malformed input, special and
long passwords, repeated challenges, cancellation, exceptions, false success,
and token cache write failure. Existing memory/TLS/QEMU launcher checks remain.
The two native-UI host fixtures also cover request IDs and rejected responses,
sequential interactions, explicit Retry, cancellation, deadlines, handler loss,
reentrant destruction, exceptions after submission, bounded workers, copied
request lifetimes, field maps and absence of UI text/inputs in logs.

Build with `ANDROID_NDK_PATH=/path/to/ndk bash tests/build_auth_guest.sh` after
building lite. `tests/auth_library_abi.cpp` runs offline inside QEMU with the real
Android libraries, including the installed constructor observation hook. It
verifies the local native dialog callback, real generated request plist,
stable GUID/cookie storage, configured User-Agent, both native `-5000` mappings,
and actual HTTP status extraction. The HTTPResponse status member is at +128;
this is pinned to the included x86_64 library, not a general C++ ABI contract.
`tests/auth_interaction_library_abi.h` extends that fixture with the real
presentation interface and completion handlers: native account selection,
Cancel/Retry, non-English text fields, an unknown keyboard type, credentials and
two code challenges. It checks owning references and exactly-once callbacks.
`CredentialsRequest::okButtonAction()` returns a borrowed shared-pointer member,
not a string. `dialog()` returns an owning shared pointer via hidden sret;
`ProtocolDialogResponse::valueForTextField()` returns an owning string via hidden
sret. Native keyboard values 0/1/2 mean ordinary/email/numeric; others remain
unsupported rather than indexing the SDK's unchecked keyboard conversion table.

The library hashes used for this audit are:

* `libstoreservicescore.so`: `6238261363d7943f1a0a27116b52544831f3e295e8533a634641fe5b09d92c7e`
* `libmediaplatform.so`: `96ec8f0a9bdd597534fb876d1945f153077d688826dcc7673807e113280d5203`

Revalidate enum values, object layouts, reference-return getters, local dialog
ordering and the observer when updating these libraries. Rebuild the Android
binary and the downstream guest bundle after repinning. Neither source changes
alone nor rebuilding only the QEMU launcher updates an installed desktop guest.

The `offline-checks` workflow runs on work/lite pushes, PRs and manual dispatch.
It verifies `tests/library_hashes.sha256` against the exact tracked runtime file
set (98 libraries, linker64 and the bundled CA trust store), builds lite, runs host sanitizers/HTTP/TLS/
launcher checks, then both ABI fixtures in a disposable QEMU initramfs with no
NIC or data disk. Guest logs are retained and checked for private fixture values.
The packaging workflow also checks the runtime hashes before building artifacts.
NDK r23b's archive hash is checked in the regression workflow, and Dobby is
pinned to the tested source commit. Intentional runtime updates must update the
hash manifest and revalidate the ABI; checksum failure must not be bypassed.
