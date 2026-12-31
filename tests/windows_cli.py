"""Black-box CLI checks using a real compiler and one temporary project."""
import json
import os
from pathlib import Path
import subprocess
import tempfile
import time

WINDOWS = os.name == "nt"
NOUR = Path("bin/nour.exe" if WINDOWS else "bin/nour").resolve()
EXE = "hello.exe" if WINDOWS else "hello"
VERBOSE = os.getenv("NOUR_WINDOWS_REPORT") == "1"
MANIFEST = """#include "tools.nour"
Library mathlib = {
    .type = STATIC,
    .sources = { "src/*.c" },
    .public_includes = { "src" },
    .defines = { "OFFSET=2" },
};
Executable hello = {
    .root = "main.c",
    .deps = { &mathlib },
};
Test unit = {
    .sources = { "tests/*.c" },
    .deps = { &mathlib },
    .std = "c11",
};
Project Hello = {
    .version = FIXTURE_VERSION,
    .std = "c17",
    .warnings = 2,
    .targets = { &hello },
};
"""
TOOLS = """#define FIXTURE_VERSION "1.0.0"
Toolchain mingw = { .cc = "gcc", .ar = "ar" };
Toolchain msvc = { .cc = "cl", .ar = "lib.exe" };
"""
MAIN = r"""#include <stdio.h>
#include <string.h>
#include <nour/config.h>
#include "answer.h"
#if __STDC_VERSION__ != 201710L
#error expected the project C17 standard
#endif
#if defined(NOUR_PROFILE_RELEASE) && !defined(NDEBUG)
#error expected NDEBUG in release
#endif
int main(int argc, char **argv) {
    printf("answer=%d version=%s\n", answer(), NOUR_PKG_VERSION);
    if (argc == 2 && !strcmp(argv[1], "fail")) return 41;
    if (argc == 2 && !strcmp(argv[1], "hold")) {
        FILE *started = fopen("started", "w");
        if (!started) return 3;
        fclose(started);
        return getchar() == 'x' ? 0 : 4;
    }
    if (argc > 1) printf("arg=[%s]\n", argv[1]);
    return 0;
}
"""
CASES = """#include <nour/test.h>
#include <nour/config.h>
#include <stdlib.h>
#include <string.h>
#include "answer.h"
#if __STDC_VERSION__ != 201112L
#error expected the test target to override C17 with C11
#endif
#ifdef _WIN32
#include <windows.h>
#endif
TEST(win, pass) { EXPECT_EQ(answer(), 42); }
TEST(win, failure) { EXPECT_EQ(answer(), 1); }
TEST(win, crash) {
#ifdef _WIN32
    SetErrorMode(SEM_NOGPFAULTERRORBOX);
    RaiseException(EXCEPTION_ACCESS_VIOLATION, EXCEPTION_NONCONTINUABLE, 0, NULL);
#else
    _Exit(99);
#endif
}
#ifdef _WIN32
TEST(win, hold) {
    FILE *started = fopen("test-started", "w");
    ASSERT_TRUE(started != NULL);
    fclose(started);
    for (unsigned int i = 0; i < 3000; ++i) {
        FILE *release = fopen("test-release", "r");
        if (release) {
            fclose(release);
            EXPECT_EQ(strcmp(NOUR_PKG_VERSION, "1.0.0"), 0);
            return;
        }
        Sleep(10);
    }
    TEST_FAIL("timed out waiting for the next manifest generation");
}
#endif
"""


def check(root, *args, success=True, env=None, exit_code=None):
    result = subprocess.run([NOUR, *args], cwd=root, capture_output=True, timeout=120, env=env)
    output = (result.stdout + result.stderr).decode("utf-8", errors="replace")
    if VERBOSE:
        print(f"\n$ nour {args!r} [exit {result.returncode}]", flush=True)
        print(output, end="" if output.endswith("\n") else "\n", flush=True)
    if (result.returncode == 0) != success or (
        exit_code is not None and result.returncode != exit_code
    ):
        raise AssertionError((args, result.returncode, output))
    return output


def write(path, text):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(text, encoding="utf-8")


def wait_for_file(process, marker):
    for _ in range(300):
        if marker.exists() or process.poll() is not None:
            break
        time.sleep(0.1)
    assert marker.exists(), marker


def check_live_reload(root, tools):
    # The test command retains its manifest while the test process waits.
    with subprocess.Popen([NOUR, "test", "-f", "win.hold"], cwd=root,
                          stdout=subprocess.PIPE, stderr=subprocess.STDOUT) as old:
        try:
            wait_for_file(old, root / "test-started")
            upgraded = TOOLS.replace("1.0.0", "3.0.0")
            write(tools, upgraded)
            assert "3.0.0" in check(root, "build", "--release")
            write(tools, '#error broken_included_manifest\n')
            assert "broken_included_manifest" in check(root, "build", success=False)
            write(tools, upgraded)
            assert "3.0.0" in check(root, "build", "--release")
        finally:
            write(root / "test-release", "")
            output, _ = old.communicate(timeout=30)
        assert old.returncode == 0 and b"v1.0.0" in output and b"win.hold" in output, output
    write(tools, TOOLS)


def check_locked_output(root):
    with subprocess.Popen([NOUR, "run", "--", "hold"], cwd=root, stdin=subprocess.PIPE,
                          stdout=subprocess.PIPE, stderr=subprocess.STDOUT) as old:
        try:
            wait_for_file(old, root / "started")
            write(root / "main.c", MAIN.replace("return 41", "return 43"))
            output = check(root, "build", success=False)
            assert "locked" in output.lower() or "running" in output.lower(), output
        finally:
            output, _ = old.communicate(b"x", timeout=30)
        assert old.returncode == 0 and b"version=1.0.0" in output, output
    write(root / "main.c", MAIN)
    check(root, "build")


def check_debug_symbols(root, app, *args):
    pdb = app.with_suffix(".pdb")
    symbols = pdb.read_bytes()
    assert symbols and b"hello.pdb\x00" in app.read_bytes(), pdb
    pdb.unlink()
    check(root, "build", *args)
    assert pdb.read_bytes() == symbols, pdb


def exercise(root):
    manifest = root / "project.nour"
    tools = root / "tools.nour"
    header = root / "src/answer.h"
    write(manifest, MANIFEST)
    write(tools, TOOLS)
    write(header, "int answer(void);\n")
    write(root / "src/value.h", "#define BASE 40\n")
    write(root / "src/answer.c", '#include "value.h"\nint answer(void) { return BASE + OFFSET; }\n')
    write(root / "main.c", MAIN)
    write(root / "tests/test_math.c", CASES)

    check(root, "build")
    app = root / "build/debug" / EXE
    assert app.is_file(), app
    assert "answer=42 version=1.0.0" in check(root, "run", "--", "hello")
    arg = 'space "quote" & tail\\'
    assert f"arg=[{arg}]" in check(root, "run", "--", arg)
    assert "41" in check(root, "run", "--", "fail", success=False,
                         exit_code=41 if WINDOWS else None)
    database = json.loads((root / "compile_commands.json").read_text(encoding="utf-8"))
    assert any("main.c" in item["file"] for item in database)
    flags = " ".join(item["command"] for item in database)
    assert ("-Wextra" in flags or "/W3" in flags) and "c17" in flags, flags
    assert check(root, "build").count("cached") >= 2
    if WINDOWS and "/W3" in flags:
        check_debug_symbols(root, app)
    if WINDOWS:
        check_live_reload(root, tools)
        check_locked_output(root)
    write(root / "src/value.h", "#define BASE 41\n")
    output = check(root, "run")
    assert "answer=43" in output and "1 compiled" in output, output
    write(root / "src/value.h", "#define BASE 40\n")
    check(root, "build")
    write(tools, TOOLS.replace("1.0.0", "2.0.0"))
    output = check(root, "run")
    assert "version=2.0.0" in output and "cached" in output, output
    check(root, "build", "--release")
    assert (root / "build/release" / EXE).is_file()
    assert not (root / "build/release/hello.pdb").exists()
    write(tools, "bad C declaration;\n")
    check(root, "build", success=False)
    write(tools, TOOLS)
    check(root, "test", "-f", "win.pass")
    for case in ("failure", "crash"):
        output = check(root, "test", "-f", "win." + case, success=False)
        assert "win." + case in output, output
    write(root / "main.c", "#error deliberate_failure\n")
    assert "deliberate_failure" in check(root, "build", success=False)
    write(root / "main.c", MAIN)
    check(root, "build")
    write(manifest, MANIFEST.replace(".warnings = 2", ".warnings = 4"))
    assert "warnings" in check(root, "build", success=False)
    write(manifest, MANIFEST)
    check(root, "build", success=False, env={**os.environ, "NOUR_CC": "missing-nour-cc"})
    if os.getenv("NOUR_WINDOWS_BOTH"):
        for name in ("mingw", "msvc", "mingw"):
            output = check(root, "run", "--toolchain", name)
            assert "answer=42" in output, output
        assert output.count("cached") >= 2, output
        check_debug_symbols(root, root / "build/msvc/debug/hello.exe", "--toolchain", "msvc")
        if VERBOSE:
            print_tree(root, "Before cleaning the named MinGW toolchain")
        check(root, "clean", "--toolchain", "mingw")
        assert (root / "build/msvc/debug/hello.exe").exists()
        assert not (root / "build/mingw/debug/hello.exe").exists()
        write(manifest, MANIFEST.replace("c17", "gnu11"))
        assert "gnu11" in check(root, "build", "--toolchain", "msvc", success=False)
    leftovers = list(root.rglob("*.exp"))
    assert not leftovers, leftovers


def print_tree(root, heading="Generated project tree"):
    print(f"\n{heading} ({root.name})", flush=True)
    for path in sorted(root.rglob("*")):
        relative = path.relative_to(root)
        detail = "/" if path.is_dir() else f" ({path.stat().st_size:,} bytes)"
        print(f"{'  ' * (len(relative.parts) - 1)}{path.name}{detail}")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="Nour café β ") as directory:
        root = Path(directory)
        try:
            exercise(root)
        finally:
            if VERBOSE:
                print_tree(root)
