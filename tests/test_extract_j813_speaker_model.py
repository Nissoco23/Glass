#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""tools/extract-j813-speaker-model.py against synthetic bundles.

Ways the extractor could hand the driver a wrong speaker model, each pinned:

1.  It reads a file whose bytes do not match the installer's manifest (a
    truncated or swapped bundle) and models from it.
2.  It picks the wrong parameter state: a different unit's, or one of two
    differing candidates, instead of refusing.
3.  It mis-maps thermal banks to lanes (banks used out of order or with gaps).
4.  It writes an out-of-bounds value the driver would have refused anyway,
    or one the driver's bounds would let through but the extractor's do not.
5.  Its record layout or CRC disagrees with the driver's parser: checked end
    to end by compiling the driver's own parser when a C compiler exists.
6.  It follows installer hard links wrongly in a tar.

All values here are synthetic.
"""

from __future__ import annotations

import hashlib
import importlib.util
import io
import json
import pathlib
import plistlib
import shutil
import struct
import subprocess
import tarfile
import tempfile
import unittest
import zlib

REPO = pathlib.Path(__file__).resolve().parents[1]
TOOL = REPO / "tools/extract-j813-speaker-model.py"
DRIVER = REPO / "drivers/AppleAopAudio"

_spec = importlib.util.spec_from_file_location("extract_j813", TOOL)
assert _spec is not None and _spec.loader is not None
tool = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(tool)

# Synthetic model: banks 1 and 3 used (exercises remapping), bank 2 present
# but unused (must be ignored even though it is out of the driver's bounds).
BANKS = {
    1: {"rth_vc": 30.0, "tau_vc": 5.0, "rth_mag": 25.0, "tau_mag": 60.0, "ambient": 45.0},
    2: {"rth_vc": 1.0, "tau_vc": 0.01, "rth_mag": 1.0, "tau_mag": 0.01, "ambient": 5.0},
    3: {"rth_vc": 120.0, "tau_vc": 2.0, "rth_mag": 180.0, "tau_mag": 45.0, "ambient": 45.0},
}
LANE_BANK = [1, 1, 3, 3]
LANE = {"full_scale": 11.89, "hard": 128.0, "soft": 118.0, "max_atten": 10.0}


def param_state(banks=BANKS, lane_bank=LANE_BANK, lane=LANE, extra=None) -> bytes:
    params = {}
    for i, b in enumerate(lane_bank):
        params[tool.LANE_BANK_ID + i] = float(b)
    for b, g in banks.items():
        for k, off in tool.BANK_FIELDS.items():
            params[tool.BANK_BASE + tool.BANK_STRIDE * b + off] = g[k]
    for i in range(4):
        for k, off in tool.LANE_FIELDS.items():
            params[tool.LANE_BASE + tool.LANE_STRIDE * i + off] = lane[k]
    params.update(extra or {})
    out = struct.pack(">III", 0, 0, len(params))
    for pid in sorted(params):
        out += struct.pack(">If", pid, params[pid])
    return out


def bundle_files(blob: bytes, decoy: bytes | None = None):
    strip = plistlib.dumps({"a": [{"b": 1, "c": {"d": blob}}, {"e": decoy or b"\x00" * 12}]},
                           fmt=plistlib.FMT_BINARY)
    other = plistlib.dumps({"x": "y"}, fmt=plistlib.FMT_BINARY)
    return {"T/one.bin": strip, "T/two.plist": other, "T/notes.txt": b"hello"}


def manifest_for(files, board="j813", corrupt=None):
    entries = []
    for name, data in files.items():
        digest = hashlib.sha256(data).hexdigest()
        if name == corrupt:
            digest = "0" * 64
        entries.append({"path": name, "bytes": len(data), "sha256": digest})
    return json.dumps({"board": board, "files": entries}).encode()


def write_tar(path: pathlib.Path, files, manifest, link=None):
    with tarfile.open(path, "w") as tf:
        def add(name, data):
            ti = tarfile.TarInfo(name)
            ti.size = len(data)
            tf.addfile(ti, io.BytesIO(data))
        for name, data in files.items():
            if link and name == link[0]:
                continue
            add(f"vendor/tuning/{name}", data)
        if link:
            ti = tarfile.TarInfo(f"vendor/tuning/{link[0]}")
            ti.type = tarfile.LNKTYPE
            ti.linkname = f"vendor/tuning/{link[1]}"
            tf.addfile(ti)
        add("vendor/tuning/manifest.json", manifest)


class Extract(unittest.TestCase):
    def setUp(self):
        self.tmp = pathlib.Path(tempfile.mkdtemp())

    def tearDown(self):
        shutil.rmtree(self.tmp)

    def run_tar(self, files, manifest=None, link=None):
        tar = self.tmp / "firmware.tar"
        write_tar(tar, files, manifest or manifest_for(files), link)
        return tool.extract(tar)

    def test_record_layout_and_bank_remap(self):
        blob = param_state()
        rec, summary = self.run_tar(bundle_files(blob))
        self.assertEqual(len(rec), tool.REC_BYTES)
        magic, fmt, size, board, lanes, banks, flags = struct.unpack_from("<IHH4sIII", rec, 0)
        self.assertEqual((magic, fmt, size, board, lanes, banks, flags),
                         (0x4D505341, 1, 220, b"j813", 4, 2, 0))
        # banks 1, 3 -> record banks 0, 1; the unused, implausible bank 2 is dropped
        self.assertEqual(struct.unpack_from("<iiiii", rec, 24), (30000, 5000, 25000, 60000, 45000))
        self.assertEqual(struct.unpack_from("<iiiii", rec, 44), (120000, 2000, 180000, 45000, 45000))
        self.assertEqual(rec[64:104], bytes(40))
        self.assertEqual([struct.unpack_from("<I", rec, 104 + 20 * i)[0] for i in range(4)],
                         [0, 0, 1, 1])
        self.assertEqual(struct.unpack_from("<Iiiii", rec, 104),
                         (0, 11890, 118000, 128000, 10000))
        self.assertEqual(rec[184:216], hashlib.sha256(blob).digest())
        self.assertEqual(struct.unpack_from("<I", rec, 216)[0], zlib.crc32(rec[:216]))
        self.assertEqual(summary["source_file"], "T/one.bin")

    def test_directory_input_matches_tar(self):
        files = bundle_files(param_state())
        rec_tar, _ = self.run_tar(files)
        d = self.tmp / "staged/vendor/tuning/T"
        d.mkdir(parents=True)
        for name, data in files.items():
            (self.tmp / "staged/vendor/tuning" / name).write_bytes(data)
        (self.tmp / "staged/vendor/tuning/manifest.json").write_bytes(manifest_for(files))
        rec_dir, _ = tool.extract(self.tmp / "staged")
        self.assertEqual(rec_tar, rec_dir)

    def test_hard_links_are_followed(self):
        files = bundle_files(param_state())
        files["T/copy.bin"] = files["T/one.bin"]
        rec, _ = self.run_tar(files, link=("T/copy.bin", "T/one.bin"))
        self.assertEqual(len(rec), tool.REC_BYTES)

    def test_manifest_mismatch_is_refused(self):
        files = bundle_files(param_state())
        with self.assertRaisesRegex(tool.ExtractError, "SHA-256"):
            self.run_tar(files, manifest_for(files, corrupt="T/one.bin"))

    def test_other_board_is_refused(self):
        files = bundle_files(param_state())
        with self.assertRaisesRegex(tool.ExtractError, "no speaker-tuning manifest"):
            self.run_tar(files, manifest_for(files, board="j815"))

    def test_two_different_candidates_are_ambiguous(self):
        files = bundle_files(param_state(), decoy=param_state(lane={**LANE, "soft": 110.0}))
        with self.assertRaisesRegex(tool.ExtractError, "ambiguous"):
            self.run_tar(files)

    def test_incomplete_state_is_not_a_candidate(self):
        partial = param_state()[:-8 * 10]
        partial = struct.pack(">III", 0, 0, (len(partial) - 12) // 8) + partial[12:]
        with self.assertRaisesRegex(tool.ExtractError, "no speaker-protection parameter state"):
            self.run_tar(bundle_files(partial))

    def test_out_of_bounds_values_are_refused(self):
        cases = [
            ({**BANKS, 3: {**BANKS[3], "rth_vc": 2.0}}, LANE, "rth_vc"),
            ({**BANKS, 1: {**BANKS[1], "tau_mag": 4.0}}, LANE, "tau_mag"),
            ({**BANKS, 1: {**BANKS[1], "ambient": 90.0}}, LANE, "ambient"),
            (BANKS, {**LANE, "soft": 140.0}, "soft"),
            (BANKS, {**LANE, "hard": 110.0}, "hard"),
            (BANKS, {**LANE, "max_atten": 40.0}, "max_atten"),
            (BANKS, {**LANE, "full_scale": 0.5}, "full_scale"),
        ]
        for banks, lane, field in cases:
            with self.subTest(field=field), self.assertRaisesRegex(tool.ExtractError, field):
                self.run_tar(bundle_files(param_state(banks=banks, lane=lane)))

    def test_driver_parser_accepts_the_record(self):
        cc = shutil.which("cc") or shutil.which("clang")
        if cc is None:
            self.skipTest("no C compiler")
        rec, _ = self.run_tar(bundle_files(param_state()))
        (self.tmp / "rec.bin").write_bytes(rec)
        src = self.tmp / "check.c"
        src.write_text(
            '#include <stdio.h>\n#include "AppleAopT8142SpkProt.h"\n'
            "int main(int argc, char **argv) {\n"
            "  unsigned char b[512]; FILE *f = fopen(argv[1], \"rb\");\n"
            "  size_t n = fread(b, 1, sizeof b, f); struct ntasi_j813sp sp;\n"
            "  (void)argc; fclose(f);\n"
            "  ntasi_j813sp_init(&sp, b, n, -30, 1, 1, 15u, 0u);\n"
            "  printf(\"%u %d %d %d %d\\n\", sp.model_status, sp.t_ramp_mdeg,\n"
            "         sp.t_mute_mdeg, sp.t_trip_mdeg, sp.model.bank_count);\n"
            "  return sp.model_valid ? 0 : 1; }\n")
        exe = self.tmp / "check"
        subprocess.run([cc, "-std=c11", f"-I{DRIVER}", str(src),
                        str(DRIVER / "AppleAopT8142SpkProt.c"),
                        str(DRIVER.parent / "AppleMcaAudio/AppleSpeakerSafetyCore.c"),
                        "-o", str(exe)], check=True)
        out = subprocess.run([str(exe), str(self.tmp / "rec.bin")],
                             capture_output=True, text=True)
        self.assertEqual(out.returncode, 0, out.stdout)
        self.assertEqual(out.stdout.split(), ["0", "98000", "108000", "113000", "2"])

    def test_cli_writes_bin_reg_json(self):
        files = bundle_files(param_state())
        tar = self.tmp / "firmware.tar"
        write_tar(tar, files, manifest_for(files))
        out = self.tmp / "out"
        self.assertEqual(tool.main([str(tar), "--out", str(out)]), 0)
        rec = (out / "j813-speaker-model.bin").read_bytes()
        reg = (out / "j813-speaker-model.reg").read_bytes().decode("utf-16")
        self.assertIn(r"[HKEY_LOCAL_MACHINE\SYSTEM\CurrentControlSet\Services\AppleAopAudio\Parameters]", reg)
        hexes = reg.split('"SpeakerProtectionModel"=hex:')[1].replace("\\\r\n", "").split()
        self.assertEqual(bytes(int(h, 16) for h in "".join(hexes).split(",")), rec)
        self.assertEqual(json.loads((out / "j813-speaker-model.json").read_text())["board"], "j813")
        self.assertEqual(tool.main([str(self.tmp / "missing.tar"), "--out", str(out)]), 1)


if __name__ == "__main__":
    unittest.main()
