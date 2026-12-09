# Apple Touch ID biometric driver

Windows Biometric Framework driver and adapter set for Apple Touch ID. The
kernel package has a hardware-independent stub backend for WBDI bring-up and a
SEP-backed backend that compiles the vendored `touchid/` protocol core.

## Status

- WBDI structures, capture-result codec, template index, enrollment state,
  presence/wake behavior, deletion policy, and stub backend are host-tested.
- Both ARM64 kernel backends compile and link at `/W4 /WX`.
- J813 (Apple M5 MacBook Air): enrolment, unlock after a restart, and
  removing and re-adding a finger work under Windows. A second finger, a
  second Windows account, and J804 (Apple M6) are untested.
- The user-mode biometric adapters require a Windows user-mode CRT that is not
  present in the macOS cross-build workspace; their ABI is checked against the
  SDK independently.

## Security model

Template and identity operations are enclave-first, index-second. A failed
enclave operation never produces a successful match or removes only the local
record. Presence indicates a touch, never an authentication result. Wake is
advertised only when the active backend supports presence callbacks.

### Host state and its protection

Templates stay in the Secure Enclave. To restore them after a restart, the
J804-family backend keeps this under `%SystemRoot%\ServiceState\AppleMesaBio`:
the identity keybag (`keybag.bin`), the master, owner and user catacombs, the
lockout state, the WinBio index, and saved copies of xART records before a
guarded rewrite. The folder has a protected DACL with a single SYSTEM
full-control ACE. Every write goes to a write-through temp file that is then
renamed over the target.

The 32-byte identity-keybag secret is stored in `keybag.bin` **in plaintext**.
While Windows runs, only the SYSTEM ACL protects it. Offline, nothing protects
it unless the system volume is encrypted (BitLocker). Sealing it to the machine
(DPAPI-NG or the TPM) is open work.

### xART writes

Enrolment and catacomb persistence write to the xART store shared with
macOS, so guarded writes are on by default. `XartGuardLevel` 1 (the minimum)
keeps every record another OS created read-only. The one exception, matching
Linux `xart_guard`, covers existing keybag policy records: one rewrite per boot
while a keybag is created or designated, and up to three during keybag set-up.
Each one is backed up before it is written. To make the store
strictly read-only, set the DWORD `Parameters\XartReadOnly` under the service
key to 1. Enrolment then fails. The legacy `XartWrites` value is ignored,
because INFs up to 0.1.14 wrote 0 there on every install.

The adapters' bring-up trace is compiled in only with `-DMESA_ADAPTER_TRACE`.

The simulated-finger control surface is privileged and is refused by the SEP
backend. It exists only to exercise WBDI match, retry, lockout, enrollment, and
wake flows before hardware is available.

## Hardware gates

- `dart-sep` must provide a verified mapping policy for every SEP/SBIO buffer.
  Identity mapping is opt-in only when the boot chain is known to leave the
  stream in bypass.
- Enroll and match require the SEP-driven SIO/SPI sensor path; they are not
  ordinary SBIO mailbox operations.
- Match-result payload offsets require a traced enrollment/match and are not
  guessed.
- The SEP mailbox interrupt and Mesa GPIO power path still need verified
  platform routing/ownership.
- Enhanced Sign-in Security requires a Microsoft-signed VTL1 secure-device
  package and is outside the current driver.

## Layout

- `AppleMesaBio.c`, `.h`, `.inx`: WBDI/KMDF package and request dispatch.
- `AppleMesaBioCore.c`, `.h`: portable capture, identity, index, and enrollment
  state.
- `AppleMesaBioStub.c`: hardware-independent backend.
- `AppleMesaBioSep.c`, `AppleMesaBioPlat.c`: SEP/SBIO and platform glue.
- `AppleMesaBioWbdi.h`: pinned WBDI ABI.
- `adapters/`: sensor, engine, and storage adapter sources.
- `tests/`: portable behavior and SDK ABI checks.

## Build and test

```sh
drivers/AppleMesaBio/tests/run-host-tests.sh
drivers/AppleMesaBio/build-macos.sh
```

Root-enumerated stub testing must never be confused with hardware or biometric
security qualification.
