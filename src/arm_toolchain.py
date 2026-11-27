"""Resolve the ARM GNU toolchain from an explicit bin directory or PATH."""
import os
import shutil
from pathlib import Path


def arm_tool(name):
    command = f"arm-none-eabi-{name}"
    directory = os.environ.get("ZVC_ARM_TOOLCHAIN")
    path = str(Path(directory).expanduser()) if directory else None
    resolved = shutil.which(command, path=path)
    if resolved is None:
        raise SystemExit(
            f"Cannot find {command}. Set ZVC_ARM_TOOLCHAIN to the toolchain bin "
            "directory or put it on PATH."
        )
    return Path(resolved).resolve()
