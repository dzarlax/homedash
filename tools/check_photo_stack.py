#!/usr/bin/env python3
"""Check compiled photo application ENTRY frames, excluding TLS runtime stack."""
import argparse
from pathlib import Path
import re
import subprocess
from check_internal_memory import find_objdump

PATTERNS = {
    "worker": r"(?:\(anonymous namespace\)::worker_task\(|_ZN\d+_GLOBAL__N_1L11worker_taskE)",
    "processing": r"\(anonymous namespace\)::process_photo_job\(",
    "tick": r"(?:\(anonymous namespace\)::tick\(|_ZN\d+_GLOBAL__N_1L4tickE)",
    "submit": r"(?:\(anonymous namespace\)::submit\(|_ZN\d+_GLOBAL__N_1L6submitE)",
    "context": r"photo_fetch_context\(",
    "manifest": r"photo_fetch_manifest\(",
}
LIMITS = {"worker": 1024, "tick": 1024, "submit": 1024,
          "context": 2048, "manifest": 1024}


def parse_frames(output):
    frames = {}
    for name, amount in re.findall(r"^[0-9a-fA-F]+ <([^\n]+)>:\n[^\n]*\bentry\s+a1,\s*(0x[0-9a-fA-F]+|[0-9]+)\b", output, re.M):
        for key, pattern in PATTERNS.items():
            if re.match(pattern, name):
                frames[key] = max(frames.get(key, 0), int(amount, 0))
    return frames


def check_frames(frames):
    missing = LIMITS.keys() - frames.keys()
    if missing:
        raise ValueError("Missing compiled ENTRY frames: " + ", ".join(sorted(missing)))
    for key, limit in LIMITS.items():
        if frames[key] > limit:
            raise ValueError(f"{key} frame exceeds {limit} bytes: {frames[key]}")
    processing = frames.get("processing", 0)
    if processing > 1024:
        raise ValueError(f"processing frame exceeds 1024 bytes: {processing}")
    combined = frames["worker"] + processing + max(frames["context"], frames["manifest"])
    if combined > 3072:
        raise ValueError(f"Worker plus processing and client exceeds 3072 bytes: {combined}")
    return combined


def main():
    root = Path(__file__).resolve().parents[1]
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", type=Path, default=root / ".pio/build/esp32-s3-touch-lcd-7b")
    parser.add_argument("--objdump", type=Path)
    args = parser.parse_args()
    try:
        objdump = find_objdump(args.objdump)
        if not objdump:
            raise ValueError("Xtensa objdump not found; supply --objdump")
        frames = {}
        for module in ("photo_frame", "photo_frame_client"):
            output = subprocess.check_output([objdump, "-d", "-C", str(args.build / "src" / (module + ".cpp.o"))], text=True, stderr=subprocess.PIPE)
            for key, size in parse_frames(output).items():
                frames[key] = max(frames.get(key, 0), size)
        combined = check_frames(frames)
        print(f"Photo application frames: {frames}; worker + processing + largest client = {combined} bytes (TLS excluded)")
    except (OSError, subprocess.CalledProcessError, ValueError) as exc:
        parser.exit(1, f"Photo stack check failed: {exc}\n")


if __name__ == "__main__":
    main()
