"""Unit tests for qemutests.harness.disk_inspect."""
from __future__ import annotations

import struct
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from qemutests.harness.disk_inspect import (
    EXT2_SUPER_MAGIC,
    GPT_SIGNATURE,
    SECTOR_SIZE,
    find_ext2_partition,
    read_ext2_superblock,
    read_gpt_partitions,
)

TEST_MANIFEST = {
    "id": "test_disk_inspect",
    "layer": "harness",
    "subsystem": "test-framework",
    "timing": "strict",
    "tier": "pr",
    "scenarios": [],
}


def _make_synthetic_gpt_ext2(path: Path) -> None:
    img = bytearray(SECTOR_SIZE * 20)
    # GPT header at LBA 1
    hdr = struct.pack(
        "<8sIIIIQQQQ16sQIII",
        GPT_SIGNATURE,
        0x00010000,
        92,
        0,
        0,
        1,
        19,
        2,
        18,
        b"\x11" * 16,
        2,
        4,
        128,
        0,
    )
    img[SECTOR_SIZE : SECTOR_SIZE + len(hdr)] = hdr
    # Partition 0 starting at LBA 4, ending at LBA 15, named "ROOT"
    name_u16 = "ROOT".encode("utf-16le").ljust(72, b"\x00")
    ent = (b"\x22" * 16) + (b"\x33" * 16) + struct.pack("<QQQ", 4, 15, 0) + name_u16
    img[2 * SECTOR_SIZE : 2 * SECTOR_SIZE + 128] = ent
    # ext2 superblock at partition offset + 1024
    sb_off = 4 * SECTOR_SIZE + 1024
    sb = bytearray(256)
    struct.pack_into("<IIIII", sb, 0, 128, 64, 0, 50, 120)
    struct.pack_into("<I", sb, 24, 0)       # 1024-byte blocks
    struct.pack_into("<I", sb, 40, 128)     # inodes_per_group
    struct.pack_into("<H", sb, 56, EXT2_SUPER_MAGIC)
    struct.pack_into("<I", sb, 76, 1)       # rev 1
    struct.pack_into("<H", sb, 88, 256)     # inode size
    sb[120:128] = b"OS01ROOT"
    img[sb_off : sb_off + 256] = sb
    path.write_bytes(img)


class TestDiskInspect(unittest.TestCase):
    def test_read_gpt_and_ext2(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            img = Path(td) / "disk.img"
            _make_synthetic_gpt_ext2(img)
            parts = read_gpt_partitions(img)
            self.assertEqual(len(parts), 1)
            self.assertEqual(parts[0].name, "ROOT")
            self.assertEqual(parts[0].first_lba, 4)

            sb = read_ext2_superblock(img, parts[0].offset_bytes)
            self.assertEqual(sb.magic, EXT2_SUPER_MAGIC)
            self.assertEqual(sb.block_size, 1024)
            self.assertEqual(sb.inode_size, 256)
            self.assertEqual(sb.volume_name, "OS01ROOT")

            found = find_ext2_partition(img)
            self.assertIsNotNone(found)
            assert found is not None
            self.assertEqual(found[0].name, "ROOT")

    def test_rejects_missing_gpt(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            img = Path(td) / "empty.img"
            img.write_bytes(b"\x00" * 4096)
            with self.assertRaises(ValueError):
                read_gpt_partitions(img)


if __name__ == "__main__":
    unittest.main()
