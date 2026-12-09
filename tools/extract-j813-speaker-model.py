#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Extract the J813 speaker thermal model for AppleAopAudio from the owner's own data.

AppleAopAudio protects the J813 (13-inch MacBook Air, M5) speakers with a
voice-coil thermal model driven by the amps' V/I sense. The model's numbers
(voice-coil and magnet thermal resistance and time constant, model ambient,
per-lane temperature limits, maximum thermal attenuation, amp full scale) are
the Mac's own: they come from the speaker tuning that Aurora Installer copies
out of the owner's macOS into the vendor firmware bundle. None of them is in
this repository. This tool reads that bundle and writes the small record the
driver loads at device start (registry value SpeakerProtectionModel); without
the record the speakers stay muted.

Input is the bundle as the installer left it, either
  * ESP:\\vendorfw\\firmware.tar (or a copy of it), or
  * a directory holding the extracted tree (for example the staged
    C:\\Windows\\System32\\drivers\\aurora-firmware).
The tuning is located by Aurora's own manifest (board "j813") and every file
it lists is checked against the manifest's SHA-256 before it is read. Nothing
is written into the bundle.

Output, into --out:
  j813-speaker-model.bin   the record (layout: AppleAopT8142SpkProt.h)
  j813-speaker-model.reg   the same as a .reg file for `reg import`
  j813-speaker-model.json  what was extracted, for the owner's own records
These are derived from the owner's data: keep them local.

The record is refused (nothing is written) if any value is outside the same
generic physical bounds the driver enforces.
"""

from __future__ import annotations

import argparse
import hashlib
import io
import json
import math
import pathlib
import plistlib
import struct
import sys
import tarfile
import zlib

BOARD = "j813"
LANES = 4
BANKS_MAX = 4
REC_MAGIC = 0x4D505341  # "ASPM"
REC_FORMAT = 1
REC_BYTES = 220
MAX_MEMBER_BYTES = 16 * 1024 * 1024
REG_KEY = r"HKEY_LOCAL_MACHINE\SYSTEM\CurrentControlSet\Services\AppleAopAudio\Parameters"
REG_VALUE = "SpeakerProtectionModel"

# Parameter identifiers in the speaker-protection unit's saved parameter
# state (big-endian sections of (scope, element, count, count x (id, f32))).
# Identifiers only: every value is read from the owner's data.
LANE_BANK_ID = 2052  # + lane: which thermal bank the lane uses
BANK_BASE, BANK_STRIDE = 18432, 1024
BANK_FIELDS = {"rth_vc": 3, "tau_vc": 4, "rth_mag": 5, "tau_mag": 6, "ambient": 7}
LANE_BASE, LANE_STRIDE = 1058816, 1024
LANE_FIELDS = {"full_scale": 0, "hard": 3, "soft": 4, "max_atten": 25}

# The driver's bounds (AppleAopT8142SpkProt.h), in the source units.
BOUNDS = {
    "rth_vc": (5.0, 1000.0),      # K/W
    "rth_mag": (5.0, 1000.0),     # K/W
    "tau_vc": (0.1, 600.0),       # s
    "tau_mag": (0.1, 600.0),      # s, and >= tau_vc
    "ambient": (25.0, 70.0),      # degC
    "full_scale": (1.0, 30.0),    # V peak
    "soft": (60.0, 130.0),        # degC
    "hard": (60.0, 160.0),        # degC, and >= soft
    "max_atten": (3.0, 30.0),     # dB
}


class ExtractError(Exception):
    pass


# ---- reading the bundle ------------------------------------------------------

class Bundle:
    """Files of the vendor bundle, from a tar or a directory, read on demand."""

    def __init__(self, source: pathlib.Path):
        self.source = source
        self._tar = None
        self._members = {}
        if source.is_file():
            try:
                self._tar = tarfile.open(source, "r:*")
            except tarfile.TarError as e:
                raise ExtractError(f"{source}: not a tar archive ({e})") from None
            for m in self._tar.getmembers():
                # Regular files, and links the archive resolves itself
                # (the installer stores duplicate files as links).
                if m.isfile() or m.islnk() or m.issym():
                    self._members[m.name.lstrip("./")] = m
        elif not source.is_dir():
            raise ExtractError(f"{source}: no such file or directory")

    def close(self):
        if self._tar is not None:
            self._tar.close()
            self._tar = None

    def names(self):
        if self._tar is not None:
            return sorted(self._members)
        return sorted(str(p.relative_to(self.source)).replace("\\", "/")
                      for p in self.source.rglob("*") if p.is_file())

    def read(self, name: str) -> bytes:
        if ".." in pathlib.PurePosixPath(name).parts:
            raise ExtractError(f"refusing path {name!r}")
        if self._tar is not None:
            m = self._members.get(name)
            if m is None:
                raise ExtractError(f"{name}: not in {self.source}")
            if m.size > MAX_MEMBER_BYTES:
                raise ExtractError(f"{name}: {m.size} bytes is too large")
            try:
                f = self._tar.extractfile(m)
            except (KeyError, tarfile.TarError):
                f = None
            if f is None:
                raise ExtractError(f"{name}: unreadable")
            data = f.read(MAX_MEMBER_BYTES + 1)
            if len(data) > MAX_MEMBER_BYTES:
                raise ExtractError(f"{name}: too large")
            return data
        p = self.source / name
        if not p.is_file() or p.stat().st_size > MAX_MEMBER_BYTES:
            raise ExtractError(f"{name}: missing or too large")
        return p.read_bytes()


def find_manifest(bundle: Bundle, board: str):
    """Aurora's tuning manifest for @board: (directory, parsed manifest)."""
    found = []
    for name in bundle.names():
        if pathlib.PurePosixPath(name).name != "manifest.json":
            continue
        try:
            doc = json.loads(bundle.read(name))
        except (ValueError, ExtractError):
            continue
        if isinstance(doc, dict) and doc.get("board") == board and isinstance(doc.get("files"), list):
            found.append((str(pathlib.PurePosixPath(name).parent), doc))
    if not found:
        raise ExtractError(f"no speaker-tuning manifest for board {board!r} in {bundle.source}")
    if len(found) > 1:
        raise ExtractError(f"{len(found)} manifests for board {board!r}: ambiguous")
    return found[0]


def verified_files(bundle: Bundle, base: str, manifest: dict):
    """Every manifest file, checked against its SHA-256."""
    out = []
    for entry in manifest["files"]:
        if not isinstance(entry, dict) or not isinstance(entry.get("path"), str):
            raise ExtractError("malformed manifest entry")
        rel = entry["path"]
        name = f"{base}/{rel}" if base not in ("", ".") else rel
        data = bundle.read(name)
        want = str(entry.get("sha256", "")).lower()
        if hashlib.sha256(data).hexdigest() != want:
            raise ExtractError(f"{rel}: SHA-256 does not match the manifest")
        out.append((rel, data))
    return out


# ---- finding the parameter state ---------------------------------------------

def decode_param_state(blob: bytes):
    """Global-section parameters of a saved parameter state, or None."""
    if len(blob) < 12 or len(blob) % 4 != 0:
        return None
    at = 0
    params = {}
    seen = set()
    while at < len(blob):
        if at + 12 > len(blob):
            return None
        scope, element, count = struct.unpack_from(">III", blob, at)
        at += 12
        if (scope, element) in seen or at + 8 * count > len(blob):
            return None
        seen.add((scope, element))
        for _ in range(count):
            pid, value = struct.unpack_from(">If", blob, at)
            at += 8
            if not math.isfinite(value):
                return None
            if scope == 0 and element == 0:
                if pid in params:
                    return None
                params[pid] = value
    return params


def walk_bytes(obj):
    if isinstance(obj, (bytes, bytearray)):
        yield bytes(obj)
    elif isinstance(obj, dict):
        for v in obj.values():
            yield from walk_bytes(v)
    elif isinstance(obj, (list, tuple)):
        for v in obj:
            yield from walk_bytes(v)


def required_ids(params: dict):
    ids = [LANE_BANK_ID + lane for lane in range(LANES)]
    ids += [LANE_BASE + LANE_STRIDE * lane + k for lane in range(LANES) for k in LANE_FIELDS.values()]
    if all(i in params for i in ids[:LANES]):
        for b in {int(params[LANE_BANK_ID + lane]) for lane in range(LANES)}:
            ids += [BANK_BASE + BANK_STRIDE * b + k for k in BANK_FIELDS.values()]
    return ids


def find_param_state(files):
    """The one parameter state that carries the whole speaker thermal model."""
    candidates = {}
    for rel, data in files:
        try:
            doc = plistlib.loads(data)
        except Exception:  # not a property list
            continue
        for blob in walk_bytes(doc):
            params = decode_param_state(blob)
            if params and all(i in params for i in required_ids(params)):
                candidates[hashlib.sha256(blob).hexdigest()] = (rel, blob, params)
    if not candidates:
        raise ExtractError("no speaker-protection parameter state with a complete thermal model")
    if len(candidates) > 1:
        raise ExtractError(f"{len(candidates)} different candidate parameter states: ambiguous")
    return next(iter(candidates.values()))


# ---- the record ----------------------------------------------------------------

def check(name, value, lo=None, hi=None):
    lo = BOUNDS[name][0] if lo is None else lo
    hi = BOUNDS[name][1] if hi is None else hi
    if not (lo <= value <= hi):
        raise ExtractError(f"{name} = {value:g} is outside [{lo:g}, {hi:g}]")
    return value


def build_model(params: dict):
    lane_bank_src = []
    for lane in range(LANES):
        v = params[LANE_BANK_ID + lane]
        if v != int(v) or not 0 <= v < 64:
            raise ExtractError(f"lane {lane}: bank selector {v!r} is not a small integer")
        lane_bank_src.append(int(v))
    used = sorted(set(lane_bank_src))
    if len(used) > BANKS_MAX:
        raise ExtractError(f"{len(used)} thermal banks: more than {BANKS_MAX}")
    remap = {b: i for i, b in enumerate(used)}

    banks = []
    for b in used:
        g = {k: params[BANK_BASE + BANK_STRIDE * b + off] for k, off in BANK_FIELDS.items()}
        for k in ("rth_vc", "rth_mag", "tau_vc", "ambient"):
            check(k, g[k])
        check("tau_mag", g["tau_mag"], lo=max(BOUNDS["tau_mag"][0], g["tau_vc"]))
        banks.append(g)

    lanes = []
    for lane in range(LANES):
        g = {k: params[LANE_BASE + LANE_STRIDE * lane + off] for k, off in LANE_FIELDS.items()}
        check("full_scale", g["full_scale"])
        check("soft", g["soft"])
        check("hard", g["hard"], lo=g["soft"])
        check("max_atten", g["max_atten"])
        g["bank"] = remap[lane_bank_src[lane]]
        lanes.append(g)
    return banks, lanes


def encode(banks, lanes, source_sha256: bytes) -> bytes:
    # Integers in thousandths, rounded toward the conservative side where it
    # matters: thermal resistance and ambient up, temperature limits down.
    rec = bytearray(REC_BYTES)
    struct.pack_into("<IHH4sIII", rec, 0, REC_MAGIC, REC_FORMAT, REC_BYTES,
                     BOARD.encode(), LANES, len(banks), 0)
    for i, g in enumerate(banks):
        struct.pack_into("<iiiii", rec, 24 + 20 * i,
                         math.ceil(g["rth_vc"] * 1000 - 1e-6), round(g["tau_vc"] * 1000),
                         math.ceil(g["rth_mag"] * 1000 - 1e-6), round(g["tau_mag"] * 1000),
                         math.ceil(g["ambient"] * 1000 - 1e-6))
    for i, g in enumerate(lanes):
        struct.pack_into("<Iiiii", rec, 104 + 20 * i, g["bank"],
                         round(g["full_scale"] * 1000),
                         math.floor(g["soft"] * 1000 + 1e-6), math.floor(g["hard"] * 1000 + 1e-6),
                         round(g["max_atten"] * 1000))
    rec[184:216] = source_sha256
    struct.pack_into("<I", rec, 216, zlib.crc32(bytes(rec[:216])) & 0xFFFFFFFF)
    return bytes(rec)


def reg_text(rec: bytes) -> str:
    hexes = [f"{b:02x}" for b in rec]
    lines = []
    for i in range(0, len(hexes), 24):
        lines.append(",".join(hexes[i:i + 24]))
    body = ",\\\r\n  ".join(lines)
    return ("Windows Registry Editor Version 5.00\r\n\r\n"
            f"[{REG_KEY}]\r\n\"{REG_VALUE}\"=hex:{body}\r\n")


def extract(source: pathlib.Path, board: str = BOARD):
    if board != BOARD:
        raise ExtractError(f"only {BOARD} is supported")
    bundle = Bundle(source)
    try:
        base, manifest = find_manifest(bundle, board)
        files = verified_files(bundle, base, manifest)
    finally:
        bundle.close()
    rel, blob, params = find_param_state(files)
    banks, lanes = build_model(params)
    sha = hashlib.sha256(blob).digest()
    rec = encode(banks, lanes, sha)
    summary = {
        "board": board,
        "source_file": rel,
        "source_sha256": sha.hex(),
        "banks": banks,
        "lanes": lanes,
        "record_sha256": hashlib.sha256(rec).hexdigest(),
        "registry": {"key": REG_KEY, "value": REG_VALUE, "type": "REG_BINARY"},
    }
    return rec, summary


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("source", type=pathlib.Path,
                    help="vendorfw firmware.tar or a directory with the extracted tree")
    ap.add_argument("--out", type=pathlib.Path, required=True, help="output directory")
    ap.add_argument("--board", default=BOARD)
    args = ap.parse_args(argv)
    try:
        rec, summary = extract(args.source, args.board)
    except ExtractError as e:
        print(f"extract-j813-speaker-model: {e}", file=sys.stderr)
        return 1
    args.out.mkdir(parents=True, exist_ok=True)
    (args.out / "j813-speaker-model.bin").write_bytes(rec)
    (args.out / "j813-speaker-model.reg").write_bytes(reg_text(rec).encode("utf-16"))
    (args.out / "j813-speaker-model.json").write_text(json.dumps(summary, indent=2) + "\n")
    print(f"wrote {args.out}/j813-speaker-model.{{bin,reg,json}} "
          f"({len(summary['banks'])} banks, record sha256 {summary['record_sha256'][:16]}...)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
