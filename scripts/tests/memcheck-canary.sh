#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
#
# Exercise the regular CTest selection, suppressions, exit code and defect
# gate. Keep the intentionally broken fixture out of the product build.
set -euo pipefail
here=$(dirname "$(realpath "$0")")
root="$(realpath "${1:?usage: memcheck-canary.sh BUILD}")/Testing/canary"
mkdir -p "$root"
cat > "$root/CMakeLists.txt" <<'CMAKE'
cmake_minimum_required(VERSION 3.22)
project(vela_memcheck_canary C)
enable_testing()
add_executable(canary canary.c)
add_test(NAME vela-canary COMMAND canary ${CASE})
CMAKE
cat > "$root/canary.c" <<'C'
#include <stdlib.h>
#include <sys/wait.h>
#include <unistd.h>

static void trigger(char mode) {
    unsigned char *p = malloc(1);
    if (!p)
        abort();
    p[0] = 42;
    volatile unsigned char value = p[mode == 'r'];
    (void)value;
    if (mode != 'l')
        free(p);
}

int main(int argc, char **argv) {
    if (argc != 2)
        return 2;
    if (argv[1][0] == 'f') {
        pid_t child = fork();
        if (child == 0) {
            trigger('r');
            _exit(0);
        }
        int status;
        if (child < 0 || waitpid(child, &status, 0) != child || !WIFEXITED(status))
            return 3;
        // A successful parent must not hide a child's invalid access.
        return 0;
    }
    trigger(argv[1][0]);
    return 0;
}
C

check() {
    local dir="$root/$1" status=0
    cmake -S "$root" -B "$dir" -DCMAKE_BUILD_TYPE=Debug -DCASE="$1"
    cmake --build "$dir"
    bash "$here/../memcheck.sh" native "$dir" > "$dir/run.log" 2>&1 || status=$?
    cat "$dir/run.log"
    local log="$dir/Testing/Temporary/MemoryChecker.1.log"
    if [[ $1 == clean ]]; then
        [[ $status == 0 ]]
        grep -F 'ERROR SUMMARY: 0 errors' "$log"
    else
        [[ $status != 0 ]]
        grep -F 'Tests failed or Memcheck reported defects' "$dir/run.log"
        if [[ $1 == fork ]]; then
            grep -E 'test result 0, defects [1-9]' "$dir/run.log"
            grep -E 'PID [0-9]+ reported 1 unsuppressed' "$dir/run.log"
            grep -F 'ERROR SUMMARY: 0 errors' "$log"
        else
            grep -E 'test result -?[1-9][0-9]*, defects [1-9]' "$dir/run.log"
        fi
        grep -F "$2" "$log"
        grep -F 'trigger (canary.c:' "$log"
        grep -F 'ERROR SUMMARY: 1 errors from 1 contexts' "$log"
    fi
}

check clean
check read 'Invalid read of size 1'
check leak '1 bytes in 1 blocks are definitely lost'
check fork 'Invalid read of size 1'
