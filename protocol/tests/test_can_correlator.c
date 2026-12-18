/* Host tests for the status-request correlator (qset_can_correlator).
 * `make correlator-test` builds this file once, for the OBC: the correlator
 * itself does not read QSET_LOCAL_NODE_ID, but these tests also feed replies
 * through the OBC's real RX path. It links the correlator, the RX path, the
 * TX scheduler, the transport, the mock, the health manager and the Rust
 * library (for the codecs).
 *
 * Time comes from a fake clock that each test moves by hand, so every
 * boundary is exact and the tests never sleep. Request frames are taken
 * from the TX scheduler through the mock's loopback and decoded with the real
 * codec; replies are encoded with the real codec and received through
 * qset_can_rx_poll, whose on_node_status handler calls the correlator, the
 * way OBC firmware will.
 *
 * CHECK is used instead of assert(): assert() calls disappear when NDEBUG is
 * defined, so the tests would "pass" without running (JPL Rule 5).
 */
#include "qset_can_correlator.h"
#include "qset_can_mock.h"
#include "qset_can_rx.h"
#include "qset_can_tx.h"
#include "qset_health.h"
#include "qset_local_node.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

_Static_assert(QSET_LOCAL_NODE_ID == QSET_CAN_NODE_OBC,
               "the correlator tests are built with the OBC node configuration");

#define TEST_BITRATE 1000000u
#define TX_CAPACITY 16u
#define TIMEOUT QSET_CAN_CORRELATOR_TIMEOUT_US
#define MS UINT64_C(1000)
#define MAX_FAULT_EVENTS 16u

/* Health-manager fault ID for "no reply from node": base + node ID. */
#define COMM_FAULT_BASE 0x0100u

#define ADCS ((uint8_t)QSET_CAN_NODE_ADCS)
#define COMMS ((uint8_t)QSET_CAN_NODE_COMMS)
#define PAYLOAD ((uint8_t)QSET_CAN_NODE_PAYLOAD)
#define BATT ((uint8_t)QSET_CAN_NODE_BATT)
#define MPPT ((uint8_t)QSET_CAN_NODE_MPPT)

static const uint8_t destinations[] = {ADCS, COMMS, PAYLOAD, BATT, MPPT};
#define DESTINATION_COUNT ((uint32_t)(sizeof(destinations) / sizeof(destinations[0])))

/* Always runs, even with NDEBUG. */
#define CHECK(condition) check((condition) != 0, #condition, __LINE__)

static const char *current_case = "setup";

static void check(int passed, const char *text, int line)
{
    if (!passed) {
        fprintf(stderr, "FAILED  correlator case \"%s\", line %d: %s\n", current_case, line,
                text);
        exit(1);
    }
}

/* ---- Fixture: controller, TX scheduler, correlator and OBC RX path ---- */

typedef struct {
    uint8_t node;
    uint8_t raised; /* 1 for raise_comm_fault, 0 for clear_comm_fault */
    uint64_t now_us;
} fault_event_t;

typedef struct {
    qset_can_controller_t controller;
    qset_can_mock_t mock;
    qset_can_tx_t tx;
    qset_can_frame_t tx_storage[TX_CAPACITY];
    qset_can_correlator_t correlator;
    qset_can_rx_t rx;

    /* Fake clock and what the callbacks and handlers saw. */
    uint64_t now_us;
    fault_event_t events[MAX_FAULT_EVENTS];
    uint32_t event_count;
    uint32_t statuses; /* node-status messages the RX path handed over */
    qset_can_correlator_result_t last_result;
    uint32_t reports; /* protocol-violation reports; must stay zero */

    /* When set, the fault callbacks also drive a real health manager. */
    qset_health_t *health;
} fixture_t;

static uint64_t read_clock(void *context)
{
    return ((const fixture_t *)context)->now_us;
}

static void record_fault(fixture_t *f, uint8_t node, uint8_t raised, uint64_t now_us)
{
    CHECK(f->event_count < MAX_FAULT_EVENTS);
    f->events[f->event_count].node = node;
    f->events[f->event_count].raised = raised;
    f->events[f->event_count].now_us = now_us;
    f->event_count++;
}

static void raise_fault(void *context, uint8_t node, uint64_t now_us)
{
    fixture_t *f = (fixture_t *)context;

    record_fault(f, node, 1u, now_us);
    if (f->health != 0) {
        CHECK(qset_health_raise_fault(f->health, (uint16_t)(COMM_FAULT_BASE + node),
                                      QSET_HEALTH_FAULT_RECOVERABLE,
                                      now_us / MS) == QSET_HEALTH_OK);
    }
}

static void clear_fault(void *context, uint8_t node, uint64_t now_us)
{
    fixture_t *f = (fixture_t *)context;

    record_fault(f, node, 0u, now_us);
    if (f->health != 0) {
        CHECK(qset_health_clear_fault(f->health, (uint16_t)(COMM_FAULT_BASE + node),
                                      now_us / MS) == QSET_HEALTH_OK);
    }
}

static const qset_can_correlator_callbacks_t callbacks = {
    .now_us = read_clock,
    .raise_comm_fault = raise_fault,
    .clear_comm_fault = clear_fault,
};

/* The OBC's on_node_status handler, wired the way firmware will wire it. */
static void on_node_status(void *context, const qset_can_node_status_t *status,
                           uint64_t timestamp_us)
{
    fixture_t *f = (fixture_t *)context;

    (void)timestamp_us;
    f->statuses++;
    f->last_result = qset_can_correlator_handle_status(&f->correlator, status);
}

static void on_heartbeat(void *context, const qset_can_heartbeat_t *message,
                         uint64_t timestamp_us)
{
    (void)context;
    (void)message;
    (void)timestamp_us;
}

static void on_violation(void *context, const qset_can_protocol_violation_t *message,
                         uint64_t timestamp_us)
{
    (void)context;
    (void)message;
    (void)timestamp_us;
}

static void on_report(void *context, const qset_can_protocol_violation_t *report)
{
    (void)report;
    ((fixture_t *)context)->reports++;
}

static const qset_can_rx_handlers_t obc_handlers = {
    .on_heartbeat = on_heartbeat,
    .on_protocol_violation = on_violation,
    .on_node_status = on_node_status,
    .report_violation = on_report,
};

/* Controller started and TX scheduler bound to it; correlator and RX path not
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
    CHECK(qset_can_correlator_init(&f->correlator, &f->controller, &f->tx, &callbacks, f) ==
          QSET_CAN_CORRELATOR_OK);
    CHECK(qset_can_rx_init(&f->rx, &f->controller, &obc_handlers, f) == QSET_CAN_RX_OK);
}

static void setup(const char *name, fixture_t *f)
{
    setup_with_capacity(name, f, TX_CAPACITY);
}

/* ---- Helpers ---- */

static qset_can_correlator_result_t start_at(fixture_t *f, uint64_t now_us, uint8_t node)
{
    f->now_us = now_us;
    return qset_can_correlator_start(&f->correlator, node);
}

static void poll_at(fixture_t *f, uint64_t now_us)
{
    f->now_us = now_us;
    CHECK(qset_can_correlator_poll(&f->correlator) == QSET_CAN_CORRELATOR_OK);
}

static qset_can_correlator_node_info_t info_of(const fixture_t *f, uint8_t node)
{
    qset_can_correlator_node_info_t info;

    CHECK(qset_can_correlator_get_node(&f->correlator, node, &info) == QSET_CAN_CORRELATOR_OK);
    return info;
}

static qset_can_diagnostics_t diag_of(const fixture_t *f)
{
    qset_can_diagnostics_t diag;

    CHECK(qset_can_controller_get_diagnostics(&f->controller, &diag) == QSET_CAN_DRIVER_OK);
    return diag;
}

/* The three correlation counters hold exactly these values, and no frame was
 * rejected, suppressed or refused on the way. */
static void check_counts(const fixture_t *f, uint32_t late, uint32_t duplicate,
                         uint32_t unexpected)
{
    const qset_can_diagnostics_t diag = diag_of(f);

    CHECK(diag.late_responses == late);
    CHECK(diag.duplicate_responses == duplicate);
    CHECK(diag.unexpected_sequences == unexpected);
    CHECK(diag.invalid_frames == 0u);
    CHECK(diag.suppressed_violation_reports == 0u);
    CHECK(f->reports == 0u);
}

/* Transmits everything the TX scheduler holds through the mock loopback and
 * copies the frames out in send order (lowest ID first). Bounded: the
 * scheduler never holds more than TX_CAPACITY frames, which is also the mock's
 * loopback depth. */
static uint32_t take_sent(fixture_t *f, qset_can_frame_t *out, uint32_t max)
{
    qset_can_rx_item_t item;
    uint32_t sent = 0u;
    uint32_t i;

    for (i = 0u; i <= TX_CAPACITY; i++) {
        const qset_can_driver_result_t result = qset_can_tx_poll(&f->tx);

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

static uint32_t sent_count(fixture_t *f)
{
    qset_can_frame_t frames[TX_CAPACITY];

    return take_sent(f, frames, TX_CAPACITY);
}

/* Same ID, DLC and all eight data bytes. Struct padding is not compared. */
static int same_frame(const qset_can_frame_t *a, const qset_can_frame_t *b)
{
    return a->id == b->id && a->dlc == b->dlc && memcmp(a->data, b->data, sizeof(a->data)) == 0;
}

/* A request-status command to node with sequence, exactly as SPEC.md lays it
 * out (ID 0x200 + node * 0x10, DLC 1, unused bytes zero), and decodable. */
static void check_request_frame(const qset_can_frame_t *frame, uint8_t node, uint8_t sequence)
{
    static const uint8_t zeros[QSET_CAN_MAX_DLC - 1u] = {0u};
    qset_can_request_status_t decoded;

    CHECK(frame->id == (uint16_t)(0x200u + 0x10u * node));
    CHECK(frame->dlc == 1u);
    CHECK(frame->data[0] == sequence);
    CHECK(memcmp(&frame->data[1], zeros, sizeof(zeros)) == 0);
    CHECK(qset_can_decode_request_status(frame, &decoded) == QSET_CAN_OK);
    CHECK(decoded.destination_node == node && decoded.sequence == sequence);
}

/* Exactly one request frame was queued; returns its sequence. */
static uint8_t take_one_request(fixture_t *f, uint8_t node)
{
    qset_can_frame_t frames[TX_CAPACITY];

    CHECK(take_sent(f, frames, TX_CAPACITY) == 1u);
    CHECK(frames[0].id == (uint16_t)(0x200u + 0x10u * node));
    check_request_frame(&frames[0], node, frames[0].data[0]);
    return frames[0].data[0];
}

/* node replies with sequence: a real node-status frame received through the
 * OBC's RX path. Returns what the correlator made of it. */
static qset_can_correlator_result_t reply_at(fixture_t *f, uint64_t now_us, uint8_t node,
                                             uint8_t sequence)
{
    qset_can_node_status_t status;
    qset_can_frame_t frame;
    const uint32_t before = f->statuses;

    status.source_node = node;
    status.sequence = sequence;
    status.state = (uint8_t)QSET_CAN_NODE_STATE_NOMINAL;
    status.uptime_s = 86400u;
    status.active_faults = 0u;
    f->now_us = now_us;
    CHECK(qset_can_encode_node_status(&status, &frame) == QSET_CAN_OK);
    CHECK(qset_can_mock_inject_receive(&f->mock, &frame) == QSET_CAN_DRIVER_OK);
    CHECK(qset_can_rx_poll(&f->rx) == QSET_CAN_RX_OK);
    CHECK(f->statuses == before + 1u);
    return f->last_result;
}

/* Starts a request to node and has it answered at once. Returns its sequence. */
static uint8_t answered_request(fixture_t *f, uint64_t now_us, uint8_t node)
{
    uint8_t sequence;

    CHECK(start_at(f, now_us, node) == QSET_CAN_CORRELATOR_OK);
    sequence = take_one_request(f, node);
    CHECK(reply_at(f, now_us, node, sequence) == QSET_CAN_CORRELATOR_ACCEPTED);
    return sequence;
}

/* Starts a request to node that is never answered, polls it through all three
 * attempts until it fails, and returns its sequence. */
static uint8_t failed_request(fixture_t *f, uint64_t t0, uint8_t node)
{
    uint8_t sequence;
    uint32_t attempt;

    CHECK(start_at(f, t0, node) == QSET_CAN_CORRELATOR_OK);
    sequence = take_one_request(f, node);
    for (attempt = 1u; attempt < QSET_CAN_CORRELATOR_MAX_ATTEMPTS; attempt++) {
        poll_at(f, t0 + attempt * TIMEOUT);
        CHECK(take_one_request(f, node) == sequence);
    }
    poll_at(f, t0 + QSET_CAN_CORRELATOR_MAX_ATTEMPTS * TIMEOUT);
    CHECK(sent_count(f) == 0u);
    CHECK(info_of(f, node).outstanding == 0u);
    return sequence;
}

static void check_event(const fixture_t *f, uint32_t index, uint8_t node, uint8_t raised,
                        uint64_t now_us)
{
    CHECK(index < f->event_count);
    CHECK(f->events[index].node == node);
    CHECK(f->events[index].raised == raised);
    CHECK(f->events[index].now_us == now_us);
}

/* ---- Tests ---- */

static void test_init_errors(void)
{
    fixture_t f;
    fixture_t other;
    qset_can_correlator_t zeroed;
    qset_can_correlator_callbacks_t missing;
    qset_can_tx_t uninitialized_tx;

    current_case = "init argument checks";
    setup_parts(&f, TX_CAPACITY);
    memset(&zeroed, 0, sizeof(zeroed));
    CHECK(qset_can_correlator_init(0, &f.controller, &f.tx, &callbacks, &f) ==
          QSET_CAN_CORRELATOR_NULL_POINTER);
    CHECK(qset_can_correlator_init(&f.correlator, 0, &f.tx, &callbacks, &f) ==
          QSET_CAN_CORRELATOR_NULL_POINTER);
    CHECK(qset_can_correlator_init(&f.correlator, &f.controller, 0, &callbacks, &f) ==
          QSET_CAN_CORRELATOR_NULL_POINTER);
    CHECK(qset_can_correlator_init(&f.correlator, &f.controller, &f.tx, 0, &f) ==
          QSET_CAN_CORRELATOR_NULL_POINTER);

    /* The TX scheduler must be initialized first. */
    memset(&uninitialized_tx, 0, sizeof(uninitialized_tx));
    CHECK(qset_can_correlator_init(&f.correlator, &f.controller, &uninitialized_tx, &callbacks,
                                   &f) == QSET_CAN_CORRELATOR_INVALID_STATE);

    /* TX scheduler bound to another controller. */
    setup_parts(&other, TX_CAPACITY);
    CHECK(qset_can_correlator_init(&f.correlator, &f.controller, &other.tx, &callbacks, &f) ==
          QSET_CAN_CORRELATOR_INVALID_ARGUMENT);

    /* Every callback is required. */
    missing = callbacks;
    missing.now_us = 0;
    CHECK(qset_can_correlator_init(&f.correlator, &f.controller, &f.tx, &missing, &f) ==
          QSET_CAN_CORRELATOR_INVALID_ARGUMENT);
    missing = callbacks;
    missing.raise_comm_fault = 0;
    CHECK(qset_can_correlator_init(&f.correlator, &f.controller, &f.tx, &missing, &f) ==
          QSET_CAN_CORRELATOR_INVALID_ARGUMENT);
    missing = callbacks;
    missing.clear_comm_fault = 0;
    CHECK(qset_can_correlator_init(&f.correlator, &f.controller, &f.tx, &missing, &f) ==
          QSET_CAN_CORRELATOR_INVALID_ARGUMENT);

    /* Failed inits leave the handle untouched, so a good init still works,
     * once, and it keeps its own copy of the callbacks. */
    CHECK(memcmp(&f.correlator, &zeroed, sizeof(zeroed)) == 0);
    missing = callbacks;
    CHECK(qset_can_correlator_init(&f.correlator, &f.controller, &f.tx, &missing, &f) ==
          QSET_CAN_CORRELATOR_OK);
    memset(&missing, 0, sizeof(missing));
    CHECK(qset_can_correlator_init(&f.correlator, &f.controller, &f.tx, &callbacks, &f) ==
          QSET_CAN_CORRELATOR_INVALID_STATE);
    CHECK(start_at(&f, 0u, ADCS) == QSET_CAN_CORRELATOR_OK);
    CHECK(f.correlator.callbacks.now_us == read_clock);
}

static void test_call_errors(void)
{
    static const uint8_t not_destinations[] = {0u, (uint8_t)QSET_CAN_NODE_OBC, 7u, 15u, 255u};
    fixture_t f;
    qset_can_correlator_t fresh;
    qset_can_correlator_node_info_t info;
    qset_can_node_status_t status;
    uint32_t i;

    current_case = "calls before init";
    memset(&fresh, 0, sizeof(fresh));
    memset(&status, 0, sizeof(status));
    status.source_node = ADCS;
    status.sequence = 1u;
    CHECK(qset_can_correlator_start(&fresh, ADCS) == QSET_CAN_CORRELATOR_INVALID_STATE);
    CHECK(qset_can_correlator_poll(&fresh) == QSET_CAN_CORRELATOR_INVALID_STATE);
    CHECK(qset_can_correlator_handle_status(&fresh, &status) ==
          QSET_CAN_CORRELATOR_INVALID_STATE);
    CHECK(qset_can_correlator_get_node(&fresh, ADCS, &info) ==
          QSET_CAN_CORRELATOR_INVALID_STATE);

    setup("null pointers", &f);
    CHECK(qset_can_correlator_start(0, ADCS) == QSET_CAN_CORRELATOR_NULL_POINTER);
    CHECK(qset_can_correlator_poll(0) == QSET_CAN_CORRELATOR_NULL_POINTER);
    CHECK(qset_can_correlator_handle_status(0, &status) == QSET_CAN_CORRELATOR_NULL_POINTER);
    CHECK(qset_can_correlator_handle_status(&f.correlator, 0) ==
          QSET_CAN_CORRELATOR_NULL_POINTER);
    CHECK(qset_can_correlator_get_node(0, ADCS, &info) == QSET_CAN_CORRELATOR_NULL_POINTER);
    CHECK(qset_can_correlator_get_node(&f.correlator, ADCS, 0) ==
          QSET_CAN_CORRELATOR_NULL_POINTER);

    /* The OBC, node 0 and unregistered nodes are not destinations: nothing is
     * sent, counted or remembered. */
    current_case = "not destinations";
    for (i = 0u; i < sizeof(not_destinations) / sizeof(not_destinations[0]); i++) {
        CHECK(start_at(&f, 0u, not_destinations[i]) == QSET_CAN_CORRELATOR_INVALID_ARGUMENT);
        CHECK(qset_can_correlator_get_node(&f.correlator, not_destinations[i], &info) ==
              QSET_CAN_CORRELATOR_INVALID_ARGUMENT);
        status.source_node = not_destinations[i];
        CHECK(qset_can_correlator_handle_status(&f.correlator, &status) ==
              QSET_CAN_CORRELATOR_INVALID_ARGUMENT);
    }
    CHECK(f.tx.count == 0u && f.event_count == 0u);
    check_counts(&f, 0u, 0u, 0u);
}

/* Every destination starts idle, with no fault and sequence 1. Polling with
 * nothing outstanding sends nothing. */
static void test_initial_state(void)
{
    fixture_t f;
    uint32_t i;

    setup("initial state", &f);
    for (i = 0u; i < DESTINATION_COUNT; i++) {
        const qset_can_correlator_node_info_t info = info_of(&f, destinations[i]);

        CHECK(info.outstanding == 0u && info.sequence == 0u && info.attempts == 0u);
        CHECK(info.next_sequence == 1u && info.comm_fault == 0u);
    }
    poll_at(&f, 0u);
    poll_at(&f, UINT64_C(100) * TIMEOUT);
    CHECK(f.tx.count == 0u && f.event_count == 0u);
}

/* The frame on the wire is the request-status command for that destination,
 * and the SPEC.md golden vector comes out exactly at sequence 42. */
static void test_request_frames_on_the_wire(void)
{
    static const qset_can_frame_t golden = {
        .id = 0x220u, .dlc = 1u, .data = {0x2au, 0u, 0u, 0u, 0u, 0u, 0u, 0u}};
    fixture_t f;
    qset_can_frame_t frames[TX_CAPACITY];
    uint32_t i;

    setup("request frames", &f);
    for (i = 0u; i < DESTINATION_COUNT; i++) {
        CHECK(start_at(&f, 0u, destinations[i]) == QSET_CAN_CORRELATOR_OK);
        CHECK(take_sent(&f, frames, TX_CAPACITY) == 1u);
        check_request_frame(&frames[0], destinations[i], 1u);
    }

    setup("golden vector", &f);
    for (i = 1u; i < 42u; i++) {
        CHECK(answered_request(&f, 0u, ADCS) == i);
    }
    CHECK(start_at(&f, 0u, ADCS) == QSET_CAN_CORRELATOR_OK);
    CHECK(take_sent(&f, frames, TX_CAPACITY) == 1u);
    CHECK(frames[0].id == golden.id && frames[0].dlc == golden.dlc);
    CHECK(memcmp(frames[0].data, golden.data, sizeof(golden.data)) == 0);
}

/* Acceptance: multiple nodes can be queried concurrently. */
static void test_concurrent_requests(void)
{
    fixture_t f;
    qset_can_frame_t frames[TX_CAPACITY];
    uint32_t i;

    setup("concurrent requests", &f);
    for (i = 0u; i < DESTINATION_COUNT; i++) {
        CHECK(start_at(&f, 0u, destinations[i]) == QSET_CAN_CORRELATOR_OK);
    }
    /* All five are on the bus at once, lowest ID first, each with its own
     * sequence 1. */
    CHECK(take_sent(&f, frames, TX_CAPACITY) == DESTINATION_COUNT);
    for (i = 0u; i < DESTINATION_COUNT; i++) {
        check_request_frame(&frames[i], destinations[i], 1u);
        CHECK(info_of(&f, destinations[i]).outstanding == 1u);
    }

    /* Replies arrive in the opposite order; each completes its own request. */
    for (i = DESTINATION_COUNT; i > 0u; i--) {
        const uint8_t node = destinations[i - 1u];

        CHECK(reply_at(&f, 10u * MS, node, 1u) == QSET_CAN_CORRELATOR_ACCEPTED);
        CHECK(info_of(&f, node).outstanding == 0u);
    }
    poll_at(&f, 10u * TIMEOUT);
    CHECK(sent_count(&f) == 0u);

    /* Interleaved: requests start and finish in any order. */
    CHECK(start_at(&f, 20u * TIMEOUT, ADCS) == QSET_CAN_CORRELATOR_OK);
    CHECK(start_at(&f, 20u * TIMEOUT, COMMS) == QSET_CAN_CORRELATOR_OK);
    CHECK(sent_count(&f) == 2u);
    CHECK(reply_at(&f, 20u * TIMEOUT, COMMS, 2u) == QSET_CAN_CORRELATOR_ACCEPTED);
    CHECK(start_at(&f, 20u * TIMEOUT, PAYLOAD) == QSET_CAN_CORRELATOR_OK);
    CHECK(take_one_request(&f, PAYLOAD) == 2u);
    CHECK(reply_at(&f, 20u * TIMEOUT, ADCS, 2u) == QSET_CAN_CORRELATOR_ACCEPTED);
    CHECK(reply_at(&f, 20u * TIMEOUT, PAYLOAD, 2u) == QSET_CAN_CORRELATOR_ACCEPTED);
    CHECK(f.event_count == 0u);
    check_counts(&f, 0u, 0u, 0u);
}

/* Only one request per destination: a second start is refused without
 * sending anything or using up a sequence. Other nodes are unaffected. */
static void test_one_outstanding_per_destination(void)
{
    fixture_t f;
    qset_can_correlator_node_info_t info;
    uint32_t i;

    setup("one outstanding per destination", &f);
    CHECK(start_at(&f, 0u, ADCS) == QSET_CAN_CORRELATOR_OK);
    for (i = 0u; i < 3u; i++) {
        CHECK(start_at(&f, 0u, ADCS) == QSET_CAN_CORRELATOR_BUSY);
    }
    CHECK(take_one_request(&f, ADCS) == 1u);
    info = info_of(&f, ADCS);
    CHECK(info.outstanding == 1u && info.sequence == 1u && info.attempts == 1u);
    CHECK(info.next_sequence == 2u);

    CHECK(start_at(&f, 0u, COMMS) == QSET_CAN_CORRELATOR_OK);
    CHECK(take_one_request(&f, COMMS) == 1u);

    CHECK(reply_at(&f, 0u, ADCS, 1u) == QSET_CAN_CORRELATOR_ACCEPTED);
    CHECK(answered_request(&f, 0u, ADCS) == 2u);
}

/* Acceptance: one stuck node does not block other communication. ADCS never
 * answers. Meanwhile COMMS is asked five times per timeout (every 100 ms) and
 * answers each time, and the OBC's heartbeat keeps going out. */
static void test_stuck_node_does_not_block_others(void)
{
    static const qset_can_frame_t heartbeat = {.id = 0x001u, .dlc = 2u, .data = {0x01u, 0x01u}};
    fixture_t f;
    qset_can_frame_t frames[TX_CAPACITY];
    uint32_t adcs_frames = 0u;
    uint32_t step;

    setup("stuck node does not block others", &f);
    CHECK(start_at(&f, 0u, ADCS) == QSET_CAN_CORRELATOR_OK);

    for (step = 0u; step < 15u; step++) {
        const uint64_t t = (TIMEOUT * step) / 5u;
        uint32_t count;
        uint32_t i;
        uint32_t comms_frames = 0u;
        uint32_t heartbeats = 0u;

        poll_at(&f, t);
        CHECK(start_at(&f, t, ADCS) == QSET_CAN_CORRELATOR_BUSY);
        CHECK(start_at(&f, t, COMMS) == QSET_CAN_CORRELATOR_OK);
        CHECK(qset_can_tx_enqueue(&f.tx, &heartbeat) == QSET_CAN_DRIVER_OK);

        count = take_sent(&f, frames, TX_CAPACITY);
        for (i = 0u; i < count; i++) {
            if (frames[i].id == 0x001u) {
                heartbeats++;
            } else if (frames[i].id == 0x230u) {
                check_request_frame(&frames[i], COMMS, (uint8_t)(step + 1u));
                comms_frames++;
            } else {
                check_request_frame(&frames[i], ADCS, 1u);
                adcs_frames++;
            }
        }
        CHECK(heartbeats == 1u && comms_frames == 1u);
        CHECK(reply_at(&f, t + TIMEOUT / 50u, COMMS, (uint8_t)(step + 1u)) ==
              QSET_CAN_CORRELATOR_ACCEPTED);
        /* ADCS is retried at T and 2T (500 and 1000 ms) with the same sequence. */
        CHECK(adcs_frames == 1u + step / 5u);
        CHECK(info_of(&f, ADCS).attempts == 1u + step / 5u);
    }

    /* At 3T (1500 ms) ADCS fails; only its fault is raised. */
    poll_at(&f, 3u * TIMEOUT);
    CHECK(sent_count(&f) == 0u);
    CHECK(f.event_count == 1u);
    check_event(&f, 0u, ADCS, 1u, 3u * TIMEOUT);
    CHECK(info_of(&f, ADCS).outstanding == 0u && info_of(&f, ADCS).comm_fault == 1u);
    CHECK(info_of(&f, COMMS).comm_fault == 0u);
    check_counts(&f, 0u, 0u, 0u);

    /* ADCS can be asked again, with its next sequence. */
    CHECK(start_at(&f, 3u * TIMEOUT, ADCS) == QSET_CAN_CORRELATOR_OK);
    CHECK(take_one_request(&f, ADCS) == 2u);
}

/* Acceptance: timeouts and retries, with exact boundaries on a simulated
 * clock. Retries repeat the first frame byte for byte. */
static void test_retry_timing(void)
{
    const uint64_t t0 = UINT64_C(7000123);
    fixture_t f;
    qset_can_frame_t first[TX_CAPACITY];
    qset_can_frame_t again[TX_CAPACITY];
    qset_can_correlator_node_info_t info;
    uint32_t attempt;

    setup("retry timing", &f);
    CHECK(start_at(&f, t0, MPPT) == QSET_CAN_CORRELATOR_OK);
    CHECK(take_sent(&f, first, TX_CAPACITY) == 1u);
    check_request_frame(&first[0], MPPT, 1u);

    for (attempt = 2u; attempt <= QSET_CAN_CORRELATOR_MAX_ATTEMPTS; attempt++) {
        const uint64_t due = t0 + (attempt - 1u) * TIMEOUT;

        poll_at(&f, due - 1u);
        CHECK(sent_count(&f) == 0u);
        CHECK(info_of(&f, MPPT).attempts == attempt - 1u);
        poll_at(&f, due);
        CHECK(take_sent(&f, again, TX_CAPACITY) == 1u);
        CHECK(same_frame(&again[0], &first[0]));
        CHECK(info_of(&f, MPPT).attempts == attempt);
        poll_at(&f, due + 1u);
        CHECK(sent_count(&f) == 0u);
    }

    /* One microsecond before the final timeout: still waiting, no fault. */
    poll_at(&f, t0 + 3u * TIMEOUT - 1u);
    info = info_of(&f, MPPT);
    CHECK(info.outstanding == 1u && info.attempts == 3u && f.event_count == 0u);

    /* Final timeout: no fourth frame, slot cleared, fault raised once. */
    poll_at(&f, t0 + 3u * TIMEOUT);
    CHECK(sent_count(&f) == 0u);
    info = info_of(&f, MPPT);
    CHECK(info.outstanding == 0u && info.sequence == 0u && info.attempts == 0u);
    CHECK(info.comm_fault == 1u && info.next_sequence == 2u);
    CHECK(f.event_count == 1u);
    check_event(&f, 0u, MPPT, 1u, t0 + 3u * TIMEOUT);

    poll_at(&f, t0 + 10u * TIMEOUT);
    CHECK(sent_count(&f) == 0u && f.event_count == 1u);
    check_counts(&f, 0u, 0u, 0u);
}

/* C1: each timeout runs from the actual retry. A late poll delays the
 * remaining attempts instead of bunching them up or skipping them. */
static void test_late_polls(void)
{
    const uint64_t delay = (TIMEOUT * 2u) / 5u; /* 200 ms */
    fixture_t f;

    setup("late poll", &f);
    CHECK(start_at(&f, 0u, BATT) == QSET_CAN_CORRELATOR_OK);
    CHECK(sent_count(&f) == 1u);
    poll_at(&f, TIMEOUT + delay); /* the first retry is 200 ms late */
    CHECK(sent_count(&f) == 1u);
    poll_at(&f, 2u * TIMEOUT); /* 2T after start, but not T after the retry */
    CHECK(sent_count(&f) == 0u);
    poll_at(&f, 2u * TIMEOUT + delay - 1u);
    CHECK(sent_count(&f) == 0u);
    poll_at(&f, 2u * TIMEOUT + delay);
    CHECK(sent_count(&f) == 1u);
    poll_at(&f, 3u * TIMEOUT + delay - 1u);
    CHECK(f.event_count == 0u && info_of(&f, BATT).outstanding == 1u);
    poll_at(&f, 3u * TIMEOUT + delay);
    CHECK(f.event_count == 1u && info_of(&f, BATT).outstanding == 0u);

    /* A first poll long after the request started makes one step, not three. */
    setup("very late poll", &f);
    CHECK(start_at(&f, 0u, BATT) == QSET_CAN_CORRELATOR_OK);
    CHECK(sent_count(&f) == 1u);
    poll_at(&f, 10u * TIMEOUT);
    CHECK(sent_count(&f) == 1u && info_of(&f, BATT).attempts == 2u);
    CHECK(f.event_count == 0u);
    poll_at(&f, 11u * TIMEOUT);
    CHECK(sent_count(&f) == 1u && info_of(&f, BATT).attempts == 3u);
    poll_at(&f, 12u * TIMEOUT);
    CHECK(sent_count(&f) == 0u && f.event_count == 1u);
}

/* A reply is accepted whichever attempt it answers, including just before the
 * final timeout. A second reply to the same request is a duplicate. */
static void test_reply_to_any_attempt_is_accepted(void)
{
    fixture_t f;

    setup("reply to an earlier attempt", &f);
    CHECK(start_at(&f, 0u, ADCS) == QSET_CAN_CORRELATOR_OK);
    CHECK(sent_count(&f) == 1u);
    poll_at(&f, TIMEOUT); /* attempt 2 is on its way */
    CHECK(take_one_request(&f, ADCS) == 1u);
    CHECK(reply_at(&f, TIMEOUT + 10u * MS, ADCS, 1u) == QSET_CAN_CORRELATOR_ACCEPTED);
    CHECK(reply_at(&f, TIMEOUT + 20u * MS, ADCS, 1u) == QSET_CAN_CORRELATOR_DUPLICATE);
    poll_at(&f, 2u * TIMEOUT);
    poll_at(&f, 3u * TIMEOUT);
    CHECK(sent_count(&f) == 0u && f.event_count == 0u);
    check_counts(&f, 0u, 1u, 0u);

    setup("reply just before the final timeout", &f);
    CHECK(start_at(&f, 0u, ADCS) == QSET_CAN_CORRELATOR_OK);
    poll_at(&f, TIMEOUT);
    poll_at(&f, 2u * TIMEOUT);
    CHECK(sent_count(&f) == 3u);
    CHECK(reply_at(&f, 3u * TIMEOUT - 1u, ADCS, 1u) == QSET_CAN_CORRELATOR_ACCEPTED);
    poll_at(&f, 3u * TIMEOUT);
    CHECK(f.event_count == 0u && info_of(&f, ADCS).comm_fault == 0u);
    check_counts(&f, 0u, 0u, 0u);
}

/* Duplicate requests: the node answers every request frame it receives, so a
 * retry sent while it is slow produces a second reply. The first is accepted,
 * the second is counted, and no third attempt is sent. */
static void test_duplicate_requests_are_safe(void)
{
    const uint64_t slow = (TIMEOUT * 6u) / 5u; /* the node answers 600 ms after each frame */
    fixture_t f;

    setup("duplicate requests", &f);
    CHECK(start_at(&f, 0u, PAYLOAD) == QSET_CAN_CORRELATOR_OK);
    CHECK(take_one_request(&f, PAYLOAD) == 1u); /* answered at 600 ms */
    poll_at(&f, TIMEOUT);
    CHECK(take_one_request(&f, PAYLOAD) == 1u); /* answered at 1100 ms */
    CHECK(reply_at(&f, slow, PAYLOAD, 1u) == QSET_CAN_CORRELATOR_ACCEPTED);
    poll_at(&f, 2u * TIMEOUT);
    CHECK(sent_count(&f) == 0u);
    CHECK(reply_at(&f, TIMEOUT + slow, PAYLOAD, 1u) == QSET_CAN_CORRELATOR_DUPLICATE);
    poll_at(&f, 3u * TIMEOUT);
    CHECK(sent_count(&f) == 0u && f.event_count == 0u);
    CHECK(info_of(&f, PAYLOAD).outstanding == 0u);
    check_counts(&f, 0u, 1u, 0u);
}

/* Acceptance: late, duplicate and unexpected replies are each counted exactly
 * once, never complete a request, and never clear a fault. Sequence 0 is
 * unsolicited and not counted. */
static void test_ignored_replies_are_counted(void)
{
    fixture_t f;
    uint64_t t = 0u;

    setup("ignored replies", &f);
    /* Nothing was ever asked: unexpected. */
    CHECK(reply_at(&f, t, PAYLOAD, 5u) == QSET_CAN_CORRELATOR_UNEXPECTED);
    check_counts(&f, 0u, 0u, 1u);

    /* Request 1 fails; replies to it are late. */
    CHECK(failed_request(&f, t, PAYLOAD) == 1u);
    t += 4u * TIMEOUT;
    CHECK(reply_at(&f, t, PAYLOAD, 1u) == QSET_CAN_CORRELATOR_LATE);
    CHECK(reply_at(&f, t, PAYLOAD, 1u) == QSET_CAN_CORRELATOR_LATE);
    check_counts(&f, 2u, 0u, 1u);

    /* Request 2 is answered; more replies to it are duplicates. */
    CHECK(answered_request(&f, t, PAYLOAD) == 2u);
    CHECK(reply_at(&f, t, PAYLOAD, 2u) == QSET_CAN_CORRELATOR_DUPLICATE);
    CHECK(reply_at(&f, t, PAYLOAD, 2u) == QSET_CAN_CORRELATOR_DUPLICATE);
    CHECK(reply_at(&f, t, PAYLOAD, 1u) == QSET_CAN_CORRELATOR_LATE);
    check_counts(&f, 3u, 2u, 1u);

    /* With request 3 outstanding, other sequences leave it outstanding. */
    CHECK(start_at(&f, t, PAYLOAD) == QSET_CAN_CORRELATOR_OK);
    CHECK(take_one_request(&f, PAYLOAD) == 3u);
    CHECK(reply_at(&f, t, PAYLOAD, 2u) == QSET_CAN_CORRELATOR_DUPLICATE);
    CHECK(reply_at(&f, t, PAYLOAD, 1u) == QSET_CAN_CORRELATOR_LATE);
    CHECK(reply_at(&f, t, PAYLOAD, 4u) == QSET_CAN_CORRELATOR_UNEXPECTED);
    CHECK(reply_at(&f, t, PAYLOAD, 0u) == QSET_CAN_CORRELATOR_UNSOLICITED);
    CHECK(reply_at(&f, t, PAYLOAD, 255u) == QSET_CAN_CORRELATOR_UNEXPECTED);
    check_counts(&f, 4u, 3u, 3u);
    CHECK(info_of(&f, PAYLOAD).outstanding == 1u && info_of(&f, PAYLOAD).sequence == 3u);
    CHECK(reply_at(&f, t, PAYLOAD, 3u) == QSET_CAN_CORRELATOR_ACCEPTED);

    /* C4: only the last answered request makes duplicates. */
    CHECK(reply_at(&f, t, PAYLOAD, 2u) == QSET_CAN_CORRELATOR_UNEXPECTED);
    CHECK(reply_at(&f, t, PAYLOAD, 3u) == QSET_CAN_CORRELATOR_DUPLICATE);
    check_counts(&f, 4u, 4u, 4u);

    /* Sequences belong to one node: MPPT was never asked anything. */
    CHECK(reply_at(&f, t, MPPT, 3u) == QSET_CAN_CORRELATOR_UNEXPECTED);
    check_counts(&f, 4u, 4u, 5u);

    /* Unsolicited status is never counted, outstanding request or not. */
    CHECK(reply_at(&f, t, MPPT, 0u) == QSET_CAN_CORRELATOR_UNSOLICITED);
    CHECK(reply_at(&f, t, ADCS, 0u) == QSET_CAN_CORRELATOR_UNSOLICITED);
    check_counts(&f, 4u, 4u, 5u);

    /* Reading the counters does not clear them. */
    check_counts(&f, 4u, 4u, 5u);
}

/* A malformed reply is rejected by the RX path before the correlator sees it:
 * the request stays outstanding and no correlation counter moves. */
static void test_malformed_reply_does_not_complete(void)
{
    static const qset_can_frame_t short_status = {
        .id = 0x420u, .dlc = 6u, .data = {0x01u, 0x01u}};
    static const qset_can_frame_t bad_state = {
        .id = 0x420u, .dlc = 7u, .data = {0x01u, 0x05u}};
    fixture_t f;
    qset_can_diagnostics_t diag;

    setup("malformed reply", &f);
    CHECK(start_at(&f, 0u, ADCS) == QSET_CAN_CORRELATOR_OK);
    CHECK(sent_count(&f) == 1u);
    CHECK(qset_can_mock_inject_receive(&f.mock, &short_status) == QSET_CAN_DRIVER_OK);
    CHECK(qset_can_rx_poll(&f.rx) == QSET_CAN_RX_REJECTED);
    CHECK(qset_can_mock_inject_receive(&f.mock, &bad_state) == QSET_CAN_DRIVER_OK);
    CHECK(qset_can_rx_poll(&f.rx) == QSET_CAN_RX_REJECTED);
    CHECK(f.statuses == 0u && info_of(&f, ADCS).outstanding == 1u);
    /* The RX path counted both, and the OBC owns bad telemetry, so it handed
     * both to report_violation (RX path rules, not the correlator's). */
    CHECK(f.reports == 2u);
    diag = diag_of(&f);
    CHECK(diag.invalid_frames == 2u);
    CHECK(diag.late_responses == 0u && diag.duplicate_responses == 0u);
    CHECK(diag.unexpected_sequences == 0u);
    CHECK(reply_at(&f, 0u, ADCS, 1u) == QSET_CAN_CORRELATOR_ACCEPTED);
}

/* C3: the fault is raised once per failure episode and cleared by the next
 * answered request, not by late or unsolicited replies. */
static void test_comm_fault_raise_and_clear(void)
{
    fixture_t f;
    uint64_t t = 0u;

    setup("comm fault raise and clear", &f);
    CHECK(failed_request(&f, t, BATT) == 1u);
    CHECK(f.event_count == 1u);
    check_event(&f, 0u, BATT, 1u, t + 3u * TIMEOUT);

    t += 4u * TIMEOUT;
    CHECK(reply_at(&f, t, BATT, 1u) == QSET_CAN_CORRELATOR_LATE);
    CHECK(reply_at(&f, t, BATT, 0u) == QSET_CAN_CORRELATOR_UNSOLICITED);
    CHECK(reply_at(&f, t, BATT, 9u) == QSET_CAN_CORRELATOR_UNEXPECTED);
    CHECK(f.event_count == 1u && info_of(&f, BATT).comm_fault == 1u);

    /* A second failure while the fault is raised does not raise it again. */
    CHECK(failed_request(&f, t, BATT) == 2u);
    CHECK(f.event_count == 1u);

    /* The next answered request clears it, once. */
    t += 4u * TIMEOUT;
    CHECK(start_at(&f, t, BATT) == QSET_CAN_CORRELATOR_OK);
    CHECK(take_one_request(&f, BATT) == 3u);
    CHECK(reply_at(&f, t + 25u * MS, BATT, 3u) == QSET_CAN_CORRELATOR_ACCEPTED);
    CHECK(f.event_count == 2u);
    check_event(&f, 1u, BATT, 0u, t + 25u * MS);
    CHECK(info_of(&f, BATT).comm_fault == 0u);
    CHECK(answered_request(&f, t + 50u * MS, BATT) == 4u);
    CHECK(f.event_count == 2u);

    /* A new failure raises it again. Other nodes never had one. */
    t += TIMEOUT;
    CHECK(failed_request(&f, t, BATT) == 5u);
    CHECK(f.event_count == 3u);
    check_event(&f, 2u, BATT, 1u, t + 3u * TIMEOUT);
    CHECK(info_of(&f, ADCS).comm_fault == 0u && info_of(&f, MPPT).comm_fault == 0u);
}

/* Acceptance: sequence wraparound. 255 is followed by 1, never 0, and each
 * destination counts on its own. */
static void test_sequence_wraparound(void)
{
    fixture_t f;
    uint32_t i;

    setup("sequence wraparound", &f);
    for (i = 1u; i <= 255u; i++) {
        CHECK(answered_request(&f, 0u, ADCS) == i);
    }
    CHECK(info_of(&f, ADCS).next_sequence == 1u);
    CHECK(answered_request(&f, 0u, ADCS) == 1u);
    CHECK(answered_request(&f, 0u, ADCS) == 2u);

    /* The other destinations were not affected. */
    CHECK(info_of(&f, COMMS).next_sequence == 1u);
    CHECK(answered_request(&f, 0u, COMMS) == 1u);
    check_counts(&f, 0u, 0u, 0u);

    /* A failed request uses its sequence too. Sequence 255 fails and wraps. */
    setup("wraparound after a failure", &f);
    for (i = 1u; i <= 254u; i++) {
        CHECK(answered_request(&f, 0u, BATT) == i);
    }
    CHECK(failed_request(&f, 0u, BATT) == 255u);
    CHECK(info_of(&f, BATT).next_sequence == 1u);
    CHECK(reply_at(&f, 4u * TIMEOUT, BATT, 255u) == QSET_CAN_CORRELATOR_LATE);
    CHECK(answered_request(&f, 4u * TIMEOUT, BATT) == 1u);
    CHECK(reply_at(&f, 4u * TIMEOUT, BATT, 255u) == QSET_CAN_CORRELATOR_LATE);
    check_counts(&f, 2u, 0u, 0u);
}

/* C4: when a sequence comes round again, its newest outcome replaces the
 * older one, so an extra reply is sorted by what happened most recently. */
static void test_reused_sequence_replaces_old_outcome(void)
{
    fixture_t f;
    uint64_t t = 0u;
    uint32_t i;

    setup("reused sequence: answered after failing", &f);
    CHECK(failed_request(&f, t, MPPT) == 1u);
    t += 4u * TIMEOUT;
    for (i = 2u; i <= 255u; i++) {
        CHECK(answered_request(&f, t, MPPT) == i);
    }
    CHECK(answered_request(&f, t, MPPT) == 1u); /* sequence 1 again, answered this time */
    CHECK(reply_at(&f, t, MPPT, 1u) == QSET_CAN_CORRELATOR_DUPLICATE);
    check_counts(&f, 0u, 1u, 0u);

    setup("reused sequence: failing after answered", &f);
    t = 0u;
    CHECK(answered_request(&f, t, MPPT) == 1u);
    for (i = 2u; i <= 255u; i++) {
        CHECK(failed_request(&f, t, MPPT) == i);
        t += 4u * TIMEOUT;
    }
    CHECK(f.correlator.slots[MPPT].last_answered == 1u);
    CHECK(failed_request(&f, t, MPPT) == 1u); /* sequence 1 again, failed this time */
    CHECK(f.correlator.slots[MPPT].last_answered == 0u);
    CHECK(f.correlator.slots[MPPT].last_failed == 1u);
    CHECK(reply_at(&f, t + 4u * TIMEOUT, MPPT, 1u) == QSET_CAN_CORRELATOR_LATE);
    check_counts(&f, 1u, 0u, 0u);
}

/* C2: when the first frame cannot be queued, start fails and changes
 * nothing; the same sequence is used once the request can go. */
static void test_start_refused_when_frame_cannot_be_queued(void)
{
    static const qset_can_controller_state_t down[] = {
        QSET_CAN_CONTROLLER_STOPPED, QSET_CAN_CONTROLLER_BUS_OFF,
        QSET_CAN_CONTROLLER_RECOVERING};
    static const qset_can_controller_state_t up[] = {
        QSET_CAN_CONTROLLER_ERROR_ACTIVE, QSET_CAN_CONTROLLER_ERROR_WARNING,
        QSET_CAN_CONTROLLER_ERROR_PASSIVE};
    static const qset_can_frame_t heartbeat = {.id = 0x001u, .dlc = 2u, .data = {0x01u, 0x01u}};
    fixture_t f;
    qset_can_correlator_node_info_t info;
    uint32_t s;

    for (s = 0u; s < sizeof(down) / sizeof(down[0]); s++) {
        setup("start while the bus is down", &f);
        CHECK(qset_can_mock_force_state(&f.mock, down[s]) == QSET_CAN_DRIVER_OK);
        CHECK(start_at(&f, 0u, ADCS) == QSET_CAN_CORRELATOR_BUS_UNAVAILABLE);
        CHECK(f.tx.count == 0u);
        info = info_of(&f, ADCS);
        CHECK(info.outstanding == 0u && info.next_sequence == 1u);
        poll_at(&f, 10u * TIMEOUT);
        CHECK(f.tx.count == 0u && f.event_count == 0u);
        CHECK(qset_can_mock_force_state(&f.mock, QSET_CAN_CONTROLLER_ERROR_ACTIVE) ==
              QSET_CAN_DRIVER_OK);
        CHECK(answered_request(&f, 10u * TIMEOUT, ADCS) == 1u);
    }
    for (s = 0u; s < sizeof(up) / sizeof(up[0]); s++) {
        setup("start while the bus is up", &f);
        CHECK(qset_can_mock_force_state(&f.mock, up[s]) == QSET_CAN_DRIVER_OK);
        CHECK(start_at(&f, 0u, ADCS) == QSET_CAN_CORRELATOR_OK);
        CHECK(f.tx.count == 1u);
    }

    setup("state read failure on start", &f);
    CHECK(qset_can_mock_fail_next(&f.mock, QSET_CAN_MOCK_OP_GET_STATE,
                                  QSET_CAN_DRIVER_FAULT_INTERNAL) == QSET_CAN_DRIVER_OK);
    CHECK(start_at(&f, 0u, ADCS) == QSET_CAN_CORRELATOR_DRIVER_ERROR);
    CHECK(f.tx.count == 0u && info_of(&f, ADCS).outstanding == 0u);
    CHECK(answered_request(&f, 0u, ADCS) == 1u);

    setup_with_capacity("TX queue full on start", &f, 2u);
    CHECK(qset_can_tx_enqueue(&f.tx, &heartbeat) == QSET_CAN_DRIVER_OK);
    CHECK(qset_can_tx_enqueue(&f.tx, &heartbeat) == QSET_CAN_DRIVER_OK);
    CHECK(start_at(&f, 0u, ADCS) == QSET_CAN_CORRELATOR_TX_FULL);
    CHECK(diag_of(&f).tx_queue_full_failures == 1u);
    CHECK(info_of(&f, ADCS).outstanding == 0u && info_of(&f, ADCS).next_sequence == 1u);
    CHECK(qset_can_tx_poll(&f.tx) == QSET_CAN_DRIVER_OK); /* make room */
    CHECK(start_at(&f, 0u, ADCS) == QSET_CAN_CORRELATOR_OK);
    CHECK(info_of(&f, ADCS).sequence == 1u);

    /* The controller was never initialized: its state reads UNINITIALIZED. */
    current_case = "controller never initialized";
    {
        qset_can_controller_t controller;
        qset_can_tx_t tx;
        qset_can_frame_t storage[2];
        qset_can_correlator_t correlator;
        fixture_t clock_only;

        memset(&controller, 0, sizeof(controller));
        memset(&tx, 0, sizeof(tx));
        memset(&correlator, 0, sizeof(correlator));
        memset(&clock_only, 0, sizeof(clock_only));
        CHECK(qset_can_tx_init(&tx, &controller, storage, 2u) == QSET_CAN_DRIVER_OK);
        CHECK(qset_can_correlator_init(&correlator, &controller, &tx, &callbacks,
                                       &clock_only) == QSET_CAN_CORRELATOR_OK);
        CHECK(qset_can_correlator_start(&correlator, ADCS) ==
              QSET_CAN_CORRELATOR_BUS_UNAVAILABLE);
        CHECK(tx.count == 0u);
    }
}

/* C2: a retry that cannot be queued still counts as an attempt, so the
 * request still ends three timeouts after it started. */
static void test_retry_that_cannot_be_queued_still_counts(void)
{
    static const qset_can_frame_t heartbeat = {.id = 0x001u, .dlc = 2u, .data = {0x01u, 0x01u}};
    fixture_t f;
    qset_can_frame_t frames[TX_CAPACITY];

    setup("retry while the bus is off", &f);
    CHECK(start_at(&f, 0u, COMMS) == QSET_CAN_CORRELATOR_OK);
    CHECK(sent_count(&f) == 1u);
    CHECK(qset_can_mock_force_state(&f.mock, QSET_CAN_CONTROLLER_BUS_OFF) ==
          QSET_CAN_DRIVER_OK);
    poll_at(&f, TIMEOUT);
    CHECK(f.tx.count == 0u && info_of(&f, COMMS).attempts == 2u);
    CHECK(qset_can_mock_force_state(&f.mock, QSET_CAN_CONTROLLER_ERROR_ACTIVE) ==
          QSET_CAN_DRIVER_OK);
    poll_at(&f, 2u * TIMEOUT);
    CHECK(take_one_request(&f, COMMS) == 1u);
    CHECK(info_of(&f, COMMS).attempts == 3u);
    poll_at(&f, 3u * TIMEOUT);
    CHECK(f.event_count == 1u && info_of(&f, COMMS).outstanding == 0u);

    setup_with_capacity("retry while the TX queue is full", &f, 2u);
    CHECK(start_at(&f, 0u, COMMS) == QSET_CAN_CORRELATOR_OK);
    CHECK(qset_can_tx_enqueue(&f.tx, &heartbeat) == QSET_CAN_DRIVER_OK);
    poll_at(&f, TIMEOUT);
    CHECK(info_of(&f, COMMS).attempts == 2u);
    CHECK(diag_of(&f).tx_queue_full_failures == 1u);
    CHECK(take_sent(&f, frames, TX_CAPACITY) == 2u); /* the heartbeat, then attempt 1 */
    CHECK(frames[0].id == 0x001u);
    check_request_frame(&frames[1], COMMS, 1u);
    poll_at(&f, 2u * TIMEOUT);
    CHECK(take_one_request(&f, COMMS) == 1u);
    poll_at(&f, 3u * TIMEOUT);
    CHECK(f.event_count == 1u);

    setup("state read failure on retry", &f);
    CHECK(start_at(&f, 0u, COMMS) == QSET_CAN_CORRELATOR_OK);
    CHECK(sent_count(&f) == 1u);
    CHECK(qset_can_mock_fail_next(&f.mock, QSET_CAN_MOCK_OP_GET_STATE,
                                  QSET_CAN_DRIVER_FAULT_INTERNAL) == QSET_CAN_DRIVER_OK);
    poll_at(&f, TIMEOUT);
    CHECK(f.tx.count == 0u && info_of(&f, COMMS).attempts == 2u);
    poll_at(&f, 2u * TIMEOUT);
    CHECK(take_one_request(&f, COMMS) == 1u);
    CHECK(reply_at(&f, 2u * TIMEOUT, COMMS, 1u) == QSET_CAN_CORRELATOR_ACCEPTED);
}

/* Timestamp edges: zero is an ordinary time, large timestamps do not
 * overflow, and a clock that jumps backwards neither retries early nor leaves
 * the request stuck until the clock catches up (C5). */
static void test_clock_edges(void)
{
    const uint64_t late = UINT64_MAX - 3u * TIMEOUT;
    const uint64_t t0 = 20u * TIMEOUT; /* 10 s */
    const uint64_t back = 8u * TIMEOUT; /* 4 s */
    fixture_t f;

    setup("large timestamps", &f);
    CHECK(start_at(&f, late, ADCS) == QSET_CAN_CORRELATOR_OK);
    CHECK(sent_count(&f) == 1u);
    poll_at(&f, late + TIMEOUT - 1u);
    CHECK(sent_count(&f) == 0u);
    poll_at(&f, late + TIMEOUT);
    CHECK(sent_count(&f) == 1u);
    poll_at(&f, late + 2u * TIMEOUT);
    CHECK(sent_count(&f) == 1u);
    poll_at(&f, UINT64_MAX - 1u);
    CHECK(f.event_count == 0u);
    poll_at(&f, UINT64_MAX);
    CHECK(f.event_count == 1u);

    setup("clock goes backwards", &f);
    CHECK(start_at(&f, t0, ADCS) == QSET_CAN_CORRELATOR_OK);
    CHECK(sent_count(&f) == 1u);
    poll_at(&f, back); /* earlier than the attempt: no early retry */
    CHECK(sent_count(&f) == 0u && info_of(&f, ADCS).attempts == 1u);
    poll_at(&f, back + TIMEOUT - 1u);
    CHECK(sent_count(&f) == 0u);
    poll_at(&f, back + TIMEOUT); /* one full timeout on the new reading */
    CHECK(take_one_request(&f, ADCS) == 1u);
    CHECK(info_of(&f, ADCS).attempts == 2u);
    CHECK(f.event_count == 0u);
}

/* Feeds every subsystem's heartbeat and ticks the health manager. */
static void health_step(qset_health_t *health, uint64_t now_ms)
{
    uint32_t i;

    for (i = 0u; i < DESTINATION_COUNT; i++) {
        CHECK(qset_health_heartbeat_received(health, destinations[i],
                                             QSET_CAN_NODE_STATE_NOMINAL,
                                             now_ms) == QSET_HEALTH_OK);
    }
    CHECK(qset_health_tick(health, now_ms) == QSET_HEALTH_OK);
}

static void check_health(const qset_health_t *health, qset_can_node_state_t state,
                         uint8_t faults, bool comm_fault_active)
{
    qset_can_node_state_t actual_state;
    uint8_t count;
    bool active;

    CHECK(qset_health_get_state(health, &actual_state) == QSET_HEALTH_OK);
    CHECK(qset_health_get_active_fault_count(health, &count) == QSET_HEALTH_OK);
    CHECK(qset_health_is_fault_active(health, (uint16_t)(COMM_FAULT_BASE + COMMS), &active) ==
          QSET_HEALTH_OK);
    CHECK(actual_state == state);
    CHECK(count == faults);
    CHECK(active == comm_fault_active);
}

/* Acceptance: the final timeout raises a local communication fault. Wired to
 * the real health manager, it makes the OBC Degraded, sends nothing on the
 * bus, and clears after the next answered request is stable. */
static void test_final_timeout_raises_local_fault(void)
{
    fixture_t f;
    qset_health_t health;
    const uint64_t restart_us = 4u * TIMEOUT;         /* 2000 ms */
    const uint64_t answered_us = restart_us + 10u * MS; /* 2010 ms */
    const uint64_t answered_ms = answered_us / MS;

    setup("final timeout raises a local fault", &f);
    memset(&health, 0, sizeof(health));
    CHECK(qset_health_init(&health, QSET_CAN_NODE_OBC, 0u) == QSET_HEALTH_OK);
    CHECK(qset_health_initialization_complete(&health) == QSET_HEALTH_OK);
    health_step(&health, 0u);
    check_health(&health, QSET_CAN_NODE_STATE_NOMINAL, 0u, false);
    f.health = &health;

    CHECK(start_at(&f, 0u, COMMS) == QSET_CAN_CORRELATOR_OK);
    CHECK(take_one_request(&f, COMMS) == 1u);
    poll_at(&f, TIMEOUT);
    CHECK(take_one_request(&f, COMMS) == 1u);
    health_step(&health, TIMEOUT / MS);
    poll_at(&f, 2u * TIMEOUT);
    CHECK(take_one_request(&f, COMMS) == 1u);
    health_step(&health, 2u * TIMEOUT / MS);
    check_health(&health, QSET_CAN_NODE_STATE_NOMINAL, 0u, false);

    poll_at(&f, 3u * TIMEOUT);
    health_step(&health, 3u * TIMEOUT / MS);
    check_health(&health, QSET_CAN_NODE_STATE_DEGRADED, 1u, true);

    /* Local only: no frame of any kind went out for the timeout, and it is
     * not a protocol violation. */
    CHECK(f.tx.count == 0u && sent_count(&f) == 0u);
    check_counts(&f, 0u, 0u, 0u);

    /* COMMS answers the next request; the fault clears once stable. */
    CHECK(start_at(&f, restart_us, COMMS) == QSET_CAN_CORRELATOR_OK);
    CHECK(take_one_request(&f, COMMS) == 2u);
    CHECK(reply_at(&f, answered_us, COMMS, 2u) == QSET_CAN_CORRELATOR_ACCEPTED);
    CHECK(f.event_count == 2u);
    check_event(&f, 0u, COMMS, 1u, 3u * TIMEOUT);
    check_event(&f, 1u, COMMS, 0u, answered_us);
    health_step(&health, answered_ms + QSET_HEALTH_FAULT_CLEAR_STABILITY_MS - 1u);
    check_health(&health, QSET_CAN_NODE_STATE_DEGRADED, 1u, true);
    health_step(&health, answered_ms + QSET_HEALTH_FAULT_CLEAR_STABILITY_MS);
    check_health(&health, QSET_CAN_NODE_STATE_NOMINAL, 0u, false);
}

int main(void)
{
    test_init_errors();
    test_call_errors();
    test_initial_state();
    test_request_frames_on_the_wire();
    test_concurrent_requests();
    test_one_outstanding_per_destination();
    test_stuck_node_does_not_block_others();
    test_retry_timing();
    test_late_polls();
    test_reply_to_any_attempt_is_accepted();
    test_duplicate_requests_are_safe();
    test_ignored_replies_are_counted();
    test_malformed_reply_does_not_complete();
    test_comm_fault_raise_and_clear();
    test_sequence_wraparound();
    test_reused_sequence_replaces_old_outcome();
    test_start_refused_when_frame_cannot_be_queued();
    test_retry_that_cannot_be_queued_still_counts();
    test_clock_edges();
    test_final_timeout_raises_local_fault();

    printf("PASSED  request correlator\n");
    return 0;
}
