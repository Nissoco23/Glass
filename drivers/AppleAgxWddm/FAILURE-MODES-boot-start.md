# Boot-time start of the unified adapter: failure modes

`AgxwBootStart = 'J13A'` (REG_DWORD, driver key) lets the J813 unified adapter
start during boot instead of after a user-mode task arms it and restarts the
device. The driver writes the same two one-shot arms the arm script writes
(`AgxwUnifiedArm = 'J13U'`, `Parameters\DcpSessionArm = 'D13H'`) at the first
StartDevice of a boot, and the existing consuming start path runs unchanged.

The guard is `AgxwBootStartPending`, written and flushed before the arms and
cleared only when the start has proved itself: 20 s after a successful start,
or at an orderly shutdown or restart of a started adapter. A pending value found
at the next boot means the previous start never settled.

Values: `AgxwBootStartStrikes` (consecutive unsettled starts),
`AgxwBootStartLast` (what the last boot did: 1 armed, 2 skipped, 3 settled,
4 cleared at shutdown, 5 disabled by strikes, 6 not armed: write failed).

| # | Failure | What happens | Handling |
| --- | --- | --- | --- |
| B1 | The armed start hangs the machine (firmware, DCP, first present). | Pending stays set. | Next boot finds it: no arms, one strike, Basic Display keeps the screen. The boot after retries. |
| B2 | The start hangs at every boot. | Hang, skip, hang. | Two consecutive strikes stop boot start (`AgxwBootStartLast = 5`) until `AgxwBootStartStrikes` is deleted. |
| B3 | Power loss between writing pending and the arms. | Pending only. | Next boot skips once (B1). Harmless. |
| B4 | Power loss after the arms, before the start consumed them. | Stale arms and pending. | The skip path deletes both arms, so a skipped boot never starts. |
| B5 | A registry write or flush fails. | Arms may be partial. | Pending not flushed: write no arms. Arms not both written: delete both and leave pending (next boot skips). `Last = 6`. |
| B6 | A second StartDevice in the same boot (pnputil restart, an old arm task). | Would re-arm a restart the driver refuses. | A volatile per-boot key lets only the first StartDevice of a boot arm. |
| B7 | The user restarts inside the 20 s window. | Pending still set. | SetPowerState to D3 for a shutdown action clears it when the adapter started. Without that DDI call, B1 applies once. |
| B8 | Sleep or hibernate D3. | Not a proof of anything. | Only PowerActionShutdown, ShutdownReset and ShutdownOff clear. |
| B9 | The start succeeds but the desktop crash-loops (user mode). | The driver settles at 20 s. | The watchdog task sets pending back and restarts; the next boot skips (B1). |
| B10 | The settle work item runs after Stop or Remove. | Registry through the PDO. | The unified start pins the image and PDO until reboot; the item touches only the registry. |
| B11 | Boot start is off (`AgxwBootStart` absent or another value). | Nothing. | No value is read or written beyond `AgxwBootStart`; the script path is unchanged. |
| B12 | The script armed by hand while boot start is on. | Arms present at the first start. | Boot start still writes pending first, so a hang of that start is guarded too. |
