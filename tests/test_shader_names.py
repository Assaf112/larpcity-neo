"""Offline tests for the shader name archive scanner and CLI."""
import io
import struct
import tempfile
import unittest
import zlib
from contextlib import redirect_stdout
from importlib.util import find_spec
from pathlib import Path
from unittest.mock import patch

from tools import shader_names


def record(name, dxbc, tag, *, size_delta=0, trailer=bytes(12)):
    stream = zlib.compressobj(wbits=-15)
    body = stream.compress(dxbc) + stream.flush() + trailer
    header = struct.pack("<B4I", tag, len(body), 123, len(body), len(dxbc) + size_delta)
    return bytes([len(name) + 1]) + name + b"\0" + header + body


class ShaderNamesTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.folder = Path(temp.name)
        self.table = self.folder / "names.tsv"
        self.key = "f6e7139e15a906d8"
        self.name = "module:CS_Test_a80Bdf75_Wrapped"

    def run_cli(self, *args):
        output = io.StringIO()
        with patch("sys.argv", ["shader_names.py", *map(str, args)]), redirect_stdout(output):
            shader_names.main()
        return output.getvalue()

    def make_archive(self):
        archive = self.folder / "game" / "shaders.rpf"
        archive.parent.mkdir()
        valid = [(self.name, b"DXBCcompute"), ("PS_Test", b"DXBCpixel"), ("VS_Test", b"DXBCvertex")]
        archive.write_bytes(b"\0junk\xff".join([
            b"junk before records",
            record(b"WrongSize", valid[0][1], 0x42, size_delta=-1),
            record(valid[0][0].encode(), valid[0][1], 0x41),
            record(b"Alias", valid[0][1], 0x32),
            record(b"Bad\tName", b"DXBCbad name", 0x40),
            record(b"WrongMagic", b"NOPEdata", 0x3C),
            record(b"WrongTrailer", b"DXBCbad trailer", 0x3C, trailer=bytes(13)),
            record(valid[1][0].encode(), valid[1][1], 0x3C),
            record(valid[2][0].encode(), valid[2][1], 0x0A),
            record(b"Truncated", b"DXBCtruncated", 0x32)[:-1],
        ]))
        return archive, valid

    def test_records_validate_name_stream_and_sizes(self):
        archive, valid = self.make_archive()
        self.assertEqual(list(shader_names.records(archive)), [valid[0], ("Alias", valid[0][1]), *valid[1:]])

    @unittest.skipUnless(find_spec("blake3"), "install blake3 for the build test")
    def test_build_writes_sorted_keys_with_first_valid_name(self):
        from blake3 import blake3

        archive, valid = self.make_archive()
        rows = sorted(f"{blake3(dxbc).digest()[:8].hex()}\t{name}\n" for name, dxbc in valid)
        for source in (self.folder, archive.parent, archive):
            with self.subTest(source=source):
                summary = self.run_cli("build", source, "-o", self.table)
                self.assertRegex(summary, r"\A4 records, 3 unique keys, \d+\.\d+ seconds\n\Z")
                self.assertEqual(self.table.read_text(encoding="utf-8"), "".join(rows))

    def test_annotate_files_and_stdin(self):
        self.table.write_text(f"{self.key}\t{self.name}\n", encoding="utf-8")
        unknown = "0000000000000000"
        text = f"pipeline: waited ms=2086 ps={self.key} cs=[{self.key.upper()}] vs={unknown}\n"
        embedded = f"longer={self.key}0 identifier=prefix_{self.key} suffix={self.key}end"
        expected = (f"pipeline: waited ms=2086 ps={self.key} (module:CS_Test) "
                    f"cs=[{self.key.upper()} (module:CS_Test)] vs={unknown}\n" + embedded)
        log = self.folder / "play.log"
        log.write_text(text, encoding="utf-16")
        capture = self.folder / "capture.txt"
        capture.write_text(embedded, encoding="utf-8")
        self.assertEqual(self.run_cli("annotate", "--names", self.table, log, capture), expected)
        with patch("sys.stdin", io.StringIO(text + embedded)):
            self.assertEqual(self.run_cli("annotate", "--names", self.table), expected)

    def test_lookup_by_key_or_substring(self):
        pixel = "0000000000000010\tPS_Test\n"
        compute = f"{self.key}\t{self.name}\n"
        self.table.write_text(pixel + compute, encoding="utf-8")
        args = ("lookup", "--names", self.table)
        self.assertEqual(self.run_cli(*args, self.key.upper()), compute)
        self.assertEqual(self.run_cli(*args, "MoDuLe:cs"), compute)
        self.assertEqual(self.run_cli(*args, "test", self.key, "unknown"), pixel + compute)
        self.assertEqual(self.run_cli(*args, "unknown"), "")


if __name__ == "__main__":
    unittest.main()
