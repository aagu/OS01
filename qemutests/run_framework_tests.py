#!/usr/bin/env python3
"""Bounded framework test supervisor (Task C1).

Runs unittest modules sequentially with per-module and total time budgets,
continuous stdout/stderr draining, and process-group cleanup on timeout
or interruption.
"""

from __future__ import annotations

import argparse
from concurrent.futures import ThreadPoolExecutor, as_completed
import os
import select
import signal
import subprocess
import sys
import threading
import time
from typing import Dict, List, Optional, Set, Tuple

_procs_lock = threading.Lock()
_output_lock = threading.Lock()
_active_procs: Set[subprocess.Popen] = set()
_interrupted: bool = False


def _sigint_handler(signum, frame):
    global _interrupted
    _interrupted = True
    with _procs_lock:
        procs = list(_active_procs)
    for proc in procs:
        if proc.poll() is None:
            try:
                os.killpg(proc.pid, signal.SIGTERM)
                time.sleep(0.5)
                if proc.poll() is None:
                    os.killpg(proc.pid, signal.SIGKILL)
            except OSError:
                pass
    print("\n[framework] Interrupted by user (SIGINT)", file=sys.stderr)
    sys.exit(130)


def _kill_process_group(proc: subprocess.Popen, grace_seconds: float = 1.0) -> None:
    if proc.poll() is not None:
        return
    try:
        os.killpg(proc.pid, signal.SIGTERM)
    except OSError:
        return
    t0 = time.monotonic()
    while time.monotonic() - t0 < grace_seconds:
        if proc.poll() is not None:
            return
        time.sleep(0.05)
    try:
        os.killpg(proc.pid, signal.SIGKILL)
    except OSError:
        pass


def run_module(
    module: str,
    module_timeout: float,
    remaining_total_budget: float,
    stream_live: bool = True,
) -> Tuple[str, float, str, str]:
    """Run a single test module.

    Returns (status, duration_s, stdout_text, stderr_text).
    status is one of "PASS", "FAIL", "TIMEOUT", "ERROR".
    """
    budget = min(module_timeout, remaining_total_budget)
    t0 = time.monotonic()

    if stream_live:
        print(f"[framework] START {module} (timeout={budget:.1f}s)", flush=True)

    proc = subprocess.Popen(
        [sys.executable, "-u", "-m", "unittest", "-v", module],
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
        start_new_session=True,
        bufsize=1,
    )
    with _procs_lock:
        _active_procs.add(proc)

    stdout_chunks: List[str] = []
    stderr_chunks: List[str] = []
    timed_out = False

    reads = [proc.stdout, proc.stderr]
    # Set non-blocking on streams
    for f in reads:
        if f is not None:
            os.set_blocking(f.fileno(), False)

    while reads:
        if time.monotonic() - t0 >= budget:
            timed_out = True
            _kill_process_group(proc)
            break

        timeout_slice = min(0.2, max(0.0, budget - (time.monotonic() - t0)))
        try:
            rlist, _, _ = select.select(reads, [], [], timeout_slice)
        except select.error:
            break

        for stream in rlist:
            data = stream.read()
            if not data:
                # EOF on stream
                reads.remove(stream)
            else:
                if stream is proc.stdout:
                    stdout_chunks.append(data)
                    if stream_live:
                        sys.stdout.write(data)
                        sys.stdout.flush()
                else:
                    stderr_chunks.append(data)
                    if stream_live:
                        sys.stderr.write(data)
                        sys.stderr.flush()

        if proc.poll() is not None and not rlist:
            # Child exited and pipes drained
            break

    # Final drain after process exit or timeout
    try:
        stdout_rem, stderr_rem = proc.communicate(timeout=0.5)
        if stdout_rem:
            stdout_chunks.append(stdout_rem)
            if stream_live:
                sys.stdout.write(stdout_rem)
                sys.stdout.flush()
        if stderr_rem:
            stderr_chunks.append(stderr_rem)
            if stream_live:
                sys.stderr.write(stderr_rem)
                sys.stderr.flush()
    except Exception:
        pass

    with _procs_lock:
        _active_procs.discard(proc)
    duration = time.monotonic() - t0

    if timed_out:
        status = "TIMEOUT"
    elif proc.returncode == 0:
        status = "PASS"
    else:
        status = "FAIL"

    stdout_text = "".join(stdout_chunks)
    stderr_text = "".join(stderr_chunks)
    if stream_live:
        print(f"[framework] END {module} status={status} duration={duration:.2f}s", flush=True)
    else:
        with _output_lock:
            print(f"[framework] START {module} (timeout={budget:.1f}s)", flush=True)
            if stdout_text:
                sys.stdout.write(stdout_text)
                if not stdout_text.endswith("\n"):
                    sys.stdout.write("\n")
                sys.stdout.flush()
            if stderr_text:
                sys.stderr.write(stderr_text)
                if not stderr_text.endswith("\n"):
                    sys.stderr.write("\n")
                sys.stderr.flush()
            print(f"[framework] END {module} status={status} duration={duration:.2f}s", flush=True)
    return status, duration, stdout_text, stderr_text


def main(argv: Optional[List[str]] = None) -> int:
    if argv is None:
        argv = sys.argv[1:]

    default_mod_to = float(os.environ.get("HARNESS_MODULE_TIMEOUT", 300.0))
    default_tot_to = float(os.environ.get("HARNESS_TOTAL_TIMEOUT", 1200.0))
    default_jobs = max(1, int(os.environ.get("HARNESS_JOBS", 1)))

    parser = argparse.ArgumentParser(description="Bounded test framework runner")
    parser.add_argument("--module-timeout", type=float, default=default_mod_to,
                        help=f"Per-module timeout in seconds (default: {default_mod_to})")
    parser.add_argument("--total-timeout", type=float, default=default_tot_to,
                        help=f"Total batch timeout in seconds (default: {default_tot_to})")
    parser.add_argument("--jobs", "-j", type=int, default=default_jobs,
                        help=f"Number of concurrent module workers (default: {default_jobs})")
    parser.add_argument("modules", nargs="*", help="Unittest modules to run")

    try:
        args = parser.parse_args(argv)
    except SystemExit as e:
        return 2

    if not args.modules:
        print("ERROR: no modules specified", file=sys.stderr)
        return 2

    signal.signal(signal.SIGINT, _sigint_handler)
    signal.signal(signal.SIGTERM, _sigint_handler)

    results: Dict[str, Tuple[str, float]] = {}
    batch_start = time.monotonic()
    total_budget = args.total_timeout
    jobs = max(1, args.jobs)

    if jobs == 1:
        for mod in args.modules:
            elapsed = time.monotonic() - batch_start
            remaining = total_budget - elapsed
            if remaining <= 0:
                print(f"[framework] SKIPPED {mod} (total budget exceeded)", flush=True)
                results[mod] = ("NOT_RUN", 0.0)
                continue

            status, dur, _, _ = run_module(mod, args.module_timeout, remaining, stream_live=True)
            results[mod] = (status, dur)
    else:
        def _run_one(mod: str) -> Tuple[str, str, float]:
            elapsed = time.monotonic() - batch_start
            remaining = total_budget - elapsed
            if remaining <= 0:
                with _output_lock:
                    print(f"[framework] SKIPPED {mod} (total budget exceeded)", flush=True)
                return mod, "NOT_RUN", 0.0
            status, dur, _, _ = run_module(mod, args.module_timeout, remaining, stream_live=False)
            return mod, status, dur

        raw_results: Dict[str, Tuple[str, float]] = {}
        with ThreadPoolExecutor(max_workers=jobs) as pool:
            futures = [pool.submit(_run_one, mod) for mod in args.modules]
            for fut in as_completed(futures):
                mod, status, dur = fut.result()
                raw_results[mod] = (status, dur)
        for mod in args.modules:
            results[mod] = raw_results[mod]

    # Print summary
    print("\n" + "=" * 60)
    print("Framework Test Summary:")
    print("=" * 60)
    all_ok = True
    for mod, (st, dur) in results.items():
        print(f"  {st:8s}  {dur:6.2f}s  {mod}")
        if st != "PASS":
            all_ok = False
    print("=" * 60)

    total_dur = time.monotonic() - batch_start
    print(f"Total time: {total_dur:.2f}s")
    if all_ok:
        print("[framework] ALL MODULES PASSED")
        return 0
    else:
        print("[framework] SOME MODULES FAILED OR TIMED OUT", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
