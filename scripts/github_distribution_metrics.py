#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
"""Archive GitHub-side aggregate metrics; never Vela runtime telemetry."""

import argparse
from datetime import datetime, timedelta, UTC
import json
import os
from pathlib import Path
import re
from statistics import mean, median
import time
import urllib.error
import urllib.request

SCHEMA_VERSION = 1
RETRY_HTTP = {408, 500, 502, 503, 504}
PACKAGE_SUFFIXES = {".pkg.tar.zst": "arch", ".rpm": "fedora", ".deb": "ubuntu"}
MILESTONES = (1, 7, 14, 30)


def natural(value, field):
    if type(value) is not int or value < 0:
        raise ValueError(f"Invalid nonnegative integer: {field}")
    return value


def github_json(url, token):
    headers = {
        "Accept": "application/vnd.github+json",
        "User-Agent": "vela-distribution-metrics",
        "X-GitHub-Api-Version": "2022-11-28",
    }
    if token:
        headers["Authorization"] = "Bearer " + token
    for attempt in range(3):
        try:
            with urllib.request.urlopen(urllib.request.Request(url, headers=headers), timeout=30) as response:
                return json.load(response)
        except urllib.error.HTTPError as error:
            h = error.headers or {}
            limited = error.code in (403, 429) and (
                error.code == 429 or h.get("Retry-After") or h.get("X-RateLimit-Remaining") == "0"
            )
            if not (limited or error.code in RETRY_HTTP) or attempt == 2:
                raise RuntimeError(f"GitHub API HTTP {error.code} at {url}") from None
            delay = 2 ** attempt
            if limited:
                try:
                    if h.get("Retry-After"):
                        delay = max(delay, float(h["Retry-After"]))
                    elif h.get("X-RateLimit-Remaining") == "0":
                        delay = max(delay, int(h["X-RateLimit-Reset"]) - time.time() + 1)
                    else:
                        delay = 60
                except (ValueError, TypeError, KeyError):
                    delay = 60
                if delay > 120:
                    raise RuntimeError(f"GitHub API rate limit exceeds retry budget at {url}") from None
            time.sleep(max(0, delay))
        except (urllib.error.URLError, TimeoutError) as error:
            if attempt == 2:
                raise RuntimeError(f"GitHub API network failure at {url}: {type(error).__name__}") from None
            time.sleep(2 ** attempt)


def paginate(url, token):
    page = 1
    while True:
        separator = "&" if "?" in url else "?"
        items = github_json(f"{url}{separator}per_page=100&page={page}", token)
        if not isinstance(items, list):
            raise ValueError(f"Unexpected API list response at {url}")
        yield from items
        if len(items) < 100:
            break
        page += 1


def read_json(path, default):
    if not path.exists():
        return default
    with path.open(encoding="utf-8") as stream:
        return json.load(stream)


def write_json(path, data):
    path.parent.mkdir(parents=True, exist_ok=True)
    with path.open("w", encoding="utf-8") as stream:
        json.dump(data, stream, indent=2, sort_keys=True, ensure_ascii=False)
        stream.write("\n")


def merge_traffic(history, kind, response):
    entries = response.get(kind)
    if not isinstance(entries, list):
        raise ValueError(f"Missing daily {kind} array")
    days = history.setdefault(kind, {})
    for entry in entries:
        date = datetime.strptime(entry["timestamp"][:10], "%Y-%m-%d").date().isoformat()
        days[date] = {
            "count": natural(entry["count"], f"{kind}.count"),
            "uniques": natural(entry["uniques"], f"{kind}.uniques"),
        }


def popular(entries, kind):
    if not isinstance(entries, list):
        raise ValueError(f"Expected popular {kind} array")
    key = "referrer" if kind == "referrers" else "path"
    normalized = []
    for entry in entries:
        if not isinstance(entry[key], str):
            raise ValueError(f"Invalid popular {key}")
        item = {
            key: entry[key], "count": natural(entry["count"], "count"),
            "uniques": natural(entry["uniques"], "uniques"),
        }
        if key == "path":
            if not isinstance(entry.get("title", ""), str):
                raise ValueError("Invalid path title")
            item["title"] = entry.get("title", "")
        normalized.append(item)
    return normalized


def downloads_delta(previous, current):
    return sum(max(0, asset["downloads"] - previous.get(key, {}).get("downloads", 0))
               for key, asset in current.items())


def track_asset_history(history, assets, timestamp):
    history["schema_version"] = SCHEMA_VERSION
    recorded = history.setdefault("assets", {})
    for asset_id, asset in assets.items():
        old = recorded.get(asset_id, {})
        recorded[asset_id] = {
            "name": asset["name"], "release_tag": asset["release_tag"],
            "first_seen_at": old.get("first_seen_at", timestamp),
            "last_seen_at": timestamp,
            "max_downloads_observed": max(old.get("max_downloads_observed", 0), asset["downloads"]),
        }
    return history


def window(series, end, length):
    start = end - timedelta(days=length - 1)
    days = [(start + timedelta(days=i)).isoformat() for i in range(length)]
    samples = [series[day] for day in days if day in series]
    uniques = [sample["uniques"] for sample in samples]
    return {
        "start_date": start.isoformat(), "end_date": end.isoformat(),
        "count": sum(sample["count"] for sample in samples), "observed_days": len(samples),
        "mean_daily_uniques": round(mean(uniques), 2) if uniques else None,
        "median_daily_uniques": median(uniques) if uniques else None,
        "complete": len(samples) == length,
    }


def summarize_traffic(history, today):
    end = today - timedelta(days=1)
    result = {}
    for kind in ("clones", "views"):
        series = history.get(kind, {})
        result[kind] = {}
        for length in (7, 30):
            recent = window(series, end, length)
            prior = window(series, end - timedelta(days=length), length)
            growth = None
            if recent["complete"] and prior["complete"] and prior["count"] > 0:
                growth = round((recent["count"] - prior["count"]) * 100 / prior["count"], 2)
            result[kind][f"last_{length}_complete_days"] = recent
            result[kind][f"previous_{length}_complete_days"] = prior
            result[kind][f"growth_vs_previous_{length}_days_percent"] = growth
    return result


def package_counts(assets, field="downloads"):
    counts = dict.fromkeys(PACKAGE_SUFFIXES.values(), 0)
    for asset in assets:
        for suffix, distro in PACKAGE_SUFFIXES.items():
            if asset["name"].endswith(suffix):
                counts[distro] += asset[field]
                break
    return {"total": sum(counts.values()), "by_distribution": counts}


def write_release_snapshot(snapshots, day, snapshot):
    daily = snapshots / f"{day}.json"
    previous = read_json(daily, None)
    if previous and previous != snapshot:
        # Keep the original observation before replacing the daily delta baseline.
        stamp = datetime.fromisoformat(previous["collected_at"])
        earlier = snapshots / day / f"{stamp:%H%M%S}.json"
        if not earlier.exists():
            write_json(earlier, previous)
    write_json(daily, snapshot)


def milestone_samples(snapshots, target, current):
    # A late workflow can cross midnight. Compare actual instants, never filenames alone.
    now = datetime.fromisoformat(current["collected_at"])
    if target > now:
        return
    limit = target + timedelta(days=1)
    for date in (target.date(), limit.date()):
        if date > now.date():
            break
        samples = [read_json(path, None) for path in (snapshots / date.isoformat()).glob("*.json")]
        daily = read_json(snapshots / f"{date}.json", None)
        if daily:
            samples.append(daily)
        if date == now.date():
            samples.append(current)
        for sample in sorted(samples, key=lambda s: datetime.fromisoformat(s["collected_at"])):
            observed = datetime.fromisoformat(sample["collected_at"])
            if target <= observed < limit and observed <= now:
                yield observed, sample


def release_milestones(tag, published, snapshots, current):
    result = {}
    for days in MILESTONES:
        target = published + timedelta(days=days)
        key = f"{days}d"
        result[key] = None
        for observed, sample in milestone_samples(snapshots, target, current):
            items = [a for a in sample["assets"].values() if a["release_tag"] == tag]
            if items:
                result[key] = {
                    "collected_at": sample["collected_at"],
                    "age_hours": round((observed - published).total_seconds() / 3600, 2),
                    **package_counts(items),
                }
                break
    return result


def summarize_releases(releases, snapshots, current):
    groups = {}
    for asset_id, asset in current["assets"].items():
        groups.setdefault(asset["release_tag"], []).append({
            "id": asset_id, "name": asset["name"], "downloads": asset["downloads"],
        })
    published = {release["tag_name"]: release["published_at"] for release in releases}
    result = []
    for tag, values in sorted(groups.items()):
        stamp = published[tag]
        result.append({
            "tag": tag, "published_at": stamp,
            "downloads_current_assets": sum(item["downloads"] for item in values),
            "packages": package_counts(values),
            "package_milestones": release_milestones(
                tag, datetime.fromisoformat(stamp), snapshots, current,
            ) if stamp else None,
            "assets": sorted(values, key=lambda item: (item["name"], item["id"])),
        })
    return result


def is_external_author(item):
    author = item["user"]
    return bool(author and author["type"] == "User" and author["login"].casefold() != "brandodev")


def issue_closures(api, token, items, oldest, end):
    closures = {}
    for item in items:
        if "pull_request" in item or not is_external_author(item):
            continue
        if datetime.fromisoformat(item["created_at"]) >= end:
            continue
        latest = max(
            (datetime.fromisoformat(stamp) for stamp in (item.get("updated_at"), item.get("closed_at")) if stamp),
            default=None,
        )
        if latest is not None and latest < oldest:
            continue
        number = natural(item["number"], "issue.number")
        events = paginate(api + f"/issues/{number}/events", token)
        closures[number] = [event["created_at"] for event in events if event.get("event") == "closed"]
    return closures


def community_window(items, end, closures=None):
    start = end - timedelta(days=30)
    previous, active = set(), set()
    issues = pulls = merged = 0
    close_times = []
    for item in items:
        if not is_external_author(item):
            continue
        author = item["user"]
        created = datetime.fromisoformat(item["created_at"])
        is_pull = "pull_request" in item
        if created < start:
            previous.add(author["id"])
        elif created < end:
            active.add(author["id"])
            if is_pull:
                pulls += 1
            else:
                issues += 1

        # A closure or merge can concern work opened before this window.
        if is_pull:
            stamp = item["pull_request"]["merged_at"]
            if stamp and start <= datetime.fromisoformat(stamp) < end:
                merged += 1
        else:
            if closures is None:
                stamps = [item["closed_at"]] if item["closed_at"] else []
            else:
                stamps = closures.get(item["number"], ())
            for stamp in stamps:
                closed = datetime.fromisoformat(stamp)
                if start <= closed < end:
                    close_times.append((closed - created).total_seconds() / 3600)

    return {
        "start_date": start.date().isoformat(), "end_date": (end - timedelta(days=1)).date().isoformat(),
        "issues_opened": issues, "issues_closed": len(close_times),
        "median_hours_to_close": round(median(close_times), 2) if close_times else None,
        "pull_requests_opened": pulls, "pull_requests_merged": merged,
        "authors": len(active), "new_authors": len(active - previous),
        "returning_authors": len(active & previous),
    }


def workflow_runs(api, token, today, runs):
    recent = {}
    for offset in range(1, 8):
        date = (today - timedelta(days=offset)).isoformat()
        if date not in runs or offset == 1:
            response = github_json(api + f"/actions/runs?created={date}&per_page=1", token)
            runs[date] = natural(response["total_count"], "workflow_runs")
        recent[date] = runs[date]
    return recent


def repository_activity(api, token, now, archive):
    repo = github_json(api, token)
    counts = {
        "stars": natural(repo["stargazers_count"], "stars"),
        "forks": natural(repo["forks_count"], "forks"),
        "watchers": natural(repo["subscribers_count"], "watchers"),
    }
    archive.setdefault("repository", {})[now.date().isoformat()] = counts
    # /issues can omit PRs depending on token permissions. Use /pulls as the
    # sole PR source so a failed read cannot silently look like zero activity.
    query = "?state=all&sort=created&direction=asc"
    items = [item for item in paginate(api + "/issues" + query, token) if "pull_request" not in item]
    for pull in paginate(api + "/pulls" + query, token):
        items.append({
            "user": pull["user"], "created_at": pull["created_at"],
            "pull_request": {"merged_at": pull["merged_at"]},
        })
    end = now.replace(hour=0, minute=0, second=0, microsecond=0)
    closures = issue_closures(api, token, items, end - timedelta(days=60), end)
    community = {
        "last_30_complete_days": community_window(items, end, closures),
        "previous_30_complete_days": community_window(items, end - timedelta(days=30), closures),
    }
    return {
        "repository": counts, "community": community,
        "last_7_days_workflow_runs": workflow_runs(api, token, now.date(), archive.setdefault("workflow_runs", {})),
    }


def format_links(items):
    links = [f"[{label}]({target})" for label, target in items]
    links[0] = f"[{items[0][0][0].upper()}{items[0][0][1:]}]({items[0][1]})"
    if len(links) == 1:
        return links[0]
    return ", ".join(links[:-1]) + " and " + links[-1]


def archive_links(data, traffic_ok):
    def has_file(name):
        return traffic_ok or (data is not None and (data / name).is_file())

    has_discovery = traffic_ok or (
        data is not None
        and (data / "discovery-snapshots").is_dir()
        and any((data / "discovery-snapshots").glob("*.json"))
    )
    links = [
        "- [Summary](data/summary.json) and [collection status](data/latest.json)",
        "- [Repository and workflow history](data/activity-daily.json)",
    ]
    if has_file("traffic-daily.json"):
        links.append("- [Daily traffic](data/traffic-daily.json)")
    discovery = [
        (label, f"data/{target}")
        for label, target, present in [
            ("referrers", "referrers.json", has_file("referrers.json")),
            ("popular paths", "popular-paths.json", has_file("popular-paths.json")),
            ("overlapping 14-day rankings", "discovery-snapshots/", has_discovery),
        ]
        if present
    ]
    if discovery:
        links.append("- " + format_links(discovery))
    links.append(
        "- [Release snapshots](data/release-snapshots/) and [observed maxima](data/release-asset-history.json)"
    )
    return links


def render_readme(summary, data=None):
    releases = summary["releases"]
    activity = summary["activity"]
    counts = activity["repository"]
    lines = [
        "# Vela distribution metrics", "",
        f'Updated {summary["generated_at"]} · {counts["stars"]} stars · '
        f'{counts["forks"]} forks · {counts["watchers"]} watchers', "",
        "## Package downloads", "",
        "| Release | Arch | Fedora | Ubuntu | Total | 24h | 7d | 14d | 30d |",
        "| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |",
    ]
    for row in sorted(releases["by_release"], key=lambda r: r["published_at"] or "", reverse=True):
        if not re.fullmatch(r"v[0-9]+(?:\.[0-9]+)*", row["tag"]):
            continue
        distro = row["packages"]["by_distribution"]
        cells = [row["tag"], distro["arch"], distro["fedora"], distro["ubuntu"], row["packages"]["total"]]
        for days in MILESTONES:
            sample = (row["package_milestones"] or {}).get(f"{days}d")
            cells.append(f'{sample["total"]} ({sample["age_hours"]:g}h)' if sample else "—")
        lines.append("| " + " | ".join(map(str, cells)) + " |")
    lines += [
        "", "Numbered releases only. Each milestone shows the first archived count within 24 hours",
        "of reaching that age, with actual hours since publication. A dash means no sample.",
        "Counts exclude checksums and include repeat downloads and automation.", "",
        "## Activity", "",
        "| Metric | Last 30 full UTC days | Previous 30 |", "| --- | ---: | ---: |",
    ]
    periods = ("last_30_complete_days", "previous_30_complete_days")
    if summary["traffic"]:
        for kind, field, label in [
            ("views", "count", "Page views"), ("views", "median_daily_uniques", "Median daily visitors"),
            ("clones", "count", "Clones"),
        ]:
            windows = [summary["traffic"][kind][period] for period in periods]
            values = [str(w[field]) if w["complete"] else "—" for w in windows]
            lines.append(f"| {label} | " + " | ".join(values) + " |")
    for key, label in [
        ("issues_opened", "External issues opened"), ("issues_closed", "External issues closed"),
        ("median_hours_to_close", "Median hours to close an issue"),
        ("pull_requests_opened", "External PRs opened"), ("pull_requests_merged", "External PRs merged"),
        ("new_authors", "New authors"), ("returning_authors", "Returning authors"),
    ]:
        values = [activity["community"][period][key] for period in periods]
        lines.append(f"| {label} | " + " | ".join("—" if v is None else str(v) for v in values) + " |")
    traffic_ok = summary["sources"]["traffic"]["status"] == "ok"
    lines += [
        "", "Authors opened issues or PRs. Counts exclude BrandoDev and bot accounts.",
        f'GitHub recorded {sum(activity["last_7_days_workflow_runs"].values())} workflow runs '
        "in the last seven full UTC days.",
        "Clones can include CI. No Vela runtime telemetry is collected.", "",
        "## Archive", "",
        *archive_links(data, traffic_ok),
        "", "Gaps are unknown. Daily uniques cannot be added to estimate distinct people.", "",
    ]
    return "\n".join(lines)


def collect(repo, output, releases_token, traffic_token, now=None):
    now = now or datetime.now(UTC)
    if now.tzinfo is None or now.utcoffset() != timedelta(0):
        raise ValueError("Collection time must be UTC")
    today = now.date()
    day = today.isoformat()
    timestamp = now.isoformat(timespec="seconds")
    api = f"https://api.github.com/repos/{repo}"
    data = output / "data"

    releases = list(paginate(api + "/releases", releases_token))
    assets = {}
    for release in releases:
        for item in paginate(api + f"/releases/{release['id']}/assets", releases_token):
            assets[str(natural(item["id"], "asset.id"))] = {
                "name": item["name"],
                "release_tag": release["tag_name"],
                "downloads": natural(item["download_count"], "asset.download_count"),
            }

    traffic_path = data / "traffic-daily.json"
    history = read_json(traffic_path, {"schema_version": SCHEMA_VERSION, "clones": {}, "views": {}})
    referrers = paths = None
    traffic_status = "not_configured"
    if traffic_token:
        for kind in ("clones", "views"):
            merge_traffic(history, kind, github_json(api + f"/traffic/{kind}?per=day", traffic_token))
        referrers = popular(github_json(api + "/traffic/popular/referrers", traffic_token), "referrers")
        paths = popular(github_json(api + "/traffic/popular/paths", traffic_token), "paths")
        traffic_status = "ok"
        history["schema_version"] = SCHEMA_VERSION
        history["last_collected_at"] = timestamp

    snapshots = data / "release-snapshots"
    earlier = sorted(path for path in snapshots.glob("*.json") if path.stem < day)
    previous_date = earlier[-1].stem if earlier else None
    previous = read_json(earlier[-1], {}) if earlier else None
    delta = downloads_delta(previous["assets"], assets) if previous else None
    asset_history = track_asset_history(
        read_json(data / "release-asset-history.json", {"schema_version": SCHEMA_VERSION, "assets": {}}),
        assets, timestamp,
    )
    total = sum(asset["downloads"] for asset in assets.values())
    observed = sum(asset["max_downloads_observed"] for asset in asset_history["assets"].values())
    snapshot = {
        "schema_version": SCHEMA_VERSION, "collected_at": timestamp,
        "releases": len(releases), "assets": assets, "total_downloads_current_assets": total,
    }
    packages = package_counts(assets.values())
    activity_path = data / "activity-daily.json"
    archive = read_json(activity_path, {"schema_version": SCHEMA_VERSION})
    activity = repository_activity(api, releases_token, now, archive)
    archive["last_collected_at"] = timestamp
    latest = {
        "schema_version": SCHEMA_VERSION, "collected_at": timestamp, "repository": repo,
        "traffic_status": traffic_status, "releases": len(releases),
        "package_downloads_total": packages["total"],
        "release_assets": len(assets), "release_asset_downloads_total": total,
        "release_asset_downloads_observed_maxima": observed,
        "downloads_since_previous_snapshot": delta,
        "previous_snapshot_date": previous_date,
    }
    summary = {
        "schema_version": SCHEMA_VERSION, "generated_at": timestamp, "repository": repo,
        "sources": {
            "activity": {"status": "ok", "last_collected_at": timestamp},
            "traffic": {"status": traffic_status, "last_collected_at": history.get("last_collected_at")},
            "releases": {"status": "ok", "last_collected_at": timestamp},
        },
        "activity": activity,
        "traffic": summarize_traffic(history, today) if traffic_status == "ok" else None,
        "releases": {
            "release_count": len(releases), "asset_count": len(assets),
            "downloads_current_assets": total, "downloads_observed_maxima": observed,
            "downloads_since_previous_daily_snapshot": delta,
            "previous_snapshot_date": previous_date, "by_release": summarize_releases(releases, snapshots, snapshot),
            "packages": packages,
            "packages_observed_maxima": package_counts(asset_history["assets"].values(), "max_downloads_observed"),
        },
        "top_referrers": referrers,
        "popular_paths": paths,
    }

    readme = render_readme(summary, data)
    # Validate every upstream response before changing any output file.
    if traffic_status == "ok":
        write_json(traffic_path, history)
        common = {
            "schema_version": SCHEMA_VERSION, "collected_at": timestamp,
            "window": "rolling_14_days", "coverage": "top_10_only",
        }
        write_json(data / "referrers.json", {**common, "items": referrers})
        write_json(data / "popular-paths.json", {**common, "items": paths})
        write_json(data / "discovery-snapshots" / f"{day}.json", {
            **common, "referrers": referrers, "popular_paths": paths,
        })
    write_json(data / "release-asset-history.json", asset_history)
    write_release_snapshot(snapshots, day, snapshot)
    write_json(activity_path, archive)
    write_json(data / "latest.json", latest)
    write_json(data / "summary.json", summary)
    (output / "README.md").write_text(readme, encoding="utf-8")
    print(json.dumps(latest, indent=2, sort_keys=True))
    return latest


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--repo", default=os.getenv("GITHUB_REPOSITORY", "vela-desktop/vela"))
    args = parser.parse_args()
    collect(args.repo, args.output, os.getenv("GITHUB_TOKEN", ""), os.getenv("VELA_TRAFFIC_TOKEN", ""))


if __name__ == "__main__":
    main()
