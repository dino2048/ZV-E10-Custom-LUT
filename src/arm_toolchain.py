"""Resolve the ARM GNU toolchain from an explicit bin directory or PATH."""
import os
import shutil
import subprocess
from pathlib import Path

EXPECTED_GCC_VENDOR = "xPack GNU Arm Embedded GCC"
EXPECTED_GCC_VERSION = "15.2.1"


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


def arm_gcc_version_line():
    out = subprocess.check_output([str(arm_tool("gcc")), "--version"], text=True)
    return out.splitlines()[0].strip() if out else ""


def reproducible_env():
    env = os.environ.copy()
    env["LC_ALL"] = "C"
    env["LANG"] = "C"
    env["TZ"] = "UTC"
    env["SOURCE_DATE_EPOCH"] = "0"
    return env
