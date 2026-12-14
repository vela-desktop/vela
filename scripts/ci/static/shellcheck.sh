#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

# Every tracked shell script, found by its shebang: the updater (which runs
# sudo), the session scripts, CI and packaging helpers. Checks the syntax
# with the script's own shell, then runs ShellCheck at warning level.
set -euo pipefail

shellcheck --version | sed -n 2p
# Match the interpreter after an optional env or env -S prefix.
shell_shebang='^#![[:blank:]]*/([^[:blank:]]*/)?(env[[:blank:]]+(-S[[:blank:]]+)?)?(bash|dash|sh)([[:blank:]]|$)'
# Check Git's exit status before consuming its NUL-delimited output.
files=$(mktemp)
trap 'rm -f "$files"' EXIT
git ls-files -z > "$files"
scripts=()
status=0
while IFS= read -r -d '' file; do
    [[ -f $file ]] || continue
    IFS= read -r shebang < "$file" || [[ -n $shebang ]] || continue
    [[ $shebang =~ $shell_shebang ]] || continue
    scripts+=("$file")
    case ${BASH_REMATCH[4]} in
        bash) bash -n -- "$file" || status=1 ;;
        dash|sh) sh -n -- "$file" || status=1 ;;
    esac
done < "$files"
printf 'Checking %d scripts with ShellCheck\n' "${#scripts[@]}"
if ((${#scripts[@]})); then
    shellcheck -S warning -x -- "${scripts[@]}" || status=1
fi
exit "$status"
