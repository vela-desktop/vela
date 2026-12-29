# GitHub distribution metrics

Daily and manually triggered GitHub-side aggregate statistics, with no
Vela runtime telemetry. The schedule asks for 03:17 UTC; GitHub starts scheduled
runs late when it is busy, often by hours, so `collected_at` is the real time.
Pull requests run collector tests with read-only access.

## Sources and interpretation

The collector archives GitHub clone and page-view traffic by UTC day, plus
top-ten referrers and popular paths. Traffic API daily data goes back at most
14 days. Rankings are **rolling 14-day top-ten aggregates**, NOT daily values;
do not add overlapping rankings or daily uniques to estimate distinct people.

GitHub Release download counters are tracked per release and asset ID.
`downloads_current_assets` is the sum of existing asset counters;
`downloads_observed_maxima` preserves last-known maxima for deleted assets.
Neither is an exact lifetime unique-user count. Daily snapshot deltas cover
the interval between observed snapshots, not necessarily 24 hours, and new
assets can have downloads predating their first observation.

No source archive downloads, Actions artifact downloads, local builds,
package-manager installs, Vela starts or crash statistics are collected.

### Comparing releases

The generated README shows numbered releases and links to the full archive.
The existing asset totals still include every file. For a package-only total,
use `releases.packages` in the summary, or `packages` on a release row.
The collector groups Vela's current formats by suffix (`.pkg.tar.zst` for Arch,
`.rpm` for Fedora and `.deb` for Ubuntu). Signatures and checksum files stay
out of these counts. `packages_observed_maxima` also covers removed assets.
Repeat downloads, CI and manual testing can all affect these figures.

Each release row includes GitHub's `published_at` and `package_milestones`.
For each of 1, 7, 14 and 30 days, the collector takes the first archived
snapshot for that tag at or after the target and less than 24 hours late.
Compare `age_hours` and `collected_at` alongside the package counts. A
missing or future observation is null. A release without a publication time
has no milestones. This works with existing snapshots and reads at most two
UTC dates per milestone. It assumes numbered release tags are never reused.

### Sampling decisions for the main collector (schema 1)

The collector on `main` allows one daily collection interval after each target
because scheduled runs can start late. Requiring an exact timestamp would
discard most samples. Accepting the next observation without a cutoff could
count several extra days of downloads. Before replacing a daily release
snapshot, the collector saves the earlier observation under its UTC time.
Milestones use the first qualifying sample across runs. Daily deltas still
use the last sample of the previous observed day.

Daily means and medians use observed days because a missing day gives no
evidence of zero traffic. Filling gaps with zeros would depress both figures.
Growth comparisons require full windows so that both periods cover equal time.

Issue closures use per-issue `closed` events for external issues active in the
60-day comparison range instead of `closed_at` or the repository-wide events
feed. Reading `closed_at` alone drops closures once an issue is reopened,
persisting observed `closed_at` values in the archive misses same-day
reopenings, and the repository-wide feed mixes in PR and label events.

The rerun regression test retains 7 downloads at 46 hours after collections
at 47, 49 and 72 hours. Replaying the 17 December 2026 archive preserved the
existing summary fields and produced 62 packages at 181.1 hours for v0.2.0.
Its 24-hour observation remained empty.

### Repository and community activity

The collector samples stars, forks and watchers (GitHub's `subscribers_count`)
on each run. A second run on the same UTC date replaces that day's sample.
For Actions, it requests the number of workflow runs created yesterday and
fills gaps in the preceding six days. The counts cover all workflows. They
help explain clone spikes but cannot identify which clones came from CI.

The `activity.community` summary compares the last 30 full UTC days with
the preceding 30. The collector reads all pages of both issues and pull
requests in creation order to identify earlier authors. It skips PRs in
the issues listing and counts them only from the pull requests endpoint.
If that request fails, collection stops before publishing a partial snapshot.
Only aggregate results are written. Author IDs and logins stay in memory.
The counts include GitHub User accounts other than BrandoDev. They exclude
bot accounts and records without an author.

- An author opened at least one issue or PR in the window. Returning authors
  had already opened one before the window. New authors had no earlier record.
- Each opening, issue closure and PR merge belongs to its own event date,
  even when the opening falls outside the window. For external issues updated
  within the 60-day comparison range, the collector reads GitHub's issue
  events endpoint and counts each `closed` event on its own date, measuring
  time to close from issue creation. Reopening an issue does not remove an
  earlier closure from its period. Median hours to close is null if no issues
  closed.

## Public output on the separate metrics branch

| File | Meaning |
| --- | --- |
| data/latest.json | Latest totals and data source status |
| data/summary.json | Versioned, dashboard-friendly traffic and release summary |
| data/activity-daily.json | Repository samples and workflow run counts by UTC date |
| data/traffic-daily.json | Per-day clone/view history |
| data/referrers.json | Latest rolling-14-day top-ten referral sources |
| data/popular-paths.json | Latest rolling-14-day top-ten paths |
| data/discovery-snapshots/YYYY-MM-DD.json | Archived overlapping top-ten windows |
| data/release-snapshots/YYYY-MM-DD.json | Latest asset counters for that UTC day |
| data/release-snapshots/YYYY-MM-DD/HHMMSS.json | Earlier observations replaced by same-day runs |
| data/release-asset-history.json | Highest observed counter for each asset ID |

JSON documents include `schema_version: 1` and collection timestamps.
Traffic summaries compare consecutive 7-day and 30-day windows, excluding
today's incomplete UTC day. Each window reports `observed_days`, `complete`
and the mean and median of daily unique counts over observed days. A window
with no samples has null daily statistics. The README omits partial traffic
totals and shows a dash for incomplete windows. Growth requires two complete
windows and a nonzero previous count.

## Setup

The collector is configured: `data/latest.json` on the `metrics` branch
reports `traffic_status: ok`. To set it up again, for example after the token
expires:

1. Create a fine-grained PAT scoped to **vela-desktop/vela** with repository
   **Administration: Read-only** (organization approval may be necessary).
2. Store it in Actions secrets as `VELA_TRAFFIC_TOKEN`.
3. Allow `contents: write` to the generated `metrics` branch in applicable rulesets.
4. Trigger Actions → Distribution metrics → Run workflow and check `traffic_status`.

The collection job uses the built-in `GITHUB_TOKEN` with `actions: read`,
`issues: read`, `pull-requests: read` and `contents: write`. The pull request
test job stays read-only.
Only the traffic requests use the PAT. Without the PAT, release metrics
are still collected but traffic is marked `not_configured` rather than zero;
previous traffic history remains archived. The generated README links only
to traffic outputs that exist in the archive. A configured but invalid PAT
fails the collection instead of committing misleading partial results.

## Validation

Run `python3 -m unittest discover -s scripts/tests -p 'test_github_distribution_metrics.py'`.
The dedicated PR workflow runs the same tests, covering mocked API responses,
retry on transient failures, payload validation, missing token, historical
assets and incomplete windows.

GitHub provides traffic history only for approximately 14 days. Monitor workflow
health and timestamps; inactivity can disable scheduled workflows on public repos.
