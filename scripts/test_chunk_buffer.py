"""The discovery chunks must fit the bridge's decompression buffer.

ha_discovery_manager decompresses one chunk at a time into a buffer of
HA_DISCOVERY_DECOMP_BUF_SIZE bytes (malloc'd, non-wrapping). A chunk larger than
that fails to decompress and its entities silently go missing, so these tests fail
the build when the generator's chunk target, the generated tables, or the buffer
size drift apart.
"""

import re
import sys
import unittest
import zlib
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(REPO / "scripts" / "ha_discovery" / "generators"))

import compress_ha_discovery as compress  # noqa: E402

MANAGER_H = REPO / "components" / "geappliances_bridge" / "ha_discovery_manager.h"
DATA_CPP = REPO / "components" / "geappliances_bridge" / "ha_discovery_data.cpp"
JSONL_DIR = REPO / "ha_discovery"


def decomp_buf_size():
    text = MANAGER_H.read_text()
    m = re.search(r"#define\s+HA_DISCOVERY_DECOMP_BUF_SIZE\s+(\d+)", text)
    if not m:
        raise AssertionError(f"HA_DISCOVERY_DECOMP_BUF_SIZE not found in {MANAGER_H}")
    return int(m.group(1))


class TestChunkBufferFit(unittest.TestCase):

    def test_chunk_target_fits_decomp_buffer(self):
        """The generator never makes a chunk bigger than the buffer."""
        self.assertLessEqual(
            compress.CHUNK_TARGET_DECOMPRESSED, decomp_buf_size(),
            "CHUNK_TARGET_DECOMPRESSED is larger than HA_DISCOVERY_DECOMP_BUF_SIZE")

    def test_every_generated_chunk_fits_and_round_trips(self):
        """Each chunk decompresses to <= the buffer size, and the chunks rebuild the input."""
        buf = decomp_buf_size()
        files = sorted(JSONL_DIR.glob("*.jsonl"))
        self.assertTrue(files, f"no JSONL files in {JSONL_DIR}")
        for path in files:
            raw = path.read_bytes()
            chunks = compress.split_into_chunks(raw)
            rebuilt = b""
            for index, (compressed, size) in enumerate(chunks):
                data = zlib.decompress(compressed)
                self.assertEqual(len(data), size, f"{path.name} chunk {index}: size field")
                self.assertLessEqual(
                    len(data), buf,
                    f"{path.name} chunk {index} decompresses to {len(data)} bytes, "
                    f"buffer is {buf}")
                rebuilt += data
            self.assertEqual([l for l in rebuilt.split(b"\n") if l],
                             [l for l in raw.split(b"\n") if l],
                             f"{path.name}: chunks don't rebuild the input")

    def test_committed_tables_fit_decomp_buffer(self):
        """max_decompressed_chunk in the generated category tables fits the buffer."""
        buf = decomp_buf_size()
        text = DATA_CPP.read_text()
        pattern = re.compile(
            r'\{\s*"(\w+)",\s*ha_discovery_data_\w+,\s*ha_discovery_chunk_\w+,\s*'
            r'(\d+),\s*(\d+)\s*\}')
        found = pattern.findall(text)
        self.assertTrue(found, f"no category descriptors found in {DATA_CPP}")
        for name, num_chunks, max_chunk in found:
            self.assertLessEqual(
                int(max_chunk), buf,
                f"category {name}: largest chunk {max_chunk} bytes, buffer is {buf}")


if __name__ == "__main__":
    unittest.main()
