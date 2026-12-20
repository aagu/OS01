#!/usr/bin/env python3
"""Generate an ospkg v2 ECDSA P-256 channel signing key without printing it.

Writes the private key JSON file with mode 0600 (refusing to overwrite an
existing file unless --force is supplied) and prints only the public trust
entry summary to stdout.  Optionally updates an existing trust.json entry
in place (matching key_id) and validates the resulting trust config.
"""

from __future__ import annotations

import argparse
import json
import os
import sys
from pathlib import Path
from typing import Any

REPO_TOOLS = Path(__file__).resolve().parent
if str(REPO_TOOLS) not in sys.path:
    sys.path.insert(0, str(REPO_TOOLS))

import signing  # noqa: E402


class KeygenError(ValueError):
    pass


def _write_private_json(path: Path, data: dict[str, Any], force: bool) -> None:
    if path.exists() and not force:
        raise KeygenError(f"refusing to overwrite existing key file: {path}")
    path.parent.mkdir(parents=True, exist_ok=True)
    payload = (json.dumps(data, indent=2, sort_keys=True) + "\n").encode("utf-8")
    flags = os.O_WRONLY | os.O_CREAT | (os.O_TRUNC if force else os.O_EXCL)
    fd = os.open(str(path), flags, 0o600)
    try:
        os.fchmod(fd, 0o600)
        view = memoryview(payload)
        while view:
            written = os.write(fd, view)
            view = view[written:]
    finally:
        os.close(fd)


def _update_trust_file(trust_path: Path, entry: dict[str, str]) -> dict[str, Any]:
    try:
        doc = json.loads(trust_path.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as exc:
        raise KeygenError(f"cannot read trust config {trust_path}: {exc}") from exc
    if not isinstance(doc, dict) or doc.get("format") != 1 or not isinstance(doc.get("keys"), list):
        raise KeygenError(f"invalid trust config format in {trust_path}")
    matched = False
    for item in doc["keys"]:
        if isinstance(item, dict) and item.get("key_id") == entry["key_id"]:
            if item.get("channel") != entry["channel"]:
                raise KeygenError(
                    f"trust key {entry['key_id']} has channel {item.get('channel')!r}, "
                    f"expected {entry['channel']!r}"
                )
            item["alg"] = entry["alg"]
            item["public_key"] = entry["public_key"]
            matched = True
            break
    if not matched:
        doc["keys"].append(entry)
    signing.validate_trust(doc)
    trust_path.write_text(json.dumps(doc, indent=2, sort_keys=True) + "\n", encoding="utf-8")
    return {"trust_updated": str(trust_path), "replaced": matched}


def generate_key_file(
    *,
    key_id: str,
    channel: str,
    out_path: str | os.PathLike[str],
    update_trust: str | os.PathLike[str] | None = None,
    force: bool = False,
) -> dict[str, Any]:
    key = signing.generate_private_key(key_id, channel)
    out = Path(out_path)
    _write_private_json(out, key, force=force)
    entry = {
        "alg": key["alg"],
        "channel": key["channel"],
        "key_id": key["key_id"],
        "public_key": key["public_key"],
    }
    summary: dict[str, Any] = {
        "out": str(out),
        "trust_entry": entry,
    }
    if update_trust is not None:
        summary.update(_update_trust_file(Path(update_trust), entry))
    return summary


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--channel", required=True, choices=signing.CHANNELS)
    parser.add_argument("--key-id", required=True)
    parser.add_argument("--out", required=True, type=Path)
    parser.add_argument("--update-trust", default=None, type=Path)
    parser.add_argument("--force", action="store_true")
    args = parser.parse_args(argv)
    try:
        result = generate_key_file(
            key_id=args.key_id,
            channel=args.channel,
            out_path=args.out,
            update_trust=args.update_trust,
            force=args.force,
        )
    except (KeygenError, signing.SigningError, OSError, ValueError) as exc:
        print(f"keygen: ERROR: {exc}", file=sys.stderr)
        return 1
    print(json.dumps(result, indent=2, sort_keys=True))
    return 0


if __name__ == "__main__":
    sys.exit(main())
