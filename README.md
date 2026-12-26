# Craton (OS01)

English · [简体中文](README.zh-CN.md)

Craton is a hobby operating system for **x86_64 and AArch64**. It boots through UEFI on QEMU and on hardware such as the Raspberry Pi 5. This repository contains the bootloaders, kernel, C library, dynamic linker, and native user programs.

Both architectures enter the same `kernel_main`. The base image starts a BusyBox ash shell. From there you can inspect the running system through `/proc` and manage packages with `ospkg`.

## Boot in QEMU

On Debian or Ubuntu, install the build tools and the QEMU emulators for the targets you want to run.

```sh
sudo apt install build-essential git python3 curl clang llvm lld \
  dosfstools mtools e2fsprogs device-tree-compiler \
  qemu-system-x86 qemu-system-arm qemu-system-gui
git submodule update --init --recommend-shallow --jobs 4
```

Run these commands from the OS01 checkout. Choose one target.

```sh
make run                         # x86_64, QEMU q35, two CPUs
make PROFILE=aarch64-clang run   # AArch64, QEMU virt, one CPU
```

The `run` targets boot the full `compat` image set, so the build creates `build/<profile>/image/sets/compat/disk.img` and fetches the UEFI firmware on first use. Pass `IMAGE_SET=base` for the minimal set (plain `make image` builds that at `build/<profile>/image/disk.img`). QEMU opens a GTK window and writes serial output to your terminal. At the ash prompt, run `cat /proc/platform` to see which platform booted.

To build third-party packages from source, clone [os01-packages](https://github.com/aagu/os01-packages) alongside OS01 and pass its path to Make.

```sh
git clone https://github.com/aagu/os01-packages.git ../os01-packages
make PACKAGES_DIR=../os01-packages run
```

The build can also use cached packages or prebuilt inputs in `build/<profile>/p-candidates/`. See the [build guide](docs/build/build.md) for firmware overrides, headless runs, and board-specific images.

## Choose an image

The [image sets](config/image-sets/) select the programs and services installed on the disk. The `run` targets default to `compat`; plain `image`/`disk.img` builds and tests default to `base`. For example, `make IMAGE_SET=desktop run` boots into the graphical terminal.

| Image set | What it provides |
| --- | --- |
| `base` (image default) | BusyBox ash, libc, and the `ospkg` package manager |
| `compat` (run default) | Everything: base plus desktop, TinyCC, Dropbear SSH, games, apps, tests, sqlite3, dte, and bugreport |
| `desktop` | A graphical terminal and window manager |
| `dev` | TinyCC for compiling C programs inside Craton |
| `ssh` | A Dropbear SSH server |
| `games` | Tetris and Doom. See the [Doom guide](docs/games/doom.md) for game data requirements. |

## Explore the system

- [Boot and architecture](docs/arch.md) — The UEFI loaders pass a shared `boot_context` to the kernel. Architecture-specific hooks handle CPU setup, interrupts, and device discovery.
- [Scheduling](docs/sched/scheduler.md) — The EEVDF scheduler uses per-CPU run queues and balances work across CPUs.
- [Virtual memory](docs/memory/cow-mmap.md) — Processes share pages after `fork` until a write triggers a copy. User programs can map memory with `mmap` and change permissions with `mprotect`.
- [Filesystems](docs/fs/filesystem.md) — The GPT disk has an ext2 root filesystem at `/` and a FAT32 EFI system partition at `/boot`. The VFS also supports tmpfs, devfs, and procfs.
- [Networking](docs/net/network.md) — The socket interface connects user programs to lwIP and the network drivers.
- [Graphics](docs/gui/gui.md) — The terminal runs ash on a pseudoterminal. The window manager can display applications locally or stream them to a host viewer.

Start with the [source tree guide](docs/structure.md) or browse the [documentation index](docs/README.md). Most project documentation is in Chinese.

## Test and debug

```sh
make lib                              # Prepare the sysroot on a fresh checkout
make test-host                        # Host tests
make test-static                      # Static checks
make test-qemu SUITE=phase-0          # x86_64 boot smoke test
make PROFILE=aarch64-clang test-aarch64 MODE=boot-contract
make debug                            # Pause x86_64 QEMU for GDB on port 1234
```

See the [testing policy](docs/testing/testing-policy.md) and [debugging guide](docs/debug/debug.md) for more targets and examples.

## License

Craton is released under the [MIT license](LICENSE). Third-party components retain their own licenses. The [submodules](.gitmodules) include lwIP, posix-uefi, and uACPI. The [musl algorithms manifest](thirdpart/musl-libc-algorithms.manifest) records the origin of imported libc code.

The [package lock](config/packages.lock) lists external packages. BusyBox and DoomGeneric are separate GPL-licensed programs distributed alongside the kernel in images that include them. See the [package recipes](https://github.com/aagu/os01-packages/tree/main/packages) for individual license terms.

## References

- [《一个64位操作系统的设计与实现》](https://www.ituring.com.cn/book/2450)
- [OSDev Wiki](https://wiki.osdev.org/Main_Page)
