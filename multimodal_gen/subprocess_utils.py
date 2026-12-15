"""Pure-stdlib helpers to suppress flashing console windows for Windows child processes."""

from __future__ import annotations

import subprocess
import sys
from typing import TypedDict


class WindowsNoWindowKwargs(TypedDict, total=False):
    """Typed keyword arguments dict for ``subprocess.run`` / ``subprocess.Popen``."""

    creationflags: int


def windows_no_window_kwargs() -> WindowsNoWindowKwargs:
    """Return ``{"creationflags": CREATE_NO_WINDOW}`` on Windows, else ``{}``."""
    if sys.platform == "win32" and hasattr(subprocess, "CREATE_NO_WINDOW"):
        return {"creationflags": int(getattr(subprocess, "CREATE_NO_WINDOW"))}
    return {}


def merge_no_window_flags(creationflags: int = 0) -> int:
    """OR ``CREATE_NO_WINDOW`` into ``creationflags`` on Windows, preserving existing flags."""
    flags = int(creationflags)
    if sys.platform == "win32" and hasattr(subprocess, "CREATE_NO_WINDOW"):
        flags |= int(getattr(subprocess, "CREATE_NO_WINDOW"))
    return flags
