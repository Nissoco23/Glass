# Apple AOP microphone driver

Capture-only KMDF/ACX driver for the internal PDM microphone array delivered by
the Apple Always-On Processor (`ACPI\NTAS0081`). This is separate from the MCA
speaker/headset complex and contains no render path.

## Status

- The ARM64 binary builds and links against ACX.
- Boot decision, AFK/EPIC, capture geometry, and telemetry cores are
  host-tested, including optional target-ADT verification.
- The hardware path has not executed on the target.
- The only advertised format is the measured AOP stream contract: 48 kHz,
  three interleaved 32-bit floating-point channels.

## PDM coefficients

The front end is configured from one of two sources, in this order:

1. the ACPI `APDM` buffer method, which is the machine's own ADT data passed
   through by Mu;
2. the compiled-in J414s table, which is correct for J414s and only for J414s.

`AOPA.asl` does not emit `APDM` today, because filling it in means transcribing
the `dc-2400000` `coefficients` property out of a private ADT capture. So on
every machine this driver has seen, the fallback is what gets used, and
`IOCTL_NTASI_AOP_GET_PDM_PARAMS` reports `FromAcpi = 0`.

The ACPI read is implemented anyway. The moment a generator for `APDM` exists,
a machine whose coefficients differ picks them up without a driver rebuild;
leaving the read unwritten would mean silently configuring the wrong front end
on the first machine that is not this one. Either source is validated against
`filterLengths` before anything is configured, so a blob is not trusted for
having come from firmware.

## Ownership and safety

Only one runtime owner may control the AOP mailbox, SRAM, and AFK endpoints.
Until `AppleAopBus` owns that lifecycle and enumerates audio/sensor children,
standalone AOP function drivers must not be published together.

The driver detects whether the preloaded AOP appears attachable or requires a
cold start, uses bounded RTKit/AFK waits, inspects rather than replaces an
inherited AOP DART domain, and publishes the ACX circuit only after the named
service and data path are live. It never stops the system AOP on teardown.

## J813 speakers

On J813 (13-inch MacBook Air, M5) the four SN012776 speaker amps are
protected by `AppleAopT8142SpkProt`: a voice-coil thermal model (every bank
on every lane, hottest governs) driven by the amps' V/I sense, a
75 ms stale-sense watchdog, |Z|/R/power/voltage plausibility checks, a
render-versus-sense cross-check, amp fault and die-temperature trips, and a
hard level ceiling (`SpeakerMaxGainDb`, default -30 dB, never above -20 dB).
`SpeakerAudible` is 0 by default, which keeps the amps in MUTE while the model
runs and reports in the V3 block of `AppleAopT8152StatusV1`.

No speaker-specific number is compiled in: the thermal model is extracted
from the owner's own macOS speaker data and loaded at device start, and the
speakers stay muted without it. See [SPEAKER_MODEL.md](SPEAKER_MODEL.md).

## Architecture

- `AppleAopAudio.c`, `.h`, `.inx`: KMDF/ACX resources and stream integration.
- `AppleAopHw.c`, `AppleAopAcx.c`: hardware runtime and ACX circuit.
- `AppleAopBootCore.c`: attach/cold-start/refusal planning.
- `AppleAopAfkCore.c`, `AppleAopAudioCore.c`: AFK/EPIC transport and service
  codecs.
- `AppleAopCaptureCore.c`: stream and ADMAC planning.
- `AppleAopIoctl.h`: read-only telemetry contract.
- `AppleAopT8142SpkProt.c`: J813 speaker protection (pure C, host-tested).

Start telemetry is signature-bearing V3 with a sampled bitmap. Unsampled zero
values are reported as absent, configuration echoes are distinguished from
hardware readbacks, and the decoder derives field offsets from the C header.

## Build and test

```sh
drivers/AppleAopAudio/tests/run-host-tests.sh
drivers/AppleAopAudio/build-macos.sh
tools/driver package aop-audio
```

No Apple firmware is stored here. Wire formats are clean-room C
reimplementations of documented Asahi/Aura behavior; see source headers and
`LICENSES.md` for provenance.
