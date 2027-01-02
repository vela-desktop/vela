# Reading desktop-suite statistics

[series.py](vela_bench/series.py) derives descriptive measurements from
audited blocks. The unit of replication is one complete independent block
of a given target, phase and track. Each row in `series` keeps the scenario,
metric, unit, individual `blocks` and `independent_blocks`. Each block carries
its repetition number, value and, where applicable, the observed sample count.
A missing count means the statistic has no reported sample denominator.

## Sample budgets and gaps

Within a block, the client uses linear interpolation between adjacent ordered
observations at the zero-based position `(n − 1) × q`. The median is p50.
The maximum is the largest observation in that block. The suite withholds
p95 below **100 observations** or when the budget is unknown. This floor
leaves five observations in the nominal upper 5% at the minimum budget.
Adjacent observations can be correlated. Meeting the floor establishes
neither independence nor precision. The suite makes no p99 claim.

The floor applies to each distribution separately. For instance, 100 presented
frames supply 99 consecutive intervals. The interval p95 is unavailable even
if the submission-to-presentation distribution has all 100 observations.
Controls and loaded cases must each qualify in the same block for a p95
difference. Repetitions cannot be pooled to reach the floor.

`metric_gaps` lists unavailable statistics in otherwise accepted blocks,
including the reason, repetition and known sample counts. For a paired
distribution, `samples` counts loaded observations and `control_samples`
counts control observations. The underlying audited distributions remain
in the archive. Failed, interrupted and unexecuted blocks contribute no
statistics. Consult `case_status`, the event journal and failure evidence
alongside the timing tables. A zero failed-action count in an accepted input
block describes only that block.

## Intervals and comparisons

An interval `[lo, hi]` records the bounds justified by the observation method.
For a median or maximum of bounded measurements, apply the statistic to
each endpoint separately. For instance, the difference between a 7–11 ms
loaded response and a 4–8 ms control is bounded by **−1 to +7 ms**. Both
directions remain compatible with those measurements.

Across blocks, each repetition has equal weight. The report shows the
median of the block values. The observed range spans the smallest lower
and largest upper endpoint, or the smallest and largest scalar. Fast mode
provides one observation per scenario and metric, without an estimate of
between-block variation.

For compatible complete series, `right_minus_left` subtracts the left
median from the right median. Interval subtraction uses
`[right.lo − left.hi, right.hi − left.lo]`. With repeated evidence,
`right_minus_left_range` applies that same formula to the observed ranges.
It covers all combinations of observed extremes and has no confidence
level. A positive delta means a larger value on the right. The interpretation
depends on the quantity. The suite assigns no significance, causal explanation
or overall ranking.

Relative change uses `100 × (right − left) / left` only for scalar times,
MiB and one-core CPU percentages with a baseline of at least 0.1 in the
displayed unit and a nonnegative result on the right. Intervals, counts,
fractions and signed load effects use absolute differences. Missing
repetitions withhold the corresponding comparison.

## Reading the visual reports

The English findings follow fixed rules over the accepted series. Only
eligible pairs can produce a comparison. The report describes ordering
across repeated blocks only when their observed ranges are disjoint, and
gives the relative change or the range of differences over all pairings.
Overlap leaves that ordering inconclusive. Disjoint ranges are weak
evidence with few blocks. For two equivalent series of `n` blocks each,
full separation has a probability of at most `2 / C(2n, n)`, or 10% with
three blocks. The report prints this limit below the findings. It assumes
exchangeable blocks and applies to one metric at a time. The single-pass view cannot
establish repeatability.

Input latency without load, the launcher, session PSS at idle and CPU
during animation give fixed reference points. A p95 near a refresh boundary
can move by a whole period while typical inputs stay equal, so the input
findings always show p50 next to it. The report also counts the inputs
presented more than 1.5 refresh periods after injection, the threshold
already used for long frame intervals. Each block gives a range from its
two injection bounds. The finding is left out if the refresh rate or a
planned block is missing. At high refresh rates the normal pipeline can
exceed this threshold, so compare the share only between equal modes.
The launcher finding uses the first stable image. Its bounds include the
opening animation and the time between captures. To keep occasional stalls visible, the
report selects the scenario with the highest per-block share of long
intervals among the unloaded animation and the four loads. The lowest
effective frame rate breaks ties and appears next to the share, which
alone cannot show how long each interval lasted. The load section plots
the load chosen by the same rule.

The header covers every measured client animation. It includes the
unloaded B2 animation and, for B3, the four loads and their four separate
controls. Only selected families contribute. Each recording contributes its
presented frame count minus one to the denominator, including each load
and control within a B3 block. The B3 control counts
are a subset of the displayed totals. The slowest block can be a control.
The header also shows presented and submitted frames and the observation
duration where recorded. Leading and trailing discards are outside the
interval rate. The report withholds effective fps below 100 observed intervals.
If there are no long intervals, the load chart ranks rates only with complete
coverage. It labels an illustrative trace when no load has an eligible rate.
Check `motion/presented_fraction` alongside every rate. Release comparisons
include this fraction among outcomes. Submitted and presented counts remain
in the full table as supporting evidence.

For load sensitivity, the report selects the load with the largest
positive minimum lower bound of the paired p95 change across the observed
blocks. It then shows the change, with p50 and p95 for the control and the
load, for every desktop or archive, including those that improve. Scaling
highlights the largest offscreen fraction first, then visible pattern
differences if no clipping is observed. These choices do not rank desktops.

A count of different pixels cannot tell wrong content from a panel shadow
drawn over the window. The report reopens the original captures, repeats
the audited count and gives the greatest distance of a differing pixel from
its nearest window edge. Differences no deeper than the corner already
excluded by the pattern check count as border differences. Any deeper case
takes precedence in the findings. The location does not identify the cause:
a buffer of the wrong size also differs along its border. Comparisons
between archives use saved statistics and cannot show this location.

Release comparisons list every outcome with disjoint ranges, grouped by
metric. Metrics that separate in most of their cases come first. The text
gives an upper bound on the average number of separations under the same
exchangeability assumption. With three blocks per side and 19 outcomes,
the bound is 1.9. The count of repeated visual states during motion
is an outcome. Interpret it alongside the gaps between captures, which
describe sampling. Instrument readings, the generated load and the checked
canvas are counted apart and stay in the full table. Pixel counts also
stay there because their fractions carry the same result. Comparison tables
show extra decimal places where rounding would hide a difference between
values or interval endpoints.

The percentile curve applies the within-block interpolation above for
p1 through p95 and takes the median at each endpoint across blocks.
The explorer shows one block of each desktop. Frame traces omit warm-up frames
and follow the archived method's ordering. Both plots use listed streams
and check their distributions against the accepted measurements.
Findings, charts and release comparisons also derive `motion/effective_fps` from the reciprocal
of each block's mean presentation interval in seconds. This equals the
number of intervals divided by their total duration. It receives the
same matching checks as other scalar series and has a relative change.
The explorer, its CSV and the measurement tables include it.
These calculations leave the recorded statistics and checkpoints intact.

## Family-specific conventions

* **B1 responsiveness.** `injection_to_presentation_ms` binds both ends
  of the injection syscall to software presentation feedback. Individual
  endpoint columns and the injection-start-to-client-receipt figure are
  instrumentation diagnostics and have no separate comparison. Client
  receipt to presentation remains a separate measurement. The launcher
  and close sequences each exclude trial 0, retain trials 1–5, and require
  all five bounds for their per-block median and maximum. Missing stable
  suffixes stay visible as gaps. A stable sampled fingerprint alone cannot
  establish usability or animation completion.
* **B2 motion.** `motion/gap_fraction` divides intervals over 1.5 refresh
  periods by presented frames minus one. Check discarded submissions
  separately. Desktop captures provide counts, capture gaps and observed
  repeats where available. A pause upper bound is represented as
  `[0, upper]`. Sampling can miss intermediate states. These observations
  cannot establish missed hardware refreshes.
* **B3 slow applications.** `loaded_minus_control/*` pairs each stimulus
  with its own unloaded observation before summarizing independent blocks.
  The installed suite compares the allowed CPU count and the CPUs selected
  for pinned workers (up to 32). It also checks the Vulkan queue family,
  capabilities and timestamp properties separately for each producer and
  the GPU contention workload. Placement must match within each track
  across targets, repetitions and compared releases. The producers may
  use a compute-only queue while the GPU load uses graphics-capable compute.
  Compare absolute values, changes, achieved load, and the number of
  presented and discarded updates together. The maximum capture gap
  describes the sampling path. Its change alone cannot establish a change
  in desktop motion.
* **B4 scaling.** The coordinate pattern excludes defined corners from
  `checked_pixels`. That count includes clipped positions. The denominator
  for `different_pixel_fraction` is `checked_pixels − offscreen_pixels`.
  The `offscreen_fraction` denominator is the full checked area or the
  reconstructed toolkit canvas area. The report withholds absolute pixel
  count comparisons if these denominators differ or are unknown. Corpus
  measurements keep separate expected and observed horizontal and vertical
  scale factors. Geometry and RGB differences provide no text-quality score.
* **B5 overhead.** `sampling_rate_hz` divides the number of intervals
  (`samples − 1`) by elapsed seconds. CPU percentage uses one logical CPU.
  Total and session PSS describe live process inventories. Collector CPU
  and the observed launch transport appear separately, without subtraction.
  The transport can exit between samples. A workload's own elapsed time,
  when present, covers only its recorded start and end. Keep the surrounding
  resource window and verified work counts alongside it. Idle comparisons use
  mean power and CPU percentage because windows may end at different times.
  Totals remain available per recording. For animation, inspect elapsed time,
  delivered frames, discards and CPU milliseconds per presented frame before
  interpreting a percentage change. See
  [energy.md](energy.md) for source scopes, sampling and exclusions.
