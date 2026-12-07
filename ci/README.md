# OS01 CI image (`ci/Dockerfile`)

A custom Docker image that pins the same toolchain as the homeserver dev
box (clang 22.1.8 + qemu 11.1.1 + lld/llvm 22.x) so GitHub Actions and
local builds exercise the same compiler/relocation/qemu behaviour
regardless of which Ubuntu release the github-hosted runner is on.

## What it provides

- `clang`, `clang++` — the prebuilt `LLVM-22.1.8-Linux-X64.tar.xz` from
  the llvm-project release, unpacked into `/usr/local/llvm-22`. The bare
  names the build system drives (`clang`, `llvm-ar`, `ld.lld`, …) are
  symlinked into `/usr/local/bin`, so they resolve without per-step
  overrides.
- `qemu-system-x86_64`, `qemu-system-aarch64` — built from
  `https://download.qemu.org/qemu-11.1.1.tar.xz` with only the two
  arches OS01 needs and every subsystem not used by the project
  disabled (`--disable-user --disable-vnc --disable-spice ...`) to
  keep the layer around ~200 MB instead of the upstream ~1.5 GB.
- CI deps that the OS01 build pipeline expects on PATH:
  `dosfstools` (mkfs.fat), `mtools` (mmd / mcopy — mkdisk needs both),
  `e2fsprogs` (mkfs.ext2 + debugfs), `device-tree-compiler` (dtc —
  the aarch64 SMP harness packs DTBs), `ripgrep` (build_contract.sh
  legacy-component scan), `git`, `wget`, `python3`, `ccache` (for optional
  `COMPILER_LAUNCHER=ccache` builds).
- The build deps (glib/pixman/fdt/zlib/aio headers, ninja) are pulled
  in only for the QEMU build layer, then auto-removed in the same
  layer so the final image doesn't carry them.

## Build (local)

```
podman build -t os01-ci:dev -f ci/Dockerfile .
podman run --rm -it os01-ci:dev bash
```

Inside the container, the toolchain is on PATH:

```
$ clang --version | head -1
Ubuntu clang version 22.1.8
$ qemu-system-x86_64 --version | head -1
QEMU emulator version 11.1.1
$ qemu-system-aarch64 --version | head -1
QEMU emulator version 11.1.1
```

## Push to ghcr.io (CI uses this)

```
podman login ghcr.io -u <github-user>
podman push os01-ci:dev ghcr.io/aagu/os01-ci:latest
```

The image workflow (`.github/workflows/image.yml`) does this on every
push to master and publishes three tags: `:latest`, `:${{ github.sha }}`
and the pin-derived `:llvm22.1.8-qemu11.1.1`. A manual run
(`workflow_dispatch`) builds and verifies the image but publishes
nothing, so an unreviewed image can never reach the registry.

The publication is ordered so that a broken image cannot be published:

1. the image is built **without** pushing it (`push: false`,
   `load: true` — it only exists in the local docker daemon),
2. the strict toolchain check runs **inside that exact local image**
   (`docker run … python3 tools/tests/test_doctor.py --strict`),
3. only then is the already-verified image pushed (never a rebuild of
   it), and
4. the registry digest of the published image is recorded in the step
   outputs and in the job summary.

The digest is the authoritative identifier of the image that has to be
reproduced later (`docker pull ghcr.io/aagu/os01-ci@sha256:…`).

## CI workflow reference

`.github/workflows/ci.yml` runs every job inside this image via
`container.image: ghcr.io/aagu/os01-ci:latest`. The per-job
`apt-get install` steps from earlier revisions are gone — the image
already provides everything the OS01 build/test pipeline consumes.

## The toolchain pin

`:latest` is a mutable tag, so the pinned toolchain is enforced in four
places instead of being implied by the image:

1. **Declaration** — `ci/Dockerfile` carries the single source of truth:
   `ARG LLVM_VERSION=22.1.8` and `ARG QEMU_VERSION=11.1.1`.
2. **Assertion** — every CI job that runs the build system inside the
   container uses the ONE shared action
   (`.github/actions/verify-toolchain`), which runs
   `python3 tools/tests/test_doctor.py --strict`. The doctor compares the
   container's `clang` / `ld.lld` / `qemu-system-*` versions against the
   Dockerfile pins and exits non-zero on drift, so a rebuilt image that no
   longer matches the repo fails the run instead of silently changing
   codegen and relocation behaviour. The assertion exists once: there is
   no per-job copy that can be forgotten.
3. **Pre-publication verification** — `image.yml` runs the same strict
   check *inside the image it just built*, before any tag is pushed. A
   drifted image therefore never reaches the registry: the previous flow
   pushed first and only compared the ARG values afterwards, so a broken
   image was already published (and `:latest` had already moved) when
   the check failed.
4. **Immutable version tag** — `image.yml` publishes the pin-derived
   version tag (`llvm<LLVM_VERSION>-qemu<QEMU_VERSION>`) at most once and
   never overwrites it: the tag is *derived* from the Dockerfile pins
   (never written down twice), the registry is queried *before* anything
   is pushed, and the publication of the version tag is gated on that
   query. A rebuild of the same pins can legitimately produce different
   bytes (the Ubuntu base image and the apt packages float), so the tag
   is not silently replaced; instead the digest of the published tag is
   recorded and is the handle for the image that has to be reproduced.

### A green job means the publication chain is complete

The publication is guarded at runtime, not by the shape of the workflow
text:

* the publish step refuses to run unless the verification step above it
  succeeded (`steps.verify_toolchain.outputs.verified`), so a weakened
  step condition cannot publish an unverified image;
* `tools/tests/verify_published_image.py` runs after the publication and
  asserts that the registry holds *the image that was verified*: the same
  image id, the per-commit tag and the `:latest` pointer present and in
  agreement, and the version tag present (and, when this run published
  it, pointing at this run's image). Anything it cannot confirm is a
  failure, so a green job means the chain holds.

`tools/tests/check_ci_toolchain.py` (`make check-ci-toolchain`) covers
what the workflow cannot express: that the pins are well-formed, that
every container job that builds uses the shared action and that the
action really runs the strict doctor, that `image.yml` verifies the image
it built and refuses to publish without the verification output, and that
no pin-derived tag literal crept back into the workflow. The workflow is
parsed structurally (jobs and steps, not substrings), so a comment or a
skipped step cannot satisfy the contract.
## Why this exists

GitHub Actions' `ubuntu-24.04` runner ships qemu 8.2.2 and clang-18.
OS01's CI (issue AAGU-7) ran into two concrete failures on that
toolchain that the homeserver dev box (Arch + qemu 11.1.1 + clang-22)
doesn't reproduce:

1. **clang-18 R_X86_64_32 relocations against `init_task_union`**
   in the kernel link step — clang-22 emits `R_X86_64_64` implicitly,
   clang-18 needs `-fno-pie` to follow suit. The CI worked around
   this with source changes (`init_task_*` moved from header to
   `kernel/core/main.c`), but the divergence between CI and dev
   compilers is a future hazard. Pinning clang-22 in CI keeps them
   aligned.

2. **`qemu-system-aarch64 -machine dumpdtb=` returns non-zero on
   qemu 8.2.2** (Ubuntu 24.04 apt) but works on qemu 11.1.1 (dev).
   Building qemu 11.1.1 from source in CI removes the version drift
   entirely.

## Update cadence

When the homeserver's `clang` or `qemu` major version bumps, update
`LLVM_VERSION` / `QEMU_VERSION` in `ci/Dockerfile` accordingly, rebuild
the image, publish `:latest` (and a sha tag), and let the next CI run
pick it up.

Bump the published tag in `image.yml` in the same commit — the pin
assertion and `make check-ci-toolchain` fail the CI run when the
Dockerfile pins and the tag literal drift apart. The new version tag is
then published once, by the next master build; the previous version tag
stays where it is and keeps pointing at the image that was verified for
it.