#!/usr/bin/env python3
"""Static audit for OSREF-2 declarative wm_proto IDL:
1. Generated artifacts match libwm/proto/wm.ipc (scripts/gen_ipc.py --check)
2. IDL compiler unit tests pass (tools/tests/test_gen_ipc.py)
3. Client/server symbol isolation:
   - libwm.a and libwm.so MUST NOT define server-side symbols
     (wm_proto_dispatch_req, wm_proto_decode_req_*, wm_proto_encode_evt_*)
   - libwm_server.a MUST define wm_proto_dispatch_req, wm_proto_decode_req_*,
     wm_proto_encode_evt_* and MUST NOT define wm_proto_dispatch_evt.
"""

from __future__ import annotations

import argparse
import pathlib
import subprocess
import sys


SERVER_PREFIXES = ("wm_proto_decode_req_", "wm_proto_encode_evt_")
SERVER_EXACT = {"wm_proto_dispatch_req"}
CLIENT_FORBIDDEN_IN_SERVER = {"wm_proto_dispatch_evt"}


def run_cmd(argv: list[str], cwd: pathlib.Path) -> tuple[int, str, str]:
    proc = subprocess.run(
        argv,
        cwd=str(cwd),
        text=True,
        capture_output=True,
    )
    return proc.returncode, proc.stdout, proc.stderr


def defined_symbols(llvm_nm: str, binary: pathlib.Path) -> set[str]:
    rc, out, err = run_cmd([llvm_nm, "--defined-only", "-g", str(binary)], binary.parent)
    if rc != 0:
        raise RuntimeError(f"{llvm_nm} failed on {binary}: {err.strip()}")
    syms: set[str] = set()
    for line in out.splitlines():
        parts = line.strip().split()
        if len(parts) >= 3 and parts[-2] in {"T", "D", "R", "B", "W"}:
            syms.add(parts[-1])
        elif len(parts) == 2 and parts[0] in {"T", "D", "R", "B", "W"}:
            syms.add(parts[1])
    return syms


def is_server_sym(name: str) -> bool:
    return name in SERVER_EXACT or name.startswith(SERVER_PREFIXES)


def main() -> int:
    ap = argparse.ArgumentParser(description="Audit wm_proto IDL drift and symbol isolation")
    ap.add_argument("--repo-root", default=".", help="Path to OS01 repository root")
    ap.add_argument("--libwm-dir", required=True, help="Directory containing libwm.a, libwm.so, libwm_server.a")
    ap.add_argument("--llvm-nm", default="llvm-nm", help="Path to llvm-nm binary")
    args = ap.parse_args()

    repo = pathlib.Path(args.repo_root).resolve()
    libwm_dir = pathlib.Path(args.libwm_dir).resolve()

    # 1. IDL drift check
    rc, out, err = run_cmd(
        [sys.executable, "scripts/gen_ipc.py", "--input", "libwm/proto/wm.ipc", "--header-dir", "libwm/include/wm", "--client-src", "libwm/src", "--server-src", "libwm/server", "--include-prefix", "wm/", "--source-label", "libwm/proto/wm.ipc", "--check"],
        repo,
    )
    if rc != 0:
        print("FAIL: gen_ipc.py --check detected drift or error:", file=sys.stderr)
        if out:
            print(out, file=sys.stderr)
        if err:
            print(err, file=sys.stderr)
        return 1

    # 2. Compiler unit tests
    rc, out, err = run_cmd(
        [sys.executable, "-m", "unittest", "discover", "-s", "tools/tests", "-p", "test_gen_ipc.py"],
        repo,
    )
    if rc != 0:
        print("FAIL: test_gen_ipc.py unit tests failed:", file=sys.stderr)
        if out:
            print(out, file=sys.stderr)
        if err:
            print(err, file=sys.stderr)
        return 1

    # 3. Symbol isolation check
    libwm_a = libwm_dir / "libwm.a"
    libwm_so = libwm_dir / "libwm.so"
    libwm_server_a = libwm_dir / "libwm_server.a"

    for artifact in (libwm_a, libwm_so, libwm_server_a):
        if not artifact.is_file():
            print(f"FAIL: missing required artifact {artifact}", file=sys.stderr)
            return 1

    try:
        syms_a = defined_symbols(args.llvm_nm, libwm_a)
        syms_so = defined_symbols(args.llvm_nm, libwm_so)
        syms_srv = defined_symbols(args.llvm_nm, libwm_server_a)
    except RuntimeError as exc:
        print(f"FAIL: {exc}", file=sys.stderr)
        return 1

    leaked_a = sorted(s for s in syms_a if is_server_sym(s))
    leaked_so = sorted(s for s in syms_so if is_server_sym(s))
    if leaked_a:
        print(f"FAIL: server symbols leaked into {libwm_a}: {leaked_a}", file=sys.stderr)
        return 1
    if leaked_so:
        print(f"FAIL: server symbols leaked into {libwm_so}: {leaked_so}", file=sys.stderr)
        return 1

    if "wm_proto_dispatch_req" not in syms_srv:
        print(f"FAIL: {libwm_server_a} missing wm_proto_dispatch_req", file=sys.stderr)
        return 1
    if not any(s.startswith("wm_proto_decode_req_") for s in syms_srv):
        print(f"FAIL: {libwm_server_a} missing wm_proto_decode_req_* symbols", file=sys.stderr)
        return 1
    if not any(s.startswith("wm_proto_encode_evt_") for s in syms_srv):
        print(f"FAIL: {libwm_server_a} missing wm_proto_encode_evt_* symbols", file=sys.stderr)
        return 1
    leaked_srv = sorted(s for s in syms_srv if s in CLIENT_FORBIDDEN_IN_SERVER)
    if leaked_srv:
        print(f"FAIL: client dispatcher symbols leaked into {libwm_server_a}: {leaked_srv}", file=sys.stderr)
        return 1

    print(
        f"PASS: wm_proto IDL drift-free, compiler tests passed, symbol isolation verified "
        f"(libwm.a={len(syms_a)} syms, libwm.so={len(syms_so)} syms, libwm_server.a={len(syms_srv)} syms)"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
