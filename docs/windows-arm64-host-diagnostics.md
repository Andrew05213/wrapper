# Windows ARM64 host diagnostics (offline)
 
Baseline at review: `work` (`ce4f10cbd1f9c926b8dd9b8a1719be1c8e182a88`).
This isolated diagnostic helper is not an ARM64 application port or a release. It does not
start a guest, modify binaries, contact a network service, or handle media/authentication.
The branch's ARM64 guest port is described in [windows-arm64-guest.md](windows-arm64-guest.md).

## Run

Python 3, standard library only:
 
```powershell
py -3 tools/windows-arm64-host-diagnostics.py --self-test
py -3 tools/windows-arm64-host-diagnostics.py --exit-code 3221225512
```
 
Optionally add `--pe C:\path\to\example.exe` (repeatable) to inspect the PE File Header's
Machine field without executing the image. Output contains input indices instead of paths;
do not interpret a machine field as proof that all binaries and dependencies can execute.

## Diagnostic interpretation

The reported application exit status is 3221225512 = 0xC0000028 = STATUS_BAD_STACK,
which indicates an invalid or unaligned stack during unwinding. It is not a diagnosis
of ARM-versus-x64 mismatch. `IsWow64Process2` distinguishes the native OS machine
and the probing process architecture; it does not identify another running process.

## Validation status

- Synthetic PE header coverage: x86, x64, ARM64, ARM64EC, ARM64X, unknown,
  truncated, invalid signature, invalid offset.
- Signed/unsigned exit code conversion, unknown status, overflow, host classification.
- Native Windows ARM64 execution and actual application feature parity: **not verified**.
- No production service, guest, protected audio, keys or credentials were accessed.

Keep this helper isolated from application runtime code. Recheck the work baseline when
reviewing changes, and preserve existing behavior on other architectures.

## References

- [Microsoft PE format](https://learn.microsoft.com/en-us/windows/win32/debug/pe-format)
- [IsWow64Process2](https://learn.microsoft.com/en-us/windows/win32/api/wow64apiset/nf-wow64apiset-iswow64process2)
- [NTSTATUS values](https://learn.microsoft.com/en-us/openspecs/windows_protocols/ms-erref/596a1078-e883-4972-9bbc-49e60bebca55)
