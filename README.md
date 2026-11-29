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
- A portable C TX scheduler (`qset_can_tx.h`) uses caller-owned frame storage
  and nonblocking enqueue. One owner polls the lowest pending CAN ID first,
  with FIFO order for equal IDs. Full enqueue returns an immediate error and
  increments diagnostics; controller errors retain pending frames. Enqueue
  acceptance and controller acceptance do not imply delivery. Callers serialize
  access; a future FreeRTOS TX task can wrap the same scheduler.
- Each firmware target selects its node ID at build time with
  `make node-config NODE=<name>`. See
  [Local node selection](protocol/SPEC.md#local-node-selection).
- Rust unit tests, linked C integration tests, standalone transport and TX tests,
  node-configuration tests, the per-node receive-path tests, and the
  violation-reporter tests run with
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
- `protocol/include/qset_can_violation_reporter.h`: rate-limited protocol-violation reporter
- `protocol/src`: portable transport wrapper, mock, receive path, TX scheduler and violation reporter
- `protocol/tests/test_c_api.c`: linked C/Rust boundary test
- `protocol/tests/test_can_transport.c`: standalone C transport/mock test
- `protocol/tests/test_can_tx.c`: standalone TX ordering, capacity and failure tests
- `protocol/tests/test_node_config.c`: host test built once per node configuration
- `protocol/tests/test_can_rx.c`: receive-path host test, built once per node
- `protocol/tests/test_can_violation_reporter.c`: rate-limit, bus-down and TX-full tests with a fake clock
- `docs/FREERTOS_DESIGN.md`: implemented C boundary and planned RTOS integration
- `docs/IMPLEMENTATION_DECISIONS.md`: approved implementation policy and deferred decisions
- `NEXT_STEPS.md`: follow-on milestones and approval gates
