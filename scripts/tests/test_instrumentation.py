# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
import importlib.util
import io
from contextlib import redirect_stdout
from pathlib import Path
import tempfile
import unittest
import xml.etree.ElementTree as ET

spec = importlib.util.spec_from_file_location("instrumentation", Path(__file__).parents[1] / "check-instrumentation.py")
m = importlib.util.module_from_spec(spec)
spec.loader.exec_module(m)


class Instrumentation(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.native = m.SECRETS | {m.NEW, m.DAMAGE, m.RESOURCES, "alloc.helpers"}

    def report(self, names, skipped=(), opener="PASS", filename="tests.xml"):
        suite = ET.Element("testsuite")
        for name in names:
            case = ET.SubElement(suite, "testcase", name=name, status="run")
            if name in skipped:
                case.set("status", "notrun")
                ET.SubElement(case, "skipped")
            if name == "settings-preferences":
                ET.SubElement(case, "system-out").text = f"{opener}   : PreferencesTest::brokenFolderOpener()"
        path = self.root / filename
        ET.ElementTree(suite).write(path)
        return path

    def test_normal_requires_each_test_and_the_qt_subcase(self):
        names = self.native | {"settings-preferences"}
        self.assertEqual(m.check("normal", [self.report(names)]), [])
        for name in names:
            with self.subTest(name=name):
                self.assertTrue(m.check("normal", [self.report(names - {name})]))
                self.assertTrue(m.check("normal", [self.report(names, skipped={name})]))
        self.assertTrue(m.check("normal", [self.report(names, opener="SKIP")]))

    def test_sanitized_reports_are_combined_but_not_substituted(self):
        native = self.native - {m.DAMAGE}
        qt = self.report({"settings-preferences"}, filename="qt.xml")
        report = self.report(native, {m.NEW})
        self.assertEqual(m.check("sanitizers", [report, qt]), [])
        self.assertTrue(m.check("sanitizers", [report, report]))
        self.assertTrue(m.check("sanitizers", [self.report(native, m.SECRETS), qt]))

    def test_memcheck_knows_the_exceptions_and_shows_new_skips(self):
        skips = m.SECRETS | {m.NEW, m.DAMAGE} | m.ENVIRONMENT
        names = self.native | skips
        self.assertEqual(m.check("memcheck", [self.report(names, skips)], "native"), [])
        self.assertTrue(m.check("memcheck", [self.report(names - {m.NEW}, skips)], "native"))
        out = io.StringIO()
        with redirect_stdout(out):
            errors = m.check("memcheck", [self.report(["files-views", "new"], {"new"})], "qt")
        self.assertEqual(errors, ["new: unexpected skip"])
        self.assertIn("skipped new", out.getvalue())
        self.assertTrue(m.check("memcheck", [self.report([])], "notifications"))

    def test_notifications_requires_the_detached_launch_test_for_diagnosis(self):
        name = "shell-searchresults"
        self.assertEqual(m.check("memcheck", [self.report(["files-views"])], "qt"), [])
        self.assertEqual(m.check("memcheck", [self.report([name])], "notifications"), [])
        self.assertEqual(m.check("memcheck", [self.report(["other"])], "notifications"), [f"{name}: missing test"])
        self.assertTrue(m.check("memcheck", [self.report([name], {name})], "notifications"))

    def test_allowed_skips_cannot_hide_failures_or_disabled_tests(self):
        for marker in ("failure", "error", "disabled", "run"):
            with self.subTest(marker=marker):
                path = self.report(self.native, {m.NEW})
                tree = ET.parse(path)
                case = tree.find(f"testcase[@name='{m.NEW}']")
                if marker in {"disabled", "run"}:
                    case.set("status", marker)
                else:
                    ET.SubElement(case, marker)
                tree.write(path)
                self.assertTrue(m.check("memcheck", [path], "native"))

    def test_nested_qt_skip_is_visible(self):
        out = io.StringIO()
        with redirect_stdout(out):
            report = self.report({"settings-preferences", "shell-searchresults"}, opener="SKIP")
            errors = m.check("memcheck", [report], "notifications")
        self.assertEqual(errors, [])
        self.assertIn("skipped PreferencesTest::brokenFolderOpener()", out.getvalue())
