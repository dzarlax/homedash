#!/usr/bin/env python3
"""Check static internal DRAM against a firmware build budget.

A baseline JSON file maps PlatformIO environment names to integer byte totals,
for example {"my-environment": 85740}. Only .dram0.data and .dram0.bss count.
"""
import argparse
import json
from pathlib import Path
import re
import shutil
import subprocess

BASELINES = {"esp32-s3-touch-lcd-7b": 85740,
             "esp32-s3-touch-lcd-7b-brightness-test": 85900}
MIN_SAVING = 28 * 1024
SECTIONS = (".dram0.data", ".dram0.bss")


def parse_sections(output):
    found = {}
    for name, size in re.findall(r"^\s*\d+\s+(\.\S+)\s+([0-9a-fA-F]+)\s", output, re.M):
        if name in SECTIONS:
            if name in found:
                raise ValueError(f"Duplicate section: {name}")
            found[name] = int(size, 16)
    missing = set(SECTIONS) - found.keys()
    if missing:
        raise ValueError("Missing required sections: " + ", ".join(sorted(missing)))
    return found


def check_budget(sections, maximum):
    total = sum(sections[name] for name in SECTIONS)
    if total > maximum:
        raise ValueError(f"Internal DRAM budget exceeded: {total} > {maximum} bytes")
    return total


def find_objdump(explicit):
    if explicit:
        return str(explicit)
    candidate = Path.home() / ".platformio/packages/toolchain-xtensa-esp-elf/bin/xtensa-esp32s3-elf-objdump"
    return str(candidate) if candidate.is_file() else shutil.which("xtensa-esp32s3-elf-objdump")


def main():
    root = Path(__file__).resolve().parents[1]
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", type=Path, default=root / ".pio/build/esp32-s3-touch-lcd-7b")
    parser.add_argument("--objdump", type=Path)
    budget = parser.add_mutually_exclusive_group()
    budget.add_argument("--baseline", type=Path, help="JSON mapping of environment names to baseline bytes")
    budget.add_argument("--max-bytes", type=int, help="explicit maximum instead of a baseline")
    args = parser.parse_args()
    try:
        maximum = args.max_bytes
        if maximum is None:
            baselines = json.loads(args.baseline.read_text()) if args.baseline else BASELINES
            if not isinstance(baselines, dict) or args.build.name not in baselines:
                raise ValueError(f"No baseline for environment {args.build.name}")
            baseline = baselines[args.build.name]
            if type(baseline) is not int or baseline < MIN_SAVING:
                raise ValueError("Baseline must be an integer at least 28 KiB")
            maximum = baseline - MIN_SAVING
        if maximum < 0:
            raise ValueError("Maximum must be nonnegative")
        objdump = find_objdump(args.objdump)
        if not objdump:
            raise ValueError("Xtensa objdump not found; supply --objdump")
        output = subprocess.check_output([objdump, "-h", str(args.build / "firmware.elf")], text=True, stderr=subprocess.PIPE)
        sections = parse_sections(output)
        total = check_budget(sections, maximum)
        print(f"Internal DRAM: {total} bytes (data {sections['.dram0.data']}, bss {sections['.dram0.bss']}); maximum {maximum}")
    except (OSError, subprocess.CalledProcessError, ValueError, json.JSONDecodeError) as exc:
        parser.exit(1, f"Internal DRAM check failed: {exc}\n")


if __name__ == "__main__":
    main()
