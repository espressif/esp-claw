#!/usr/bin/env python3
"""Board-local pinned tools. Setup never touches a device; writes remain explicit."""
from pathlib import Path
import json
import subprocess
import sys

BOARD = Path(__file__).resolve().parent
APP = BOARD.parents[2]
UTILS = BOARD / ".deps/esp-mosaico-utils"
HOST_PYTHON = BOARD / ".deps/host-env/bin/python"
LOCK = json.loads((BOARD / "utils.lock.json").read_text())


def check_utils():
    if not (UTILS / ".git").exists():
        raise SystemExit("Run this board's mosaico.py setup first")
    revision = subprocess.check_output(["git", "-C", str(UTILS), "rev-parse", "HEAD"], text=True).strip()
    if revision != LOCK["commit"]:
        raise SystemExit("Utils revision mismatch; expected " + LOCK["commit"])


def setup():
    if not UTILS.exists():
        UTILS.parent.mkdir(parents=True, exist_ok=True)
        subprocess.run(["git", "clone", "--no-checkout", LOCK["url"], str(UTILS)], check=True)
        subprocess.run(["git", "-C", str(UTILS), "checkout", "--detach", LOCK["commit"]], check=True)
    check_utils()
    if not HOST_PYTHON.exists():
        subprocess.run([sys.executable, "-m", "venv", str(HOST_PYTHON.parent.parent)], check=True)
    subprocess.run([str(HOST_PYTHON), "-m", "pip", "install", "-r",
                    str(UTILS / "ESP-Iris/components/esp_iris/tools/requirements.txt")], check=True)
    print("Mosaico dependencies ready; no device was accessed")


def main():
    args = sys.argv[1:]
    if args == ["setup"]:
        setup()
        return 0
    check_utils()
    if args and args[0] == "check-build":
        build = Path(args[1]) if len(args) > 1 else APP / "build"
        return subprocess.call([sys.executable, str(BOARD / "tools/check_build.py"), str(build)])
    if not HOST_PYTHON.exists():
        raise SystemExit("Run this board's mosaico.py setup to prepare host dependencies")
    # Workspace is selected explicitly, so calling from another cwd cannot
    # accidentally select a different product or download a second Iris copy.
    command = [str(HOST_PYTHON), str(UTILS / "mosaico-tools/mosaico.py"),
               "--workspace", str(BOARD), *args]
    return subprocess.call(command)


if __name__ == "__main__":
    raise SystemExit(main())
