# ospkg v2 shared fixtures

These fixtures are the host/C handover samples for the local ospkg v2 format
(design §5.3, §7). Regenerate them with:

```sh
python3 tools/tests/fixtures/ospkg-v2/make_fixture.py
```

## Layout

- `valid/` — one complete local snapshot:
  - `release.json` binds format 2, channel `local`, snapshot `fixture-local`,
    target `x86_64-clang`, arch `x86_64`, platform `x86_64-uefi`,
    ABI `x86_64-sysv`, index `INDEX.v2` and its SHA-256.
  - `INDEX.v2` is strict LF-only TSV with a `# ospkg-index-v2` header, a
    metadata comment line (`# format=2 snapshot=... channel=... target=...
    arch=... platform=... abi=...`), and columns:
    `name version revision domain arch platform abi type size sha256 filename
    deps conflicts manifest_sha256`.
  - `objects/sha256/<digest>` holds deterministic gzip-compressed POSIX ustar
    archives. Each archive contains only regular files: `PKGINFO`, `MANIFEST`
    and `rootfs/<path>` payloads. Tar links/directories are rejected.
  - `image-sets/valid.json` selects roots `init`, `busybox` and `app`
    (which depends on `libfoo`). The snapshot also publishes `sqlite3`
    (`/bin/sqlite3`) for guest query/remove/reinstall consistency tests.
- `corrupt/` — one directory per rejection case, each a complete snapshot
  plus its own `image-sets/case.json`:
  - `identity-mismatch`: INDEX.v2 version differs from PKGINFO.
  - `manifest-mismatch`: MANIFEST digest differs from PKGINFO/INDEX.
  - `cross-platform`: only an aarch64 package exists for the x86_64 target.
  - `duplicate-path`: two packages own `/bin/shared`.
  - `host-package`: a `host`-domain package is selected for a runtime image.
- `expected/` — host-composed output for `valid/`:
  - `installed.db` (ospkg-db-v2 rows with identity, digest, epoch,
    disposition, dependencies and manifest digest),
  - `files/<package>.list` (per-package ospkg-files-v2 lists),
  - `system.list`, `file-table.tsv`, `rootfs.manifest`, `esp.manifest`,
  - `meta/` tables for commands, config baselines, directories, instance
    data, licenses, reserved paths and startup entries.

PKGINFO v2 fields: `pkg_format=2`, `domain`, `name`, `version`,
`revision`, `arch`, `platform`, `abi`, `type`, `reboot_required`,
`deps`, `conflicts`, `description`, `manifest_sha256`, `protected`,
`test_only`, `license`, `license_files`, `config_files`,
`instance_dirs`, `services`, `startup`, `applets`. List fields use `-`
for empty and comma separation otherwise.

MANIFEST rows are `file<TAB>/abs<TAB>mode4<TAB>size<TAB>sha256` and
`symlink<TAB>/abs<TAB>relative_target`.
