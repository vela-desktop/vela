# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
import importlib.util
from datetime import datetime, timedelta, UTC
import json
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch
import urllib.error
from io import BytesIO

spec = importlib.util.spec_from_file_location("collector", Path(__file__).parents[1] / "github_distribution_metrics.py")
m = importlib.util.module_from_spec(spec)
spec.loader.exec_module(m)
NOW = datetime(2026, 10, 10, 3, 17, tzinfo=UTC)


def api(url, token):
    if url.endswith("/vela-desktop/vela"):
        return {"stargazers_count": 160, "watchers_count": 160, "subscribers_count": 3, "forks_count": 11}
    if "/actions/runs?" in url:
        return {"total_count": 40}
    if "/issues?" in url or "/pulls?" in url:
        return []
    if url.endswith("/releases?per_page=100&page=1"):
        return [{"id": 20, "tag_name": "v1", "published_at": "2026-10-09T01:00:00Z"}]
    if "/releases/20/assets?" in url:
        return [{"id": 7, "name": "vela.rpm", "download_count": 10}]
    for kind in ("clones", "views"):
        if f"/traffic/{kind}" in url:
            return {kind: [{"timestamp": (NOW.date() - timedelta(days=i)).isoformat() + "T00:00:00Z",
                            "count": 3, "uniques": 2} for i in range(14)]}
    if url.endswith("/traffic/popular/referrers"):
        return [{"referrer": "Google", "count": 12, "uniques": 9}]
    if url.endswith("/traffic/popular/paths"):
        return [{"path": "/vela-desktop/vela", "title": "Vela", "count": 8, "uniques": 5}]
    raise AssertionError(url)


class MetricsTests(unittest.TestCase):
    def test_download_deltas_and_deleted_assets(self):
        old = {"1": {"downloads": 12}, "2": {"downloads": 7}}
        self.assertEqual(m.downloads_delta(old, {"1": {"downloads": 15}, "3": {"downloads": 4}}), 7)
        self.assertEqual(m.downloads_delta(old, {"1": {"downloads": 5}}), 0)
        history = {"assets": {"1": {"name": "old", "release_tag": "v0",
                   "first_seen_at": "before", "last_seen_at": "before", "max_downloads_observed": 12}}}
        m.track_asset_history(history, {"2": {"name": "new", "release_tag": "v1", "downloads": 4}}, "now")
        self.assertEqual(sum(v["max_downloads_observed"] for v in history["assets"].values()), 16)
        self.assertEqual(history["assets"]["1"]["last_seen_at"], "before")

    def test_history_validation_and_coverage(self):
        history = {"clones": {"2026-09-01": {"count": 1, "uniques": 1}}}
        m.merge_traffic(history, "clones", {"clones": [{"timestamp": "2026-10-10T00:00:00Z", "count": 8, "uniques": 5}]})
        self.assertIn("2026-09-01", history["clones"])
        with self.assertRaises(ValueError):
            m.merge_traffic(history, "clones", {"clones": {}})
        with self.assertRaises(ValueError):
            m.popular([{"referrer": "x", "count": -1, "uniques": 1}], "referrers")
        series = {(NOW.date() - timedelta(days=i)).isoformat(): {"count": 4, "uniques": 2} for i in range(1, 31)}
        result = m.summarize_traffic({"clones": series, "views": series}, NOW.date())
        self.assertEqual(result["clones"]["last_30_complete_days"]["count"], 120)
        self.assertEqual(result["clones"]["growth_vs_previous_7_days_percent"], 0)
        self.assertNotIn("uniques", result["clones"]["last_7_complete_days"])
        del series[(NOW.date() - timedelta(days=2)).isoformat()]
        self.assertIsNone(m.summarize_traffic({"clones": series, "views": series}, NOW.date())["clones"]["growth_vs_previous_7_days_percent"])

    def test_monthly_traffic_distinguishes_spikes_and_gaps(self):
        series = {(NOW.date() - timedelta(days=i)).isoformat(): {"count": 10, "uniques": 1}
                  for i in range(1, 61)}
        series["2026-10-09"] = {"count": 40, "uniques": 31}
        series["2026-10-10"] = {"count": 500, "uniques": 200}
        result = m.summarize_traffic({"views": series}, NOW.date())
        self.assertEqual(result["views"]["growth_vs_previous_30_days_percent"], 10)
        month = result["views"]["last_30_complete_days"]
        self.assertEqual(month["mean_daily_uniques"], 2)
        self.assertEqual(month["median_daily_uniques"], 1)
        self.assertIsNone(result["clones"]["last_30_complete_days"]["median_daily_uniques"])
        del series["2026-08-15"]
        views = m.summarize_traffic({"views": series}, NOW.date())["views"]
        self.assertIsNone(views["growth_vs_previous_30_days_percent"])
        self.assertEqual(views["previous_30_complete_days"]["observed_days"], 29)

    def test_packages_exclude_checksums_and_signatures(self):
        assets = [{"name": name, "downloads": i} for i, name in enumerate([
            "vela.pkg.tar.zst", "vela.fc44.rpm", "vela.fc45.rpm", "vela.deb",
            "SHA256SUMS", "SHA256SUMS-fedora", "vela.deb.sig", "source.tar.gz",
        ], 1)]
        self.assertEqual(m.package_counts(assets), {
            "total": 10, "by_distribution": {"arch": 1, "fedora": 5, "ubuntu": 4},
        })

    def test_milestones_use_actual_age_and_ignore_missing_or_late_data(self):
        def sample(hours, downloads):
            return {"collected_at": (NOW + timedelta(hours=hours)).isoformat(), "assets": {
                "1": {"name": "vela.deb", "downloads": downloads, "release_tag": "v1"},
                "2": {"name": "vela.rpm", "downloads": 50, "release_tag": "v2"},
            }}

        with tempfile.TemporaryDirectory() as temp:
            path = Path(temp)
            m.write_json(path / "2026-10-11.json", sample(23, 1))
            m.write_json(path / "2026-10-12.json", sample(46, 7))
            m.write_json(path / "2026-10-18.json", sample(192, 90))
            result = m.release_milestones("v1", NOW, path, sample(336, 17))
            self.assertEqual(result["1d"]["age_hours"], 46)
            self.assertEqual(result["1d"]["total"], 7)
            self.assertIsNone(result["7d"])
            self.assertEqual(result["14d"]["total"], 17)
            self.assertIsNone(result["30d"])
            self.assertIsNone(m.release_milestones("absent", NOW, path, sample(336, 0))["1d"])

    def test_same_day_reruns_keep_first_milestone_and_latest_daily_counters(self):
        published = datetime(2026, 10, 1, 12, tzinfo=UTC)

        def release_api(url, token):
            response = api(url, token)
            if "/releases?" in url:
                response[0]["published_at"] = published.isoformat()
            if "/releases/20/assets?" in url:
                response[0]["download_count"] = downloads
            return response

        with tempfile.TemporaryDirectory() as temp, patch.object(m, "github_json", side_effect=release_api):
            out = Path(temp)
            # The first three observations share a UTC date. Only the first two qualify.
            for hours, downloads in [(46, 7), (47, 9), (49, 12), (72, 15)]:
                with self.subTest(hours=hours):
                    now = published + timedelta(hours=hours)
                    latest = m.collect("vela-desktop/vela", out, "gh", "", now)
                    summary = json.loads((out / "data/summary.json").read_text())
                    release = summary["releases"]["by_release"][0]
                    sample = release["package_milestones"]["1d"]
                    self.assertIsNotNone(sample)
                    self.assertEqual(sample["age_hours"], 46)
                    self.assertEqual(sample["total"], 7)
                    self.assertIn("7 (46h)", (out / "README.md").read_text())
                    self.assertEqual(release["packages"]["total"], downloads)
            self.assertEqual(latest["downloads_since_previous_snapshot"], 3)

    def test_rerun_can_reach_a_milestone_after_an_early_sample(self):
        published = datetime(2026, 10, 9, 1, tzinfo=UTC)
        with tempfile.TemporaryDirectory() as temp, patch.object(m, "github_json", side_effect=api):
            out = Path(temp)
            for hours in (23, 24, 25, 50):
                m.collect("vela-desktop/vela", out, "gh", "", published + timedelta(hours=hours))
                summary = json.loads((out / "data/summary.json").read_text())
                sample = summary["releases"]["by_release"][0]["package_milestones"]["1d"]
                if hours < 24:
                    self.assertIsNone(sample)
                else:
                    self.assertEqual(sample["age_hours"], 24)

    def test_community_counts_people_once_and_uses_event_dates(self):
        def issue(uid, days, name="contributor", kind="User"):
            return {"user": {"id": uid, "login": name, "type": kind},
                    "created_at": (NOW - timedelta(days=days)).isoformat(), "closed_at": None}

        end = NOW.replace(hour=0, minute=0)
        items = [
            issue(1, 40), issue(1, 30), issue(1, 2), issue(2, 1),
            issue(3, 5, "BrandoDev"), issue(4, 5, "automation", "Bot"), issue(5, 0),
            {**issue(6, 32), "closed_at": (NOW - timedelta(days=29)).isoformat()},
            {**issue(7, 45), "pull_request": {"merged_at": (NOW - timedelta(days=2)).isoformat()}},
            {**issue(2, 3), "pull_request": {"merged_at": None}},
        ]
        result = m.community_window(items, end)
        self.assertEqual(result["issues_opened"], 3)
        self.assertEqual(result["issues_closed"], 1)
        self.assertEqual(result["median_hours_to_close"], 72)
        self.assertEqual(result["pull_requests_opened"], 1)
        self.assertEqual(result["pull_requests_merged"], 1)
        self.assertEqual(result["authors"], 2)
        self.assertEqual(result["new_authors"], 1)
        self.assertEqual(result["returning_authors"], 1)

    def test_pull_activity_is_independent_of_issue_listing(self):
        user = {"id": 7, "login": "contributor", "type": "User"}
        recent = (NOW - timedelta(days=2)).isoformat()
        older = (NOW - timedelta(days=42)).isoformat()
        pulls = [
            {"number": 1, "user": user, "created_at": older, "merged_at": recent},
            {"number": 2, "user": user, "created_at": recent, "merged_at": None},
        ]
        duplicate = {"number": 2, "user": user, "created_at": recent, "pull_request": {"merged_at": None}}

        def activity_api(url, token):
            if "/issues?" in url:
                return issues
            if "/pulls?" in url:
                self.assertIn("state=all", url)
                self.assertEqual(token, "gh")
                return pulls
            return api(url, token)

        for issues in ([], [duplicate]):
            with self.subTest(issues=issues), patch.object(m, "github_json", side_effect=activity_api):
                result = m.repository_activity("https://api.github.com/repos/vela-desktop/vela", "gh", NOW, {})
                current = result["community"]["last_30_complete_days"]
                self.assertEqual(current["pull_requests_opened"], 1)
                self.assertEqual(current["pull_requests_merged"], 1)
                self.assertEqual(current["issues_opened"], 0)
                self.assertEqual(current["returning_authors"], 1)
                self.assertEqual(result["community"]["previous_30_complete_days"]["pull_requests_opened"], 1)

    def test_pull_api_failure_leaves_archive_untouched(self):
        def denied(url, token):
            if "/pulls?" in url:
                raise RuntimeError("HTTP 403")
            return api(url, token)

        with tempfile.TemporaryDirectory() as temp, patch.object(m, "github_json", side_effect=denied):
            with self.assertRaisesRegex(RuntimeError, "HTTP 403"):
                m.collect("vela-desktop/vela", Path(temp), "gh", "", NOW)
            self.assertFalse((Path(temp) / "data").exists())

    def test_reopened_issue_closures_stay_in_activity_counts(self):
        end = NOW.replace(hour=0, minute=0)
        issues = [
            # Closed in last window, then reopened (closed_at is None).
            {"number": 10, "user": {"id": 1, "login": "alice", "type": "User"},
             "created_at": (end - timedelta(days=20)).isoformat(),
             "updated_at": (end - timedelta(days=5)).isoformat(), "closed_at": None},
            # Closed in previous window, reopened, closed again in last window.
            {"number": 11, "user": {"id": 2, "login": "bob", "type": "User"},
             "created_at": (end - timedelta(days=50)).isoformat(),
             "updated_at": (end - timedelta(days=2)).isoformat(),
             "closed_at": (end - timedelta(days=2)).isoformat()},
            # Untouched before the 60-day range: events should not be fetched.
            {"number": 12, "user": {"id": 3, "login": "carol", "type": "User"},
             "created_at": (end - timedelta(days=90)).isoformat(),
             "updated_at": (end - timedelta(days=61)).isoformat(),
             "closed_at": (end - timedelta(days=61)).isoformat()},
            # Created during today's incomplete day: events should not be fetched.
            {"number": 13, "user": {"id": 4, "login": "dave", "type": "User"},
             "created_at": (end + timedelta(hours=1)).isoformat(),
             "updated_at": (end + timedelta(hours=1)).isoformat(), "closed_at": None},
            # Excluded authors and PRs: events should not be fetched.
            {"number": 14, "user": {"id": 5, "login": "BrandoDev", "type": "User"},
             "created_at": (end - timedelta(days=5)).isoformat(),
             "updated_at": (end - timedelta(days=1)).isoformat(), "closed_at": None},
            {"number": 15, "user": {"id": 6, "login": "bot", "type": "Bot"},
             "created_at": (end - timedelta(days=5)).isoformat(),
             "updated_at": (end - timedelta(days=1)).isoformat(), "closed_at": None},
            {"number": 16, "user": {"id": 7, "login": "erin", "type": "User"},
             "created_at": (end - timedelta(days=5)).isoformat(),
             "updated_at": (end - timedelta(days=1)).isoformat(), "closed_at": None,
             "pull_request": {"merged_at": None}},
        ]
        events_by_number = {
            10: [
                {"event": "closed", "created_at": (end - timedelta(days=18)).isoformat()},
                {"event": "reopened", "created_at": (end - timedelta(days=5)).isoformat()},
            ],
            11: [
                {"event": "closed", "created_at": (end - timedelta(days=45)).isoformat()},
                {"event": "reopened", "created_at": (end - timedelta(days=10)).isoformat()},
                {"event": "closed", "created_at": (end - timedelta(days=2)).isoformat()},
            ],
        }
        fetched = []

        def activity_api(url, token):
            if "/issues?" in url:
                return issues
            for number, events in events_by_number.items():
                if f"/issues/{number}/events?" in url:
                    fetched.append(number)
                    return events
            if "/events?" in url:
                raise AssertionError(f"Unexpected event fetch: {url}")
            return api(url, token)

        with patch.object(m, "github_json", side_effect=activity_api):
            result = m.repository_activity("https://api.github.com/repos/vela-desktop/vela", "gh", NOW, {})
        self.assertEqual(fetched, [10, 11])
        recent = result["community"]["last_30_complete_days"]
        previous = result["community"]["previous_30_complete_days"]
        self.assertEqual(recent["issues_closed"], 2)
        self.assertEqual(recent["median_hours_to_close"], 600.0)
        self.assertEqual(previous["issues_closed"], 1)
        self.assertEqual(previous["median_hours_to_close"], 120.0)

    def test_readme_links_only_existing_traffic_outputs(self):
        traffic_targets = (
            "data/traffic-daily.json",
            "data/referrers.json",
            "data/popular-paths.json",
            "data/discovery-snapshots/",
        )
        with tempfile.TemporaryDirectory() as temp, patch.object(m, "github_json", side_effect=api):
            fresh = Path(temp) / "fresh"
            m.collect("vela-desktop/vela", fresh, "release", "", NOW)
            fresh_readme = (fresh / "README.md").read_text()
            for target in traffic_targets:
                self.assertNotIn(target, fresh_readme)
            self.assertIn("data/summary.json", fresh_readme)
            self.assertIn("data/activity-daily.json", fresh_readme)
            self.assertIn("data/release-snapshots/", fresh_readme)

            existing = Path(temp) / "existing"
            m.collect("vela-desktop/vela", existing, "release", "traffic", NOW)
            m.collect("vela-desktop/vela", existing, "release", "", NOW + timedelta(days=1))
            preserved_readme = (existing / "README.md").read_text()
            for target in traffic_targets:
                self.assertIn(target, preserved_readme)

            partial = Path(temp) / "partial"
            m.write_json(partial / "data/traffic-daily.json", {"schema_version": 1, "clones": {}, "views": {}})
            m.write_json(partial / "data/popular-paths.json", {"schema_version": 1, "items": []})
            (partial / "data/discovery-snapshots").mkdir(parents=True)
            m.collect("vela-desktop/vela", partial, "release", "", NOW)
            partial_readme = (partial / "README.md").read_text()
            self.assertIn("- [Daily traffic](data/traffic-daily.json)", partial_readme)
            self.assertIn("- [Popular paths](data/popular-paths.json)", partial_readme)
            self.assertNotIn("data/referrers.json", partial_readme)
            self.assertNotIn("data/discovery-snapshots/", partial_readme)

    def test_workflow_history_backfills_only_missing_days_and_refreshes_yesterday(self):
        runs = {"2026-09-01": 9, "2026-10-04": 0, "2026-10-09": 8}
        with patch.object(m, "github_json", side_effect=api) as get:
            recent = m.workflow_runs("https://api.github.com/repos/vela-desktop/vela", "gh", NOW.date(), runs)
            self.assertEqual(get.call_count, 6)
            self.assertEqual(len(recent), 7)
            self.assertNotIn("2026-10-10", recent)
            self.assertEqual(recent["2026-10-04"], 0)
            self.assertEqual(recent["2026-10-09"], 40)
            self.assertEqual(runs["2026-09-01"], 9)

    def test_collection_schema_and_missing_token(self):
        with tempfile.TemporaryDirectory() as temp, patch.object(m, "github_json", side_effect=api):
            out = Path(temp)
            first = m.collect("vela-desktop/vela", out, "release", "traffic", NOW)
            self.assertIsNone(first["downloads_since_previous_snapshot"])
            s = json.loads((out / "data/summary.json").read_text())
            self.assertEqual(s["schema_version"], 1)
            self.assertEqual(s["activity"]["repository"]["watchers"], 3)
            self.assertEqual(s["releases"]["packages"]["total"], 10)
            self.assertEqual(s["releases"]["by_release"][0]["package_milestones"]["1d"]["total"], 10)
            archive = json.loads((out / "data/activity-daily.json").read_text())
            self.assertEqual(archive["repository"]["2026-10-10"]["stars"], 160)
            self.assertIn("| v1 | 0 | 10 | 0 | 10 |", (out / "README.md").read_text())
            self.assertIn("| Page views | — | — |", (out / "README.md").read_text())
            self.assertEqual(s["top_referrers"][0]["referrer"], "Google")
            self.assertEqual(s["popular_paths"][0]["path"], "/vela-desktop/vela")
            self.assertTrue((out / "data/discovery-snapshots/2026-10-10.json").exists())
            m.collect("vela-desktop/vela", out, "release", "", NOW + timedelta(days=1))
            s = json.loads((out / "data/summary.json").read_text())
            self.assertIsNone(s["traffic"])
            self.assertIsNone(s["top_referrers"])
            self.assertEqual(s["sources"]["traffic"]["status"], "not_configured")
            self.assertEqual(s["releases"]["downloads_since_previous_daily_snapshot"], 0)

    def test_failed_api_does_not_write_partial_data(self):
        def fail(url, token):
            if url.endswith("/traffic/popular/paths"):
                raise RuntimeError("API unavailable")
            return api(url, token)
        with tempfile.TemporaryDirectory() as temp, patch.object(m, "github_json", side_effect=fail):
            with self.assertRaises(RuntimeError):
                m.collect("vela-desktop/vela", Path(temp), "", "token", NOW)
            self.assertFalse((Path(temp) / "data").exists())

    def test_invalid_run_count_leaves_archive_untouched(self):
        def invalid(url, token):
            if "/actions/runs?" in url:
                return {"total_count": False}
            return api(url, token)

        with tempfile.TemporaryDirectory() as temp, patch.object(m, "github_json", side_effect=invalid):
            out = Path(temp)
            with self.assertRaisesRegex(ValueError, "workflow_runs"):
                m.collect("vela-desktop/vela", out, "gh", "", NOW)
            self.assertFalse((out / "data").exists())

    def test_auth_fails_fast_and_5xx_retries(self):
        def denied(request, timeout):
            raise urllib.error.HTTPError(request.full_url, 403, "Forbidden", {}, BytesIO())
        with patch.object(m.urllib.request, "urlopen", side_effect=denied) as mock:
            with self.assertRaisesRegex(RuntimeError, "HTTP 403"):
                m.github_json("https://api.github.com/repos/a/b", "token")
            self.assertEqual(mock.call_count, 1)
        class Response:
            def __enter__(self): return BytesIO(b'{"ok": true}')
            def __exit__(self, *args): return None
        def flaky(request, timeout):
            if mock.call_count == 1:
                raise urllib.error.HTTPError(request.full_url, 502, "Bad Gateway", {}, BytesIO())
            return Response()
        with patch.object(m.urllib.request, "urlopen", side_effect=flaky) as mock:
            with patch.object(m.time, "sleep") as sleep:
                self.assertEqual(m.github_json("https://api.github.com/repos/a/b", ""), {"ok": True})
                self.assertEqual(mock.call_count, 2)
                sleep.assert_called_once()

if __name__ == "__main__":
    unittest.main()
