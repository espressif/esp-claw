#!/usr/bin/env python3
"""Collect the board's read-only task table and on-demand stack snapshot over Iris."""
from __future__ import annotations

import argparse
import base64
import hashlib
import json
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
import time

BOARD = Path(__file__).resolve().parents[1]
APP = BOARD.parents[2]
SERVICE = "0x434c"


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--device-id", required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--elf", type=Path, required=True)
    parser.add_argument("--addr2line", default=shutil.which("riscv32-esp-elf-addr2line"))
    parser.add_argument("--tasks-only", action="store_true")
    args = parser.parse_args()
    if not args.tasks_only and not args.addr2line:
        parser.error("Export ESP-IDF or supply --addr2line")
    args.output.mkdir(parents=True, exist_ok=True)
    wrapper = BOARD / "mosaico.py"

    def command(*parts: str) -> dict:
        result = subprocess.run([sys.executable, str(wrapper), "--json", "iris", *parts,
                                 "--device-id", args.device_id], cwd=APP, capture_output=True,
                                text=True, timeout=25, check=False)
        if result.returncode:
            raise RuntimeError(result.stdout + result.stderr)
        return json.loads(result.stdout)

    def rpc(method: int, payload: bytes = b"") -> bytes:
        reply = command("rpc", SERVICE, str(method), "--payload-hex", payload.hex(), "--deadline-ms", "15000")
        data = reply["response"].get("payload_base64")
        if not isinstance(data, str):
            raise RuntimeError("RPC did not return a confirmed payload")
        return base64.b64decode(data, validate=True)

    def status() -> dict:
        return command("device-status")["device"]

    initial = status()
    digest = hashlib.sha256(args.elf.read_bytes()).hexdigest()
    if initial["firmware_sha256"] != digest:
        raise RuntimeError("The supplied ELF does not match the device firmware; refusing incorrect symbolization")
    (args.output / "device-before.json").write_text(json.dumps(initial, indent=2) + "\n")
    tasks: dict[int, dict] = {}
    offset = 0
    generation = 0
    for _ in range(16):
        page = json.loads(rpc(2, struct.pack("<II", offset, generation)))
        generation = page["snapshot"]
        for task in page["tasks"]:
            tasks[task["id"]] = task
        offset = page["next"]
        if not offset:
            break
    else:
        raise RuntimeError("Task pagination exceeded its bound")
    snapshot = {"boot_id": initial["boot_id"], "firmware_sha256": digest,
                "total_reported": page["total"], "tasks": sorted(tasks.values(), key=lambda task: task["id"])}
    (args.output / "tasks.json").write_text(json.dumps(snapshot, indent=2) + "\n")
    print(f"Saved {len(tasks)} tasks to {args.output / 'tasks.json'}", flush=True)
    if len(tasks) != page["total"]:
        print("Task membership changed during collection; stack names provide the coherent all-task snapshot", file=sys.stderr)
    if not args.tasks_only:
        capture = json.loads(rpc(3, b"capture"))
        deadline = time.monotonic() + 10
        while capture["busy"]:
            if time.monotonic() >= deadline:
                (args.output / "stacks.json").write_text(json.dumps(capture, indent=2) + "\n")
                raise RuntimeError("Stack capture is still busy; task evidence saved, device not reset")
            time.sleep(0.1)
            capture = json.loads(rpc(3))
        (args.output / "stacks.json").write_text(json.dumps(capture, indent=2) + "\n")
        if capture["error"]:
            raise RuntimeError(f"SDK backtrace capture failed: {capture['error']}")
        data = bytearray()
        while len(data) < capture["bytes"]:
            chunk = rpc(4, struct.pack("<II", capture["generation"], len(data)))
            if not chunk or len(data) + len(chunk) > capture["bytes"]:
                raise RuntimeError("Invalid stack snapshot chunk")
            data.extend(chunk)
        text = data.decode("utf-8", errors="replace")
        (args.output / "stacks.txt").write_text(text)
        # Preserve raw evidence before releasing the device's temporary internal RAM.
        rpc(3, b"release")
        addresses = list(dict.fromkeys(re.findall(r"0x([0-9a-fA-F]{8}):0x[0-9a-fA-F]{8}", text)))
        if not addresses:
            raise RuntimeError("Stack snapshot contains no PC/SP pairs")
        decoded = subprocess.run([args.addr2line, "-a", "-p", "-f", "-C", "-e", str(args.elf),
                                  *["0x" + address for address in addresses]], check=True,
                                 capture_output=True, text=True)
        (args.output / "symbols.txt").write_text(decoded.stdout)
        print(f"Saved {len(data)} stack bytes and {len(addresses)} symbolized addresses", flush=True)
        if capture["truncated"]:
            print(f"Snapshot reached its capture bound ({capture['bytes']} bytes); stacks.json marks it truncated",
                  file=sys.stderr)
    final = status()
    (args.output / "device-after.json").write_text(json.dumps(final, indent=2) + "\n")
    if final["boot_id"] != initial["boot_id"]:
        raise RuntimeError("Device rebooted during collection; snapshots have different Boot IDs")
    print("Collection completed without resetting the device", flush=True)
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except (OSError, ValueError, KeyError, RuntimeError, subprocess.SubprocessError) as error:
        print(f"Diagnostics failed: {error}", file=sys.stderr)
        raise SystemExit(1)
