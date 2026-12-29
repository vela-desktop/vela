# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

import importlib.util
from pathlib import Path
import runpy
import unittest
from unittest.mock import Mock

spec = importlib.util.spec_from_file_location("suppressions", Path(__file__).parents[1] / "check-suppressions.py")
m = importlib.util.module_from_spec(spec)
spec.loader.exec_module(m)

SUPP = """{
qt-test
Memcheck:Leak
match-leak-kinds: possible
fun:malloc
fun:qt_test
}
"""


def review(site):
    return dict(sites=[site.key], issue="#496", date="2026-01-01", scope="one test",
                classification="coverage", reason="The allocator is interposed.", evidence="test.cpp")


class Inventory(unittest.TestCase):
    def test_directives_and_options_require_review(self):
        for path, text in [
            ("a.c", "/* cppcheck-suppress memleak */\nf();"),
            ("a.c", "// cppcheck-suppress[nullPointer]\nf();"),
            ("a.c", "// cppcheck-suppress-file[nullPointer]\nf();"),
            ("a.cpp", "/*\nNOLINTBEGIN\n*/\nf();\n/*\nNOLINTEND\n*/"),
            ("a.cpp", 'f(); const char *s = "NOLINT";'),
            ("a.hpp", "int value; // NOLINT"),
            ("a.h", "// clazy:excludeall=qproperty-without-notify"),
            ("a.cpp", "rand(); // NOSONAR(cpp:S2245)"),
            ("a.qml", "// qmllint disable unqualified\nItem {}"),
            ("a.py", "run() # NOSONAR S8705"),
            ("a.py", "import foo # noqa: E402"),
            ("launcher.in", "#!@Python3_EXECUTABLE@\nfrom helper import main  # noqa: E402"),
            ("a.py", 'run(["cppcheck", "--suppress=memleak"])'),
            ("a.py", 'run(["clang-tidy", "--checks", "-clang-analyzer-core.*"])'),
            ("a.py", 'os.environ["ASAN_OPTIONS"] = "detect_leaks=0"'),
            ("a.py", 'env["ASAN_OPTIONS"] = "halt_on_error=1:detect_leaks=0"'),
            ("a.yml", "ASAN_OPTIONS: detect_leaks=no:halt_on_error=1"),
            ("a.c", "#if defined(__SANITIZE_ADDRESS__)\nreturn 77;\n#endif"),
            ("launcher", "#!/bin/sh\n# shellcheck disable=SC2086\nrun $args"),
            ("launcher", "#!/bin/sh\n# shellcheck shell=bash disable=SC2086\nrun $args"),
            ("a.sh", "checks+=',-clang-analyzer-cplusplus.NewDeleteLeaks'"),
            ("a.sh", "clang-tidy --checks '-clang-analyzer-core.*' file.cpp"),
            ("a.sh", "clazy --checks=level0,no-connect-not-normalized"),
            ("a.sh", "cppcheck --suppress=unusedFunction"),
            ("CMakeLists.txt", "target_compile_options(a PRIVATE -fno-sanitize=all)"),
            ("a.cmake", 'set(VALGRIND_OPTS "--child-silent-after-fork=yes")'),
            ("a.cpp", "if (VELA_UNDER_VALGRIND()) return 77;"),
            ("a.c", "if (RUNNING_ON_VALGRIND) return 77;"),
            ("a.supp", SUPP),
        ]:
            with self.subTest(path=path, text=text):
                report, errors = m.inventory(m.scan(path, text), [], set())
                self.assertEqual(len(report), 1)
                self.assertIn("unreviewed", errors[0])

    def test_warning_flags_and_strings_are_not_exemptions(self):
        self.assertEqual(list(m.scan("a.cpp", "Q_UNUSED(foo);")), [])
        self.assertEqual(list(m.scan("a.py", 'print("# NOSONAR")')), [])
        self.assertEqual(list(m.scan("a.sh", 'echo "# shellcheck disable=SC2046"')), [])
        self.assertEqual(list(m.scan("a.yml", "ASAN_OPTIONS: detect_leaks=1:halt_on_error=1")), [])
        self.assertEqual(list(m.scan("a.yml", "group: static-checks-ci")), [])
        self.assertEqual(list(m.scan("a.cmake", "add_compile_options(-Wno-unused-parameter -Wno-error)")), [])

    def test_qml_markers_cover_only_their_own_line_and_the_next(self):
        for marker in ("// motion:", "//motion:custom", "// scroll:custom", "//scroll: mouse"):
            for prefix in ("", "value: 1 "):
                with self.subTest(marker=marker, prefix=prefix):
                    source = f"{prefix}{marker}\n// comment\nx: 1"
                    site, = m.scan("a.qml", source)
                    changed, = m.scan("a.qml", source.replace("// comment", "duration: 500"))
                    outside, = m.scan("a.qml", source.replace("x: 1", "x: 2"))
                    self.assertNotEqual(changed.key, site.key)
                    self.assertEqual(outside.key, site.key)
        self.assertEqual(list(m.scan("a.qml", "// scroll:  ")), [])
        self.assertEqual(list(m.scan("a.cpp", "// motion: custom")), [])

    def test_each_repository_qml_marker_suppresses_a_finding(self):
        for rule in ("motion", "scroll"):
            checker = runpy.run_path(str(m.ROOT / f"scripts/check-qml-{rule}.py"))
            for directory in checker["DIRECTORIES"]:
                for path in (m.ROOT / directory).rglob("*.qml"):
                    text = path.read_text(encoding="utf-8")
                    for marker in checker["EXEMPT"].finditer(text):
                        with self.subTest(path=path, marker=marker[0]):
                            edited = Mock()
                            edited.read_text.return_value = (text[:marker.start()] + marker[0].replace(":", "")
                                                             + text[marker.end():])
                            self.assertTrue(checker["check_file"](edited, str(path)))

    def test_locations_follow_edits_but_duplicates_and_stale_reviews_fail(self):
        text = "call(); // NOLINT(check)\n"
        site, = m.scan("a.cpp", text)

        def run(source):
            return m.inventory(m.scan("a.cpp", source), [review(site)], {"test.cpp"})

        report, errors = run("\n    " + text)
        self.assertEqual(errors, [])
        self.assertEqual(report[0]["line"], 2)
        self.assertEqual(report[0]["evidence"], "test.cpp")
        self.assertIn("unreviewed", run(text * 2)[1][0])
        self.assertIn("stale", run("")[1][0])

    def test_replacing_a_single_target_or_widening_a_scope_fails_at_equal_count(self):
        for path, source, before, after in [
            ("a.sh", 'set -e\n# shellcheck disable=SC2086\nf() {\necho "$args"\n}', '"$args"', "$args"),
            ("a.c", "// cppcheck-suppress-file nullPointer\nint x;\nvoid f() { g(); }", "g()", "h()"),
            ("a.yml", "# shellcheck disable=SC2046\ngcc main.c \\\n$(pkg-config --libs libevdev)", "libevdev", "libevdev) $(other"),
            ("a.sh", 'set -e\n# shellcheck disable=SC2086\nif f $args; then\ng "$args"\nfi', '"$args"', "$args"),
            ("a.sh", 'set -e\n# shellcheck disable=SC2086\nls $glob |\nwhile read -r f; do\ncat "$f"\ndone', '"$f"', "$f"),
            ("a.sh", "clang-tidy -checks \\\n'-clang-analyzer-core.*' file.cpp", "core", "cplusplus"),
            ("a.cpp", "open(name,\nO_EXCL | O_CREAT,\n0666); // NOSONAR(cpp:S2612)", "O_EXCL | ", ""),
            ("a.py", "run(args,  # NOSONAR S6350\n    shell=False)", "False", "True"),
            ("a.py", "paths = (p,\n    q)  # NOSONAR S5443", "(p,", "(r,"),
            ("a.py", 'run(["cppcheck",\n"--suppress=unusedFunction",\n"one.cpp"])', "one.cpp", "two.cpp"),
            ("a.cpp", "if (VELA_UNDER_VALGRIND())\n    QSKIP(\"one\");", 'QSKIP("one")', "return"),
            ("a.cpp", "// NOLINTNEXTLINE(check)\nf();", "f();", "g();"),
            ("a.cpp", "void f() {\nnew Foo;\n} // NOLINT(check)", "Foo", "Bar"),
            ("a.h", "// cppcheck-suppress-begin a\nx;\n// cppcheck-suppress-end a", "x;", "x;\ny;"),
            ("a.c", "#ifndef VELA_TEST_ASAN\nx();\n#endif", "x();", "x();\ny();"),
            ("a.c", "#if defined(__SANITIZE_ADDRESS__)\nreturn 77;\n#endif", "defined", "1 || defined"),
            ("a.c", "#if __has_feature(address_sanitizer)\nreturn 77;\n#endif", "__has", "1 || __has"),
            ("a.h", "#define VELA_UNDER_VALGRIND() 0", "0", "1"),
            ("a.h", "#define VELA_TEST_ASAN 1", "1", "0"),
            ("a.cpp", "bool instrumented()\n{\nreturn false;\n}", "false", "true"),
            ("a.cpp", "if (instrumented()) {\nreturn;\n}", "instrumented", "true || instrumented"),
            ("a.cmake", "if(asan)\nset(VELA_TEST_ASAN ON)\nendif()", "asan", "TRUE"),
            ("a.c", "if (!RUNNING_ON_VALGRIND) {\nif (ok) {\n}\nx();\n}", "x();", "x();\ny();"),
            ("a.qml", "// qmllint disable foo\nx\n// qmllint enable foo", "x", "x\ny"),
            ("a.sh", "cppcheck --suppress='memleak:*/tests/*'", "*/tests/*", "*"),
            ("a.cmake", "set_tests_properties(one PROPERTIES\n ENV --child-silent-after-fork=yes)", "one", "one two"),
            ("a.cmake", "target_compile_options(one PRIVATE\n -fno-sanitize=all)", "one", "two"),
            ("a.supp", SUPP, "fun:qt_test", "...\nfun:qt_test"),
            ("a.supp", SUPP, "possible", "possible,definite"),
        ]:
            with self.subTest(path=path, after=after):
                site, = m.scan(path, source)
                changed = m.scan(path, source.replace(before, after))
                _, errors = m.inventory(changed, [review(site)], {"test.cpp"})
                self.assertEqual(len(errors), 2)
                self.assertIn("unreviewed", errors[0])
                self.assertIn("stale", errors[1])

    def test_shellcheck_function_scope_ends_after_the_complete_definition(self):
        prefix = "#!/bin/bash\nset -e\n# shellcheck disable=SC2086\n"
        for header in ("f() {", "f()\n{", "function f {", "function f() {"):
            with self.subTest(header=header):
                source = (prefix + header + "\n  { echo '}'; }  # }\n"
                          "  cat <<EOF\n}\nEOF\n  echo \"$args\"\n}\necho outside")
                site, = m.scan("a.sh", source)
                edited, = m.scan("a.sh", source.replace('"$args"', "$args"))
                outside, = m.scan("a.sh", source.replace("outside", "other"))
                self.assertNotEqual(site.key, edited.key)
                self.assertEqual(site.key, outside.key)

    def test_shellcheck_includes_redirection_on_the_function_definition(self):
        source = ("set -e\n# shellcheck disable=SC2086\nf() {\n  cat\n} <<EOF\n"
                  "first\nEOF\necho outside")
        site, = m.scan("a.sh", source)
        self.assertTrue(site.match.endswith("first\nEOF"))

    def test_incomplete_shell_function_keeps_the_rest_of_the_file_in_scope(self):
        source = 'set -e\n# shellcheck disable=SC2086\nf() {\n  echo "}"\n  echo $args'
        site, = m.scan("a.sh", source)
        self.assertTrue(site.match.endswith("echo $args"))

    def test_file_and_single_command_directives_have_different_scopes(self):
        for path, directive, source, broad in [
            ("a.c", "// cppcheck-suppress-file[nullPointer]", "int x;\nvoid g() {}", True),
            ("a.c", "// cppcheck-suppress nullPointer", "int x;\nvoid g() {}", False),
            ("a.sh", "#!/bin/sh\n# shellcheck disable=SC2086", "echo $x\ng", True),
            ("a.sh", "#!/bin/sh\nset -e\n# shellcheck disable=SC2086", "echo $x\ng", False),
        ]:
            with self.subTest(directive=directive):
                site, = m.scan(path, directive + "\n" + source)
                edited, = m.scan(path, directive + "\n" + source.replace("g", "h"))
                self.assertEqual(site.key != edited.key, broad)

    def test_nested_blocks_track_the_outer_target_through_its_own_end(self):
        for start, end in [("NOLINTBEGIN", "NOLINTEND"),
                           ("cppcheck-suppress-begin", "cppcheck-suppress-end")]:
            with self.subTest(start=start):
                source = f"// {start}(a)\n// {start}(b)\n// {end}(b)\nf();\n// {end}(a)\ng();"
                if start.startswith("cppcheck"):
                    source = source.replace("(a)", "[a]").replace("(b)", "[b]")
                outer, inner = m.scan("a.cpp", source)
                self.assertIn("f();", outer.match)
                self.assertNotIn("f();", inner.match)
                self.assertNotIn("g();", outer.match)

    def test_review_needs_provenance(self):
        site, = m.scan("a.supp", SUPP)
        for key, value in (("issue", "none"), ("scope", ""), ("reason", " "), ("date", "2026-02-30"),
                           ("classification", "unknown"), ("evidence", "missing.cpp"), ("sites", [])):
            with self.subTest(key=key), self.assertRaises(ValueError):
                m.inventory([site], [review(site) | {key: value}], {"test.cpp"})

    def test_malformed_valgrind_blocks_fail_closed(self):
        for source in [SUPP.rstrip("}\n"), SUPP + "}", "bad", "{\n}"]:
            with self.subTest(source=source), self.assertRaises(ValueError):
                list(m.scan("a.supp", source))
