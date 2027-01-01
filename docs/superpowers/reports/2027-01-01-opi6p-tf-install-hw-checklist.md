# Orange Pi 6 Plus (CIX P1 / CD8160) — TF Card `os01-install` Hardware Verification Checklist

**Date**: 2027-01-01  
**Target Board**: Orange Pi 6 Plus (CIX P1 / CD8160, AArch64 UEFI EDK2)  
**Scope**: End-to-end on-device installation of OS01 onto a TF/microSD card via `/bin/os01-install` (`--from-live` and `--from-repo`), followed by standalone UEFI cold boot from the newly installed TF card.  
**Prerequisite**: OS01 `aarch64-clang` `compat` (or `ssh`/`desktop`) image booted from USB drive, plus a blank/disposable TF card inserted via USB card reader (or SD slot once exposed as `/dev/usb*` or `/dev/mmcblk*`).

---

## 1. Pre-flight Safety Checks

- [ ] Boot OS01 on Orange Pi 6 Plus from the primary USB drive and open the serial console (115200 8N1).
- [ ] Run `lsblk` and `cat /proc/mounts` to identify:
  - Primary boot disk (e.g., `/dev/usba`, mounted on `/` and `/boot`).
  - Target TF card whole-disk node (e.g., `/dev/usbb`, **unmounted**, `RO=0`, capacity ≥ 128 MiB).
- [ ] Confirm negative safety guards reject unsafe targets:
  - `os01-install --from-live --yes /dev/usba` → must fail (refuses mounted root/ESP disk).
  - `os01-install --from-live --yes /dev/usbb1` → must fail (refuses partition node instead of whole disk).

---

## 2. Offline Mode (`--from-live`) Installation & Cold Boot

- [ ] Run offline clone installation onto the TF card (replace `/dev/usbb` with the actual TF card device):
  ```sh
  os01-install --from-live --yes /dev/usbb
  ```
- [ ] Verify stdout reports each phase succeeding without errors:
  1. Target disk validation & capacity check.
  2. `mkpart --gpt-esp-ext2 --esp-mb 64 --yes /dev/usbb` + partition nodes `/dev/usbb1` and `/dev/usbb2` appearing via `BLKRRPART`.
  3. `mkfs.vfat -n OS01_ESP --yes /dev/usbb1` and `mkfs.ext2 -L OS01_ROOT --yes /dev/usbb2`.
  4. Mounting ESP (`/mnt/os01-install/boot`) and root (`/mnt/os01-install`), creating the 19-directory skeleton (`/tmp` mode `01777`).
  5. Copying `/boot/EFI/BOOT/BOOTAA64.EFI`, `/boot/kernel.elf`, and `/boot/config.txt`.
  6. Whitelist cloning installed packages, `files/*.list`, canonical `files/system.list`, `meta/*`, and `/etc/ospkg/repo.conf` (excluding runtime cache/logs/host keys).
  7. `ospkg --root /mnt/os01-install sync-system` regenerating BusyBox applet symlinks and `/etc/inittab`.
  8. `sync` and clean `umount` of `/boot` and root.
- [ ] Run `poweroff`, unplug the original live USB boot drive, keep only the newly installed TF card attached, and power on the board.
- [ ] Confirm EDK2 UEFI boots `/EFI/BOOT/BOOTAA64.EFI` -> `kernel.elf` from the TF card and reaches the interactive OS01 shell (`# `).
- [ ] On the newly booted TF card system, verify:
  - [ ] `lsblk` shows the TF card with `OS01_ESP` and `OS01_ROOT` partitions.
  - [ ] `test -L /bin/sh && ls -l /bin/sh` points to `busybox`.
  - [ ] `cat /etc/inittab` is present and valid.
  - [ ] `ospkg verify` exits `0` with no missing or corrupted files.
  - [ ] `ls /var/lib/pkg/cache /var/log` contains no stale runtime artifacts from the live USB drive.
  - [ ] If `dropbear` is installed, verify fresh SSH host keys are generated on first boot rather than copied from the live USB drive.

---

## 3. Online Mode (`--from-repo`) Installation & Cold Boot

- [ ] Boot back into the live USB drive with working Ethernet/network (`ipaddr` shows IPv4 lease and `ospkg update` succeeds).
- [ ] Run online repository bootstrap onto the TF card:
  ```sh
  os01-install --from-repo --profile base --yes /dev/usbb
  ```
  *(Optional: also test `--profile ssh` or `--profile desktop`.)*
- [ ] Verify stdout reports:
  1. Partitioning, formatting, mounting, skeleton creation, and `/boot` copy.
  2. `ospkg --root /mnt/os01-install update` fetching the remote repository index using the live system's `/etc/ospkg/repo.conf` fallback (no pre-existing target config required).
  3. `ospkg --root /mnt/os01-install install ...` resolving dependencies, installing all profile packages, and running `ospkg_sync_system_state()` (regenerating BusyBox symlinks and `/etc/inittab`).
  4. Clean `sync` and `umount`.
- [ ] Power off, boot solely from the TF card, and repeat the Section 2 post-boot verification (`lsblk`, `/bin/sh`, `/etc/inittab`, `ospkg verify` == 0).

---

## 4. Sign-off

| Check | Result (PASS / FAIL) | Notes / Serial Log Path |
|---|---|---|
| Pre-flight safety guards | PASS (2027-01-01) | `os01-install --from-live --yes /dev/usba` refused: `partition /dev/usba1 is mounted at /boot` |
| `--from-live` install + cold boot + `ospkg verify` | PASS (2027-01-01) | Fixed `mount(..., "fat32", ...)` -> `"vfat"` in `user/os01_install/main.c` (`ENODEV` on real hardware); GPT + `mkfs.vfat` + `mkfs.ext2` + clone + `/boot` copy + EDK2 cold boot from `/dev/usbb` (14G) verified (`/dev/usbb1` `/boot`, `/dev/usbb2` `/`, `/bin/sh -> busybox`, `/etc/inittab`, canonical `/var/lib/pkg/files/system.list` migrated from legacy `/var/lib/pkg/system.list`, `/etc/ospkg/repo.conf`, empty `/var/log` & `/etc/dropbear`, `ipaddr` = `192.168.2.143`). `ospkg verify` reported only `mode-mismatch ospkg /bin/ospkg` due to manual `wget` replacement on live USB without preserving `0755`. |
| `--from-repo --profile base` install + cold boot + `ospkg verify` | PENDING | Not run in this round |
| `--from-repo --profile ssh` (optional) | PENDING | Not run in this round |
