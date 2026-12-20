#!/usr/bin/env python3
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))
from export import main

if __name__ == "__main__":
    sys.exit(main(["--package", "sqlite3", *sys.argv[1:]]))
