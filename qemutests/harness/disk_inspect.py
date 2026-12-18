"""qemutests/harness/disk_inspect.py — Offline rootless GPT + ext2 image inspector."""
from __future__ import annotations

import shutil
import struct
import subprocess
import tempfile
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


def find_e2fsprogs_tool(name: str) -> str:
    """Locate an e2fsprogs binary (debugfs, e2fsck, mke2fs) including /usr/sbin:/sbin."""
    for cand in (name, f"/sbin/{name}", f"/usr/sbin/{name}"):
        found = shutil.which(cand)
        if found:
            return found
        if Path(cand).is_file():
            return cand
    raise FileNotFoundError(f"{name} not found (install e2fsprogs)")


def _find_debugfs() -> str:
    return find_e2fsprogs_tool("debugfs")


def extract_ext2_partition(
    image_path: str | Path, dest_slice: str | Path
) -> tuple[Path, int, int]:
    """Extract the first ext2 GPT partition from image_path into dest_slice."""
    img = Path(image_path)
    out = Path(dest_slice)
    found = find_ext2_partition(img)
    if found is None:
        raise ValueError(f"{img}: no ext2 partition found")
    part, _info = found
    offset = part.offset_bytes
    length = part.size_bytes
    out.parent.mkdir(parents=True, exist_ok=True)
    with img.open("rb") as src, out.open("wb") as dst:
        src.seek(offset)
        remaining = length
        buf_sz = 1024 * 1024
        while remaining > 0:
            chunk = src.read(min(buf_sz, remaining))
            if not chunk:
                raise ValueError(f"{img}: unexpected EOF while extracting ext2 slice")
            dst.write(chunk)
            remaining -= len(chunk)
    return out, offset, length


def splice_ext2_partition(
    image_path: str | Path, slice_path: str | Path, offset: int
) -> None:
    """Write a modified ext2 slice back into image_path at byte offset."""
    img = Path(image_path)
    slc = Path(slice_path)
    with slc.open("rb") as src, img.open("r+b") as dst:
        dst.seek(offset)
        buf_sz = 1024 * 1024
        while True:
            chunk = src.read(buf_sz)
            if not chunk:
                break
            dst.write(chunk)


def prepare_scratch_image(
    base_image: str | Path,
    run_dir: str | Path,
    plan_text: str | None = None,
) -> Path:
    """Clone base_image into run_dir/scratch.img and optionally inject /etc/test.plan."""
    base = Path(base_image)
    out_dir = Path(run_dir)
    out_dir.mkdir(parents=True, exist_ok=True)
    scratch = out_dir / "scratch.img"
    res = subprocess.run(
        ["cp", "--reflink=auto", str(base), str(scratch)],
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
    )
    if res.returncode != 0:
        shutil.copy2(base, scratch)

    if plan_text is not None:
        slice_path = out_dir / "rootfs.ext2.slice"
        plan_host = out_dir / "test.plan"
        plan_host.write_text(plan_text, encoding="utf-8")
        _, offset, _ = extract_ext2_partition(scratch, slice_path)
        debugfs = _find_debugfs()
        # Remove any existing /etc/test.plan first (ignore error if absent), then write new one
        subprocess.run(
            [debugfs, "-w", "-R", "rm /etc/test.plan", str(slice_path)],
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
        )
        wres = subprocess.run(
            [debugfs, "-w", "-R", f"write {plan_host} /etc/test.plan", str(slice_path)],
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
        )
        if wres.returncode != 0:
            raise RuntimeError(f"debugfs write /etc/test.plan failed: {wres.stderr.strip()}")
        splice_ext2_partition(scratch, slice_path, offset)
        slice_path.unlink(missing_ok=True)

    return scratch


def check_ext2_fsck(image_path: str | Path) -> tuple[bool, str]:
    """Extract the ext2 partition from a GPT image and run `e2fsck -fn` (read-only).

    Returns (ok, combined_output). Zero root required.
    """
    e2fsck = find_e2fsprogs_tool("e2fsck")
    with tempfile.TemporaryDirectory(prefix="os01-fsck-") as td:
        slice_path = Path(td) / "rootfs.ext2"
        extract_ext2_partition(image_path, slice_path)
        res = subprocess.run(
            [e2fsck, "-fn", str(slice_path)],
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            text=True,
        )
        return (res.returncode == 0, res.stdout)


def extract_file(
    image_path: str | Path, guest_path: str, dest_path: str | Path
) -> Path:
    """Extract a file from the ext2 partition of a GPT disk image using debugfs."""
    debugfs = find_e2fsprogs_tool("debugfs")
    dst = Path(dest_path)
    dst.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="os01-extract-") as td:
        slice_path = Path(td) / "rootfs.ext2"
        extract_ext2_partition(image_path, slice_path)
        res = subprocess.run(
            [debugfs, "-R", f"dump {guest_path} {dst}", str(slice_path)],
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
        )
        if res.returncode != 0 or not dst.is_file():
            raise FileNotFoundError(
                f"debugfs dump {guest_path} failed: {(res.stderr or res.stdout).strip()}"
            )
    return dst
