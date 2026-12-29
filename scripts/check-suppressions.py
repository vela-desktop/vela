#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
"""Compare analyzer exceptions in tracked files with scripts/suppressions.json.

--list prints the inventory as JSON, including current locations and exact matches.
A site key includes the directive and its target, never its line number. Keep
multiplicity: adding another copy of a reviewed exception still needs review.
"""
import argparse
import ast
from collections import defaultdict
from datetime import date
import hashlib
import io
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tokenize
from typing import NamedTuple

ROOT = Path(__file__).resolve().parents[1]
REGISTER = "scripts/suppressions.json"
SOURCE = {".c", ".h", ".cc", ".cpp", ".cxx", ".hpp", ".hh", ".qml", ".js"}
SCRIPTS = {".sh", ".cmake", ".yml", ".yaml", ".properties"}
CONFIG = {".clang-tidy", ".clang-tidy-ignore", ".qmllint.ini", ".clazy", ".shellcheckrc"}
CLASSIFICATIONS = {"external", "lifetime", "false-positive", "coverage", "lint", "unresolved"}

SONAR = r"NOSONAR\b(?:\([^)]*\)|\s+S\d+)?"
# clang-tidy searches raw source lines, including inside multiline comments.
NOLINT = re.compile(r"\bNOLINT(?:NEXTLINE|BEGIN)?\b(?:\([^)]*\))?")
INLINE = re.compile(
    SONAR + r"|cppcheck-suppress(?!-end)(?:-begin|-file|-macro)?(?:\s+|(?=\[))[^;:/]+"
    r"|clazy:(?:exclude\w*|skip)\S*|qmllint\s+disable\b.*"
)
# check-qml-motion accepts a bare marker. check-qml-scroll requires a reason.
QML = re.compile(r"(?<=//)\s*(?:motion:|scroll:(?=\s*\S))")
PYTHON = re.compile(SONAR + r"|(?i:\bnoqa\b(?:\s*:\s*[A-Z0-9, ]+)?)")
SHELL = re.compile(SONAR + r"|^#\s*shellcheck\s+(?:\S+\s+)*disable=\S+")
# Match the interpreters checked by scripts/ci/static/shellcheck.sh.
SHELL_SHEBANG = re.compile(r"^#![ \t]*/(?:\S*/)?(?:env[ \t]+(?:-S[ \t]+)?)?(?:bash|dash|sh)(?:[ \t]|$)")
INSTRUMENTATION = re.compile(
    r"#\s*define\s+VELA_(?:TEST_ASAN|UNDER_VALGRIND)\b.*"
    r"|#\s*(?:if\w*|elif)\b.*?\b(?:VELA_TEST_ASAN|VELA_UNDER_VALGRIND|__clang_analyzer__|__CPPCHECK__"
    r"|__SANITIZE_\w+__|__has_feature\s*\(\s*\w+_sanitizer\s*\)|__has_include\s*\(<valgrind/valgrind\.h>\)).*"
    r"|\b(?:VELA_UNDER_VALGRIND|RUNNING_ON_VALGRIND|underValgrind|instrumented(?=\s*\())\b"
    r"|\b(?:no_sanitize\w*|disable_sanitizer_instrumentation|__lsan_ignore_object|__lsan_disable|clang::suppress)\b"
    r"|-W(?:no-)?analyzer-[\w-]+"
)
SANITIZER_OPTIONS = re.compile(r"\b(?:detect_leaks=(?:0|false|no)\b|suppressions=[^:'\" ]+)")
OPTIONS = re.compile(
    r"""--suppress(?:ions(?:-list)?|-xml)?=[^\s)]+|-fno-sanitize=[\w,]+|--child-silent-after-fork=yes"""
    r"""|(?<![\w-])--?(?:checks|exclude-header-filter)\b(?:=\S+)?|(?:\bchecks\+?|CLAZY_CHECKS)=\S+"""
    r"""|--(?:disable|errors-for-leak-kinds)=\S+|CTEST_MEMORYCHECK_SUPPRESSIONS_FILE"""
    r"""|QT_ENABLE_REGEXP_JIT=0|QV4_FORCE_INTERPRETER=1|""" + SANITIZER_OPTIONS.pattern +
    r"""|\b(?:SKIP_LINTING|NO_LINT|sonar\.\S*(?:exclusions|ignore)\S*)|if\(NOT VELA_TEST_ASAN\)|\bVELA_TEST_ASAN\b"""
    r"""|--(?:leak-check=no|error-exitcode=0)|-analyzer-disable-checker\S*|-Wno-analyzer-[\w-]+"""
)
BLOCKS = {"NOLINTBEGIN": "NOLINTEND", "cppcheck-suppress-begin": "cppcheck-suppress-end",
          "qmllint disable": "qmllint enable"}


class Site(NamedTuple):
    path: str
    line: int
    check: str
    match: str

    @property
    def key(self):
        digest = hashlib.sha256(self.match.encode()).hexdigest()[:16]
        return f"{self.path} {self.check} {digest}"


def valgrind(path, lines):
    block = None
    for i, line in enumerate(lines, 1):
        if not line or line.startswith("#"):
            continue
        if line == "{" and block is None:
            start, block = i, []
        elif line == "}" and block and len(block) >= 3:
            yield Site(path, start, block[0], " ".join(block))
            block = None
        elif block is None or line in ("{", "}"):
            raise ValueError(f"{path}:{i}: malformed Valgrind suppression")
        else:
            block.append(line)
    if block is not None:
        raise ValueError(f"{path}:{start}: unterminated Valgrind suppression")


def python_tokens(text):
    """Keep the logical statement containing each marker, including continued calls."""
    statement = []
    for token in tokenize.generate_tokens(io.StringIO(text).readline):
        if token.type in (tokenize.INDENT, tokenize.DEDENT):
            continue
        statement.append(token)
        if token.type in (tokenize.NEWLINE, tokenize.ENDMARKER) or (
                token.type == tokenize.NL and statement[0].type in (tokenize.COMMENT, tokenize.NL)):
            for part in statement:
                yield part, statement[0].start[0] - 1, token.start[0]
            statement = []


def shell_command_end(lines, first):
    # Bash can distinguish closing braces from quotes, groups and here-docs.
    # Parse without executing (-n), stop after one command (-t) and echo the
    # lines read (-v). Keep the rest of the file if the boundary is unclear.
    command = lines[first:]
    # A case arm's terminator is only valid inside the enclosing case.
    # Omit it for parsing, but retain the original line in the key.
    command[0] = command[0].removesuffix(";;")
    source = "\n".join(command) + "\n"
    result = subprocess.run(["bash", "-ntv"], input=source, text=True, capture_output=True,
                            env={"PATH": os.environ.get("PATH", os.defpath)})
    if result.returncode or not result.stderr.endswith("\n") or not source.startswith(result.stderr):
        return len(lines) - 1
    return first + result.stderr.count("\n") - 1


def shellcheck_target(text, lines, directive, script):
    # Before the first command, ShellCheck applies the directive to the
    # entire script, even when the first command defines a function.
    if script and all(not line or line.startswith("#") for line in lines[:directive]):
        return text
    first = directive + 1
    while first < len(lines) and (not lines[first] or lines[first].startswith("#")):
        first += 1
    raw = text.splitlines()
    if first == len(lines):
        return "\n".join(raw[directive:])
    last = shell_command_end(raw, first)
    # Keep significant whitespace in multiline commands, including here-docs.
    return "\n".join((raw if last > first else lines)[directive:last + 1])


def scan(path, text):
    lines = [line.strip() for line in text.splitlines()]
    suffix = Path(path).suffix
    if text.startswith("#!"):
        if SHELL_SHEBANG.match(lines[0]):
            suffix = ".sh"
        elif "python" in lines[0].lower():
            suffix = ".py"
    if suffix == ".supp":
        yield from valgrind(path, lines)
        return
    if suffix == ".py":
        # Distinguish comments from fixture text, but include command arguments.
        for token, first, stop in python_tokens(text):
            n = token.start[0]
            if token.type == tokenize.COMMENT:
                for m in PYTHON.finditer(token.string):
                    yield Site(path, n, m[0].strip(), "\n".join(lines[first:stop]))
            elif token.type == tokenize.STRING:
                value = os.fsdecode(ast.literal_eval(token.string))
                if value.startswith("-") and (m := OPTIONS.fullmatch(value)):
                    yield Site(path, n, m[0], "\n".join(lines[first:stop]))
                for option in value.split(":"):
                    if SANITIZER_OPTIONS.fullmatch(option):
                        yield Site(path, n, option, "\n".join(lines[first:stop]))
        return
    source = suffix in SOURCE
    if Path(path).name in CONFIG:
        # Also pin overrides introduced in subdirectories.
        yield Site(path, 1, Path(path).name, text)
        return
    if not (source or suffix in SCRIPTS or path.endswith("CMakeLists.txt") or text.startswith("#!")):
        return
    for i, line in enumerate(lines):
        if source:
            comment = re.search(r"//|/\*|^\*", line)
            markers = list(INLINE.finditer(line, comment.end())) if comment else []
            if suffix not in (".qml", ".js"):
                markers.extend(NOLINT.finditer(line))
            if suffix == ".qml":
                markers.extend(QML.finditer(line))
            if not line.startswith(("//", "/*")):
                markers.extend(INSTRUMENTATION.finditer(line))
        else:
            markers = list(SHELL.finditer(line)) if "#" in line else []
            if not line.startswith("#"):
                markers.extend(OPTIONS.finditer(line))
        for marker in markers:
            check = marker[0].strip()
            if marker.re is SHELL:
                check = check.removeprefix("#").strip()
            if check.startswith(("cppcheck-suppress-file", "clazy:skip", "clazy:excludeall=")):
                yield Site(path, i + 1, check, text)
                continue
            if check.startswith("shellcheck"):
                target = shellcheck_target(text, lines, i, suffix == ".sh" or text.startswith("#!"))
                yield Site(path, i + 1, check, target)
                continue
            first = last = i
            block = next((start for start in BLOCKS if " ".join(check.split()).startswith(start)), None)
            if block:
                depth = 0
                for last in range(i, len(lines)):
                    normalized = " ".join(lines[last].split())
                    depth += normalized.count(block) - normalized.count(BLOCKS[block])
                    if depth <= 0:
                        break
            elif check.startswith("NOSONAR") and source:
                # The mode argument to open() is on the last line of the call.
                depth = 0
                for first in range(i, -1, -1):
                    code = lines[first].split("//", 1)[0]
                    depth += code.count(")") - code.count("(")
                    if depth <= 0:
                        break
            elif (check.startswith("NOLINTNEXTLINE") or check in ("motion:", "scroll:")
                  or (check.startswith("clazy:exclude=") and line.startswith("//"))):
                last += 1
            elif check.startswith("NOLINT") and line.startswith("}"):
                # Leak diagnostics can point at the closing brace. Include the
                # body so the exception cannot follow a different allocation.
                depth = 1
                while first > 0 and depth > 0:
                    first -= 1
                    depth += lines[first].count("}") - lines[first].count("{")
                if lines[first] == "{":
                    while first > 0 and lines[first - 1]:
                        first -= 1
            elif check.startswith("cppcheck-suppress") and line.startswith(("//", "/*")):
                last += 1
                while last < len(lines) and (not lines[last] or lines[last].startswith("//")):
                    last += 1
            elif re.match(r"#\s*(if|elif)", check) or check in (
                    "VELA_UNDER_VALGRIND", "RUNNING_ON_VALGRIND", "underValgrind", "instrumented"):
                begin, stop = ("#if", "#endif") if line.startswith("#") else ("{", "}")
                if begin == "{" and last + 1 < len(lines) and (
                        lines[last + 1] == "{" or re.match(r"if\s*\(.*\)$", line)):
                    last += 1
                depth = int(begin == "#if" or lines[last].endswith("{"))
                while last + 1 < len(lines) and depth > 0:
                    last += 1
                    depth += lines[last].count(begin) - lines[last].count(stop)
            elif check == "if(NOT VELA_TEST_ASAN)":
                while last + 1 < len(lines) and not lines[last].startswith("endif("):
                    last += 1
            elif check.lstrip("-") in ("checks", "exclude-header-filter"):
                # The value may be a separate argument on a continued line.
                last = shell_command_end(text.splitlines(), i)
            elif suffix == ".cmake" or path.endswith("CMakeLists.txt"):
                # Include the target even when the option lives on its own line.
                while first > 0 and not re.match(r"\w+\s*\(", lines[first]):
                    first -= 1
                if check == "VELA_TEST_ASAN" and first and lines[first - 1].startswith("if("):
                    first -= 1
            yield Site(path, i + 1, check, "\n".join(lines[first:last + 1]))


def inventory(sites, reviews, files):
    pending = defaultdict(list)
    if not isinstance(reviews, list):
        raise ValueError(f"{REGISTER}: expected a list of reviews")
    for row in reviews:
        fields = ("scope", "reason", "classification", "evidence", "issue", "date")
        if not isinstance(row, dict) or not all(isinstance(row.get(k), str) and row[k].strip() for k in fields):
            raise ValueError(f"{REGISTER}: incomplete review: {row}")
        if (row["classification"] not in CLASSIFICATIONS or row["evidence"] not in files
                or not re.fullmatch(r"#[1-9]\d*", row["issue"]) or date.fromisoformat(row["date"]) > date.today()):
            raise ValueError(f"{REGISTER}: invalid review: {row}")
        if not isinstance(row.get("sites"), list) or not row["sites"] or not all(isinstance(k, str) for k in row["sites"]):
            raise ValueError(f"{REGISTER}: missing sites: {row}")
        for key in row["sites"]:
            pending[key].append({k: v for k, v in row.items() if k != "sites"})

    report, errors = [], []
    for site in sites:
        review = pending[site.key].pop() if pending[site.key] else {}
        if not review:
            errors.append(f"{site.path}:{site.line}: unreviewed suppression: {site.key}")
        report.append({**review, **site._asdict(), "key": site.key})
    for key, remaining in pending.items():
        if remaining:
            errors.append(f"{REGISTER}: stale review: {key}")
    return report, errors


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--list", action="store_true", help="print the inventory as JSON")
    args = parser.parse_args()
    paths = subprocess.check_output(["git", "ls-files", "-z"], cwd=ROOT).decode().split("\0")
    files = [p for p in paths if p and not (ROOT / p).is_symlink() and (ROOT / p).is_file()]

    def sites():
        for path in files:
            file = ROOT / path
            if (file.suffix not in SOURCE | SCRIPTS | {".py", ".supp"}
                    and file.name not in CONFIG | {"CMakeLists.txt"}):
                with file.open("rb") as stream:
                    if stream.read(2) != b"#!":
                        continue
            yield from scan(path, file.read_text(encoding="utf-8"))

    reviews = json.loads((ROOT / REGISTER).read_text(encoding="utf-8"))
    report, errors = inventory(sites(), reviews, set(files))
    if args.list:
        print(json.dumps(report, indent=2))
    for error in errors:
        print(error, file=sys.stderr)
    if errors:
        return 1
    if not args.list:
        print(f"{len(report)} reviewed analyzer exceptions")
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (OSError, ValueError, tokenize.TokenError) as error:
        sys.exit(str(error))
