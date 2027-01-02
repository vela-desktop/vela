# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

"""Real checkpoint/export I/O; all account, session and hardware work mocked."""

import contextlib
import copy
import io
import os
from pathlib import Path
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import patch

from vela_bench import BenchError
from vela_bench.archive import append_event, atomic_json, read_events, read_json
from vela_bench.campaign import (
    blocks_for,
    condition_identity,
    execute,
    export_campaign,
    export_campaign_as_operator,
    freeze_conditions,
    inspect_campaign,
    latest,
    read_export,
)
from vela_bench.host import Layout
from vela_bench.qualification import P0_INSTRUMENTS


class CalibrationCampaign(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.addCleanup(self.temporary.cleanup)
        self.layout = Layout(Path(self.temporary.name))
        (self.layout.base / "pilots").mkdir(parents=True)
        self.setup = {"account_tag": "tag", "uid": 1001,
                      "files": {str(self.layout.helper.parent / name): "fixture" for name in P0_INSTRUMENTS}}
        patch("vela_bench.campaign.require_uinput").start()
        self.snapshot = {"profile": {"primary": "DP-1", "mode": {"width": 1920, "height": 1080, "refresh_mhz": 60000}},
                         "brightness": {"backend": "fixture", "connector": "card1-DP-1", "maximum": 100, "edid_sha256": "edid"},
                         "power_sources": {}}
        self.context = {"targets": {"vela": {}, "plasma": {}}}
        self.calls, self.fail_plasma = [], True
        self.addCleanup(patch.stopall)
        patch("vela_bench.campaign.trusted").start()
        patch("vela_bench.campaign.load_setup", return_value=self.setup).start()
        patch("vela_bench.campaign.require_workers_stopped").start()
        patch("vela_bench.campaign.context", side_effect=lambda *args: copy.deepcopy(self.context)).start()
        patch("vela_bench.pilot.resolve_targets", return_value={"vela": {}, "plasma": {}}).start()
        patch("vela_bench.pilot.tty_preconditions").start()
        self.begin = patch("vela_bench.pilot.begin", side_effect=self.fake_begin).start()
        patch("vela_bench.campaign.audit_pilot", return_value={"status": "passed", "calibration": {
            "input": {"session_accounting": {"cpu_usage_begin_usec": 100, "cpu_usage_end_usec": 200},
                      "metrics": {"actions": 20, "injection_to_presentation_upper_ms": {"p50": 5}}}}}).start()

    def test_export_reaudits_lifecycle_and_rejects_rehashed_qualification_or_selection(self):
        from vela_bench.discovery import file_hash

        self.fail_plasma = False
        self.assertEqual(self.campaign(), 0)
        data = latest(self.layout)
        directory = export_campaign(self.layout.path("review-export"), data, self.layout)
        self.assertEqual(read_export(directory), data)
        with patch("vela_bench.campaign.audit_pilot", return_value={"status": "failed", "checks": {"successful_run": False}}):
            with self.assertRaisesRegex(BenchError, "lifecycle acceptance"):
                read_export(directory)
        for field, value in (("selection_complete", False), ("qualification", dict(data["qualification"], status="passed"))):
            changed = copy.deepcopy(data)
            changed[field] = value
            atomic_json(directory / "summary.json", changed)
            manifest = read_json(directory / "manifest.json")
            manifest["files"]["summary.json"] = file_hash(directory / "summary.json")
            atomic_json(directory / "manifest.json", manifest)
            with self.subTest(field=field), self.assertRaisesRegex(BenchError, "selection acceptance|P0 qualification"):
                read_export(directory)

    def test_operator_streamed_export_round_trips_and_rejects_existing_directory(self):
        self.fail_plasma = False
        self.assertEqual(self.campaign(), 0)
        data = latest(self.layout)
        out_root = self.layout.path("operator-exports")
        with (
            patch("vela_bench.campaign.os.setgroups"),
            patch("vela_bench.campaign.os.setgid"),
            patch("vela_bench.campaign.os.setuid"),
        ):
            directory = export_campaign_as_operator(out_root, data, os.getuid(), os.getgid(), self.layout)
            self.assertEqual(read_export(directory), data)
            self.assertEqual(directory.stat().st_mode & 0o777, 0o700)
            for path in directory.rglob("*"):
                self.assertEqual(path.stat().st_mode & 0o777, 0o700 if path.is_dir() else 0o600)
            with self.assertRaisesRegex(BenchError, "File exists"):
                export_campaign_as_operator(out_root, data, os.getuid(), os.getgid(), self.layout)

    def fake_begin(self, host, targets, **options):
        self.calls.append(targets[0])
        if targets == ["plasma"] and self.fail_plasma:
            raise BenchError("synthetic collector failure")
        path = self.layout.base / "pilots" / options["run_id"]
        path.mkdir()
        freeze_conditions(self.layout, options["campaign_run_id"], self.snapshot)
        atomic_json(path / "state.json", {
            "conditions_snapshot": self.snapshot,
            "run_id": options["run_id"],
            "campaign_run_id": options["campaign_run_id"],
        })
        (path / "sample.jsonl").write_text('{"sample":1}\n')
        return 0

    def campaign(self, **options):
        with contextlib.redirect_stdout(io.StringIO()):
            return execute(SimpleNamespace(), assume_yes=True, layout=self.layout, **options)

    def test_resume_retains_completed_blocks_and_restarts_only_incomplete_attempts(self):
        self.assertEqual(self.campaign(), 1)
        first = latest(self.layout)
        directory = self.layout.base / "campaigns" / first["run_id"]
        completed = directory / "blocks/calibrate-vela-r1/complete.json"
        before = completed.read_bytes()
        self.assertEqual([block["status"] for block in first["blocks"]], ["complete", "failed"])
        self.fail_plasma = False
        self.assertEqual(self.campaign(resume=first["run_id"]), 0)
        self.assertEqual(self.calls, ["vela", "plasma", "plasma"])
        self.assertEqual(completed.read_bytes(), before)
        self.assertEqual(len(list((directory / "blocks/calibrate-plasma-r1").glob("attempt-*.json"))), 2)
        result = latest(self.layout)
        self.assertTrue(result["selection_complete"])
        self.assertEqual(result["qualification"]["status"], "pending")
        self.assertFalse(result["full_suite_complete"])

    def test_intermittent_power_agrees_across_checkpoints_resume_and_export(self):
        from vela_bench import campaign
        from vela_bench.discovery import file_hash

        self.fail_plasma = False
        self.snapshot["power_sources"] = {"AC": None}
        readings = {"vela": "1", "plasma": "0"}
        original = campaign.audit_pilot.return_value
        campaign.audit_pilot.side_effect = lambda path, target, *args, **kw: dict(
            original, observed_power_sources={"AC": readings[target]})
        self.assertEqual(self.campaign(), 1)
        first = latest(self.layout)
        self.assertEqual([b["status"] for b in first["blocks"]], ["complete", "failed"])
        self.assertIn("Power source changed", first["blocks"][-1]["error"])
        self.assertEqual(self.campaign(resume=first["run_id"]), 1)
        readings["plasma"] = "1"
        self.assertEqual(self.campaign(resume=first["run_id"]), 0)
        data = latest(self.layout)
        self.assertEqual(data["resolved_conditions"]["power_sources"], {"AC": None})
        directory = export_campaign(self.layout.path("exports"), data, self.layout)
        self.assertEqual(read_export(directory), data)

        # A rehashed pair of individually consistent blocks can still disagree.
        readings["plasma"] = "0"
        with self.assertRaisesRegex(BenchError, "lifecycle acceptance"):
            read_export(directory)
        block = data["blocks"][-1]
        block["audit"]["observed_power_sources"]["AC"] = "0"
        manifest = read_json(directory / "manifest.json")
        checkpoint = f"attempts/{block['id']}-complete.json"
        complete = dict(read_json(directory / checkpoint), audit=block["audit"])
        for name, value in (("summary.json", data), (checkpoint, complete)):
            atomic_json(directory / name, value)
            manifest["files"][name] = file_hash(directory / name)
        atomic_json(directory / "manifest.json", manifest)
        with self.assertRaisesRegex(BenchError, "Power source changed"):
            read_export(directory)

    def test_resume_across_boots_exports_new_checkpoint_and_preserves_partial_journal(self):
        output = self.layout.path("exports")
        with patch("vela_bench.archive.boot_id", return_value="first-boot"), patch("vela_bench.archive.time.monotonic_ns", return_value=200):
            self.assertEqual(self.campaign(), 1)
        first = latest(self.layout)
        original = export_campaign(output, first, self.layout)
        journal = self.layout.base / "campaigns" / first["run_id"] / "events.jsonl"
        with journal.open("ab") as stream:
            stream.write(b'{"unfinished":')
        self.fail_plasma = False
        with patch("vela_bench.archive.boot_id", return_value="second-boot"), patch("vela_bench.archive.time.monotonic_ns", return_value=100):
            self.assertEqual(self.campaign(resume=first["run_id"]), 0)
        complete = latest(self.layout)
        resumed = export_campaign(output, complete, self.layout)
        self.assertEqual(resumed.name, original.name + "-r2")
        self.assertEqual(read_export(original), first)
        self.assertEqual(read_export(resumed), complete)
        events = read_events(resumed / "campaign-events.jsonl")
        self.assertEqual({row["boot_id"] for row in events}, {"first-boot", "second-boot"})
        fragment, = resumed.glob("campaign-events-interrupted-*.txt")
        self.assertEqual(bytes.fromhex(fragment.read_text()), b'{"unfinished":')
        with self.assertRaisesRegex(BenchError, "checkpoint changed"):
            latest(self.layout, run_id=first["run_id"], execution_id=first["execution_id"])

    def test_post_checkpoint_journal_failure_keeps_attempt_complete(self):
        self.fail_plasma = False

        def append(path, event, **options):
            if event["event"] == "block-complete":
                raise OSError("journal I/O fault")
            return append_event(path, event, **options)

        with patch("vela_bench.campaign.append_event", side_effect=append), contextlib.redirect_stderr(io.StringIO()):
            self.assertEqual(self.campaign(), 1)
        data = latest(self.layout)
        block_dir = self.layout.base / "campaigns" / data["run_id"] / "blocks" / "calibrate-vela-r1"
        complete = read_json(block_dir / "complete.json")
        self.assertEqual(complete, read_json(block_dir / "attempt-0001.json"))
        self.assertEqual(complete["status"], "complete")
        self.assertEqual(self.campaign(resume=data["run_id"]), 0)
        self.assertEqual(self.calls, ["vela", "plasma"])

    def test_failed_export_leaves_no_published_archive_and_can_retry(self):
        self.fail_plasma = False
        self.campaign()
        data = latest(self.layout)
        output = self.layout.path("exports")
        with patch("vela_bench.campaign._write_evidence", side_effect=OSError("disk full")):
            with self.assertRaisesRegex(OSError, "disk full"):
                export_campaign(output, data, self.layout)
        self.assertEqual(list(output.iterdir()), [])
        self.assertEqual(read_export(export_campaign(output, data, self.layout)), data)

    def test_operator_export_failure_leaves_no_published_archive_and_can_retry(self):
        self.fail_plasma = False
        self.campaign()
        data = latest(self.layout)
        output = self.layout.path("exports")
        with (
            patch("vela_bench.campaign.os.setgroups"),
            patch("vela_bench.campaign.os.setgid"),
            patch("vela_bench.campaign.os.setuid"),
        ):
            with patch("vela_bench.campaign._write_evidence", side_effect=OSError("disk full")):
                with self.assertRaisesRegex(BenchError, "disk full"):
                    export_campaign_as_operator(output, data, os.getuid(), os.getgid(), self.layout)
            self.assertEqual(list(output.iterdir()), [])
            archive = export_campaign_as_operator(output, data, os.getuid(), os.getgid(), self.layout)
        self.assertEqual(read_export(archive), data)

    def test_results_can_inspect_the_requested_run_after_the_latest_pointer_moves(self):
        self.fail_plasma = False
        self.campaign()
        first = latest(self.layout)
        self.campaign()
        self.assertNotEqual(latest(self.layout)["run_id"], first["run_id"])
        self.assertEqual(latest(self.layout, run_id=first["run_id"], execution_id=first["execution_id"]), first)

    def test_calibration_rejects_an_autostart_inventory_outside_the_campaign_plan(self):
        self.fail_plasma = False
        self.context.update(desktop_profile_policy={"revision": 1}, autostart_inventory=[])

        def begin(host, targets, **options):
            CalibrationCampaign.fake_begin(self, host, targets, **options)
            path = self.layout.base / "pilots" / options["run_id"] / "state.json"
            state = read_json(path)
            state["plan"] = {"desktop_profile_policy": {"revision": 1}, "autostart_inventory": [{"name": "new.desktop"}]}
            atomic_json(path, state)
            return 0

        self.begin.side_effect = begin
        self.assertEqual(self.campaign(), 1)
        self.assertFalse(latest(self.layout)["blocks"][0]["audit"]["checks"]["desktop_profile_binding"])
        self.assertEqual(self.calls, ["vela"])

    def test_changed_completed_evidence_is_not_reused_or_overwritten(self):
        self.campaign()
        result = latest(self.layout)
        source = self.layout.base / "pilots" / result["blocks"][0]["pilot_run_id"] / "sample.jsonl"
        source.write_text("changed")
        before = list(self.calls)
        with self.assertRaisesRegex(BenchError, "evidence changed"):
            self.campaign(resume=result["run_id"])
        self.assertEqual(self.calls, before)
        self.assertEqual(source.read_text(), "changed")

    def test_resume_rejects_changed_environment_or_mode_before_starting_a_session(self):
        self.campaign()
        result = latest(self.layout)
        self.context["environment"] = {"kernel": "different"}
        before = list(self.calls)
        with self.assertRaisesRegex(BenchError, "identical"):
            self.campaign(resume=result["run_id"])
        self.assertEqual(self.calls, before)

    def test_modified_immutable_plan_is_rejected(self):
        self.campaign()
        result = latest(self.layout)
        directory = self.layout.base / "campaigns" / result["run_id"]
        plan = read_json(directory / "plan.json")
        plan["case"] = "all"
        atomic_json(directory / "plan.json", plan)
        with self.assertRaisesRegex(BenchError, "fingerprint"):
            inspect_campaign(directory)

    def test_hardware_resolution_is_written_once_and_rejects_changed_mode(self):
        self.campaign()
        data = latest(self.layout)
        directory = self.layout.base / "campaigns" / data["run_id"]
        before = (directory / "conditions.json").read_bytes()
        self.assertEqual(data["resolved_conditions"], condition_identity(self.snapshot))
        freeze_conditions(self.layout, data["run_id"], self.snapshot)
        self.assertEqual((directory / "conditions.json").read_bytes(), before)
        different = copy.deepcopy(self.snapshot)
        different["profile"]["mode"]["refresh_mhz"] = 144000
        with self.assertRaisesRegex(BenchError, "immutable campaign resolution"):
            freeze_conditions(self.layout, data["run_id"], different)
        self.assertEqual((directory / "conditions.json").read_bytes(), before)

    def test_corrupted_hardware_resolution_is_rejected_on_resume(self):
        self.campaign()
        data = latest(self.layout)
        path = self.layout.base / "campaigns" / data["run_id"] / "conditions.json"
        record = read_json(path)
        record["conditions"]["primary"] = "changed"
        atomic_json(path, record)
        before = list(self.calls)
        with self.assertRaisesRegex(BenchError, "conditions changed"):
            self.campaign(resume=data["run_id"])
        self.assertEqual(self.calls, before)

    def test_cancel_before_start_never_probes_hardware_or_launches_a_worker(self):
        with (
            patch("builtins.input", return_value="CANCEL"),
            patch("vela_bench.pilot.snapshot_conditions") as snapshot,
            contextlib.redirect_stdout(io.StringIO()),
        ):
            with self.assertRaisesRegex(BenchError, "not authorized"):
                execute(SimpleNamespace(), assume_yes=False, layout=self.layout)
        snapshot.assert_not_called()
        self.begin.assert_not_called()
        self.assertFalse(list((self.layout.base / "campaigns").glob("*/conditions.json")))

    def test_full_qualification_needs_independent_blocks_and_both_fault_types(self):
        self.fail_plasma = False
        self.assertEqual(self.campaign(case="all"), 0)
        data = latest(self.layout)
        self.assertEqual(len(data["blocks"]), 8)
        self.assertEqual(data["qualification"]["status"], "passed")
        self.assertTrue(all(data["qualification"]["checks"].values()))
        self.assertFalse(data["performance_comparison_available"])

    def test_export_retains_raw_files_detects_tampering_and_escapes_errors(self):
        self.campaign()
        data = latest(self.layout)
        data["blocks"][1]["error"] = "<script>failure</script>"
        output = export_campaign(self.layout.path("exports"), data, self.layout)
        self.assertTrue((output / "calibrate-vela-r1/sample.jsonl").is_file())
        self.assertEqual(read_export(output)["run_id"], data["run_id"])
        document = (output / "report.html").read_text()
        self.assertNotIn("<script>", document)
        self.assertIn("&lt;script&gt;", document)
        (output / "calibrate-vela-r1/sample.jsonl").write_text("tampered")
        with self.assertRaisesRegex(BenchError, "evidence changed"):
            read_export(output)

    def test_fixed_selection_order_and_seed_do_not_change_workload(self):
        default = blocks_for(["vela", "plasma"], "all")
        rotated = blocks_for(["vela", "plasma"], "all", 1)
        self.assertEqual([row["target"] for row in default[:4]], ["vela", "plasma", "plasma", "vela"])
        self.assertEqual([row["target"] for row in rotated[:4]], ["plasma", "vela", "vela", "plasma"])
        self.assertEqual({row["id"] for row in default}, {row["id"] for row in rotated})
        self.assertEqual(len(blocks_for(["vela", "plasma"], "calibrate")), 2)
        with self.assertRaises(BenchError):
            blocks_for([], "all")


if __name__ == "__main__":
    unittest.main()
