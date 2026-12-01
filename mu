#!/usr/bin/env python3
"""mu: MuConfigurator, Slyvixen's configuration and build tool. `./mu --help`, docs/mu.md."""
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent / "tools"))
from mu.cli import main  # noqa: E402

if __name__ == "__main__":
    sys.exit(main())
