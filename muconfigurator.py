#!/usr/bin/env python3
"""MuConfigurator under its long name: the same tool as ./mu (`mu --help`)."""
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent / "tools"))
from mu.cli import main  # noqa: E402

if __name__ == "__main__":
    sys.exit(main())
