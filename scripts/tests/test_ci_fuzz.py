# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
"""Exercise the fuzzing workers without requiring Clang, Qt or live fuzzing."""
import os
from pathlib import Path
import re
import subprocess
import tempfile
import time
import unittest

ROOT = Path(__file__).resolve().parents[2]
WORKFLOW = (ROOT / ".github/workflows/fuzz.yml").read_text()
GROUPS = [line.split() for line in re.findall(r"^ +targets: (.+)$", WORKFLOW, re.M)]
PARSERS = sorted(path.name for path in (ROOT / "fuzz/corpus").iterdir() if path.is_dir())


class FuzzWorkers(unittest.TestCase):
    def setUp(self):
        self.temp = self.enterContext(tempfile.TemporaryDirectory())
        tools = Path(self.temp)
        self.env = dict(os.environ, PATH=f"{tools}:{os.environ['PATH']}", CC="compiler", CXX="compiler")
        (tools / "pkg-config").write_text('#!/bin/sh\nexit "${NO_QT:-0}"\n')
        (tools / "compiler").write_text("""#!/bin/sh
set -eu
while [ "$1" != -o ]; do shift; done
target=${2##*/vela-fuzz-}
echo "compile $target"
if [ "$target" = "${FAIL_BUILD:-}" ]; then exit 13; fi
cat > "$2" <<'FUZZ'
#!/bin/sh
set -eu
target=${0##*/vela-fuzz-}
echo "run $target $*"
if [ -n "${PID_DIR:-}" ]; then
    echo "$$" > "$PID_DIR/$target.pid"
    exec sleep 10
fi
if [ "$target" = "${CRASH:-}" ]; then
    echo "$target" > "${4#-artifact_prefix=}reproducer"
    exit 77
fi
FUZZ
chmod +x "$2"
""")
        for tool in ("compiler", "pkg-config"):
            (tools / tool).chmod(0o755)

    def invoke(self, *args, **env):
        return subprocess.run(args, cwd=ROOT, env=self.env | env, text=True,
                              capture_output=True, timeout=15)

    def test_partition_builds_each_parser_once_and_seeds_private_corpora(self):
        self.assertEqual(list(map(len, GROUPS)), [4, 4])
        self.assertEqual(sorted(sum(GROUPS, [])), PARSERS)
        for i, targets in enumerate(GROUPS):
            out = Path(self.temp) / f"group {i}"
            result = self.invoke("bash", "fuzz/ci.sh", out, "60", *targets)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            for target in targets:
                log = (out / "logs" / f"{target}.log").read_text()
                self.assertEqual(re.findall(r"^compile (.+)$", log, re.M), [target])
                self.assertIn(f"run {target} -max_total_time=60 -timeout=10 -rss_limit_mb=2048 "
                              f"-artifact_prefix=crashes/{target}/ -print_final_stats=1 corpus/{target}", log)
                seeds = ROOT / "fuzz/corpus" / target
                for seed in seeds.iterdir():
                    self.assertEqual((out / "corpus" / target / seed.name).read_bytes(), seed.read_bytes())

    def test_failure_does_not_skip_other_targets(self):
        targets = ["config", "icons", "calculator", "ddc"]
        for reason, status in (("FAIL_BUILD", 13), ("CRASH", 77)):
            with self.subTest(reason=reason):
                out = Path(self.temp) / reason
                result = self.invoke("bash", "fuzz/ci.sh", out, "600", *targets, **{reason: "config"})
                self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
                self.assertIn(f"config (exit {status})", result.stdout)
                if reason == "CRASH":
                    self.assertEqual((out / "crashes/config/reproducer").read_text(), "config\n")
                else:
                    self.assertNotIn("run config", result.stdout)
                for target in targets[1:]:
                    self.assertIn(f"run {target} -max_total_time=600", result.stdout)

    def test_default_build_and_missing_qt(self):
        out = Path(self.temp) / "default"
        result = self.invoke("sh", "fuzz/build.sh", out)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(sorted(re.findall(r"^compile (.+)$", result.stdout, re.M)), PARSERS)
        for target, status in (("ddc", 0), ("themefile", 1)):
            result = self.invoke("sh", "fuzz/build.sh", out, target, NO_QT="1")
            self.assertEqual(result.returncode, status, result.stderr)

    def test_cancellation_reaps_the_workers(self):
        root = Path(self.temp)
        targets = ["config", "icons"]
        with subprocess.Popen(["bash", "fuzz/ci.sh", root / "cancel", "60", *targets],
                              cwd=ROOT, env=self.env | {"PID_DIR": self.temp},
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE) as runner:
            try:
                deadline = time.monotonic() + 5
                while len(list(root.glob("*.pid"))) < len(targets):
                    self.assertLess(time.monotonic(), deadline)
                    time.sleep(0.01)
                runner.terminate()
                self.assertEqual(runner.wait(timeout=3), 143)
                for target in targets:
                    pid = int((root / f"{target}.pid").read_text())
                    with self.assertRaises(ProcessLookupError):
                        os.kill(pid, 0)
            finally:
                if runner.poll() is None:
                    runner.kill()
