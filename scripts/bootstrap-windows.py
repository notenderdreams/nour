"""Build the native x64 CLI with MinGW-w64 GCC, without a shell or xxd."""

from pathlib import Path
import os
import subprocess

os.chdir(Path(__file__).resolve().parents[1])
Path("bin").mkdir(exist_ok=True)
config = Path(".nour/nour/config.h")
config.parent.mkdir(parents=True, exist_ok=True)
config.write_text("""#pragma once
#define NOUR_PKG_NAME "nour"
#define NOUR_PKG_VERSION "0.1.0"
#define NOUR_PKG_VERSION_MAJOR 0
#define NOUR_PKG_VERSION_MINOR 1
#define NOUR_PKG_VERSION_PATCH 0
#define NOUR_TARGET_NAME "nour"
#define NOUR_PROFILE_DEBUG 1
""", encoding="ascii")

with Path("nour-core/nour_header.h").open("w", encoding="ascii") as out:
    for header in ("include/nour.h", "include/nour/test.h"):
        name = header.replace("/", "_").replace(".", "_")
        data = Path(header).read_bytes().replace(b"\r\n", b"\n")
        print("unsigned char", name, "[] = {", file=out)
        for i in range(0, len(data), 16):
            print(", ".join(map(str, data[i:i+16])) + ",", file=out)
        print("};", file=out)
        print(f"unsigned int {name}_len = {len(data)};", file=out)

folders = ("nour-core", "nour-cli", "nour-lsp", "third_party/blake3")
sources = sorted(str(p) for folder in folders for p in Path(folder).glob("*.c"))
subprocess.run([
    "gcc", "-std=c11", "-O2", "-Wall", "-Wextra", "-municode", "-static", "-I.", "-I.nour",
    "-Iinclude", *("-I" + folder for folder in folders),
    "-DBLAKE3_NO_SSE2", "-DBLAKE3_NO_SSE41", "-DBLAKE3_NO_AVX2",
    "-DBLAKE3_NO_AVX512", "-DBLAKE3_USE_NEON=0",
    *sources, "-o", "bin/nour.exe",
], check=True)
