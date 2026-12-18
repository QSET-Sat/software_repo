# QSET software: CAN protocol foundation

This repository contains the first host-tested foundation for QSET's custom
Classic CAN application protocol. The [protocol specification](protocol/SPEC.md)
is the versioned source of truth for implemented wire-level rules. The older
`Intro_Project_README.md` describes a separate teaching exercise; its `0x321`
sensor message is not a QSET production message.

## What works today

- A `no_std` Rust protocol core constructs and parses the four draft ID tiers,
  checks the registered node table, and validates standard 11-bit data-frame
  IDs and DLCs.
- A small C API exposes those functions for future FreeRTOS firmware. No
  FreeRTOS kernel or board driver is needed for host testing.
- A portable, nonblocking C transport API defines controller lifecycle, raw
  RX/TX, primary/backup channel identity, controller state, normalized driver
  faults, receive timestamps, asynchronous bus-off recovery, and saturating
  diagnostics for RX controller overruns, error-warning/error-passive/bus-off
  events, bus-off recovery attempts and failures, RX queue overflows, TX queue-full failures, invalid frames,
  late/duplicate/unexpected responses, and suppressed violation reports,
  returned with the live bus state and latest driver fault as one consistent
  snapshot (using an optional platform critical section).
- An allocation-free mock controller provides deterministic FIFO loopback,
  manual timestamps, and fault/recovery/controller-event/corrupt-frame
  injection for host tests.
- A portable C receive path (`qset_can_rx.h`) validates and decodes each
  frame, applies the protocol-error ownership rules, routes valid messages to
  the handlers a node registers, and counts rejected frames in the transport
  diagnostics. It is tested for all six node builds with the mock adapter.
- A portable C violation reporter (`qset_can_violation_reporter.h`) sends the
  protocol-violation reports the receive path hands it. It limits each
  reason/offending-ID pair to one report per second and each node to five
  per second, counts suppressed reports in the diagnostics, and never queues
  reports while the bus is down. Host tests use an injected fake clock, and
  per-node tests show one malformed frame cannot start an error storm.
- A portable C request correlator (`qset_can_correlator.h`) lets the OBC query
  several subsystems at once. Each destination has its own request sequence
  counter (1 to 255, wrapping to 1) and at most one outstanding status request.
  Replies are matched on source node and sequence. An unanswered request is
  retried with the same sequence after a provisional 500 ms, three attempts in
  total, and the final timeout raises a local communication fault through a
  callback (wired to the health manager), never a protocol-violation frame.
  Late, duplicate, and unexpected replies are ignored and counted in the
  transport diagnostics. Nothing blocks, so one silent node never holds up the
  others. Host tests use an injected fake clock and feed replies through the
  OBC's real RX path.
- A portable C TX scheduler (`qset_can_tx.h`) uses caller-owned frame storage
  and nonblocking enqueue. One owner polls the lowest pending CAN ID first,
  with FIFO order for equal IDs. Full enqueue returns an immediate error and
  increments diagnostics; controller errors retain pending frames. Enqueue
  acceptance and controller acceptance do not imply delivery. Callers serialize
  access; a future FreeRTOS TX task can wrap the same scheduler.
- A portable C health manager schedules this node's heartbeat once per
  second, starting in the Starting state, from an injected monotonic
  millisecond clock, with no RTOS or hardware calls. The OBC monitors every
  subsystem and every subsystem monitors the OBC, recording each monitored
  node's latest heartbeat. Three missed heartbeats declare a node missing,
  after a ten-second startup grace period, and it recovers after a
  provisional three good heartbeats. The health manager is the single owner
  of the node state and of a fixed-size active-fault registry, and moves
  between Starting, Nominal, Degraded, Safe, and Stopping by one
  deterministic rule; subsystem Safe actions run through a callback. The
  active-fault count is distinct active faults and missing nodes, keeps a
  cleared fault for a provisional five-second stability interval, and
  saturates at 254. Uptime is whole monotonic seconds since reset, wrapping
  modulo 2^32. Registered tasks check in; the health manager
  permits watchdog service only while every critical task is on time, and
  never touches watchdog hardware itself. A state change makes one
  unsolicited status snapshot due, and rapid changes are coalesced into at
  most one status per provisional 200 ms gap, reporting the latest state.
- Each firmware target selects its node ID at build time with
  `make node-config NODE=<name>`. See
  [Local node selection](protocol/SPEC.md#local-node-selection).
- Rust unit tests, linked C integration tests, standalone transport, TX, and
  health tests, node-configuration tests, the per-node receive-path tests, the
  violation-reporter tests, and the request-correlator tests run with
  `make test`.

Rust owns application-protocol decisions. C owns the portable transport and
will also own the FreeRTOS tasks, queues, hardware driver, and ISR handoff when
hardware is selected. See the [FreeRTOS design](docs/FREERTOS_DESIGN.md) and
[next steps](NEXT_STEPS.md).

## Build and test

Requirements: stable Rust/Cargo, a C11 compiler, and Make. Tested on macOS;
CI runs on macOS and Ubuntu.

```sh
make test
make clean
```

For the stable CI quality gates, also install Rustfmt and Clippy and have a C++
compiler available (the fuzz harness dependency builds libFuzzer):

```sh
rustup component add --toolchain stable rustfmt clippy
make rust-fmt-check  # Check all three Rust crates without rewriting files
make rust-lint       # All targets, warnings denied, plus no_std linting
PROPTEST_CASES=256 PROPTEST_RNG_SEED=7 make check
```

`make check` combines formatting, linting, and `make test`. It uses stable Rust
with the default toolchain setup; it does not install tools or change toolchains.
`make test` remains available for tests and the host `no_std` check alone.
Linting uses the committed lockfiles, including explicitly selecting the test
support crate through the fuzz manifest so its code is checked too.

Every pull request and push runs these gates automatically:

| Required check | Local command | CI hosts |
| -------------- | ------------- | -------- |
| Rust formatting | `make rust-fmt-check` | macOS, Linux |
| Rust linting | `make rust-lint` | macOS, Linux |
| Rust unit tests | `make rust-test` | macOS, Linux |
| `no_std` build check | `make rust-check-no-std` | macOS, Linux |
| C compilation with warnings as errors | `make test` (C11, `-Wall -Wextra -Werror -pedantic`) | macOS, Linux |
| Linked C/Rust and ABI tests | `make c-test` (also included in `make test`) | macOS, Linux |
| Rust and C conformance tests | `make rust-test c-test` | macOS, Linux |
| Bounded property tests and seed replay | `make rust-test` (256 cases per property, seed 7 in CI) | macOS, Linux |
| Bounded sanitizer fuzzing | `make fuzz-smoke` (three targets, 20 seconds or 10,000 runs each) | Linux |
| Host builds and portable integration suites | `make test` | macOS, Linux |

The linked tests assert C/Rust structure layouts, and the conformance tests
compare codecs with independent expected frames. A failing assertion, compiler
warning, lint, or fuzz failure fails its CI job. All checks run on hosts with
mock controllers and require no target hardware. The `no_std` gate checks the
protocol on the host with default features disabled; target-specific firmware
builds remain deferred.

Generated property tests and checked-in fuzz seed replay also run with
`make test`. For short local sanitizer campaigns use `make fuzz-smoke`; for a
longer campaign use `make fuzz-ci`. See [the fuzzing guide](docs/FUZZING.md) for
one-time tool setup, replay/minimization commands, CI budgets, and coverage.
After that setup, `PROPTEST_CASES=256 PROPTEST_RNG_SEED=7 make check fuzz-smoke`
runs the full PR suite locally. The stable gates need no nightly toolchain or
cargo-fuzz; sanitizer campaigns use the existing pinned nightly.

The four readable golden vectors are supplemented by deterministic conformance
tests. Small domains are swept exhaustively; uptime uses endpoints, byte-carry
boundaries, and a mixed-byte little-endian pattern rather than all 32-bit values.

| Suite | Coverage |
| ----- | -------- |
| Rust unit tests | Per-message golden vectors, valid fields, reserved values, validation order, and codec boundaries |
| [Rust conformance](protocol/rust/tests/conformance.rs) | Direct native/ABI comparisons; every 16-bit ID, node/index byte, raw tier, DLC, state/reason byte, and sequence; fault-count values and uptime boundaries |
| [Compiled C conformance](protocol/tests/test_c_conformance.c) | Independent expected frames, all registered nodes/states/reasons, sequence and fault bytes, malformed frames and exact errors, and unchanged outputs on rejection |
| [Health-to-wire integration](protocol/tests/test_health_wire.c) | Actual health snapshots and state changes through the codecs on all six nodes, uptime rollover, and fault-count saturation and stable recovery with a 300-slot registry |

Both language entry points check exact round trips, zeroed unused transmit
bytes, and ignored receive bytes beyond DLC. The existing standalone health,
transport, TX, and RX suites also remain part of `make test`. These conformance
tests cover the implemented protocol-violation codec; reporter/rate-limiter
integration belongs to the separate reporter implementation. The existing CI
matrix runs the complete command on both macOS and Ubuntu.

The host build links the Rust standard library for its panic runtime, but the
protocol code itself uses only `core` and does not allocate. Firmware builds
will disable Cargo's `host-std` feature and select the target toolchain and
panic/fault policy during board integration.

## Layout

- `protocol/SPEC.md`: authoritative implemented protocol rules and pending decisions
- `protocol/rust`: Rust core and unit tests
- `protocol/include/qset_can.h`: C ABI contract
- `protocol/include/qset_local_node.h`: local node identity and its build-time checks
- `protocol/include/qset_can_transport.h`: portable C controller contract
- `protocol/include/qset_can_mock.h`: host mock interface and static storage
- `protocol/include/qset_can_rx.h`: receive path and handler table
- `protocol/include/qset_can_tx.h`: bounded priority TX scheduler and ownership contract
- `protocol/include/qset_health.h`: portable C health manager contract
- `protocol/include/qset_can_violation_reporter.h`: rate-limited protocol-violation reporter
- `protocol/include/qset_can_correlator.h`: OBC status-request sequencing, retries, and reply correlation
- `protocol/src`: portable transport wrapper, mock, receive path, TX scheduler, health manager, violation reporter, and request correlator
- `protocol/tests/test_c_api.c`: linked C/Rust boundary test
- `protocol/tests/test_can_transport.c`: standalone C transport/mock test
- `protocol/tests/test_can_tx.c`: standalone TX ordering, capacity and failure tests
- `protocol/tests/test_health.c`: standalone C health manager test
- `protocol/tests/test_health_fault_count.c`: fault-count saturation test, built with a larger registry
- `protocol/tests/test_node_config.c`: host test built once per node configuration
- `protocol/tests/test_can_rx.c`: receive-path host test, built once per node
- `protocol/tests/test_can_violation_reporter.c`: rate-limit, bus-down and TX-full tests with a fake clock
- `protocol/tests/test_can_correlator.c`: concurrency, retry timing, wraparound, late/duplicate/unexpected replies, and the local fault, with a fake clock and the OBC RX path
- `docs/FREERTOS_DESIGN.md`: implemented C boundary and planned RTOS integration
- `docs/IMPLEMENTATION_DECISIONS.md`: approved implementation policy and deferred decisions
- `NEXT_STEPS.md`: follow-on milestones and approval gates
