#!/usr/bin/env python3
"""End-to-end checks for the deflatecmd command line tool."""

from __future__ import annotations

import subprocess
import sys
import tempfile
import zlib
from pathlib import Path

failures = 0


def check(condition: bool, message: str) -> None:
    global failures
    if not condition:
        print(f"FAIL: {message}", file=sys.stderr)
        failures += 1


def run(tool: Path, *args: str) -> subprocess.CompletedProcess[bytes]:
    return subprocess.run([str(tool), *args], capture_output=True, check=False)


def main() -> int:
    if len(sys.argv) != 3:
        print("usage: deflate_tool_test.py <deflatecmd> <data-dir>", file=sys.stderr)
        return 2
    tool = Path(sys.argv[1])
    data_dir = Path(sys.argv[2])

    version = run(tool, "--version")
    check(version.returncode == 0, "version exits 0")
    check(b"deflatecmd" in version.stdout, "version mentions the tool")
    check(run(tool).returncode == 2, "no arguments exit 2")

    payload = (b"Quirewise deflate tool payload.\n" * 200)
    with tempfile.TemporaryDirectory(prefix="deflate-tool-") as temp:
        work = Path(temp)
        source = work / "payload.bin"
        source.write_bytes(payload)

        # zlib round trip through our own encoder.
        encoded = work / "payload.zz"
        result = run(tool, "--encode", "zlib", str(source), str(encoded))
        check(result.returncode == 0, "zlib encode exits 0")
        if result.returncode == 0:
            decoded = work / "payload.out"
            result = run(tool, "--decode", "zlib", str(encoded), str(decoded),
                         "--size", str(len(payload)))
            check(result.returncode == 0, "zlib decode exits 0")
            if result.returncode == 0:
                check(decoded.read_bytes() == payload, "zlib round trip is exact")

            # Our zlib stream must be readable by the reference implementation.
            try:
                reference = zlib.decompress(encoded.read_bytes())
                check(reference == payload, "zlib stream accepted by zlib")
            except zlib.error as error:
                check(False, f"zlib rejected our stream: {error}")

        # raw round trip
        raw = work / "payload.raw"
        result = run(tool, "--encode", "raw", str(source), str(raw))
        check(result.returncode == 0, "raw encode exits 0")
        if result.returncode == 0:
            decoded = work / "payload.rawout"
            result = run(tool, "--decode", "raw", str(raw), str(decoded),
                         "--size", str(len(payload)))
            check(result.returncode == 0, "raw decode exits 0")
            if result.returncode == 0:
                check(decoded.read_bytes() == payload, "raw round trip is exact")
            try:
                reference = zlib.decompress(raw.read_bytes(), -15)
                check(reference == payload, "raw stream accepted by zlib")
            except zlib.error as error:
                check(False, f"zlib rejected our raw stream: {error}")

        # gzip decode of a reference stream
        if (data_dir / "sample.gz").is_file() and (data_dir / "sample.txt").is_file():
            got = work / "sample.out"
            result = run(tool, "--decode", "gzip", str(data_dir / "sample.gz"),
                         str(got), "--size",
                         str((data_dir / "sample.txt").stat().st_size))
            check(result.returncode == 0, "gzip decode exits 0")
            if result.returncode == 0:
                check(got.read_bytes() == (data_dir / "sample.txt").read_bytes(),
                      "gzip decode matches the reference payload")

        # wrong size and garbage
        bogus = work / "bogus.zz"
        bogus.write_bytes(b"not a deflate stream")
        check(
            run(tool, "--decode", "zlib", str(bogus), str(work / "x"), "--size",
                "16").returncode == 4,
            "malformed input exits 4",
        )

    if failures:
        print(f"{failures} deflate tool check(s) failed", file=sys.stderr)
        return 1
    print("deflate tool checks passed")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
