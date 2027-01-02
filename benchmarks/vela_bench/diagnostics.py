# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

"""Bounded presentation diagnostics, separate from qualified benchmarks."""

import hashlib
import html
import json
import os
from pathlib import Path
import re
import shutil
import statistics
import tempfile

from . import BenchError
from .archive import atomic_json, decode_json, read_json
from .targets import MEASURED

SCENARIOS = {"baseline": 0, "client-delay": 40}
FRAMES = 120
PROBE_UNIT = "vela-benchmark-probe.service"
MAX_PROBE_BYTES = 2 * 1024 * 1024
MAX_PROBE_INT = (1 << 64) - 1


def distribution(values):
    if not values:
        return None
    ordered = sorted(value / 1_000_000 for value in values)
    def percentile(fraction):
        position = (len(ordered) - 1) * fraction
        lower = int(position)
        return ordered[lower] + (ordered[min(lower + 1, len(ordered) - 1)] - ordered[lower]) * (position - lower)
    return {"samples": len(ordered), "min": ordered[0], "p50": percentile(.5), "p95": percentile(.95),
            "max": ordered[-1], "mean": statistics.mean(ordered)}


TIMED_COMMIT = 'flush-before-logging-v1'


def verify_timed_commit(rows):
    if not any(row.get('event') == 'probe' and row.get('timed_commit') == TIMED_COMMIT for row in rows):
        raise BenchError('Missing timed commit evidence. Rebuild vela-bench-probe and refresh setup')
    clock = next(row for row in rows if row['event'] == 'clock')
    if clock['presentation_clock_id'] == clock['monotonic_clock_id'] and any(
            row['commit_clock_ns'] != row['monotonic_ns'] for row in rows if row['event'] == 'commit'):
        raise BenchError('Commit timestamps disagree in a shared clock domain')


def verify_refresh(rows, profile):
    """Require VSYNC feedback compatible with the selected physical mode."""
    mode = profile.get('mode') if isinstance(profile, dict) else None
    mhz = mode.get('refresh_mhz') if isinstance(mode, dict) else None
    if type(mhz) is not int or mhz <= 0:
        raise BenchError('Missing fixed refresh for physical presentation feedback')
    period = 1_000_000_000_000 / mhz
    shown = [r for r in rows if r.get('event') == 'presented']
    if not shown or any(not row['flags'] & 1 or abs(row['refresh_ns'] - period) > .03 * period for row in shown):
        raise BenchError('Presentation feedback does not verify the declared fixed refresh')


def parse_probe(raw, *, frames=FRAMES, delay=0, method="wayland-presentation-v1", scope="diagnostic-client-only",
                physical_profile=None):
    """Validate bounded unprivileged output before deriving any statistics."""
    if len(raw.encode("utf-8")) > MAX_PROBE_BYTES or not raw.endswith("\n"):
        raise BenchError("Probe stream is oversized or truncated")
    try:
        rows = [decode_json(line) for line in raw.splitlines()]
    except (ValueError, UnicodeError) as exc:
        raise BenchError(f"Invalid probe JSON: {exc}") from exc
    if not rows or any(not isinstance(row, dict) for row in rows):
        raise BenchError("Invalid probe records")
    def integer(row, key):
        value = row.get(key)
        if type(value) is not int or value < 0 or value > MAX_PROBE_INT:
            raise BenchError(f"Invalid probe integer: {key}")
        return value
    clocks, metadata, commits, feedback, final = [], [], {}, {}, []
    for index, row in enumerate(rows):
        event = row.get("event")
        if event == "clock":
            if index != 0:
                raise BenchError("Probe clock must precede samples")
            integer(row, "presentation_clock_id")
            integer(row, "monotonic_clock_id")
            clocks.append(row)
        elif event == "probe":
            if index != 1 or type(row.get("schema")) is not int or row["schema"] != 1 or row.get("method") != method or row.get("scope") != scope:
                raise BenchError("Unsupported probe method or scope")
            if integer(row, "frames") != frames or integer(row, "delay_requested_ms") != delay:
                raise BenchError("Probe scenario differs from requested workload")
            metadata.append(row)
        elif event == "commit":
            frame = integer(row, "frame")
            if len(metadata) != 1 or frame != len(commits) + 1 or frame > frames:
                raise BenchError("Invalid probe submission identity")
            integer(row, "commit_clock_ns")
            integer(row, "monotonic_ns")
            if integer(row, "delay_elapsed_ns") < delay * 1_000_000:
                raise BenchError("Known client delay was not observed")
            if commits and (row["commit_clock_ns"] < commits[frame - 1]["commit_clock_ns"]
                            or row["monotonic_ns"] < commits[frame - 1]["monotonic_ns"]):
                raise BenchError("Probe submission clock moved backwards")
            commits[frame] = row
        elif event in ("presented", "discarded"):
            frame = integer(row, "frame")
            if frame not in commits or frame in feedback:
                raise BenchError("Unmatched or duplicate presentation feedback")
            if integer(row, "received_monotonic_ns") < commits[frame]["monotonic_ns"]:
                raise BenchError("Feedback receipt predates submission")
            if event == "presented":
                if integer(row, "commit_clock_ns") != commits[frame]["commit_clock_ns"]:
                    raise BenchError("Feedback refers to a different submission clock")
                if integer(row, "presentation_ns") < row["commit_clock_ns"]:
                    raise BenchError("Presentation predates submission")
                for key in ("refresh_ns", "sequence", "flags"):
                    integer(row, key)
                # DRM timestamps the end of vblank/start of active scanout;
                # an interrupt delivered inside vblank can precede that time.
                # Bound this lead by one reported refresh for vsynced feedback.
                # https://docs.kernel.org/gpu/drm-kms.html#c.drm_crtc_funcs.get_vblank_timestamp
                allowance = row['refresh_ns'] if row['flags'] & 1 else 0
                if (clocks[0]['presentation_clock_id'] == clocks[0]['monotonic_clock_id']
                        and row['presentation_ns'] > row['received_monotonic_ns'] + allowance):
                    raise BenchError('Presentation timestamp exceeds the refresh bound after its feedback receipt')
            feedback[frame] = row
        elif event == "summary":
            if index != len(rows) - 1 or row.get("complete") is not True:
                raise BenchError("Probe did not complete")
            final.append(row)
        else:
            raise BenchError("Unknown probe event")
    presented = [feedback[frame] for frame in sorted(feedback) if feedback[frame]["event"] == "presented"]
    discarded = len(feedback) - len(presented)
    if (len(clocks) != 1 or len(metadata) != 1 or len(final) != 1 or len(commits) != frames
            or len(feedback) != frames or not presented or integer(final[0], "committed") != frames
            or integer(final[0], "presented") != len(presented) or integer(final[0], "discarded") != discarded):
        raise BenchError("Incomplete or inconsistent probe counts")
    # Older diagnostics sampled the two clocks independently. A probe that
    # declares a timed commit must meet the same contract on capture and replay.
    if "timed_commit" in metadata[0]:
        verify_timed_commit(rows)
    intervals = [b["presentation_ns"] - a["presentation_ns"] for a, b in zip(presented, presented[1:])]
    if any(value < 0 for value in intervals):
        raise BenchError("Presentation clock moved backwards")
    if physical_profile is not None:
        verify_refresh(presented, physical_profile)
    return {"method": method, "scope": scope, "clock": clocks[0],
            "frames": frames, "presented": len(presented), "discarded": discarded,
            "client_delay_ms": delay, "submission_to_presentation_ms": distribution([
                row["presentation_ns"] - row["commit_clock_ns"] for row in presented]),
            "presentation_intervals_ms": distribution(intervals),
            "client_sleep_ms": distribution([row["delay_elapsed_ns"] for row in commits.values()]),
            "feedback_flags": sorted({row["flags"] for row in presented}),
            "raw_sha256": hashlib.sha256(raw.encode("utf-8")).hexdigest()}


def user_prefix(record, layout):
    uid, gid = record["uid"], record["gid"]
    runtime = str(layout.path(f"run/user/{uid}"))
    # PID 1's user manager supplies the desktop's Wayland environment and
    # its existing mount namespace. The root controller never executes the
    # client itself and never guesses a Wayland socket from /run/user.
    return ["setpriv", f"--reuid={uid}", f"--regid={gid}", "--clear-groups", "/usr/bin/env", "-i",
            "PATH=/usr/bin:/bin", "LANG=C.UTF-8", "HOME=" + str(layout.home), "XDG_RUNTIME_DIR=" + runtime,
            "DBUS_SESSION_BUS_ADDRESS=unix:path=" + runtime + "/bus"]


def user_command(record, layout, operation, command, runtime_seconds=25):
    if operation not in ("probe", "display", "capture", "calibration", "measurement", "producer", "scene", "observation") or runtime_seconds not in (25, 60, 120, 180, 240):
        raise BenchError("Unknown fixed diagnostic operation")
    return user_prefix(record, layout) + ["/usr/bin/systemd-run", "--user",
            "--quiet", "--wait", "--pipe", "--collect", "--service-type=exec", "--unit=vela-benchmark-" + operation + ".service",
            f"--property=RuntimeMaxSec={runtime_seconds}", "--property=TimeoutStopSec=3", "--property=NoNewPrivileges=yes", *command]


def stop_instrument(host, record, layout, operation):
    if operation not in ("probe", "display", "capture", "calibration", "measurement", "producer", "scene", "observation"):
        raise BenchError("Unknown fixed instrument unit")
    unit = 'vela-benchmark-' + operation + '.service'
    prefix = user_prefix(record, layout) + ['/usr/bin/systemctl', '--user']
    stopped = host.run(prefix + ['stop', unit], check=False, timeout=8)
    active = host.run(prefix + ['show', unit, '--property=ActiveState', '--value'], timeout=5)
    if stopped.returncode:
        # --collect removes successfully exited transient units before cleanup.
        # A missing unit is stopped, but require both native read-backs; other
        # stop errors must not become silent success.
        loaded = host.run(prefix + ['show', unit, '--property=LoadState', '--value'], timeout=5)
        if (stopped.returncode != 5 or active.stdout.strip() != 'inactive'
                or loaded.stdout.strip() != 'not-found'):
            from .host import HostOperationError
            raise HostOperationError(prefix + ['stop', unit], stopped.returncode,
                                     stopped.stdout, stopped.stderr)
    if active.stdout.strip() not in ('inactive', 'failed'):
        raise BenchError('Instrument still active after stop: ' + unit)


def probe_command(record, scenario, layout):
    if scenario not in SCENARIOS:
        raise BenchError("Unknown presentation diagnostic scenario")
    return user_command(record, layout, "probe", [str(layout.probe), "--frames", str(FRAMES),
                        "--delay-ms", str(SCENARIOS[scenario]), "--timeout", "20"])


def probe_profile(state):
    """Only standalone diagnostics may run without a fixed physical mode."""
    snapshot = state.get("conditions_snapshot")
    if snapshot is None and not state.get("plan", {}).get("controlled_conditions"):
        return None
    if not isinstance(snapshot, dict) or not isinstance(snapshot.get("profile"), dict):
        raise BenchError("Missing controlled display profile for presentation probe")
    return snapshot["profile"]


def run_probe(host, record, directory, target, scenario, layout, *, physical_profile=None):
    if target not in MEASURED or scenario not in SCENARIOS:
        raise BenchError("Unknown fixed presentation diagnostic operation")
    prefix = directory / f"{target}-{scenario}"
    outcome = {"target": target, "scenario": scenario, "status": "failed", "frames": FRAMES,
               "client_delay_ms": SCENARIOS[scenario], "probe_sha256": record["files"].get(str(layout.probe))}
    try:
        result = host.run(probe_command(record, scenario, layout), check=False, timeout=32)
        # Raw stdout/stderr survive parse failure as well as a nonzero exit.
        prefix.with_suffix(".jsonl").write_text(result.stdout, encoding="utf-8")
        prefix.with_suffix(".stderr").write_text(result.stderr, encoding="utf-8")
        outcome["returncode"] = result.returncode
        outcome["stderr"] = result.stderr[:16384]
        if result.returncode:
            raise BenchError(f"Probe exited with status {result.returncode}; see its saved stderr")
        outcome["metrics"] = parse_probe(result.stdout, delay=SCENARIOS[scenario], physical_profile=physical_profile)
        outcome["status"] = "complete"
    except (BenchError, OSError) as exc:
        outcome["error"] = str(exc)
    finally:
        try:
            stop_instrument(host, record, layout, "probe")
        except (BenchError, OSError) as exc:
            outcome["status"] = "failed"
            outcome.pop("metrics", None)
            failure = f"Probe stop failed: {exc}"
            outcome["error"] = f"{outcome['error']}. {failure}" if outcome.get("error") else failure
    atomic_json(prefix.with_suffix(".json"), outcome)
    return outcome


def read_bounded_text(path, limit=MAX_PROBE_BYTES):
    with Path(path).open("rb") as stream:
        raw = stream.read(limit + 1)
    if len(raw) > limit:
        raise BenchError("Probe stream is oversized or truncated")
    try:
        return raw.decode("utf-8")
    except UnicodeDecodeError as exc:
        raise BenchError(f"Invalid UTF-8 in {path}: {exc}") from exc


def pilot_results(directory, state):
    plan = state.get("plan", {})
    order = plan.get("target_order", list(plan.get("targets", {})))
    if not isinstance(order, list) or any(target not in MEASURED for target in order):
        raise BenchError("Invalid pilot target order")
    samples = []
    for target in order:
        for scenario, delay in SCENARIOS.items():
            prefix = directory / f"{target}-{scenario}"
            if not prefix.with_suffix(".json").exists():
                samples.append({"target": target, "scenario": scenario, "status": "not-run"})
                continue
            row = read_json(prefix.with_suffix(".json"))
            if not isinstance(row, dict) or row.get("target") != target or row.get("scenario") != scenario:
                raise BenchError("Saved probe scenario identity changed")
            if row.get("status") == "complete":
                raw = read_bounded_text(prefix.with_suffix(".jsonl"))
                metrics = parse_probe(raw, delay=delay, physical_profile=probe_profile(state))
                if metrics != row.get("metrics"):
                    raise BenchError("Saved probe summary differs from raw evidence")
                row["raw_jsonl"] = raw
            else:
                # Older failed stops could leave unaudited timings attached.
                # Preserve the diagnostic without publishing those numbers.
                row.pop("metrics", None)
                row.pop("raw_jsonl", None)
            samples.append(row)
    complete = bool(samples) and all(row.get("status") == "complete" for row in samples)
    logs = {}
    for name in ("vela-session-log.json", *(f"{target}-session-exit.json" for target in MEASURED),
                 *(f"{target}-session-stop.json" for target in MEASURED), "display-manager-recovery.json",
                 "conditions-recovery.json", "greeter-user-release.json",
                 "failed-operation.json", "input-isolation.json"):
        path = directory / name
        if path.exists():
            try:
                logs[name] = read_json(path)
            except BenchError as exc:
                logs[name] = {"status": "unreadable", "error": str(exc)}
    for target in order:
        path = directory / f"{target}-launch.stderr"
        if path.exists():
            with path.open("rb") as stream:
                size = stream.seek(0, 2)
                stream.seek(max(0, size - 131072))
                logs[path.name] = {"schema": 1, "status": "collected", "truncated": size > 131072,
                                   "text": stream.read(131072).decode("utf-8", errors="replace")}
    return {"kind": "session-presentation-diagnostic", "schema": 1, "run_id": state["run_id"],
            "stage": state["stage"], "result": state["result"], "error": state.get("error"),
            "lifecycle_result": state.get("lifecycle_result", "unknown"),
            "conditions_snapshot": state.get("conditions_snapshot"), "conditions_restore": state.get("conditions_restore"),
            "session_logs": logs,
            "cleanup_errors": state.get("cleanup_errors", []), "target_order": order,
            "targets": plan.get("targets", {}), "launcher_files": state.get("launcher_files", {}),
            "vela_sync_test": plan.get("vela_sync_test", False),
            "vela_runtime_environment": plan.get("vela_runtime_environment", {}),
            "diagnostics_requested": plan.get("presentation_probe", False),
            "diagnostics_complete": complete, "full_suite_complete": False,
            "performance_comparison_available": False, "samples": samples,
            "limits": ["Client protocol timestamps; no input or optical latency measurement.",
                       "Display layout, refresh, brightness and power conditions are not qualified.",
                       "No warm-up qualification, repeated campaign or desktop ranking.",
                       "Client CPU sleep is an instrument control, not slow-GPU workload B3."]}


def export_report(parent, result):
    # Refuse reuse, even when an earlier export has the same run identity.
    run_id = result["run_id"]
    if not isinstance(run_id, str) or not re.fullmatch(r"[0-9a-f]{32}", run_id):
        raise BenchError("Invalid diagnostic run identity")
    parent = Path(parent)
    parent.mkdir(parents=True, exist_ok=True)  # NOSONAR S8707: operator-selected local export parent, no agent/server.
    directory = parent / ("pilot-" + run_id)
    if directory.exists() or directory.is_symlink():
        raise FileExistsError(f"Report directory already exists: {directory}")

    def escape(value):
        return html.escape(str(value), quote=True)

    document = """<!doctype html><html lang="en"><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<meta http-equiv="Content-Security-Policy" content="default-src 'none'; style-src 'unsafe-inline'">
<title>Vela session presentation diagnostic</title><style>
body{font:16px/1.5 system-ui;max-width:70rem;margin:3rem auto;padding:0 1rem;background:#fafbfc;color:#18232b}
table{border-collapse:collapse;width:100%}th,td{text-align:left;padding:.5rem;border-bottom:1px solid #ccd4dc}
</style><h1>Session presentation diagnostic</h1>
<p>Unqualified client diagnostics. These results do not establish which desktop is faster.</p>"""
    document += f"<p>Kind: {escape(result['kind'])}. Run: {escape(run_id)}. Stage: {escape(result['stage'])}. Result: {escape(result['result'])}.</p>"
    if result.get("vela_sync_test"):
        flags = ", ".join(f"{key}={value}" for key, value in result["vela_runtime_environment"].items())
        document += f"<p>Vela sync-test profile ({escape(flags)}).</p>"
    if result.get("error"):
        document += f"<p>Error: {escape(result['error'])}</p>"
    for error in result["cleanup_errors"]:
        document += f"<p>Cleanup error: {escape(error)}</p>"
    for name, evidence in result.get("session_logs", {}).items():
        document += f"<details><summary>{escape(name)}</summary><pre>{escape(json.dumps(evidence, indent=2))}</pre></details>"
    document += "<table><tr><th>Desktop</th><th>Scenario</th><th>Status</th><th>Presented / discarded</th><th>Submission → presentation p50 / p95 (ms)</th></tr>"
    for row in result["samples"]:
        metrics = row.get("metrics") or {}
        counts = f"{metrics['presented']} / {metrics['discarded']}" if metrics else "—"
        times = metrics.get("submission_to_presentation_ms")
        times = f"{times['p50']:.3f} / {times['p95']:.3f}" if times else "—"
        document += "<tr>" + "".join(f"<td>{escape(value)}</td>" for value in
            (row["target"], row["scenario"], row["status"], counts, times)) + "</tr>"
        if row.get("error"):
            document += f"<tr><td colspan='5'>{escape(row['error'])}</td></tr>"
        if row.get("stderr"):
            document += f"<tr><td colspan='5'><pre>{escape(row['stderr'])}</pre></td></tr>"
    document += "</table><ul>" + "".join(f"<li>{escape(limit)}</li>" for limit in result["limits"]) + "</ul>"
    document += "<p>The JSON file retains validated raw feedback and diagnostic metadata.</p></html>\n"
    # Stage into a temporary directory and write through an O_NOFOLLOW dir_fd so
    # partial write failures never reserve the final pilot-<run_id> pathname.
    staging = Path(tempfile.mkdtemp(prefix=f".pilot-{run_id}.", dir=parent))
    published = False
    try:
        dir_fd = os.open(staging, os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW)
        try:
            for filename, payload in (
                ("summary.json", (json.dumps(result, indent=2, sort_keys=True, allow_nan=False) + "\n").encode("utf-8")),
                ("report.html", document.encode("utf-8")),
            ):
                fd = os.open(filename, os.O_WRONLY | os.O_CREAT | os.O_EXCL | os.O_NOFOLLOW, 0o600, dir_fd=dir_fd)
                with os.fdopen(fd, "wb") as stream:
                    stream.write(payload)
                    stream.flush()
                    os.fchmod(stream.fileno(), 0o600)
                    os.fsync(stream.fileno())
            os.fchmod(dir_fd, 0o700)
            os.fsync(dir_fd)
        finally:
            os.close(dir_fd)
        if directory.exists() or directory.is_symlink():
            raise FileExistsError(f"Report directory already exists: {directory}")
        os.rename(staging, directory)  # NOSONAR S8707: validated exclusive local report directory.
        published = True
        parent_fd = os.open(parent, os.O_RDONLY | os.O_DIRECTORY)  # NOSONAR S8707: fsync operator-selected local report parent.
        try:
            os.fsync(parent_fd)
        finally:
            os.close(parent_fd)
    finally:
        if not published:
            shutil.rmtree(staging, ignore_errors=True)
    return directory
