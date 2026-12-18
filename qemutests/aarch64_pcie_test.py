#!/usr/bin/env python3
"""OS01 AArch64 PCIe ECAM & RPi5 graceful-fallback acceptance suite.

Checks
------
ecam-virt : Boots QEMU ``virt`` with ``-device virtio-rng-pci,rng=rng0``,
            verifies ``subsys: init  device-boot ... ok``, ``ls /dev/pci``,
            ``lspci``, ``lspci -n``, ``lspci -v`` (resources + ``IRQ: none``),
            and ``lspci -x`` (256-byte config space dump).
usb-devfs: Boots QEMU ``virt`` with ``qemu-xhci`` plus a USB keyboard and a
            USB mouse, verifies the kernel publishes the ``/dev/usb``
            attribute tree and that the user-space ``/bin/lsusb`` tool lists
            the enumerated devices (``lsusb``, ``lsusb -v``, ``lsusb -s 1:1``).
no-ecam   : Replaces ``pci-host-ecam-generic`` with ``brcm,bcm2712-pcie`` in
            the diagnostic DTB, verifies graceful fallback without
            ``FATAL``/``PANIC``, reaches the shell, and verifies ``lspci``
            exits cleanly with status 1.
root-port : Boots QEMU ``virt`` with a ``pcie-root-port`` bridge and a
            downstream ``virtio-rng-pci`` device on bus 1, verifies INTx
            swizzle routing (valid non-``none`` IRQ) and parent-child
            hierarchy in ``/proc/devices``.
virtio-net-pci : Boots QEMU ``virt`` with a ``pcie-root-port`` bridge and a
            Modern ``virtio-net-pci`` (``disable-legacy=on``) downstream
            device, verifies binding and ``lspci -v`` visibility.

``--self-test`` validates command construction, DTS transformation, and output
checkers against synthetic transcripts without invoking QEMU.
"""

from __future__ import annotations

import argparse
import json
import os
import re
import subprocess
import sys
import time
from pathlib import Path

_ROOT = Path(__file__).resolve().parents[1]
if str(_ROOT) not in sys.path:
    sys.path.insert(0, str(_ROOT))
if str(Path(__file__).resolve().parent) not in sys.path:
    sys.path.insert(0, str(Path(__file__).resolve().parent))

try:
    from qemutests.harness.machine import MachineProfile, MachineSession
except ImportError:  # pragma: no cover
    MachineProfile = None  # type: ignore[assignment]
    MachineSession = None  # type: ignore[assignment]

try:
    from qemutests.harness.result import RunArchive
except ImportError:  # pragma: no cover
    RunArchive = None  # type: ignore[assignment]

SUITE = "aarch64-pcie"

# Device lines printed by /bin/lsusb for the QEMU HID devices the usb-devfs
# check attaches (the keyboard and the mouse share QEMU's 0627:0001 id).
_USB_DEVICE_LINE_RE = re.compile(
    r"(?m)^Bus 001 Device (?P<devnum>\d{3}): ID (?P<vid>[0-9a-f]{4}):(?P<pid>[0-9a-f]{4}) (?P<name>.+)$"
)


def _extra_args_for_check(*, attach_pci_rng: bool = False, ahci_disk: str | None = None,
                          usb_devices: bool = False, bochs_display: bool = False,
                          root_port: bool = False, virtio_net_pci: bool = False,
                          rng_id: str = "rng0") -> list[str]:
    extra: list[str] = []
    if root_port:
        extra += [
            "-device", "pcie-root-port,id=rp0,slot=1,chassis=1",
            "-object", f"rng-random,filename=/dev/urandom,id={rng_id}",
            "-device", f"virtio-rng-pci,bus=rp0,rng={rng_id}",
        ]
    elif attach_pci_rng:
        extra += [
            "-object", f"rng-random,filename=/dev/urandom,id={rng_id}",
            "-device", f"virtio-rng-pci,rng={rng_id}",
        ]
    if virtio_net_pci:
        extra += [
            "-device", "pcie-root-port,id=rp0,slot=1,chassis=1",
            "-netdev", "user,id=net0",
            "-device", "virtio-net-pci,bus=rp0,netdev=net0,disable-legacy=on",
        ]
    if ahci_disk:
        extra += [
            "-device", "ich9-ahci,id=ahci",
            "-drive", f"if=none,file={ahci_disk},format=raw,id=ahci_disk",
            "-device", "ide-hd,drive=ahci_disk,bus=ahci.0",
        ]
    if usb_devices:
        extra += [
            "-device", "qemu-xhci,id=xhci",
            "-device", "usb-kbd,bus=xhci.0",
            "-device", "usb-mouse,bus=xhci.0",
        ]
    if bochs_display:
        extra += ["-device", "bochs-display"]
    return extra


def qemu_command(args: argparse.Namespace, diagnostic_dtb: str | None,
                 attach_pci_rng: bool, ahci_disk: str | None = None,
                 usb_devices: bool = False, bochs_display: bool = False,
                 root_port: bool = False, virtio_net_pci: bool = False) -> list[str]:
    """Build the QEMU argv for one AArch64 PCIe acceptance boot."""
    command = [
        args.qemu,
        "-M", "virt,gic-version=2,acpi=off",
        "-cpu", "cortex-a53",
        "-smp", str(getattr(args, "cpus", 1)),
        "-m", str(getattr(args, "ram_mib", 512)),
        "-drive", f"if=pflash,format=raw,readonly=on,file={args.firmware}",
        "-drive", f"if=none,file={args.image},format=raw,readonly=on,id=disk",
        "-device", "virtio-blk-device,drive=disk",
        "-serial", "stdio",
        "-display", "none",
        "-no-reboot",
        "-no-shutdown",
    ]
    if not root_port and not attach_pci_rng:
        command += ["-device", "virtio-rng-device"]
    command += _extra_args_for_check(
        attach_pci_rng=attach_pci_rng,
        ahci_disk=ahci_disk,
        usb_devices=usb_devices,
        bochs_display=bochs_display,
        root_port=root_port,
        virtio_net_pci=virtio_net_pci,
    )
    if diagnostic_dtb:
        command += ["-dtb", diagnostic_dtb]
    return command


def replace_ecam_with_bcm2712(dts_text: str) -> str:
    """Replace ``pci-host-ecam-generic`` compatible string with RPi5 BCM2712."""
    pattern = re.compile(r'(compatible\s*=\s*")pci-host-ecam-generic(")')
    if not pattern.search(dts_text):
        raise ValueError("DTS does not contain compatible = \"pci-host-ecam-generic\"")
    transformed = pattern.sub(r'\1brcm,bcm2712-pcie\2', dts_text)
    if "pci-host-ecam-generic" in transformed:
        raise ValueError("pci-host-ecam-generic still present after DTS transform")
    return transformed


def build_no_ecam_dtb(base_dtb: str, out_dir: Path) -> str:
    """Decompile ``base_dtb``, inject ``brcm,bcm2712-pcie``, and recompile."""
    dts_path = out_dir / "no-ecam.dts"
    dtb_path = out_dir / "no-ecam.dtb"
    decompile = subprocess.run(
        ["dtc", "-I", "dtb", "-O", "dts", base_dtb],
        check=True,
        capture_output=True,
        text=True,
    )
    dts_text = replace_ecam_with_bcm2712(decompile.stdout)
    dts_path.write_text(dts_text, encoding="utf-8")
    subprocess.run(
        ["dtc", "-I", "dts", "-O", "dtb", "-o", str(dtb_path), str(dts_path)],
        check=True,
        capture_output=True,
    )
    return str(dtb_path)


def _has_fatal_or_panic(text: str) -> list[str]:
    failures = []
    for kw in ("FATAL", "PANIC", "vmm_gate_violation"):
        if kw in text:
            failures.append(f"unexpected {kw!r} in serial log")
    return failures


def _expect_rc(steps: dict[str, tuple[int, str]], step_id: str,
               expected: int = 0) -> tuple[str, list[str]]:
    if step_id not in steps:
        return "", [f"missing testd step {step_id!r}"]
    rc, out = steps[step_id]
    if rc != expected:
        return out, [f"step {step_id!r} exited with rc={rc}, expected {expected}"]
    return out, []


def check_ecam_virt(steps: dict[str, tuple[int, str]], serial_text: str = "") -> list[str]:
    """Validate positive QEMU virt ECAM enumeration + /dev/pci + lspci output."""
    serial_text = serial_text.replace("\r", "")
    failures = _has_fatal_or_panic(serial_text)
    if not re.search(r"subsys:\s+init\s+device-boot[^\n]*ok", serial_text):
        failures.append("missing 'subsys: init  device-boot ... ok' boot marker")
    if "pcie: GICv2m @" not in serial_text:
        failures.append("missing 'pcie: GICv2m @' boot marker")

    ls_out, errs = _expect_rc(steps, "ls_pci")
    failures.extend(errs)
    if "0000:00:00.0" not in ls_out:
        failures.append("missing '0000:00:00.0' in /dev/pci listing")
    if "0000:00:01.0" not in ls_out:
        failures.append("missing '0000:00:01.0' in /dev/pci listing")

    lspci_out, errs = _expect_rc(steps, "lspci")
    failures.extend(errs)
    if "00:00.0 Host bridge:" not in lspci_out:
        failures.append("missing '00:00.0 Host bridge:' in lspci output")

    lspci_n, errs = _expect_rc(steps, "lspci_n")
    failures.extend(errs)
    if "1b36:0008" not in lspci_n:
        failures.append("missing '1b36:0008' in lspci -n output")
    if "1af4:1005" not in lspci_n and "1af4:1044" not in lspci_n:
        failures.append("missing Virtio RNG '1af4:1005'/'1af4:1044' in lspci -n output")

    lspci_v, errs = _expect_rc(steps, "lspci_v")
    failures.extend(errs)
    if "IRQ: none" not in lspci_v:
        failures.append("missing 'IRQ: none' in lspci -v output")
    if "IRQ: 36" not in lspci_v:
        failures.append("missing 'IRQ: 36' in lspci -v output")
    if "Region " not in lspci_v or "Memory at 0x" not in lspci_v:
        failures.append("missing BAR 'Region ... Memory at 0x...' in lspci -v output")

    lspci_x, errs = _expect_rc(steps, "lspci_x")
    failures.extend(errs)
    if "36 1b 08 00" not in lspci_x:
        failures.append("missing host bridge config space bytes '36 1b 08 00' in lspci -x")
    if "f4 1a" not in lspci_x:
        failures.append("missing virtio-rng vendor bytes 'f4 1a' in lspci -x")
    return failures


def check_proc_devices_inspect(text: str, *, expect_ecam: bool) -> list[str]:
    """Validate /proc/devices Inspect invariants (root_diag, virtio_blk0, BAR extents, ECAM/no-ECAM)."""
    text = text.replace("\r", "")
    failures: list[str] = []
    if not re.search(
        r"root_diag\s+stage=mounted\s+source=\S+\s+candidates=[1-9]\d*\s+disk=hda\s+part=hda2\s+err=0\b",
        text,
    ):
        failures.append("missing root_diag stage=mounted disk=hda part=hda2 err=0 in /proc/devices")
    res_matches = list(
        re.finditer(
            r"res\s+(?:mmio|mem|pio|dma)\s+0x([0-9a-fA-F]+)\.\.0x([0-9a-fA-F]+)\s+size=0x([0-9a-fA-F]+)\b",
            text,
        )
    )
    for rm in res_matches:
        start = int(rm.group(1), 16)
        end = int(rm.group(2), 16)
        size = int(rm.group(3), 16)
        if end < start or (end - start + 1) != size:
            failures.append(f"bad resource extent 0x{start:x}..0x{end:x} size=0x{size:x}")

    virtio_blk_found = False
    virtio_blk_mmio_ok = False
    in_virtio_blk = False
    for raw_line in text.splitlines():
        line = raw_line.strip()
        if line.startswith("dev "):
            in_virtio_blk = (
                "name=virtio_blk0" in line
                and "bus=virtio" in line
                and "class=block" in line
                and "driver=virtio-blk" in line
                and "state=bound" in line
            )
            if in_virtio_blk:
                virtio_blk_found = True
        elif in_virtio_blk and line.startswith("res "):
            if re.search(r"^res\s+mmio\s+0x[0-9a-fA-F]+\.\.0x[0-9a-fA-F]+\s+size=0x200\b", line):
                virtio_blk_mmio_ok = True

    if not virtio_blk_found:
        failures.append("missing bound virtio_blk0 (bus=virtio class=block driver=virtio-blk state=bound) in /proc/devices")
    elif not virtio_blk_mmio_ok:
        failures.append("missing MMIO size=0x200 resource under virtio_blk0 in /proc/devices")

    has_pci = "bus=pci " in text
    if expect_ecam and not has_pci:
        failures.append("expected bus=pci entries in ECAM /proc/devices")
    if not expect_ecam and has_pci:
        failures.append("unexpected bus=pci entry in no-ECAM /proc/devices")
    return failures


def check_usb_devfs(steps: dict[str, tuple[int, str]], serial_text: str = "") -> list[str]:
    """Validate the aarch64 /dev/usb publication and the user-space lsusb run."""
    serial_text = serial_text.replace("\r", "")
    failures = _has_fatal_or_panic(serial_text)
    if not re.search(r"subsys:\s+init\s+device-boot[^\n]*ok", serial_text):
        failures.append("missing 'subsys: init  device-boot ... ok' boot marker")
    if not re.search(r"\[usb_devfs\] registered [1-9]\d* USB device\(s\)", serial_text):
        failures.append("missing '[usb_devfs] registered N USB device(s)' kernel marker")

    usbdev_out, errs = _expect_rc(steps, "ls_usbdev")
    failures.extend(errs)
    if "cannot open /dev/usb" in usbdev_out:
        failures.append("lsusb reported 'cannot open /dev/usb'")

    plain, errs = _expect_rc(steps, "lsusb")
    failures.extend(errs)
    if "lsusb: cannot open /dev/usb" in plain:
        failures.append("lsusb reported 'cannot open /dev/usb'")
    devices = _USB_DEVICE_LINE_RE.findall(plain)
    if not devices:
        failures.append("no 'Bus 001 Device NNN: ID xxxx:yyyy' line in lsusb output")
    for _devnum, vid, pid, _name in devices:
        if vid != "0627" or pid != "0001":
            failures.append(f"unexpected USB id {vid}:{pid} in lsusb output")

    verbose, errs = _expect_rc(steps, "lsusb_v")
    failures.extend(errs)
    for needle in ("Device Descriptor:", "Configuration Descriptor:",
                   "Interface Descriptor:", "Endpoint Descriptor:"):
        if needle not in verbose:
            failures.append(f"missing {needle!r} in lsusb -v output")

    filtered, errs = _expect_rc(steps, "lsusb_s")
    failures.extend(errs)
    filtered_devices = _USB_DEVICE_LINE_RE.findall(filtered)
    if len(filtered_devices) != 1:
        failures.append(
            f"lsusb -s 1:1 listed {len(filtered_devices)} device(s), expected exactly 1")
    elif filtered_devices[0][0] != "001":
        failures.append(
            f"lsusb -s 1:1 listed device {filtered_devices[0][0]}, expected 001")
    if "Device 002" in filtered:
        failures.append("lsusb -s 1:1 leaked a second device")

    return failures


def check_no_ecam(steps: dict[str, tuple[int, str]], serial_text: str = "") -> list[str]:
    """Validate negative DTB graceful fallback (BUS_UNAVAILABLE -> lspci rc=1)."""
    serial_text = serial_text.replace("\r", "")
    failures = _has_fatal_or_panic(serial_text)
    if not re.search(r"subsys:\s+init\s+device-boot[^\n]*ok", serial_text):
        failures.append("missing 'subsys: init  device-boot ... ok' boot marker")
    _, errs = _expect_rc(steps, "lspci", expected=1)
    failures.extend(errs)
    return failures


def check_bochs_virt(steps: dict[str, tuple[int, str]], serial_text: str = "") -> list[str]:
    """Validate QEMU virt -device bochs-display BAR0 sizing, bind & /dev/fb."""
    serial_text = serial_text.replace("\r", "")
    failures = _has_fatal_or_panic(serial_text)
    if not re.search(r"subsys:\s+init\s+device-boot[^\n]*ok", serial_text):
        failures.append("missing 'subsys: init  device-boot ... ok' boot marker")
    if "[bochs-display] bound" not in serial_text:
        failures.append("missing '[bochs-display] bound' serial marker")
    _, errs = _expect_rc(steps, "ls_fb")
    failures.extend(errs)
    lspci_v, errs = _expect_rc(steps, "lspci_v")
    failures.extend(errs)
    if "1234:1111" not in lspci_v and "Bochs" not in lspci_v and "Display controller" not in lspci_v:
        failures.append("missing bochs-display in lspci -v output")
    if not re.search(r"Region 0:\s+Memory at 0x[0-9a-fA-F]+", lspci_v):
        failures.append("missing BAR0 Region 0 in lspci -v output")
    return failures


def check_ahci_virt(steps: dict[str, tuple[int, str]], serial_text: str = "") -> list[str]:
    """Validate QEMU virt ich9-ahci enumeration, driver binding, and /dev/hda read."""
    serial_text = serial_text.replace("\r", "")
    failures = _has_fatal_or_panic(serial_text)
    if not re.search(r"subsys:\s+init\s+device-boot[^\n]*ok", serial_text):
        failures.append("missing 'subsys: init  device-boot ... ok' boot marker")
    if "pcie: GICv2m @" not in serial_text:
        failures.append("missing 'pcie: GICv2m @' boot marker")
    _, errs = _expect_rc(steps, "ls_hda")
    failures.extend(errs)
    hda_head, errs = _expect_rc(steps, "head_hda")
    failures.extend(errs)
    if "OS01-AARCH64-AHCI-OK" not in hda_head:
        failures.append("missing 'OS01-AARCH64-AHCI-OK' read from /dev/hda")
    lspci_v, errs = _expect_rc(steps, "lspci_v")
    failures.extend(errs)
    if "82801IR/IO/IH SATA AHCI Controller" not in lspci_v:
        failures.append("missing ICH9 AHCI controller in lspci -v output")
    if "Kernel driver in use: ahci" not in lspci_v:
        failures.append("missing 'Kernel driver in use: ahci' in lspci -v output")
    return failures


def check_root_port(steps: dict[str, tuple[int, str]], serial_text: str = "") -> list[str]:
    """Validate QEMU virt pcie-root-port + downstream virtio-rng-pci swizzle & hierarchy."""
    serial_text = serial_text.replace("\r", "")
    failures = _has_fatal_or_panic(serial_text)
    if not re.search(r"subsys:\s+init\s+device-boot[^\n]*ok", serial_text):
        failures.append("missing 'subsys: init  device-boot ... ok' boot marker")
    lspci_v, errs = _expect_rc(steps, "lspci_v")
    failures.extend(errs)
    if "01:00.0" not in lspci_v:
        failures.append("missing downstream device '01:00.0' in lspci -v output")
    dev_idx = lspci_v.find("01:00.0")
    if dev_idx >= 0 and not re.search(r"IRQ:\s+[1-9]\d*\b", lspci_v[dev_idx:]):
        failures.append("missing routed numeric 'IRQ: <num>' for downstream 01:00.0")
    proc_dev, errs = _expect_rc(steps, "proc_devices")
    failures.extend(errs)
    if "pci:0000:01:00.0" not in proc_dev:
        failures.append("missing 'pci:0000:01:00.0' in /proc/devices output")
    return failures


def check_virtio_net_pci(steps: dict[str, tuple[int, str]], serial_text: str = "") -> list[str]:
    """Validate QEMU virt pcie-root-port + Modern virtio-net-pci bind."""
    serial_text = serial_text.replace("\r", "")
    failures = _has_fatal_or_panic(serial_text)
    if not re.search(r"subsys:\s+init\s+device-boot[^\n]*ok", serial_text):
        failures.append("missing 'subsys: init  device-boot ... ok' boot marker")
    lspci_v, errs = _expect_rc(steps, "lspci_v")
    failures.extend(errs)
    if "01:00.0" not in lspci_v:
        failures.append("missing downstream '01:00.0' in lspci -v output")
    if ("virtio-net-pci: bound" not in serial_text
            and "Kernel driver in use: virtio-net-pci" not in lspci_v):
        failures.append("missing virtio-net-pci bind marker or 'Kernel driver in use: virtio-net-pci'")
    return failures


_CHECK_COMMANDS: dict[str, tuple[tuple[str, str], ...]] = {
    "ecam-virt": (
        ("ls_pci", "ls /dev/pci"),
        ("lspci", "lspci"),
        ("lspci_n", "lspci -n"),
        ("lspci_v", "lspci -v"),
        ("lspci_x", "lspci -x"),
        ("proc_devices", "cat /proc/devices"),
    ),
    "ahci-virt": (
        ("ls_hda", "ls /dev/hda"),
        ("head_hda", "head -n 1 /dev/hda"),
        ("lspci_v", "lspci -v"),
    ),
    "usb-devfs": (
        ("ls_usbdev", "ls -d /dev/usb"),
        ("lsusb", "lsusb"),
        ("lsusb_v", "lsusb -v"),
        ("lsusb_s", "lsusb -s 1:1"),
    ),
    "bochs-virt": (
        ("ls_fb", "ls -l /dev/fb"),
        ("lspci_v", "lspci -v"),
    ),
    "root-port": (
        ("lspci_v", "lspci -v"),
        ("proc_devices", "cat /proc/devices"),
    ),
    "virtio-net-pci": (
        ("lspci_v", "lspci -v"),
    ),
    "no-ecam": (
        ("lspci", "lspci"),
        ("proc_devices", "cat /proc/devices"),
    ),
}


def _run_qemu_check(args: argparse.Namespace, *, check_name: str,
                    run_dir: Path) -> tuple[dict, list[str]]:
    result = {
        "serial_text": "",
        "steps": {},
        "testchan_errors": [],
        "timed_out": False,
        "error": None,
        "environment_error": False,
    }
    command: list[str] = []
    try:
        from aarch64_uefi_smp import generate_diagnostic_dtb

        run_dir.mkdir(parents=True, exist_ok=True)
        cpus = int(getattr(args, "cpus", 1))
        ram_mib = int(getattr(args, "ram_mib", 512))
        diagnostic_dtb = None
        if getattr(args, "diagnostic_dtb", None):
            diagnostic_dtb = generate_diagnostic_dtb(
                args.qemu, str(run_dir), cpus, ram_mib)
            if check_name == "no-ecam":
                diagnostic_dtb = build_no_ecam_dtb(diagnostic_dtb, run_dir)

        ahci_disk = None
        if check_name == "ahci-virt":
            ahci_path = run_dir / "ahci-test.img"
            with open(ahci_path, "wb") as f:
                f.write(b"OS01-AARCH64-AHCI-OK\n")
                f.truncate(2 * 1024 * 1024)
            ahci_disk = str(ahci_path)
        extra_args = _extra_args_for_check(
            attach_pci_rng=False,  # build_qemu_aarch64 already attaches rng0 + virtio-rng-pci
            ahci_disk=ahci_disk,
            usb_devices=(check_name == "usb-devfs"),
            bochs_display=(check_name == "bochs-virt"),
            root_port=(check_name == "root-port"),
            virtio_net_pci=(check_name == "virtio-net-pci"),
            rng_id="rng_rp",
        )
        use_pci_rng = check_name in ("ecam-virt", "root-port")
        profile = MachineProfile(
            arch="aarch64",
            firmware=args.firmware,
            image=args.image,
            cpus=cpus,
            memory=ram_mib,
            dtb=diagnostic_dtb,
            interactive=True,
            pvpanic=(check_name not in ("no-ecam", "bochs-virt")),
            pci_rng=use_pci_rng,
            qemu_bin=args.qemu,
            extra_qemu_args=extra_args,
        )
        with MachineSession(profile, run_dir=run_dir) as session:
            command = session.build_command()
            (run_dir / "command.json").write_text(
                json.dumps(command, indent=2) + "\n", encoding="utf-8")
            session.wait_ready(timeout=args.timeout)
            steps: dict[str, tuple[int, str]] = {}
            for step_id, cmd in _CHECK_COMMANDS[check_name]:
                steps[step_id] = session.exec_cmd(cmd, step_id=step_id, timeout=30.0)
            session.quit_testd(timeout=15.0)
            res = session.finish_testchan()
            result["steps"] = steps
            if res.errors:
                result["testchan_errors"].extend(res.errors)
            if res.failure_class is not None:
                result["testchan_errors"].append(f"guest failure_class={res.failure_class}")
            if session.serial_log.is_file():
                result["serial_text"] = session.serial_log.read_text(encoding="utf-8", errors="replace")
    except TimeoutError as error:
        result["timed_out"] = True
        result["error"] = str(error)
    except Exception as error:  # noqa: BLE001
        result["error"] = f"{type(error).__name__}: {error}"
        result["environment_error"] = True
    return result, command


def _write_suite_report(archive, *, argv, profile, cpu, memory_mib, firmware,
                        image, started_monotonic, status, runner_exit_code,
                        errors, extra=None) -> None:
    try:
        from qemutests.boot_suite import write_suite_report
        write_suite_report(
            archive,
            suite=SUITE,
            argv=argv,
            profile=profile,
            session=None,
            started_monotonic=started_monotonic,
            status=status,
            runner_exit_code=runner_exit_code,
            errors=errors,
            cpu=int(cpu),
            memory_mib=int(memory_mib or 0),
            firmware=firmware,
            image=image,
            stopped_by_runner=True,
            extra=extra,
            warn_only=True,
        )
    except Exception:
        pass


def self_test() -> None:
    """QEMU-free unit tests for command builder, DTS transform, and checkers."""
    args = argparse.Namespace(
        qemu="qemu-system-aarch64",
        firmware="QEMU_EFI.fd",
        image="disk.img",
        cpus=1,
        ram_mib=512,
    )
    cmd_pos = qemu_command(args, "/tmp/virt.dtb", True)
    assert "-device" in cmd_pos and "virtio-rng-pci,rng=rng0" in cmd_pos
    assert "-object" in cmd_pos and "rng-random,filename=/dev/urandom,id=rng0" in cmd_pos
    assert "-dtb" in cmd_pos and "/tmp/virt.dtb" in cmd_pos
    assert "virt,gic-version=2,acpi=off" in cmd_pos

    cmd_neg = qemu_command(args, "/tmp/no-ecam.dtb", False)
    assert "virtio-rng-pci,rng=rng0" not in cmd_neg
    assert "virtio-rng-device" in cmd_neg

    cmd_usb = qemu_command(args, "/tmp/virt.dtb", False, usb_devices=True)
    assert "qemu-xhci,id=xhci" in cmd_usb
    assert "usb-kbd,bus=xhci.0" in cmd_usb
    assert "usb-mouse,bus=xhci.0" in cmd_usb
    assert "qemu-xhci" not in cmd_neg

    sample_dts = (
        "/dts-v1/;\n"
        "/ {\n"
        "    pcie@10000000 {\n"
        "        compatible = \"pci-host-ecam-generic\";\n"
        "        device_type = \"pci\";\n"
        "    };\n"
        "};\n"
    )
    transformed = replace_ecam_with_bcm2712(sample_dts)
    assert "brcm,bcm2712-pcie" in transformed
    assert "pci-host-ecam-generic" not in transformed

    try:
        replace_ecam_with_bcm2712("/ { };\n")
        raise AssertionError("expected ValueError for missing ECAM compatible")
    except ValueError:
        pass

    good_pos_serial = "pcie: GICv2m @ 0x8020000 base_spi=80 num_spis=64\nsubsys: init  device-boot ... ok\n"
    good_pos_steps = {
        "ls_pci": (0, "0000:00:00.0\n0000:00:01.0\n"),
        "lspci": (0, "00:00.0 Host bridge: Red Hat, Inc. (QEMU Virtual Machine) QEMU PCIe Host bridge (rev 00)\n"),
        "lspci_n": (0, "00:00.0 0600: 1b36:0008 (rev 00)\n00:01.0 00ff: 1af4:1044 (rev 01)\n"),
        "lspci_v": (0, "\tIRQ: none\n\tIRQ: 36\n\tRegion 4: Memory at 0x8000000000\n"),
        "lspci_x": (0, "00: 36 1b 08 00 07 00 10 00\n00: f4 1a 44 10 07 00 10 00\n"),
    }
    assert check_ecam_virt(good_pos_steps, good_pos_serial) == []
    assert check_ecam_virt(good_pos_steps, good_pos_serial + "PANIC: boom") != []
    bad_v = dict(good_pos_steps)
    bad_v["lspci_v"] = (0, good_pos_steps["lspci_v"][1].replace("IRQ: none", "IRQ: 16"))
    assert check_ecam_virt(bad_v, good_pos_serial) != []
    bad_v2 = dict(good_pos_steps)
    bad_v2["lspci_v"] = (0, good_pos_steps["lspci_v"][1].replace("IRQ: 36", "IRQ: none"))
    assert check_ecam_virt(bad_v2, good_pos_serial) != []

    good_neg_serial = "subsys: init  device-boot ... ok\n[terminal] ERROR: cannot open /dev/fb\n"
    good_neg_steps = {"lspci": (1, "lspci: cannot open /dev/pci\n")}
    assert check_no_ecam(good_neg_steps, good_neg_serial) == []
    assert check_no_ecam({"lspci": (0, "")}, good_neg_serial) != []
    assert check_no_ecam(good_neg_steps, good_neg_serial + "FATAL: bad") != []

    good_usb_serial = (
        "subsys: init  device-boot ... ok\n"
        "[xhci] controller bdf=00:03.0 initialized and running (slots=64, ports=8, csz=0)\n"
        "[usb_devfs] registered 2 USB device(s)\n"
    )
    good_usb_steps = {
        "ls_usbdev": (0, "/dev/usb\n"),
        "lsusb": (0, "Bus 001 Device 001: ID 0627:0001 QEMU USB Tablet\nBus 001 Device 002: ID 0627:0001 QEMU USB Tablet\n"),
        "lsusb_v": (0, "Bus 001 Device 001: ID 0627:0001 QEMU USB Tablet\nDevice Descriptor:\n  Configuration Descriptor:\n    Interface Descriptor:\n      Endpoint Descriptor:\n"),
        "lsusb_s": (0, "Bus 001 Device 001: ID 0627:0001 QEMU USB Tablet\n"),
    }
    assert check_usb_devfs(good_usb_steps, good_usb_serial) == []
    assert check_usb_devfs(good_usb_steps, good_usb_serial + "PANIC: boom") != []
    bad_usb = dict(good_usb_steps, lsusb=(1, ""))
    assert check_usb_devfs(bad_usb, good_usb_serial) != []
    bad_usb_v = dict(good_usb_steps, lsusb_v=(0, "Nope:"))
    assert check_usb_devfs(bad_usb_v, good_usb_serial) != []
    one_usb = dict(good_usb_steps, lsusb=(0, "Bus 001 Device 001: ID 0627:0001 QEMU USB Tablet\n"))
    assert check_usb_devfs(one_usb, good_usb_serial) == []
    two_s = dict(good_usb_steps, lsusb_s=(0, "Bus 001 Device 001: ID 0627:0001 QEMU USB Tablet\nBus 001 Device 002: ID 0627:0001 QEMU USB Tablet\n"))
    assert check_usb_devfs(two_s, good_usb_serial) != []

    cmd_rp = qemu_command(args, "/tmp/virt.dtb", False, root_port=True)
    assert "pcie-root-port,id=rp0,slot=1,chassis=1" in cmd_rp
    assert "virtio-rng-pci,bus=rp0,rng=rng0" in cmd_rp
    assert "virtio-rng-device" not in cmd_rp

    cmd_vnp = qemu_command(args, "/tmp/virt.dtb", False, virtio_net_pci=True)
    assert "pcie-root-port,id=rp0,slot=1,chassis=1" in cmd_vnp
    assert "virtio-net-pci,bus=rp0,netdev=net0,disable-legacy=on" in cmd_vnp

    good_rp_serial = "subsys: init  device-boot ... ok\n"
    good_rp_steps = {
        "lspci_v": (0, "00:01.0 PCI bridge: Red Hat, Inc. QEMU PCIe Root port\n01:00.0 Unclassified device: Red Hat, Inc. Virtio modern RNG device (rev 01)\n\tIRQ: 37\n"),
        "proc_devices": (0, "dev id=3 name=pci:0000:01:00.0 bus=pci class=misc driver=none state=unbound\n"),
    }
    assert check_root_port(good_rp_steps, good_rp_serial) == []
    assert check_root_port(dict(good_rp_steps, lspci_v=(0, good_rp_steps["lspci_v"][1].replace("IRQ: 37", "IRQ: none"))), good_rp_serial) != []
    assert check_root_port(dict(good_rp_steps, lspci_v=(0, good_rp_steps["lspci_v"][1].replace("01:00.0", "00:02.0"))), good_rp_serial) != []
    assert check_root_port(good_rp_steps, good_rp_serial + "PANIC: boom") != []

    good_vnp_serial = "subsys: init  device-boot ... ok\nvirtio-net-pci: bound 0000:01:00.0 mac=52:54:00:12:34:56\n"
    good_vnp_steps = {"lspci_v": (0, "01:00.0 Ethernet controller: Red Hat, Inc. Virtio 1.0 network device (rev 01)\n\tKernel driver in use: virtio-net-pci\n")}
    assert check_virtio_net_pci(good_vnp_steps, good_vnp_serial) == []
    assert check_virtio_net_pci({"lspci_v": (0, "01:00.0 Ethernet controller\n\tKernel driver in use: none\n")}, "subsys: init  device-boot ... ok\n") != []
    assert check_virtio_net_pci({"lspci_v": (0, "00:02.0 Ethernet controller\n\tKernel driver in use: virtio-net-pci\n")}, good_vnp_serial) != []
    assert check_virtio_net_pci(good_vnp_steps, good_vnp_serial + "FATAL: boom") != []


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="OS01 AArch64 PCIe acceptance suite")
    parser.add_argument("--check", choices=("all", "ecam-virt", "ahci-virt", "usb-devfs", "bochs-virt", "no-ecam", "root-port", "virtio-net-pci"), default="all")
    parser.add_argument("--self-test", action="store_true")
    parser.add_argument("--firmware", default=None)
    parser.add_argument("--image", default=None)
    parser.add_argument("--qemu", default="qemu-system-aarch64")
    parser.add_argument("--log-dir", default="build/aarch64-clang/logs/aarch64-pcie")
    parser.add_argument("--build-dir", default=None)
    parser.add_argument("--profile", default=os.environ.get("OS01_PROFILE", "aarch64-clang"))
    parser.add_argument("--timeout", type=float, default=120.0)
    parser.add_argument("--cpus", type=int, default=1)
    parser.add_argument("--ram-mib", type=int, default=512)
    parser.add_argument("--diagnostic-dtb", default="auto")
    args = parser.parse_args(argv)

    if args.self_test:
        self_test()
        print("aarch64_pcie_test: self-test passed")
        return 0

    if not (args.firmware and args.image):
        parser.error("--firmware and --image are required outside --self-test")

    if MachineSession is None or MachineProfile is None:
        print("ERROR: qemutests.harness.machine is unavailable", file=sys.stderr)
        return 2

    checks = ("ecam-virt", "ahci-virt", "usb-devfs", "bochs-virt", "no-ecam", "root-port", "virtio-net-pci") if args.check == "all" else (args.check,)
    checkers = {
        "ecam-virt": check_ecam_virt,
        "ahci-virt": check_ahci_virt,
        "usb-devfs": check_usb_devfs,
        "bochs-virt": check_bochs_virt,
        "no-ecam": check_no_ecam,
        "root-port": check_root_port,
        "virtio-net-pci": check_virtio_net_pci,
    }

    failures: list[str] = []
    environment_errors: list[str] = []

    for check_name in checks:
        started = time.monotonic()
        archive = None
        if RunArchive is not None and args.build_dir:
            archive = RunArchive.create(Path(args.build_dir), f"{SUITE}-{check_name}")
            run_dir = archive.run_dir
        else:
            run_dir = Path(args.log_dir) / check_name
            run_dir.mkdir(parents=True, exist_ok=True)

        capture, command = _run_qemu_check(args, check_name=check_name, run_dir=run_dir)
        problems: list[str] = []
        if capture.get("error"):
            problems.append(str(capture["error"]))
        if capture["timed_out"]:
            problems.append("timed out waiting for shell/PCIe check markers")
        if not capture.get("environment_error") and not capture["timed_out"]:
            problems.extend(capture.get("testchan_errors", []))
            problems.extend(checkers[check_name](capture["steps"], capture["serial_text"]))
            if check_name in ("ecam-virt", "no-ecam"):
                proc_rc, proc_body = capture["steps"].get("proc_devices", (-1, ""))
                if proc_rc != 0:
                    problems.append(f"cat /proc/devices exited with non-zero status {proc_rc}")
                elif not proc_body.strip():
                    problems.append("empty /proc/devices capture")
                else:
                    problems.extend(
                        check_proc_devices_inspect(
                            proc_body,
                            expect_ecam=(check_name == "ecam-virt"),
                        )
                    )

        is_env = bool(capture.get("environment_error"))
        if is_env:
            environment_errors.extend(f"{check_name}: {p}" for p in problems)
        else:
            failures.extend(f"{check_name}: {p}" for p in problems)

        print(json.dumps({
            "check": check_name,
            "failures": problems,
            "environment_error": is_env,
            "run_dir": str(run_dir),
        }))

        _write_suite_report(
            archive,
            argv=command,
            profile=args.profile,
            cpu=args.cpus,
            memory_mib=args.ram_mib,
            firmware=args.firmware,
            image=args.image,
            started_monotonic=started,
            status="ERROR" if is_env else ("PASS" if not problems else "FAIL"),
            runner_exit_code=2 if is_env else (0 if not problems else 1),
            errors=problems,
            extra={"check": check_name, "timed_out": capture["timed_out"],
                   "environment_error": is_env},
        )

    if environment_errors:
        print("ERROR: aarch64 PCIe suite (environment failure)", file=sys.stderr)
        for err in environment_errors:
            print(f"  - {err}", file=sys.stderr)
        return 2
    if failures:
        print("FAIL: aarch64 PCIe suite", file=sys.stderr)
        for f in failures:
            print(f"  - {f}", file=sys.stderr)
        return 1
    print("PASS: aarch64 PCIe suite")
    return 0


if __name__ == "__main__":
    sys.exit(main())
