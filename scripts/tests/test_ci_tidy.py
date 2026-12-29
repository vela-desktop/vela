# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
import asyncio
from contextlib import redirect_stdout
import importlib.util
import io
import json
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

spec = importlib.util.spec_from_file_location("tidy", Path(__file__).parents[1] / "ci-tidy.py")
tidy = importlib.util.module_from_spec(spec)
spec.loader.exec_module(tidy)


class Sharding(unittest.TestCase):
    def test_longest_first_with_stable_ties(self):
        costs = dict(a=8, b=1, c=1, d=7, e=2, f=2)
        parts = tidy.partition(set(costs), costs, 3)
        self.assertEqual(parts, [["a"], ["d"], ["e", "f", "b", "c"]])
        # Every third name would put the two expensive files together.
        self.assertEqual(max(sum(costs[name] for name in part) for part in parts), 8)

    def test_new_files_use_current_lane_upper_quartile(self):
        costs = dict(a=1, b=2, c=3, d=4, e=10, stale=999)
        self.assertEqual(tidy.partition(set("abcdeX"), costs, 2), [["e", "b"], ["X", "d", "c", "a"]])
        self.assertEqual(tidy.partition(set("abc"), {}, 2), [["a", "c"], ["b"]])

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.out = Path(tmp.name)

    def test_three_databases_cover_the_tools_lane_once(self):
        entries = [dict(directory=str(tidy.ROOT), file=f"dir/{name}", command=f"clang {name}")
                   for name in ("a.c", "x.cpp", "a test.cpp", "y.cpp", "z.c")]
        database = self.out / "compile_commands.json"
        database.write_text(json.dumps(entries))
        tidy.prepare(self.out, "qt", "1/1")
        (self.out / "source.txt").write_text(f"{tidy.ROOT}\n")
        self.assertEqual((self.out / "files-cpp.txt").read_text().splitlines(),
                         [str(tidy.ROOT / "dir" / name) for name in ("a test.cpp", "x.cpp", "y.cpp")])
        combined = []
        for i in range(1, 4):
            database.write_text(json.dumps(entries[i:] + entries[:i]))
            tidy.prepare(self.out, "qt", f"{i}/3")
            combined.extend(json.loads((self.out / "tidy/compile_commands.json").read_text()))
            names = json.loads((self.out / f"tidy-{i}.json").read_text())
            (self.out / f"clang-tidy-{i}.log").write_text("".join(
                f"[{n}/{len(names)}][0.1s] clang-tidy '{tidy.ROOT / name}'\n"
                for n, name in enumerate(names, 1)))
        self.assertCountEqual(combined, entries)
        tidy.check(self.out)
        lane = self.out / "tidy-lane.json"
        full = lane.read_text()
        lane.write_text(json.dumps(json.loads(full) + ["unassigned.cpp"]))
        with self.assertRaisesRegex(SystemExit, "unassigned.cpp"):
            tidy.check(self.out)
        lane.write_text(full)
        first = self.out / "clang-tidy-1.log"
        log = first.read_text()
        for invalid in ("", log.splitlines()[0], log + log, log.replace("/dir/", "/other/")):
            first.write_text(invalid)
            with self.assertRaises(SystemExit):
                tidy.check(self.out)
        first.write_text(log)
        third = self.out / "tidy-3.json"
        complete = json.loads(third.read_text())
        for invalid in ([], complete * 2, complete + ["unknown.c"]):
            third.write_text(json.dumps(invalid))
            with self.assertRaises(SystemExit):
                tidy.check(self.out)
        third.unlink()
        with self.assertRaises(FileNotFoundError):
            tidy.check(self.out)

    def test_worker_starts_expensive_files_first_and_finishes_after_failure(self):
        names = ["a.c", "b.c", "long test.cpp", "d.c"]
        entries = [dict(directory=str(tidy.ROOT), file=n, command=f"clang {n}") for n in names]
        (self.out / "compile_commands.json").write_text(json.dumps(entries))
        (self.out / "source.txt").write_text(f"{tidy.ROOT}\n")
        costs = self.out / "costs.json"
        costs.write_text(json.dumps({"qt": dict(zip(names, [3, 5, 6, 1], strict=True))}))
        with patch.object(tidy, "COSTS", costs):
            tidy.prepare(self.out, "qt", "1/2")
        # A nonzero exit and invalid diagnostics must both fail the shard
        # without dropping the remaining files or their diagnostics.
        start = asyncio.create_subprocess_exec
        flags = ["-checks=test", "-p=a b", "-quiet"]
        for error in ("raise SystemExit(23)", "sys.stderr.buffer.write(b'\\xff')", "pass"):
            calls = []

            async def launch(tool, *args, **kwargs):
                calls.append((tool, *args))
                code = "import sys; " + (error if len(calls) == 1 else "print('last diagnostic', file=sys.stderr)")
                return await start(sys.executable, "-c", code, **kwargs)

            with patch.object(asyncio, "create_subprocess_exec", launch), redirect_stdout(io.StringIO()) as log:
                status = asyncio.run(tidy.run(self.out, "1/2", 1, flags))
            self.assertEqual(status, int(error != "pass"))
            expected = ["long test.cpp", "d.c"]
            self.assertEqual(calls, [("clang-tidy", *flags, str(tidy.ROOT / n)) for n in expected])
            self.assertIn("last diagnostic", log.getvalue())
            output = self.out / "clang-tidy-1.log"
            output.write_text(log.getvalue())
            self.assertEqual(list(tidy.measure(output)), expected)

    def test_cancellation_reaps_active_workers_and_stops_dispatch(self):
        tidy.manifest(self.out, "1/3").write_text(json.dumps(["a", "b", "c"]))
        start = asyncio.create_subprocess_exec
        children = []

        async def cancel():
            active = asyncio.Event()

            async def launch(*args, **kwargs):
                child = await start(sys.executable, "-c", "import time; time.sleep(20)", **kwargs)
                children.append(child)
                if len(children) == 2:
                    active.set()
                return child

            with patch.object(asyncio, "create_subprocess_exec", launch):
                task = asyncio.create_task(tidy.run(self.out, "1/3", 2, []))
                await asyncio.wait_for(active.wait(), timeout=5)
                task.cancel()
                with self.assertRaises(asyncio.CancelledError):
                    await task

        asyncio.run(cancel())
        self.assertEqual(len(children), 2)
        self.assertTrue(all(child.returncode is not None for child in children))

    def test_refresh_requires_all_timings_and_keeps_lanes_separate(self):
        for lane, seconds in (("native", 0), ("qt", 12)):
            for i in range(1, 4):
                folder = self.out / f"static-analysis-{lane}-logs-{i}"
                folder.mkdir()
                (folder / "source.txt").write_text("/runner/vela\n")
                log = folder / f"clang-tidy-{i}.log"
                log.write_text(f"[ 1/1][{seconds}.0s] clang-tidy -quiet '/runner/vela/test {i}.cpp'\n")
        target = self.out / "costs.json"
        with patch.object(tidy, "COSTS", target):
            tidy.update(self.out)
            expected = json.loads(target.read_text())
            self.assertEqual(expected["native"]["test 1.cpp"], 1)
            self.assertEqual(expected["qt"]["test 1.cpp"], 120)
            log.unlink()
            with self.assertRaisesRegex(SystemExit, "expected one qt clang-tidy log"):
                tidy.update(self.out)
            for bad in ("[1/2][1.1s] clang-tidy /runner/vela/a.cpp",
                        "[1/1][1.1s] clang-tidy '/runner/vela/test 1.cpp'"):
                log.write_text(bad)
                with self.assertRaises(SystemExit):
                    tidy.update(self.out)
                self.assertEqual(json.loads(target.read_text()), expected)
