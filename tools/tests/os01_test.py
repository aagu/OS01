"""Repository-local interface for authoring and running OS01 tests."""

import argparse
import json
import re
import shlex
import subprocess
import sys
import tempfile
from pathlib import Path

from . import scan_tests

ROOT = Path(__file__).resolve().parents[2]
DEFAULT_PROFILE = "x86_64-clang"
SERIAL_SUITE = "phase-0"
TOKEN = re.compile(r"[A-Za-z0-9_.+=-]+")
NAME = re.compile(r"[a-z][a-z0-9_]*")


def read_json(root, path):
    return json.loads((root / path).read_text(encoding="utf-8"))


def resolve(entries, scenarios, selector):
    if selector in entries:
        return [entries[selector]]
    matches = [entry for entry in entries.values()
               if selector in entry.get("scenarios", [])]
    scenario = scenarios.get(selector)
    if not matches and scenario:
        primary = scenario["primary"]
        exact = entries.get(primary["selector"])
        if exact and exact["layer"] == primary["layer"]:
            return [exact]
        matches = [entry for entry in entries.values()
                   if entry["layer"] == primary["layer"]
                   and entry["source"] == primary["source"]]
    if not matches:
        if scenario:
            raise ValueError(f"scenario {selector!r} has no catalogued test entry")
        raise ValueError(f"unknown test or scenario {selector!r}")
    return matches


def execution(entry, entries, profile):
    test_id = entry["id"]
    layer = entry["layer"]
    suite = entries[entry["suite"]] if "suite" in entry else entry
    required_profile = suite.get("profile")
    if profile and required_profile and profile != required_profile:
        raise ValueError(f"{test_id} requires profile {required_profile}")
    selected_profile = profile or required_profile or DEFAULT_PROFILE
    argv = ["make", f"PROFILE={selected_profile}"]
    if layer == "host":
        if entry.get("acceptance") == "expected-failure":
            return "contract", argv + ["test-framework-contract"]
        binaries = " ".join(entry.get("binaries", [test_id]))
        return "binary", argv + ["test-host-case", f"HOST_TEST_BINARIES={binaries}"]

    entrypoint = suite.get("entrypoint")
    if not entrypoint and layer == "harness":
        # A harness entry IS a unittest module in the generated harness
        # list, so its execution entry is that one module — no manifest
        # field needed to point at it.
        module = entry["source"][:-3].replace("/", ".")
        entrypoint = f"test-harness HARNESS_MODULE={module}"
    if not entrypoint:
        return None, None
    if suite["id"] == "systest":
        return "suite", argv + ["KERNEL_SELFTEST=0", "OS01_SYSTEST=1", "test-syscall"]
    if suite["id"] == "kernel-selftest":
        return "suite", argv + ["OS01_SYSTEST=0", "KERNEL_SELFTEST=1", "test-kernel-selftest"]
    words = shlex.split(entrypoint)
    if words[:1] == ["make"]:
        words = words[1:]
    if not words or any(
        word.startswith("-") or not TOKEN.fullmatch(word) for word in words
    ):
        raise ValueError(f"unsupported Make entrypoint for {test_id}: {entrypoint!r}")
    if layer == "harness":
        return "case", argv + words
    if suite is not entry:
        return "case", argv + words + [f"OS01_QEMU_CASE={test_id}"]
    if entry.get("kind") == "suite":
        return "suite", argv + words
    # A single case with its own Make entrypoint (a static audit, a
    # contract check, a standalone E2E runner) is not a suite.
    return "case", argv + words


def scaffold(root, kind, name, reference, entries=()):
    if not NAME.fullmatch(name):
        raise ValueError("name must start with a lowercase letter and contain only lowercase letters, digits and underscores")
    if kind == "host":
        if reference["layer"] != "host":
            raise ValueError("--like must select a host test")
        test_id = f"test_{name}"
        link = reference.get("link", "standalone")
        fields = [f"id: {test_id}", "layer: host",
                  f"subsystem: {reference['subsystem']}", f"link: {link}"]
        for field in ("mock", "isolation"):
            if field in reference:
                fields.append(f"{field}: {reference[field]}")
        manifest = "".join(f" * {line}\n" for line in fields)
        path = root / "hosttests/cases" / f"{test_id}.c"
        source = f'''/* @os01-test
{manifest} */
#include "test_framework.h"

TEST_FUNC(test_{name}_behavior)
{{
    /* TODO: set up the fixture and assert the expected behavior. */
    assert_true(0 && "implement this test");
}}

TEST_LIST_BEGIN
    TEST_ENTRY(test_{name}_behavior),
TEST_LIST_END

TEST_MAIN()
'''
    else:
        if reference["id"] != SERIAL_SUITE or reference.get("kind") != "suite":
            raise ValueError(f"serial scaffolding currently supports --suite {SERIAL_SUITE}")
        test_id = f"{SERIAL_SUITE}.{name.replace('_', '-')}"
        path = root / "qemutests" / f"serial_case_{name}.py"
        source = f'''"""Check serial evidence for {name.replace('_', ' ')}."""

# @os01-test
# id: {test_id}
# layer: qemu_e2e
# subsystem: boot
# suite: {SERIAL_SUITE}

COMPLETION = "init: running as PID 1"


def check_evidence(text: str) -> list[str]:
    # TODO: assert the behavior this case is meant to prove.
    return ["implement this test"]
'''
    if test_id in entries:
        raise ValueError(f"test ID {test_id!r} is already registered")
    scan_tests.parse_manifest(source)
    with path.open("x", encoding="utf-8") as stream:
        stream.write(source)
    return path


def run(root, entry, argv, as_json):
    output_root = root / "test-results/os01-test"
    output_root.mkdir(parents=True, exist_ok=True)
    run_dir = Path(tempfile.mkdtemp(dir=output_root))
    log_path = run_dir / "output.log"
    result_path = run_dir / "result.json"
    result = {"id": entry["id"], "argv": argv, "log": str(log_path),
              "result": str(result_path)}
    try:
        with log_path.open("w", encoding="utf-8") as log:
            with subprocess.Popen(argv, cwd=root, stdout=subprocess.PIPE,
                                  stderr=subprocess.STDOUT, text=True,
                                  encoding="utf-8", errors="replace") as process:
                for line in process.stdout:
                    log.write(line)
                    if not as_json:
                        print(line, end="", flush=True)
                code = process.wait()
        result["returncode"] = code if code >= 0 else 128 - code
    except KeyboardInterrupt:
        result["returncode"] = 130
    except OSError as exc:
        result.update(returncode=2, error=str(exc))
    result_path.write_text(json.dumps(result, indent=2) + "\n", encoding="utf-8")
    if as_json:
        print(json.dumps(result, indent=2))
    else:
        print(f"Result: {result_path}", file=sys.stderr)
        if "error" in result:
            print(result["error"], file=sys.stderr)
    return result["returncode"]


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    listing = commands.add_parser("list", help="list catalogued tests")
    listing.add_argument("--layer")
    listing.add_argument("--subsystem")
    show = commands.add_parser("show", help="explain a test or scenario")
    show.add_argument("selector")
    runner = commands.add_parser("run", help="run a test or a scenario with one matching entry")
    runner.add_argument("selector")
    runner.add_argument("--profile")
    runner.add_argument("--dry-run", action="store_true")
    for subparser in (listing, show, runner):
        subparser.add_argument("--json", action="store_true")
    commands.add_parser("check", help="check generated catalog and scenario references")
    create = commands.add_parser("new", help="create a failing test scaffold")
    kinds = create.add_subparsers(dest="kind", required=True)
    host = kinds.add_parser("host")
    host.add_argument("name")
    host.add_argument("--like", required=True, help="host test whose link configuration to reuse")
    qemu = kinds.add_parser("qemu")
    qemu.add_argument("name")
    qemu.add_argument("--suite", default=SERIAL_SUITE)
    args = parser.parse_args(argv)

    try:
        if args.command == "check":
            status = scan_tests.main(["--root", str(ROOT), "--check-drift"])
            if status:
                print("Run make regen-test-catalog after correcting any metadata errors.", file=sys.stderr)
                return status
            from qemutests.scenario_catalog import validate_catalog, validate_host_mapping

            scenarios_data = read_json(ROOT, "config/test-scenarios.json")
            test_catalog = read_json(ROOT, "config/test-catalog.json")
            errors = validate_catalog(scenarios_data, ROOT, test_catalog)
            errors.extend(validate_host_mapping(scenarios_data, test_catalog))
            if errors:
                print("\n".join(errors), file=sys.stderr)
                return 1
            return 0

        entries = {item["id"]: item for item in
                   read_json(ROOT, "config/test-catalog.json")["entries"]}
        if args.command == "new":
            reference_id = args.like if args.kind == "host" else args.suite
            if reference_id not in entries:
                raise ValueError(f"unknown test {reference_id!r}")
            path = scaffold(ROOT, args.kind, args.name, entries[reference_id], entries)
            print(f"Created {path.relative_to(ROOT)}")
            print("Fill in the evidence and run make regen-test-catalog.")
            return 0
        if args.command == "list":
            matches = [entry for entry in entries.values()
                       if (not args.layer or entry["layer"] == args.layer)
                       and (not args.subsystem or entry["subsystem"] == args.subsystem)]
            if args.json:
                print(json.dumps(matches, indent=2))
            else:
                for entry in matches:
                    print(entry["id"], entry["layer"], entry["subsystem"], sep="\t")
            return 0

        scenarios = {item["id"]: item for item in
                     read_json(ROOT, "config/test-scenarios.json")["scenarios"]}
        matches = resolve(entries, scenarios, args.selector)
        if args.command == "show":
            details = []
            for entry in matches:
                granularity, command = execution(entry, entries, None)
                details.append(dict(entry, granularity=granularity, argv=command))
            if args.json:
                print(json.dumps(details, indent=2))
            else:
                for entry in details:
                    print(f"{entry['id']} ({entry['layer']})")
                    print(f"  Source: {entry['source']}")
                    if entry["argv"]:
                        print(f"  Run ({entry['granularity']}): {shlex.join(entry['argv'])}")
                    else:
                        print("  No standalone execution entry in the catalog")
            return 0
        if len(matches) != 1:
            raise ValueError("selector matches multiple entries: " +
                             ", ".join(entry["id"] for entry in matches))
        if args.profile and (not TOKEN.fullmatch(args.profile)
                             or not (ROOT / "mk/profiles" / f"{args.profile}.mk").is_file()):
            raise ValueError(f"unknown profile {args.profile!r}")
        entry, = matches
        granularity, command = execution(entry, entries, args.profile)
        if command is None:
            raise ValueError(f"{entry['id']} has no standalone execution entry")
        if args.dry_run:
            if args.json:
                print(json.dumps({"id": entry["id"], "granularity": granularity,
                                  "cwd": str(ROOT), "argv": command}, indent=2))
            else:
                print(shlex.join(command))
            return 0
        return run(ROOT, entry, command, args.json)
    except (OSError, ValueError) as exc:
        print(f"os01-test: {exc}", file=sys.stderr)
        return 2
