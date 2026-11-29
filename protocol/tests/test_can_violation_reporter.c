/* Host tests for the protocol-violation reporter (qset_can_violation_reporter).
 * `make violation-test` builds this file once: the reporter does not read
 * QSET_LOCAL_NODE_ID. It links the transport, the mock, the TX scheduler and
 * the Rust library (for the encoder).
 *
 * Time comes from a fake clock (test_clock_t) that each test moves by hand,
 * so every boundary is exact and the tests never sleep.
 *
 * CHECK is used instead of assert(): assert() calls disappear when NDEBUG is
 * defined, so the tests would "pass" without running (JPL Rule 5).
 */
#include "qset_can_mock.h"
#include "qset_can_tx.h"
#include "qset_can_violation_reporter.h"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TEST_BITRATE 1000000u
#define TX_CAPACITY 8u
#define WINDOW QSET_CAN_VIOLATION_WINDOW_US

/* Always runs, even with NDEBUG. */
#define CHECK(condition) check((condition) != 0, #condition, __LINE__)

static const char *current_case = "setup";

static void check(int passed, const char *text, int line)
{
    if (!passed) {
        fprintf(stderr, "FAILED  reporter case \"%s\", line %d: %s\n", current_case, line,
                text);
        exit(1);
    }
}

/* ---- Fake clock ---- */

typedef struct {
    uint64_t now_us;
    uint32_t reads;
} test_clock_t;

static uint64_t read_test_clock(void *context)
{
    test_clock_t *clock = (test_clock_t *)context;

    clock->reads++;
    return clock->now_us;
}

/* ---- Fixture ---- */

typedef struct {
    qset_can_controller_t controller;
    qset_can_mock_t mock;
    qset_can_tx_t tx;
    qset_can_frame_t tx_storage[TX_CAPACITY];
    qset_can_violation_reporter_t reporter;
    test_clock_t clock;
} fixture_t;

/* Controller initialized and started, TX scheduler bound to it, reporter not
 * yet initialized. */
static void setup_parts(fixture_t *f, size_t tx_capacity)
{
    static const qset_can_controller_config_t config = {
        .channel = QSET_CAN_BUS_PRIMARY,
        .nominal_bitrate = TEST_BITRATE,
    };

    memset(f, 0, sizeof(*f));
    CHECK(qset_can_controller_init(&f->controller, &qset_can_mock_driver_ops, &f->mock,
                                   &config) == QSET_CAN_DRIVER_OK);
    CHECK(qset_can_controller_start(&f->controller) == QSET_CAN_DRIVER_OK);
    CHECK(qset_can_tx_init(&f->tx, &f->controller, f->tx_storage, tx_capacity) ==
          QSET_CAN_DRIVER_OK);
}

static void setup_with_capacity(const char *name, fixture_t *f, size_t tx_capacity)
{
    current_case = name;
    setup_parts(f, tx_capacity);
    CHECK(qset_can_violation_reporter_init(&f->reporter, &f->controller, &f->tx,
                                           read_test_clock, &f->clock) ==
          QSET_CAN_VIOLATION_OK);
}

static void setup(const char *name, fixture_t *f)
{
    setup_with_capacity(name, f, TX_CAPACITY);
}

/* An ADCS report. ADCS is the node in the SPEC.md golden vector. */
static qset_can_protocol_violation_t make_report(uint8_t reason, uint16_t offending_id,
                                                 uint8_t observed_dlc)
{
    qset_can_protocol_violation_t report;

    report.source_node = (uint8_t)QSET_CAN_NODE_ADCS;
    report.reason = reason;
    report.offending_id = offending_id;
    report.observed_dlc = observed_dlc;
    return report;
}

/* Reports at the current fake time and returns the result. */
static qset_can_violation_result_t report_at(fixture_t *f, uint64_t now_us, uint8_t reason,
                                             uint16_t offending_id)
{
    const qset_can_protocol_violation_t report = make_report(reason, offending_id, 2u);

    f->clock.now_us = now_us;
    return qset_can_violation_reporter_report(&f->reporter, &report);
}

static qset_can_diagnostics_t diag_of(const fixture_t *f)
{
    qset_can_diagnostics_t diag;

    CHECK(qset_can_controller_get_diagnostics(&f->controller, &diag) == QSET_CAN_DRIVER_OK);
    return diag;
}

static uint32_t suppressed(const fixture_t *f)
{
    return diag_of(f).suppressed_violation_reports;
}

/* Sends everything the TX scheduler holds through the mock loopback and
 * copies the frames out in send order. Returns how many there were. Bounded:
 * the scheduler never holds more than TX_CAPACITY frames. */
static uint32_t drain(fixture_t *f, qset_can_frame_t *out, uint32_t max)
{
    uint32_t sent = 0u;
    uint32_t i;
    qset_can_rx_item_t item;

    for (i = 0u; i <= TX_CAPACITY; i++) {
        qset_can_driver_result_t result = qset_can_tx_poll(&f->tx);

        if (result == QSET_CAN_DRIVER_NO_DATA) {
            break;
        }
        CHECK(result == QSET_CAN_DRIVER_OK);
        sent++;
    }
    CHECK(sent <= max);
    for (i = 0u; i < sent; i++) {
        CHECK(qset_can_controller_receive(&f->controller, &item) == QSET_CAN_DRIVER_OK);
        out[i] = item.frame;
    }
    CHECK(qset_can_controller_receive(&f->controller, &item) == QSET_CAN_DRIVER_NO_DATA);
    return sent;
}

static uint32_t frames_queued(fixture_t *f)
{
    qset_can_frame_t frames[TX_CAPACITY];

    return drain(f, frames, TX_CAPACITY);
}

#define REASON_UNASSIGNED ((uint8_t)QSET_CAN_VIOLATION_REASON_UNASSIGNED_MESSAGE_INDEX)
#define REASON_WRONG_DLC ((uint8_t)QSET_CAN_VIOLATION_REASON_WRONG_DLC)
#define REASON_BAD_VALUE ((uint8_t)QSET_CAN_VIOLATION_REASON_INVALID_OR_RESERVED_FIELD_VALUE)

/* ---- Tests ---- */

static void test_api_errors(void)
{
    fixture_t f;
    fixture_t other;
    qset_can_violation_reporter_t fresh;
    const qset_can_protocol_violation_t good = make_report(REASON_WRONG_DLC, 0x220u, 2u);
    qset_can_tx_t uninitialized_tx;

    current_case = "init argument checks";
    setup_parts(&f, TX_CAPACITY);
    CHECK(qset_can_violation_reporter_init(0, &f.controller, &f.tx, read_test_clock,
                                           &f.clock) == QSET_CAN_VIOLATION_NULL_POINTER);
    CHECK(qset_can_violation_reporter_init(&f.reporter, 0, &f.tx, read_test_clock,
                                           &f.clock) == QSET_CAN_VIOLATION_NULL_POINTER);
    CHECK(qset_can_violation_reporter_init(&f.reporter, &f.controller, 0, read_test_clock,
                                           &f.clock) == QSET_CAN_VIOLATION_NULL_POINTER);
    CHECK(qset_can_violation_reporter_init(&f.reporter, &f.controller, &f.tx, 0,
                                           &f.clock) == QSET_CAN_VIOLATION_NULL_POINTER);

    /* TX scheduler must be initialized first. */
    memset(&uninitialized_tx, 0, sizeof(uninitialized_tx));
    CHECK(qset_can_violation_reporter_init(&f.reporter, &f.controller, &uninitialized_tx,
                                           read_test_clock, &f.clock) ==
          QSET_CAN_VIOLATION_INVALID_STATE);

    /* TX scheduler bound to another controller. */
    setup_parts(&other, TX_CAPACITY);
    CHECK(qset_can_violation_reporter_init(&f.reporter, &f.controller, &other.tx,
                                           read_test_clock, &f.clock) ==
          QSET_CAN_VIOLATION_INVALID_ARGUMENT);

    /* Failed inits leave the handle untouched, so a good init still works. */
    CHECK(f.reporter.initialized == 0u);
    CHECK(qset_can_violation_reporter_init(&f.reporter, &f.controller, &f.tx,
                                           read_test_clock, &f.clock) ==
          QSET_CAN_VIOLATION_OK);
    CHECK(qset_can_violation_reporter_init(&f.reporter, &f.controller, &f.tx,
                                           read_test_clock, &f.clock) ==
          QSET_CAN_VIOLATION_INVALID_STATE);

    current_case = "report argument checks";
    memset(&fresh, 0, sizeof(fresh));
    CHECK(qset_can_violation_reporter_report(&fresh, &good) == QSET_CAN_VIOLATION_INVALID_STATE);
    CHECK(qset_can_violation_reporter_report(0, &good) == QSET_CAN_VIOLATION_NULL_POINTER);
    CHECK(qset_can_violation_reporter_report(&f.reporter, 0) == QSET_CAN_VIOLATION_NULL_POINTER);
    CHECK(frames_queued(&f) == 0u && suppressed(&f) == 0u);
}

/* A report the encoder rejects changes nothing: not queued, not counted, and
 * it does not use up an entry. */
static void test_unencodable_reports_change_nothing(void)
{
    fixture_t f;
    qset_can_protocol_violation_t bad;
    uint32_t i;

    setup("unencodable reports", &f);

    bad = make_report(0u, 0x220u, 2u); /* reason 0 is reserved */
    CHECK(qset_can_violation_reporter_report(&f.reporter, &bad) ==
          QSET_CAN_VIOLATION_INVALID_ARGUMENT);
    bad = make_report(REASON_WRONG_DLC, 0x800u, 2u); /* offending ID above 0x7FF */
    CHECK(qset_can_violation_reporter_report(&f.reporter, &bad) ==
          QSET_CAN_VIOLATION_INVALID_ARGUMENT);
    bad = make_report(REASON_WRONG_DLC, 0x220u, 16u); /* observed DLC above 15 */
    CHECK(qset_can_violation_reporter_report(&f.reporter, &bad) ==
          QSET_CAN_VIOLATION_INVALID_ARGUMENT);
    bad = make_report(REASON_WRONG_DLC, 0x220u, 2u);
    bad.source_node = 7u; /* unregistered node */
    CHECK(qset_can_violation_reporter_report(&f.reporter, &bad) ==
          QSET_CAN_VIOLATION_INVALID_ARGUMENT);

    CHECK(frames_queued(&f) == 0u && suppressed(&f) == 0u);
    for (i = 0u; i < QSET_CAN_VIOLATION_GLOBAL_LIMIT; i++) {
        CHECK(f.reporter.recent[i].used == 0u);
    }
    /* All five entries are still free. */
    for (i = 0u; i < QSET_CAN_VIOLATION_GLOBAL_LIMIT; i++) {
        CHECK(report_at(&f, 0u, REASON_WRONG_DLC, (uint16_t)(0x220u + i)) ==
              QSET_CAN_VIOLATION_OK);
    }
}

/* The frame handed to the TX scheduler is the SPEC.md golden vector, with
 * the unused bytes zeroed. */
static void test_golden_vector(void)
{
    static const uint8_t expected[QSET_CAN_MAX_DLC] = {0x02u, 0x20u, 0x02u, 0x09u,
                                                       0x00u, 0x00u, 0x00u, 0x00u};
    fixture_t f;
    qset_can_frame_t frames[TX_CAPACITY];
    const qset_can_protocol_violation_t report = make_report(REASON_WRONG_DLC, 0x220u, 9u);

    setup("golden vector", &f);
    CHECK(qset_can_violation_reporter_report(&f.reporter, &report) == QSET_CAN_VIOLATION_OK);
    CHECK(f.clock.reads == 1u);
    CHECK(drain(&f, frames, TX_CAPACITY) == 1u);
    CHECK(frames[0].id == 0x120u && frames[0].dlc == 4u);
    CHECK(memcmp(frames[0].data, expected, sizeof(expected)) == 0);
}

/* One report per reason/offending-ID pair per window, with an exact boundary. */
static void test_same_pair_is_limited(void)
{
    fixture_t f;
    const uint64_t t0 = UINT64_C(12345);

    setup("same pair is limited", &f);
    CHECK(report_at(&f, t0, REASON_WRONG_DLC, 0x220u) == QSET_CAN_VIOLATION_OK);
    CHECK(report_at(&f, t0, REASON_WRONG_DLC, 0x220u) == QSET_CAN_VIOLATION_SUPPRESSED);
    CHECK(report_at(&f, t0 + WINDOW - 1u, REASON_WRONG_DLC, 0x220u) ==
          QSET_CAN_VIOLATION_SUPPRESSED);
    CHECK(suppressed(&f) == 2u);

    /* Exactly one window after the send, the pair may be reported again. */
    CHECK(report_at(&f, t0 + WINDOW, REASON_WRONG_DLC, 0x220u) == QSET_CAN_VIOLATION_OK);
    CHECK(report_at(&f, t0 + WINDOW, REASON_WRONG_DLC, 0x220u) ==
          QSET_CAN_VIOLATION_SUPPRESSED);
    CHECK(suppressed(&f) == 3u);
    CHECK(frames_queued(&f) == 2u);
}

/* A burst of identical violations sends one report and counts the rest. */
static void test_burst_of_identical_reports(void)
{
    fixture_t f;
    uint32_t i;

    setup("burst of identical reports", &f);
    for (i = 0u; i < 100u; i++) {
        qset_can_violation_result_t expected =
            (i == 0u) ? QSET_CAN_VIOLATION_OK : QSET_CAN_VIOLATION_SUPPRESSED;

        CHECK(report_at(&f, (uint64_t)i * 1000u, REASON_BAD_VALUE, 0x420u) == expected);
    }
    CHECK(suppressed(&f) == 99u);
    CHECK(frames_queued(&f) == 1u);
}

/* Only an exact reason/offending-ID match is a duplicate. The observed DLC is
 * not part of the pair. */
static void test_different_pairs_are_separate(void)
{
    fixture_t f;
    qset_can_protocol_violation_t other_dlc;

    setup("different pairs are separate", &f);
    CHECK(report_at(&f, 0u, REASON_WRONG_DLC, 0x220u) == QSET_CAN_VIOLATION_OK);
    CHECK(report_at(&f, 0u, REASON_BAD_VALUE, 0x220u) == QSET_CAN_VIOLATION_OK);
    CHECK(report_at(&f, 0u, REASON_WRONG_DLC, 0x230u) == QSET_CAN_VIOLATION_OK);

    other_dlc = make_report(REASON_WRONG_DLC, 0x220u, 5u);
    CHECK(qset_can_violation_reporter_report(&f.reporter, &other_dlc) ==
          QSET_CAN_VIOLATION_SUPPRESSED);
    CHECK(suppressed(&f) == 1u);
    CHECK(frames_queued(&f) == 3u);
}

/* At most five reports per window, whatever the pairs. */
static void test_global_limit(void)
{
    fixture_t f;
    uint32_t i;

    setup("global limit", &f);
    /* Five different pairs at t = 0, 1, 2, 3, 4 us are all sent. */
    for (i = 0u; i < QSET_CAN_VIOLATION_GLOBAL_LIMIT; i++) {
        CHECK(report_at(&f, i, REASON_UNASSIGNED, (uint16_t)(0x401u + i)) ==
              QSET_CAN_VIOLATION_OK);
    }
    /* A sixth different pair in the same window is skipped and counted. */
    CHECK(report_at(&f, 5u, REASON_UNASSIGNED, 0x40Fu) == QSET_CAN_VIOLATION_SUPPRESSED);
    CHECK(report_at(&f, WINDOW - 1u, REASON_UNASSIGNED, 0x40Fu) ==
          QSET_CAN_VIOLATION_SUPPRESSED);
    CHECK(suppressed(&f) == 2u);

    /* At t = WINDOW the t = 0 entry has expired: exactly one more fits. */
    CHECK(report_at(&f, WINDOW, REASON_UNASSIGNED, 0x40Fu) == QSET_CAN_VIOLATION_OK);
    CHECK(report_at(&f, WINDOW, REASON_UNASSIGNED, 0x40Eu) == QSET_CAN_VIOLATION_SUPPRESSED);
    /* At t = WINDOW + 1 the t = 1 entry has expired. */
    CHECK(report_at(&f, WINDOW + 1u, REASON_UNASSIGNED, 0x40Eu) == QSET_CAN_VIOLATION_OK);
    CHECK(suppressed(&f) == 3u);
    CHECK(frames_queued(&f) == 7u);
}

/* R1: the window slides. Fixed one-second buckets would let five more
 * through just after the bucket boundary at t = 1 s. */
static void test_window_slides(void)
{
    fixture_t f;
    uint32_t i;

    setup("window slides", &f);
    for (i = 0u; i < QSET_CAN_VIOLATION_GLOBAL_LIMIT; i++) {
        CHECK(report_at(&f, UINT64_C(900000), REASON_UNASSIGNED, (uint16_t)(0x401u + i)) ==
              QSET_CAN_VIOLATION_OK);
    }
    CHECK(report_at(&f, UINT64_C(1100000), REASON_UNASSIGNED, 0x40Fu) ==
          QSET_CAN_VIOLATION_SUPPRESSED);
    CHECK(report_at(&f, UINT64_C(1899999), REASON_UNASSIGNED, 0x40Fu) ==
          QSET_CAN_VIOLATION_SUPPRESSED);
    CHECK(report_at(&f, UINT64_C(1900000), REASON_UNASSIGNED, 0x40Fu) ==
          QSET_CAN_VIOLATION_OK);
    CHECK(suppressed(&f) == 2u);
}

/* Zero is a valid timestamp, so an entry sent at t = 0 still limits. Large
 * timestamps do not overflow. */
static void test_timestamp_edges(void)
{
    fixture_t f;
    const uint64_t late = UINT64_MAX - WINDOW;

    setup("timestamp zero", &f);
    CHECK(report_at(&f, 0u, REASON_WRONG_DLC, 0x220u) == QSET_CAN_VIOLATION_OK);
    CHECK(report_at(&f, 0u, REASON_WRONG_DLC, 0x220u) == QSET_CAN_VIOLATION_SUPPRESSED);

    setup("large timestamps", &f);
    CHECK(report_at(&f, late, REASON_WRONG_DLC, 0x220u) == QSET_CAN_VIOLATION_OK);
    CHECK(report_at(&f, UINT64_MAX - 1u, REASON_WRONG_DLC, 0x220u) ==
          QSET_CAN_VIOLATION_SUPPRESSED);
    CHECK(report_at(&f, UINT64_MAX, REASON_WRONG_DLC, 0x220u) == QSET_CAN_VIOLATION_OK);

    /* R4: a clock that jumps backwards suppresses rather than floods. */
    setup("clock goes backwards", &f);
    CHECK(report_at(&f, UINT64_C(5000000), REASON_WRONG_DLC, 0x220u) == QSET_CAN_VIOLATION_OK);
    CHECK(report_at(&f, UINT64_C(1000), REASON_WRONG_DLC, 0x220u) ==
          QSET_CAN_VIOLATION_SUPPRESSED);
}

/* R2: nothing is queued while the bus is down, however many violations
 * arrive, and those reports are not counted as suppressed. */
static void test_bus_unavailable(void)
{
    static const qset_can_controller_state_t down[] = {
        QSET_CAN_CONTROLLER_STOPPED, QSET_CAN_CONTROLLER_BUS_OFF,
        QSET_CAN_CONTROLLER_RECOVERING};
    static const qset_can_controller_state_t up[] = {
        QSET_CAN_CONTROLLER_ERROR_ACTIVE, QSET_CAN_CONTROLLER_ERROR_WARNING,
        QSET_CAN_CONTROLLER_ERROR_PASSIVE};
    fixture_t f;
    uint32_t s;
    uint32_t i;

    for (s = 0u; s < sizeof(down) / sizeof(down[0]); s++) {
        setup("bus down", &f);
        CHECK(qset_can_mock_force_state(&f.mock, down[s]) == QSET_CAN_DRIVER_OK);
        for (i = 0u; i < 50u; i++) {
            CHECK(report_at(&f, (uint64_t)i * WINDOW, REASON_WRONG_DLC,
                            (uint16_t)(0x200u + (i % 16u))) ==
                  QSET_CAN_VIOLATION_BUS_UNAVAILABLE);
        }
        CHECK(f.tx.count == 0u);
        CHECK(suppressed(&f) == 0u);

        /* Back up: the same pair is reported straight away (R3). */
        CHECK(qset_can_mock_force_state(&f.mock, QSET_CAN_CONTROLLER_ERROR_ACTIVE) ==
              QSET_CAN_DRIVER_OK);
        CHECK(report_at(&f, 50u * WINDOW, REASON_WRONG_DLC, 0x200u) == QSET_CAN_VIOLATION_OK);
        CHECK(frames_queued(&f) == 1u);
    }

    for (s = 0u; s < sizeof(up) / sizeof(up[0]); s++) {
        setup("bus up", &f);
        CHECK(qset_can_mock_force_state(&f.mock, up[s]) == QSET_CAN_DRIVER_OK);
        CHECK(report_at(&f, 0u, REASON_WRONG_DLC, 0x220u) == QSET_CAN_VIOLATION_OK);
        CHECK(f.tx.count == 1u);
    }

    current_case = "controller not started";
    setup_parts(&f, TX_CAPACITY);
    {
        qset_can_controller_t unstarted;
        qset_can_mock_t unstarted_mock;
        qset_can_tx_t unstarted_tx;
        qset_can_frame_t storage[2];
        qset_can_violation_reporter_t reporter;
        const qset_can_protocol_violation_t report =
            make_report(REASON_WRONG_DLC, 0x220u, 2u);

        memset(&unstarted, 0, sizeof(unstarted));
        memset(&unstarted_mock, 0, sizeof(unstarted_mock));
        memset(&unstarted_tx, 0, sizeof(unstarted_tx));
        memset(&reporter, 0, sizeof(reporter));
        CHECK(qset_can_tx_init(&unstarted_tx, &unstarted, storage, 2u) == QSET_CAN_DRIVER_OK);
        CHECK(qset_can_violation_reporter_init(&reporter, &unstarted, &unstarted_tx,
                                               read_test_clock, &f.clock) ==
              QSET_CAN_VIOLATION_OK);
        /* Controller never initialized: state reads UNINITIALIZED. */
        CHECK(qset_can_violation_reporter_report(&reporter, &report) ==
              QSET_CAN_VIOLATION_BUS_UNAVAILABLE);
        CHECK(unstarted_tx.count == 0u);
    }
}

/* R2: if the controller state cannot be read, the report is dropped. */
static void test_state_read_failure(void)
{
    fixture_t f;

    setup("state read failure", &f);
    CHECK(qset_can_mock_fail_next(&f.mock, QSET_CAN_MOCK_OP_GET_STATE,
                                  QSET_CAN_DRIVER_FAULT_INTERNAL) == QSET_CAN_DRIVER_OK);
    CHECK(report_at(&f, 0u, REASON_WRONG_DLC, 0x220u) == QSET_CAN_VIOLATION_DRIVER_ERROR);
    CHECK(f.tx.count == 0u && suppressed(&f) == 0u);
    CHECK(report_at(&f, 0u, REASON_WRONG_DLC, 0x220u) == QSET_CAN_VIOLATION_OK);
}

/* A full TX queue is counted by the scheduler, not as a suppression, and the
 * refused report does not use up an entry (R3). */
static void test_tx_full(void)
{
    static const qset_can_frame_t heartbeat = {.id = 0x002u, .dlc = 2u, .data = {1u, 1u}};
    fixture_t f;
    qset_can_diagnostics_t diag;

    setup_with_capacity("TX queue full", &f, 2u);
    CHECK(qset_can_tx_enqueue(&f.tx, &heartbeat) == QSET_CAN_DRIVER_OK);
    CHECK(qset_can_tx_enqueue(&f.tx, &heartbeat) == QSET_CAN_DRIVER_OK);

    CHECK(report_at(&f, 0u, REASON_WRONG_DLC, 0x220u) == QSET_CAN_VIOLATION_TX_FULL);
    diag = diag_of(&f);
    CHECK(diag.tx_queue_full_failures == 1u);
    CHECK(diag.suppressed_violation_reports == 0u);

    /* Make room: the same pair goes out at once. */
    CHECK(qset_can_tx_poll(&f.tx) == QSET_CAN_DRIVER_OK);
    CHECK(report_at(&f, 1u, REASON_WRONG_DLC, 0x220u) == QSET_CAN_VIOLATION_OK);
    CHECK(report_at(&f, 2u, REASON_WRONG_DLC, 0x220u) == QSET_CAN_VIOLATION_SUPPRESSED);
}

/* Suppressed reports appear in the diagnostics snapshot, and reading it does
 * not clear them. */
static void test_suppressed_count_in_diagnostics(void)
{
    fixture_t f;
    uint32_t i;

    setup("suppressed count in diagnostics", &f);
    for (i = 0u; i < 10u; i++) {
        (void)report_at(&f, 0u, REASON_UNASSIGNED, (uint16_t)(0x401u + i));
    }
    CHECK(suppressed(&f) == 5u);
    CHECK(suppressed(&f) == 5u);
    CHECK(diag_of(&f).invalid_frames == 0u);
}

int main(void)
{
    test_api_errors();
    test_unencodable_reports_change_nothing();
    test_golden_vector();
    test_same_pair_is_limited();
    test_burst_of_identical_reports();
    test_different_pairs_are_separate();
    test_global_limit();
    test_window_slides();
    test_timestamp_edges();
    test_bus_unavailable();
    test_state_read_failure();
    test_tx_full();
    test_suppressed_count_in_diagnostics();

    printf("PASSED  violation reporter\n");
    return 0;
}
