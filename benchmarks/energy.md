# Optional energy measurements (P4)

The [resource controller](resources.md) takes a read-only sysfs sample after
each process and cgroup snapshot, usually about once per second. It runs no
power-management command and never changes permissions. Private compositor
tests, including runs in a VM, skip these reads because their counters cannot
establish the energy used by the desktop under test.

Each condition has two independent results in `resources.energy`. A missing
or unreliable reading has status `unsupported` and a reason. Other resource
metrics remain usable when the sensor is unavailable. P4 v11 rejects the
whole physical block on observed drift, even inside a short window. This
includes a changed supply, a battery starting or stopping discharge and
a measured primary backlight below its configured maximum. The controller
checks the same conditions across all five workloads and during replay.
Earlier v3–v10 archives keep their original coverage.

The initial inventory and the P4 sampler use the same rule for external
power. They compare the `online` value of every non-battery supply except
those marked `scope=Device`. This includes USB charging modes and wireless
chargers even when the driver omits `scope`. Adding or removing a system
supply invalidates the block even when `online` is unreadable. The
snapshot and readbacks retain its name with a null value in that case.
Within a block, the first available value sets the reference. Missing
readings never replace it. Setup, the workload and the final check share
this reference without modifying the frozen campaign snapshot. Replay
compares the recorded readbacks and interior samples by the same rule.

When a snapshot contains an unreadable source, the block audit records
`observed_power_sources` separately. Later accepted blocks must agree
with every known value, including after a resume. A missing value cannot
erase an earlier reading. Comparing separate campaigns also excludes
conflicting observed states. Failed attempts never set the reference.

A battery can report a discharge transition even if its driver omits
`scope` or reports `Unknown`. P4 v11 rejects the comparison in that case.
Only batteries explicitly marked `Device` are ignored for this check.
Missing status readings cannot establish a change or erase an earlier
known state. A battery without `scope=System` cannot supply system joules.

An internal panel may take time to reach maximum brightness after accepting
the request. At initial setup only, the controller allows up to ten extra
reads of `actual_brightness`, 100 ms apart. Each read must identify the
same panel and confirm the requested maximum. If a reported level is below
maximum, including on the first readback of the brightness request, it
must reach that exact maximum before measurement starts.
Losing the reading during this wait fails setup. Panels without this
reading use the requested level. Subsequent checks and offline replay
reject a reported mismatch immediately.

## Reading the numbers

* **Component energy** comes from each Linux powercap zone's `energy_uj`
  counter. Divide the sum of forward steps by 1,000,000 to obtain joules.
  Keep the zone ID and name together. A package and its subzones may cover
  the same work, so the controller never adds zones or reports them as system power.
* **System energy** requires one battery with `scope=System` continuously
  discharging for at least 30 seconds. Peripherals are excluded. All
  external supplies must stay offline, the backlight readings must stay stable,
  and the reported charge percentage must never increase. The result records
  the charge endpoints and backlight values. It cannot predict battery life.
* With `energy_now` in µWh, the system result is the decrease multiplied by
  0.0036 J/µWh. The counter must decrease at least twice and never increase.
  Only when this counter is absent throughout can the controller use positive
  `power_now` readings in µW. It integrates each pair's mean power over the
  actual time between samples. Compare like methods only.
* **Mean watts** equal joules divided by elapsed seconds. The window runs
  between the first and last read midpoints on `CLOCK_MONOTONIC`. Gaps
  over three seconds or reads longer than 500 ms make the window unsupported.
  Each result includes the sample count, elapsed time, largest gap, total
  read duration and collector thread CPU time. No overhead is subtracted.

## Rollover and limitations

For a range *R* in µJ, a backward step from *a* to *b* counts as one visible
wrap only if *a* is in the top quarter and *b* in the bottom quarter.
The step then contributes *R − a + b*. Larger steps than half the range,
changing ranges, missing samples and stationary counters are unsupported.
When `max_power_range_uw` is available, a step must also fit that bound,
and the bound must exclude a full wrap between reads. This check uses the
longest possible interval, from the start of the earlier read to the end of
the later one. Mean power still uses read midpoints. Without this field
the calculation assumes at most one rollover per interval. Counter resets
near the boundary and hidden full wraps can be indistinguishable from normal
progress. The raw series and observed wrap counts remain available for review.

## Reopening one condition

Each v10 `<target>-resources-<condition>.json` file holds `samples` and
`energy_samples`. From the repository root, the following command checks
their timing and recomputes both results using the file alone.

```sh
PYTHONPATH=benchmarks python3 -c '
import json, sys
from vela_bench.archive import read_json
from vela_bench.energy import metrics
raw = read_json(sys.argv[1])
print(json.dumps(metrics(raw["energy_samples"], raw["samples"]), indent=2))
' /path/to/vela-resources-idle.json
```

Use the full campaign audit to verify the surrounding workload, file digests,
accounting boundary and saved summary.
