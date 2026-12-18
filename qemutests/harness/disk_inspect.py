"""qemutests/harness/disk_inspect.py — Offline rootless GPT + ext2 image inspector."""
from __future__ import annotations

import struct
from dataclasses import dataclass
from pathlib import Path

SECTOR_SIZE = 512
GPT_SIGNATURE = b"EFI PART"
EXT2_SUPER_MAGIC = 0xEF53
EXT2_ROOT_INO = 2


@dataclass
class GptPartition:
    index: int
    type_guid: bytes
    unique_guid: bytes
    first_lba: int
    last_lba: int
    attributes: int
    name: str

    @property
    def offset_bytes(self) -> int:
        return self.first_lba * SECTOR_SIZE

    @property
    def size_bytes(self) -> int:
        return (self.last_lba - self.first_lba + 1) * SECTOR_SIZE


@dataclass
class Ext2Info:
    magic: int
    block_size: int
    inode_size: int
    inodes_count: int
    blocks_count: int
    free_blocks_count: int
    free_inodes_count: int
    inodes_per_group: int
    volume_name: str


def read_gpt_partitions(image_path: str | Path) -> list[GptPartition]:
    path = Path(image_path)
    with path.open("rb") as f:
        f.seek(SECTOR_SIZE)
        hdr = f.read(92)
        if len(hdr) < 92 or hdr[:8] != GPT_SIGNATURE:
            raise ValueError(f"{path}: missing GPT header at LBA 1")
        (
            _sig,
            _rev,
            _hsize,
            _hcrc,
            _rsv,
            _cur_lba,
            _bak_lba,
            _first_usable,
            _last_usable,
            _disk_guid,
            part_entry_lba,
            num_entries,
            entry_size,
            _entry_crc,
        ) = struct.unpack("<8sIIIIQQQQ16sQIII", hdr)
        f.seek(part_entry_lba * SECTOR_SIZE)
        raw = f.read(num_entries * entry_size)

    parts: list[GptPartition] = []
    for idx in range(num_entries):
        off = idx * entry_size
        entry = raw[off : off + entry_size]
        if len(entry) < 128:
            break
        type_guid = entry[0:16]
        if type_guid == b"\x00" * 16:
            continue
        unique_guid = entry[16:32]
        first_lba, last_lba, attrs = struct.unpack("<QQQ", entry[32:56])
        name = entry[56:128].decode("utf-16le", errors="ignore").rstrip("\x00")
        parts.append(
            GptPartition(
                index=idx,
                type_guid=type_guid,
                unique_guid=unique_guid,
                first_lba=first_lba,
                last_lba=last_lba,
                attributes=attrs,
                name=name,
            )
        )
    return parts


def read_ext2_superblock(image_path: str | Path, part_offset: int = 0) -> Ext2Info:
    path = Path(image_path)
    with path.open("rb") as f:
        f.seek(part_offset + 1024)
        sb = f.read(256)
    if len(sb) < 256:
        raise ValueError(f"{path}: truncated ext2 superblock at offset {part_offset}")
    inodes_count, blocks_count, _r_blocks, free_blocks, free_inodes = struct.unpack("<IIIII", sb[0:20])
    log_block_size = struct.unpack("<I", sb[24:28])[0]
    inodes_per_group = struct.unpack("<I", sb[40:44])[0]
    magic = struct.unpack("<H", sb[56:58])[0]
    if magic != EXT2_SUPER_MAGIC:
        raise ValueError(f"{path}: invalid ext2 magic 0x{magic:04x} at offset {part_offset}")
    rev_level = struct.unpack("<I", sb[76:80])[0]
    inode_size = struct.unpack("<H", sb[88:90])[0] if rev_level >= 1 else 128
    vol_name = sb[120:136].split(b"\x00", 1)[0].decode("utf-8", errors="replace")
    return Ext2Info(
        magic=magic,
        block_size=1024 << log_block_size,
        inode_size=inode_size,
        inodes_count=inodes_count,
        blocks_count=blocks_count,
        free_blocks_count=free_blocks,
        free_inodes_count=free_inodes,
        inodes_per_group=inodes_per_group,
        volume_name=vol_name,
    )


def find_ext2_partition(image_path: str | Path) -> tuple[GptPartition, Ext2Info] | None:
    for part in read_gpt_partitions(image_path):
        try:
            info = read_ext2_superblock(image_path, part.offset_bytes)
            return part, info
        except ValueError:
            continue
    return None
