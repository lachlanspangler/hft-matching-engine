# Roadmap

Ordered list of real increments for this engine. The automation script
(`scripts/prep_next.sh`) picks the first unchecked item, spins up a working
branch, verifies the build is green, and pings you to implement it — it does not
write or commit the feature itself. Check an item off (`- [x]`) when its work is
merged.

Each item is scoped to land in a single focused session and to be something you
can explain in an interview.

- [x] **Order modify (cancel/replace).** Add an `OpType::Modify` that changes a
      resting order's price and/or quantity. A price change or size increase
      loses time priority (re-queue at the tail); a pure size decrease keeps it.
      Cover both books; assert identical behavior via the fill checksum.
- [x] **Depth & imbalance API.** Expose top-N bid/ask levels with aggregate
      size, plus an order-book-imbalance ratio. Print live depth in the bench
      summary. This is the input a real signal/quoting layer would consume.
- [x] **Bursty flow model.** Add a second `generate_flow` variant with clustered
      arrivals (Poisson base rate with occasional bursts) so the latency tail is
      stressed the way real markets stress it, not uniformly.
- [ ] **Ring occupancy + backpressure report.** Track max/mean ring occupancy
      during the tick-to-trade run and report it, so the pacing/saturation story
      is measured rather than asserted.
- [ ] **TWAP execution demo.** A small strategy that liquidates a target
      quantity through the engine on a schedule and reports implementation
      shortfall vs. the arrival mid. Connects the engine to an execution result.
- [ ] **CSV latency export + plot.** Dump the histogram to CSV and add a tiny
      Python script that renders the latency distribution, so the README can
      show a real chart instead of a table.
- [ ] **Affinity / pinning notes.** Abstract a `pin_thread()` no-op on macOS and
      a real implementation path for Linux, and document the expected tail
      improvement from core isolation.
