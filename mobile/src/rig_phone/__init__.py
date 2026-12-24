"""Phone app package.

Path setup for hermetic usage: we insert the standard source roots so that
``rigpk`` (PC side) and ``rig_phone`` resolve regardless of how the app is launched.
Roots are resolved relative to this file (repo root = two levels above
the Rig-phone folder); the client also carries a built-in RG01 fallback.
"""
import os
import sys

_HERE = os.path.dirname(os.path.abspath(__file__))          # .../src/rig_phone
_SRC = os.path.dirname(_HERE)                               # .../src
_REPO = os.path.dirname(os.path.dirname(_SRC))              # repo root (E:\rig)
for _p in (_SRC,
           os.path.join(_REPO, "legacy_python", "src"),
           os.path.join(_REPO, "rig pk", "src")):
    if os.path.isdir(_p) and _p not in sys.path:
        sys.path.insert(0, _p)

from rig_phone import client, webrtc_client  # noqa: F401,E402
