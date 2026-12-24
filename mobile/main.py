"""Rig-phone - entry point for `flet build`.

The actual app is in src/rig_phone/main.py; this wrapper lets `flet build`
(Flet 0.84, default entry `main.py` in the project dir) find and run it.
"""

import sys
from pathlib import Path

_ROOT = Path(__file__).resolve().parent
sys.path.insert(0, str(_ROOT / "src"))

from rig_phone.main import main  # noqa: E402


if __name__ == "__main__":
    main()
