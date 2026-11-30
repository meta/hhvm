# (c) Meta Platforms, Inc. and affiliates. Confidential and proprietary.

import os
import subprocess
import tempfile
import unittest
from pathlib import Path


# Five nodes in unsorted hash order. Nodes 0 and 2 share neighbors {1, 3, 4},
# nodes 1 and 4 share an empty list, and node 3 has one neighbor, 2.
COMPRESSED = bytes.fromhex(
    """
    4848445a 01000000 0500000000000000 1200000000000000
    0500000011111111 0200000011111111 0900000022222222
    0700000011111111 0100000000000010
    28b52ffd0458290000010105010712664d56
    28b52ffd045839000007050301010309f336bf2f
    """
)

# Complete output of the decoder at 5e8e6c736c94. This checks that the
# optimization preserves bytes, not that the .hhdg layout is frozen forever.
# If the bytes change intentionally, it's OK to update or delete this test.
EXPECTED = bytes.fromhex(
    """
    48484447 01000000 0500000000000000 0000000000000000
    0500000011111111 0200000011111111 0900000022222222
    0700000011111111 0100000000000010
    04000000 01000000 00000000 03000000 02000000
    00000000 0c000000 00000000 0e000000 0c000000
    050701000000010300000002 0101 03030200000001
    """
)


class DepgraphDecompressTest(unittest.TestCase):
    def test_depgraph_byte_identical(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            source = Path(tmp) / "small.zhhdg"
            output = Path(tmp) / "small.hhdg"
            source.write_bytes(COMPRESSED)
            subprocess.run(
                [os.environ["DEPGRAPH_DECOMPRESS"], source, "-o", output], check=True
            )
            self.assertEqual(output.read_bytes(), EXPECTED)
