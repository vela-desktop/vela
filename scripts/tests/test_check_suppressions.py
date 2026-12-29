# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

import importlib.util
from pathlib import Path
import unittest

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
            ("a.hpp", "int value; // NOLINT"),
            ("a.h", "// clazy:excludeall=qproperty-without-notify"),
            ("a.cpp", "rand(); // NOSONAR(cpp:S2245)"),
            ("a.qml", "// qmllint disable unqualified\nItem {}"),
            ("a.py", "run() # NOSONAR S8705"),
            ("a.py", "import foo # noqa: E402"),
            ("a.py", 'run(["cppcheck", "--suppress=memleak"])'),
            ("a.py", 'os.environ["ASAN_OPTIONS"] = "detect_leaks=0"'),
            ("a.py", 'env["ASAN_OPTIONS"] = "halt_on_error=1:detect_leaks=0"'),
            ("a.c", "#if defined(__SANITIZE_ADDRESS__)\nreturn 77;\n#endif"),
            ("launcher", "#!/bin/sh\n# shellcheck disable=SC2086\nrun $args"),
            ("a.sh", "checks+=',-clang-analyzer-cplusplus.NewDeleteLeaks'"),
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
                self.assertIn("unreviewed", errors[0])
                self.assertIn("stale", errors[1])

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
