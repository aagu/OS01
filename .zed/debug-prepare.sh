#!/usr/bin/env bash
set -euo pipefail

ARCH="${1:-x86_64}"
PID_FILE=".zed/.qemu.pid"

gdb_listener() {
    ss -ltnH 'sport = :1234' | grep -q .
}

# Stop any previous QEMU launched by this helper so port 1234 is free.
if [[ -f "$PID_FILE" ]]; then
    old_pgid="$(cat "$PID_FILE" 2>/dev/null || true)"
    if [[ -n "$old_pgid" ]]; then
        kill -- "-$old_pgid" 2>/dev/null || true
        for _ in $(seq 1 20); do
            gdb_listener || break
            sleep 0.1
        done
    fi
    rm -f "$PID_FILE"
fi

if gdb_listener; then
    echo "Error: GDB port 1234 is already in use by another process." >&2
    exit 1
fi

case "$ARCH" in
    x86_64)
        LOG_FILE="/tmp/os01-zed-qemu-x86_64.log"
        make DEBUG=1 KERNEL_SELFTEST=1 \
            DEBUG_CHANNELS=sched,tty,vfs,mm,fs,net,ipc,drivers,init,syscall \
            image
        setsid make DEBUG=1 KERNEL_SELFTEST=1 \
            DEBUG_CHANNELS=sched,tty,vfs,mm,fs,net,ipc,drivers,init,syscall \
            DISPLAY="${OS01_QEMU_DISPLAY:-gtk}" debug \
            </dev/null >"$LOG_FILE" 2>&1 &
        qemu_pgid=$!
        ;;
    aarch64)
        LOG_FILE="/tmp/os01-zed-qemu-aarch64.log"
        make PROFILE=aarch64-clang KERNEL_EXTRA_CFLAGS=-g image
        mkdir -p build/aarch64-clang/logs/aarch64-uefi-dtb
        qemu-system-aarch64 -M virt,gic-version=2 -cpu cortex-a53 -smp 1 \
            -machine 'dumpdtb=build/aarch64-clang/logs/aarch64-uefi-dtb/qemu-virt.dtb.sparse' \
            -display none -m 512
        dtc -I dtb -O dtb \
            -o build/aarch64-clang/logs/aarch64-uefi-dtb/qemu-virt.dtb \
            build/aarch64-clang/logs/aarch64-uefi-dtb/qemu-virt.dtb.sparse
        rm -f build/aarch64-clang/logs/aarch64-uefi-dtb/qemu-virt.dtb.sparse
        setsid qemu-system-aarch64 -M virt,gic-version=2,acpi=off -cpu cortex-a53 -smp 1 -m 512 -S -s \
            -drive if=pflash,format=raw,readonly=on,file=build/aarch64-clang/firmware/QEMU_EFI.fd \
            -drive if=none,file=build/aarch64-clang/image/disk.img,format=raw,readonly=on,id=disk \
            -device virtio-blk-device,drive=disk -device virtio-rng-device \
            -device bochs-display \
            -device qemu-xhci,id=xhci -device usb-kbd,bus=xhci.0 -device usb-mouse,bus=xhci.0 \
            -dtb build/aarch64-clang/logs/aarch64-uefi-dtb/qemu-virt.dtb \
            -serial stdio -display "${OS01_QEMU_DISPLAY:-gtk}" -no-reboot \
            </dev/null >"$LOG_FILE" 2>&1 &
        qemu_pgid=$!
        ;;
    *)
        echo "Usage: $0 [x86_64|aarch64]" >&2
        exit 2
        ;;
esac

echo "$qemu_pgid" >"$PID_FILE"

for _ in $(seq 1 150); do
    if gdb_listener; then
        exit 0
    fi
    if ! kill -0 "$qemu_pgid" 2>/dev/null; then
        echo "QEMU exited before opening GDB port 1234. Log ($LOG_FILE):" >&2
        tail -n 30 "$LOG_FILE" >&2 || true
        rm -f "$PID_FILE"
        exit 1
    fi
    sleep 0.2
done

echo "Timed out waiting for GDB port 1234. Log ($LOG_FILE):" >&2
tail -n 30 "$LOG_FILE" >&2 || true
exit 1
