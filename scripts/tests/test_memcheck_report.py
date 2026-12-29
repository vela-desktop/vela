# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
import importlib.util
from pathlib import Path
import tempfile
import unittest
import xml.etree.ElementTree as ET

spec = importlib.util.spec_from_file_location("report", Path(__file__).parents[1] / "memcheck-report.py")
m = importlib.util.module_from_spec(spec)
spec.loader.exec_module(m)

CLEAN = """==12== Memcheck, a memory error detector
==12== ERROR SUMMARY: 0 errors from 0 contexts (suppressed: 0 from 0)
"""
CHILD = "==23== ERROR SUMMARY: 1 errors from 1 contexts (suppressed: 0 from 0)\n"
PARENT_USE = CLEAN.replace("suppressed: 0 from 0", "suppressed: 1 from 1")
CHILD_USE = "==23== ERROR SUMMARY: 0 errors from 0 contexts (suppressed: 2 from 1)\n"
USED = PARENT_USE + CHILD_USE + """--12-- used_suppression:   1 sample /my source/valgrind.supp:42 suppressed: 16 bytes in 1 blocks
--23-- used_suppression:   2 sample /my source/valgrind.supp:42
""" + CHILD_USE


class MemcheckReport(unittest.TestCase):
    def setUp(self):
        root = tempfile.TemporaryDirectory()
        self.addCleanup(root.cleanup)
        self.xml = Path(root.name) / "memcheck.xml"

    def write(self, cases):
        suite = ET.Element("testsuite")
        for name, log in cases.items():
            case = ET.SubElement(suite, "testcase", name=name)
            ET.SubElement(case, "system-out").text = log
        ET.ElementTree(suite).write(self.xml)

    def test_selects_only_project_rules_and_the_detached_launch_test(self):
        cases = {"clean": CLEAN, "affected": USED,
                 "system": PARENT_USE + "--12-- used_suppression: 1 sample /usr/lib/valgrind/default.supp:2",
                 "shell-searchresults": CLEAN}
        self.write(cases)
        self.assertEqual(list(m.targets(self.xml)), ["affected", "shell-searchresults"])
        m.report(self.xml, set(cases), False, {"sample": ["affected"]})
        self.assertIn("affected\t12\t12,23\tsample\t3\n", self.xml.with_suffix(".tsv").read_text())

    def test_new_rule_or_same_rule_on_another_test_fails(self):
        self.write({"new": USED})
        for allowed in ({}, {"sample": ["known"]}):
            with self.assertRaisesRegex(ValueError, "new: sample"):
                m.report(self.xml, {"new"}, False, allowed)

    def test_suppression_location_requires_a_complete_line_number(self):
        record = "--12-- used_suppression: 1 sample /my source:dir/valgrind.supp:"
        counts, _, _ = m.parse_log(PARENT_USE + record + "42 suppressed: 16 bytes in 1 blocks")
        self.assertEqual(counts, {("12", "sample"): 1})
        for suffix in ("", "42other", "42:bad"):
            with self.subTest(suffix=suffix), self.assertRaisesRegex(ValueError, "unrecognised suppression"):
                m.parse_log(PARENT_USE + record + suffix)

    def test_definitely_lost_glib_queue_is_allowed_only_in_a_forked_child(self):
        rule = "glib-thread-default-contexts-in-tls"
        line = f"--23-- used_suppression: 1 {rule} /src/scripts/valgrind.supp:82"
        self.write({"known": CLEAN + CHILD_USE.replace("suppressed: 2", "suppressed: 1") + line})
        m.report(self.xml, {"known"}, False, {rule: ["known"]})
        self.write({"known": PARENT_USE + CHILD + line.replace("--23--", "--12--")})
        with self.assertRaisesRegex(ValueError, "outside a forked child"):
            m.report(self.xml, {"known"}, False, {rule: ["known"]})
        self.assertEqual(list(m.targets(self.xml)), ["known"])

    def test_leak_limits_apply_to_each_process_independently(self):
        def child(pid, count, rule):
            return (f"=={pid}== ERROR SUMMARY: 0 errors from 0 contexts (suppressed: {count} from {count})\n"
                    f"--{pid}-- used_suppression: {count} {rule} /src/scripts/valgrind.supp:42\n")

        for rule, limit in (("glib-thread-default-contexts-in-tls", 1),
                            ("glibc-search-scopes-queued-at-exit", 1),
                            ("librsvg-servo-arc-interior-pointers", 4)):
            with self.subTest(rule=rule):
                allowed = {rule: ["known"]}
                self.write({"known": CLEAN + child(23, limit, rule) + child(24, limit, rule)})
                m.report(self.xml, {"known"}, False, allowed)
                self.write({"known": CLEAN + child(23, limit + 1, rule)})
                with self.assertRaisesRegex(ValueError, f"PID 23 .*limit {limit}"):
                    m.report(self.xml, {"known"}, False, allowed)

    def test_diagnosis_accepts_findings_but_requires_child_logs_and_no_project_rules(self):
        name = "shell-searchresults"
        second = CHILD.replace("==23==", "==24==")
        self.write({name: CLEAN + CHILD + second})
        m.report(self.xml, {name}, True, {})
        for log in (CLEAN, CLEAN + CHILD, CLEAN + CHILD + CHILD, USED + second, CHILD, ""):
            self.write({name: log})
            with self.assertRaises(ValueError):
                m.report(self.xml, {name}, True, {})

    def test_forked_process_cannot_lose_its_final_summary(self):
        for summary in ("HEAP", "LEAK"):
            log = CLEAN + f"==23== {summary} SUMMARY:\n"
            with self.subTest(summary=summary), self.assertRaisesRegex(ValueError, "missing Memcheck"):
                m.parse_log(log)
            self.assertEqual(m.parse_log(log + CHILD)[2], {"12": 0, "23": 1})

    def test_child_diagnostic_before_exit_requires_its_own_summary(self):
        warning = "==23== Warning: invalid file descriptor -1 in syscall close()\n"
        # A child which execs can emit warnings before leaving Valgrind.
        self.assertEqual(m.parse_log(CLEAN + warning)[2], {"12": 0})
        for diagnostic in ("Invalid read of size 4\n==23==    at 0x401234: trigger (canary.c:10)",
                           "Syscall param waitid(infop) points to unaddressable byte(s)",
                           "Conditional jump or move depends on uninitialised value(s)",
                           "ERROR SUMMARY: 1 errors from"):
            log = CLEAN + f"==23== {diagnostic}\n"
            with self.subTest(diagnostic=diagnostic), self.assertRaisesRegex(ValueError, "missing Memcheck .*PID 23"):
                m.parse_log(log)
        # A warning does not excuse a later error in the same process.
        log = CLEAN + warning + "==23== Invalid write of size 1\n"
        with self.assertRaisesRegex(ValueError, "missing Memcheck .*PID 23"):
            m.parse_log(log + CHILD.replace("==23==", "==24=="))
        self.assertEqual(m.parse_log(log + CHILD)[2], {"12": 0, "23": 1})

    def test_child_error_fails_standard_gate_even_if_parent_is_clean(self):
        self.write({"fork": CLEAN + CHILD})
        with self.assertRaisesRegex(ValueError, "PID 23 reported 1"):
            m.report(self.xml, {"fork"}, False, {})
        self.write({"fork": CHILD})
        with self.assertRaisesRegex(ValueError, "missing Memcheck log"):
            list(m.targets(self.xml))

    def test_missing_results_and_lost_usage_records_are_errors(self):
        self.write({"one": CLEAN})
        with self.assertRaises(ValueError):
            m.report(self.xml, {"one", "two"}, False, {})
        lost_child = "\n".join(line for line in USED.splitlines() if not line.startswith("--23--"))
        for log in (PARENT_USE, CLEAN + "used_suppression: ???", lost_child):
            with self.assertRaises(ValueError):
                m.parse_log(log)
