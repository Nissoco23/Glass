# J813 speaker model

AppleAopAudio protects the J813 (13-inch MacBook Air, M5) speakers with a
voice-coil thermal model driven by the four amps' own voltage and current
sense (`AppleAopT8142SpkProt`). The model's numbers are not in this
repository. They are this Mac's own, read from the speaker tuning that Aurora
Installer copies out of the owner's macOS into the vendor firmware bundle, and
the driver loads them at device start. Without them the speakers stay muted;
the headphone jack and the microphones work either way.

## What the record holds

Up to four thermal banks (voice-coil and magnet thermal resistance and time
constant, model ambient) and, for each of the four lanes (left woofer, right
woofer, left tweeter, right tweeter), its bank, the amp full-scale voltage,
the soft and hard coil temperature limits and the maximum thermal
attenuation. The binary layout is in `AppleAopT8142SpkProt.h`; it carries a
CRC-32 and the SHA-256 of the data it was made from.

The driver checks every value against generic physical bounds (for example
thermal resistances 5 to 1000 K/W, time constants 0.1 to 600 s, a magnet no
faster than its coil, soft limits 60 to 130 C) and the full-scale voltage
against the amps' programmed gain (within 1 dB). Policy is applied on top and
is stricter than the record: limiting starts 20 C under the lowest soft limit
(never above 100 C), the lane group mutes 10 C under it (never above 110 C),
a latched trip fires 5 C under it (never above 115 C), every bank runs on
every lane with the hottest governing, and the `SpeakerMaxGainDb` ceiling
(default -30 dB, never above -20 dB) stays in force.

## Making the record

On any machine with Python 3, from the vendor bundle the installer wrote to
the EFI partition (`vendorfw\firmware.tar`), or from the tree
`tools\stage-aurora-vendorfw.ps1` staged:

```sh
tools/extract-j813-speaker-model.py /path/to/vendorfw/firmware.tar --out speaker-model
```

It writes `j813-speaker-model.bin` (the record), `j813-speaker-model.reg`
(the same, for `reg import`) and `j813-speaker-model.json` (what was read).
The tool verifies every bundle file against the installer's manifest and
refuses to write anything if the data is ambiguous, incomplete or out of
bounds. The output is derived from the owner's data: keep it local.

## Installing it

As administrator on the Mac, either

```bat
reg import j813-speaker-model.reg
```

or

```powershell
Set-ItemProperty -Path HKLM:\SYSTEM\CurrentControlSet\Services\AppleAopAudio\Parameters `
    -Name SpeakerProtectionModel -Type Binary `
    -Value ([IO.File]::ReadAllBytes("$PWD\j813-speaker-model.bin"))
```

then disable and enable the audio device (or reboot). The value lives with
`SpeakerAudible` and `SpeakerMaxGainDb` under the service's `Parameters` key
(writable by administrators); the INF never writes or removes it, so driver
updates keep it.

## Checking it

`AppleAopT8152StatusV1` (V3) reports `SpkProtModelStatus` (0 loaded,
1 absent, 2 wrong size, 3 magic, 4 format, 5 board, 6 CRC, 7 out of bounds,
8 full scale does not match the amps), `SpkProtModelDetail` (the offending
byte offset or lane), the bank count, the derived ramp/mute/trip temperatures
and ambient, the ramp attenuation, the full scale in use and the first bytes
of the source SHA-256. Mute reason `0x80` means no valid model.
