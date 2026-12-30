#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
#
# One CPU lane's tests (docs/ci-lanes.md) under Valgrind Memcheck, from a
# configured, built tree: check build-tree executables, including those
# using qt-test-xdg.sh. Other launchers such as dbus-run-session need a
# separate harness. Fail on any failed test or Memcheck defect.
#
#   memcheck.sh native|qt|notifications BUILD [--split|--diagnose]
#
# Memcheck's logs stay in BUILD/Testing/Temporary/MemoryChecker.*.log.
set -euo pipefail

if [[ $# -lt 2 || $# -gt 3 || ( $# == 3 && $3 != --split && $3 != --diagnose ) ||
      ! $1 =~ ^(native|qt|notifications)$ ]]; then
    echo "usage: $0 native|qt|notifications BUILD [--split|--diagnose]" >&2
    exit 2
fi
lane=$1
build=$(realpath "$2")
here=$(dirname "$(realpath "$0")")

results="$build/Testing/memcheck-$lane.xml"
supp="$here/valgrind.supp"
options="--error-exitcode=99"
report_args=()
gate=ON
if [[ ${3:-} == --diagnose ]]; then
    # Keep CTest's logs separate even if both dashboards start in the same minute.
    listing=$(python3 "$here/memcheck-report.py" "$results" --targets)
    if [[ -z $listing ]]; then
        echo "No diagnostic targets in $lane"
        exit 0
    fi
    original=$build
    build="$build/Testing/diagnose-$lane"
    mkdir -p "$build"
    echo "subdirs(\"$original\")" > "$build/CTestTestfile.cmake"
    results="$build/Testing/memcheck-$lane.xml"
    # Command-line options override VALGRIND_OPTS on shell-searchresults.
    options="--error-exitcode=0 --child-silent-after-fork=no"
    report_args=(--diagnose)
    supp=
    gate=OFF
else
    listing=$(python3 "$here/ci-lanes.py" memcheck "$build" --lane "$lane" "${@:3}" --with-programs)
fi
regex=$(cut -f1 <<< "$listing" |
    python3 -c 'import re, sys
print("^(" + "|".join(re.escape(name) for name in sys.stdin.read().splitlines()) + ")$")')

# Memcheck reads each library's debug information through debuginfod, and
# every test process would download the same files at once: fetch them first.
if [[ -n ${DEBUGINFOD_URLS:-} ]]; then
    # Keep the prefetched symbols available after the XDG launcher changes HOME.
    export DEBUGINFOD_CACHE_PATH="${DEBUGINFOD_CACHE_PATH:-${XDG_CACHE_HOME:-$HOME/.cache}/debuginfod_client}"
    cut -sf2- <<< "$listing" | sort -u | xargs -r -d '\n' ldd |
        awk '$3 ~ /^\// { print $3 }' | sort -u |
        xargs -r -P 8 -n 1 debuginfod-find debuginfo > /dev/null 2>&1 || true
fi

# Code generated at run time has no symbols, and PCRE2's reads whole vectors
# past the end of a string: QRegularExpression and QML interpret instead.
export QT_ENABLE_REGEXP_JIT=0 QV4_FORCE_INTERPRETER=1

checker=$(command -v valgrind)
if [[ $lane == qt || $lane == notifications ]]; then
    checker="$here/valgrind-ctest.sh"
fi
script="$build/memcheck-$lane.cmake"
cat > "$script" <<CMAKE
if("\$ENV{VELA_MEMCHECK_REGEX}" STREQUAL "")
    message(FATAL_ERROR "Refusing to run Memcheck without a test selection")
endif()
set(CTEST_SOURCE_DIRECTORY "$(dirname "$here")")
set(CTEST_BINARY_DIRECTORY "$build")
set(CTEST_MEMORYCHECK_TYPE Valgrind)
set(CTEST_MEMORYCHECK_COMMAND "$checker")
set(CTEST_MEMORYCHECK_SUPPRESSIONS_FILE "$supp")
set(CTEST_MEMORYCHECK_COMMAND_OPTIONS "--tool=memcheck --leak-check=full --show-leak-kinds=definite,possible --errors-for-leak-kinds=definite,possible --track-origins=yes --num-callers=40 -s $options")
# Tests without a TIMEOUT of their own; the declared ones are scaled at
# configure time (VELA_TEST_TIMEOUT_SCALE).
set(CTEST_TEST_TIMEOUT 900)
ctest_start(Experimental QUIET)
ctest_memcheck(INCLUDE "\$ENV{VELA_MEMCHECK_REGEX}" PARALLEL_LEVEL $(nproc)
    OUTPUT_JUNIT "$results" RETURN_VALUE result DEFECT_COUNT defects)
message(STATUS "Memcheck ($lane): test result \${result}, defects \${defects}")
if(NOT result EQUAL 0 OR ($gate AND NOT defects EQUAL 0))
    message(FATAL_ERROR "Tests failed or Memcheck reported defects")
endif()
CMAKE
status=0
VELA_MEMCHECK_REGEX=$regex ctest -S "$script" -V || status=$?
cut -f1 <<< "$listing" | python3 "$here/memcheck-report.py" "$results" "${report_args[@]}"
exit "$status"
