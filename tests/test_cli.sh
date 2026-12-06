#!/usr/bin/env bash
set -euo pipefail

# ANSI Colors
BOLD="\033[1m"
GREEN="\033[32m"
RED="\033[31m"
GRAY="\033[90m"
RESET="\033[0m"

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
NOUR_BIN="${REPO_ROOT}/bin/nour"

if [[ ! -x "${NOUR_BIN}" ]]; then
    echo -e "${RED}Error: ${NOUR_BIN} not found. Run 'just build' first.${RESET}"
    exit 1
fi

TEMP_DIR=$(mktemp -d /tmp/nour_cli_test_XXXXXX)
trap 'rm -rf "${TEMP_DIR}"' EXIT

PASSED=0
FAILED=0

test_assert() {
    local name="$1"
    local expected_code="$2"
    local cmd="$3"
    local stdout_pattern="${4:-}"
    local stderr_pattern="${5:-}"

    local out_file="${TEMP_DIR}/out.txt"
    local err_file="${TEMP_DIR}/err.txt"

    set +e
    eval "${cmd}" > "${out_file}" 2> "${err_file}"
    local actual_code=$?
    set -e

    local failed=0
    if [[ ${actual_code} -ne ${expected_code} ]]; then
        echo -e "  ${RED}✗ [${name}]${RESET} expected exit code ${expected_code}, got ${actual_code}"
        failed=1
    elif [[ -n "${stdout_pattern}" ]] && ! grep -q "${stdout_pattern}" "${out_file}"; then
        echo -e "  ${RED}✗ [${name}]${RESET} stdout missing pattern: '${stdout_pattern}'"
        failed=1
    elif [[ -n "${stderr_pattern}" ]] && ! grep -q "${stderr_pattern}" "${err_file}"; then
        echo -e "  ${RED}✗ [${name}]${RESET} stderr missing pattern: '${stderr_pattern}'"
        failed=1
    fi

    if [[ ${failed} -eq 0 ]]; then
        echo -e "  ${GREEN}✓${RESET} ${name}"
        PASSED=$((PASSED + 1))
    else
        FAILED=$((FAILED + 1))
    fi
}

echo -e "\n${BOLD}Running Nour CLI End-to-End Test Suite${RESET}\n"

# 1. Help & Version
test_assert "nour --help" 0 "'${NOUR_BIN}' --help" "USAGE"
test_assert "nour -h" 0 "'${NOUR_BIN}' -h" "USAGE"
test_assert "nour help" 0 "'${NOUR_BIN}' help" "USAGE"
test_assert "nour help build" 0 "'${NOUR_BIN}' help build" "build — Compile the project"
test_assert "nour --version" 0 "'${NOUR_BIN}' --version" "nour v0.1.0"
test_assert "nour -V" 0 "'${NOUR_BIN}' -V" "nour v0.1.0"
test_assert "nour -v" 0 "'${NOUR_BIN}' -v" "nour v0.1.0"

# 2. Subcommand Help
test_assert "nour build --help" 0 "'${NOUR_BIN}' build --help" "build — Compile the project"
test_assert "nour run --help" 0 "'${NOUR_BIN}' run --help" "run — Builds then runs"
test_assert "nour gc --help" 0 "'${NOUR_BIN}' gc --help" "gc — "
test_assert "nour clean --help" 0 "'${NOUR_BIN}' clean --help" "clean — Remove build artifacts"
test_assert "nour new --help" 0 "'${NOUR_BIN}' new --help" "new — Create a new project directory"

# 3. Error handling
test_assert "unknown command" 1 "'${NOUR_BIN}' nonexistent_cmd" "" "error: unknown command 'nonexistent_cmd'"
test_assert "unknown flag" 1 "'${NOUR_BIN}' build --bad-flag" "" "error: unknown flag '--bad-flag'"
test_assert "build invalid target" 1 "'${NOUR_BIN}' build --target not_exists" "" "Target 'not_exists' not found in project"
test_assert "run invalid target" 1 "'${NOUR_BIN}' run --target not_exists" "" "Target 'not_exists' not found in project"
test_assert "new without name" 1 "'${NOUR_BIN}' new" "" "requires a project name"
test_assert "new invalid identifier" 1 "'${NOUR_BIN}' new 123-bad" "" "invalid project name"

# 4. Scaffolding with 'new'
NEW_DIR="${TEMP_DIR}/scaffold_test"
mkdir -p "${NEW_DIR}"
test_assert "new project scaffolding" 0 "cd '${NEW_DIR}' && '${NOUR_BIN}' new test_app" "Project 'test_app' created successfully"
test_assert "new project files exist" 0 "test -f '${NEW_DIR}/test_app/project.nour' && test -f '${NEW_DIR}/test_app/src/main.c' && test -f '${NEW_DIR}/test_app/.gitignore' && grep -q '\.nour/' '${NEW_DIR}/test_app/.gitignore'"
test_assert "new duplicate rejection" 1 "cd '${NEW_DIR}' && '${NOUR_BIN}' new test_app" "" "already exists"

# 5. Build, Run, Clean Workflow
test_assert "build new project" 0 "'${NOUR_BIN}' build '${NEW_DIR}/test_app'" "Finished build"
test_assert "build artifact exists" 0 "test -x '${NEW_DIR}/test_app/build/debug/test_app' && test -f '${NEW_DIR}/test_app/.nour/libnour.so'"
test_assert "run project" 0 "'${NOUR_BIN}' run '${NEW_DIR}/test_app'" "Hello, test_app!"
test_assert "rebuild reuses objects" 0 "'${NOUR_BIN}' build '${NEW_DIR}/test_app' >/dev/null && '${NOUR_BIN}' build '${NEW_DIR}/test_app'" "1/1 objects reused"
test_assert "clean project" 0 "'${NOUR_BIN}' clean '${NEW_DIR}/test_app'" "Removed"
test_assert "clean removed build directory" 0 "! test -d '${NEW_DIR}/test_app/build' && ! test -d '${NEW_DIR}/test_app/.nour'"

# 6. Scaffolding with 'init'
INIT_DIR="${TEMP_DIR}/init_test"
mkdir -p "${INIT_DIR}"
test_assert "init current directory" 0 "cd '${INIT_DIR}' && '${NOUR_BIN}' init init_app" "Initialized Nour project"
test_assert "init files exist" 0 "test -f '${INIT_DIR}/project.nour' && test -f '${INIT_DIR}/src/main.c' && test -f '${INIT_DIR}/.gitignore'"
test_assert "init duplicate rejection" 1 "cd '${INIT_DIR}' && '${NOUR_BIN}' init" "" "already exists in current directory"

# 7. Nested mod.nour Multi-file Support
NESTED_DIR="${TEMP_DIR}/nested_test"
mkdir -p "${NESTED_DIR}/core/sub" "${NESTED_DIR}/src"
cat << 'EOF' > "${NESTED_DIR}/core/sub/mod.nour"
Module sub = {
    .sources = { "*.c" },
    .includes = { "." },
};
EOF
cat << 'EOF' > "${NESTED_DIR}/core/sub/sub.c"
int sub_fn(void) { return 42; }
EOF
cat << 'EOF' > "${NESTED_DIR}/core/mod.nour"
#include "sub/mod.nour"
Module core = {
    .sources = { "*.c" },
    .includes = { "." },
    .mods = { &sub },
};
EOF
cat << 'EOF' > "${NESTED_DIR}/core/core.c"
int sub_fn(void);
int core_fn(void) { return sub_fn() * 2; }
EOF
cat << 'EOF' > "${NESTED_DIR}/project.nour"
#include "core/mod.nour"
Executable nested_app = {
    .root = "src/main.c",
    .mods = { &core },
};
Project NestedCLI = {
    .version = "1.0.0",
    .targets = { &nested_app },
};
EOF
cat << 'EOF' > "${NESTED_DIR}/src/main.c"
#include <stdio.h>
int core_fn(void);
int main(void) {
    printf("NESTED_RESULT: %d\n", core_fn());
    return 0;
}
EOF

test_assert "run nested mod.nour project" 0 "'${NOUR_BIN}' run '${NESTED_DIR}'" "NESTED_RESULT: 84"

# Static library archive reuse
LIB_DIR="${TEMP_DIR}/lib_test"
mkdir -p "${LIB_DIR}/src"
# Declarations written on one line.
printf '%s\n' 'Library nums = { .type = STATIC, .sources = { "src/*.c" } };' \
    'Project LibCLI = { .targets = { &nums } };' > "${LIB_DIR}/project.nour"
echo 'int one(void) { return 1; }' > "${LIB_DIR}/src/one.c"

test_assert "first build archives" 0 "'${NOUR_BIN}' build '${LIB_DIR}'" "0/1 objects reused, archived"
test_assert "rebuild reuses archive" 0 "'${NOUR_BIN}' build '${LIB_DIR}'" "1/1 objects reused, reused archive"

# Build, edit, build across a dependency
APP_DIR="${TEMP_DIR}/chain_test"
mkdir -p "${APP_DIR}/lib" "${APP_DIR}/src"
printf '%s\n' 'Library val = {' '    .type = SHARED,' '    .sources = { "lib/*.c" },' '};' \
    'Executable app = {' '    .root = "src/main.c",' '    .deps = { &val },' '};' \
    'Project Chain = {' '    .targets = { &val, &app },' '};' > "${APP_DIR}/project.nour"
echo 'int val(void) { return 1; }' > "${APP_DIR}/lib/val.c"
printf '%s\n' '#include <stdio.h>' 'int val(void);' \
    'int main(void) { printf("VAL=%d\n", val()); return 0; }' > "${APP_DIR}/src/main.c"

test_assert "chain first build links" 0 "'${NOUR_BIN}' build '${APP_DIR}'" "app: 0/1 objects reused, linked"
test_assert "chain rebuild reuses links" 0 "'${NOUR_BIN}' build '${APP_DIR}'" "app: 1/1 objects reused, reused link"
echo 'int val(void) { return 2; }' > "${APP_DIR}/lib/val.c"
test_assert "chain edit relinks dependent" 0 "'${NOUR_BIN}' build '${APP_DIR}'" "app: 1/1 objects reused, linked"
test_assert "chain runs with new library" 0 "'${NOUR_BIN}' run '${APP_DIR}'" "VAL=2"
test_assert "gc removes stale entries" 0 "'${NOUR_BIN}' gc '${APP_DIR}'" "Removed"
test_assert "build after gc reuses everything" 0 "'${NOUR_BIN}' build '${APP_DIR}'" "app: 1/1 objects reused, reused link"
test_assert "gc again removes nothing" 0 "'${NOUR_BIN}' gc '${APP_DIR}'" "Nothing to remove"

# nour test
test_assert "nour test --help" 0 "'${NOUR_BIN}' test --help" "test — Builds every Test"
test_assert "test without tests" 2 "'${NOUR_BIN}' test -C '${APP_DIR}'" "" "declares no tests"

T_DIR="${TEMP_DIR}/test_cmd"
mkdir -p "${T_DIR}/src" "${T_DIR}/tests" "${T_DIR}/data"
printf '%s\n' 'Executable app = {' '    .root = "src/main.c",' '    .sources = { "src/*.c" },' '};' \
    'Test unit = {' '    .sources = { "tests/*.c" },' '    .deps = { &app },' '    .data = "data",' '};' \
    'Project T = {' '    .targets = { &app },' '    .tests = { &unit },' '};' > "${T_DIR}/project.nour"
echo 'int twice(int x) { return 2 * x; }' > "${T_DIR}/src/twice.c"
echo 'int twice(int x); int main(void) { return twice(0); }' > "${T_DIR}/src/main.c"
echo 'hi' > "${T_DIR}/data/note.txt"
printf '%s\n' '#include <nour/test.h>' 'int twice(int x);' \
    'TEST(math, twice) { ASSERT_EQ(twice(2), 4); }' \
    'TEST(math, data) { char *t = test_read_file("note.txt"); ASSERT_STR_EQ(t, "hi\n"); free(t); }' \
    'TEST(math, args) { ASSERT_EQ(nour_test_argc(), 1); ASSERT_STR_EQ(nour_test_argv()[0], "x y"); }' \
    > "${T_DIR}/tests/a_math.c"
printf '%s\n' '#include <nour/test.h>' 'TEST(broken, fails) { EXPECT_EQ(1, 2); }' > "${T_DIR}/tests/b_broken.c"

test_assert "test reports a failure" 1 "'${NOUR_BIN}' test -C '${T_DIR}' -- 'x y'" "1 failed"
test_assert "test shows where it failed" 1 "'${NOUR_BIN}' test -C '${T_DIR}' -- 'x y'" "tests/b_broken.c:2  expected 1 == 2"
test_assert "test filter passes" 0 "'${NOUR_BIN}' test -C '${T_DIR}' -f 'math.t*'" "1 test: 1 passed"
test_assert "test args after --" 0 "'${NOUR_BIN}' test -C '${T_DIR}' -f 'math.*' -- 'x y'" "3 passed"
test_assert "test args missing" 1 "'${NOUR_BIN}' test -C '${T_DIR}' -f 'math.*'" "2 passed, 1 failed"
test_assert "test filter matching nothing" 1 "'${NOUR_BIN}' test -C '${T_DIR}' -f 'nope'" "" "no test matched 'nope'"
test_assert "test --list" 0 "'${NOUR_BIN}' test -C '${T_DIR}' --list" "broken.fails"
test_assert "test --fail-fast" 1 "'${NOUR_BIN}' test -C '${T_DIR}' -j 1 --fail-fast -f 'broken.*'" "1 failed"
test_assert "test named target" 0 "'${NOUR_BIN}' test unit -C '${T_DIR}' -f 'math.data'" "1 passed"
test_assert "test unknown target" 2 "'${NOUR_BIN}' test nope -C '${T_DIR}'" "" "'nope' not found"
test_assert "test plain output" 0 "! (NO_COLOR=1 '${NOUR_BIN}' test -C '${T_DIR}' -- 'x y' || true) | grep -q \$'\\033'"
echo 'int x = ;' > "${T_DIR}/tests/c_bad.c"
test_assert "test build failure" 2 "'${NOUR_BIN}' test -C '${T_DIR}'" "" "error:"
rm "${T_DIR}/tests/c_bad.c"

# Summary
echo -e "\n──────────────────────────────────────────────────────"
if [[ ${FAILED} -eq 0 ]]; then
    echo -e "${GREEN}✓ All ${PASSED} CLI tests passed!${RESET}\n"
    exit 0
else
    echo -e "${RED}✗ ${FAILED} failed, ${PASSED} passed.${RESET}\n"
    exit 1
fi
