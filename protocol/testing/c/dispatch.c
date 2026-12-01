/* Built six times alongside the real RX source, with renamed entry points. */
#include "qset_can_mock.h"
#include "qset_can_rx.h"
#include "qset_local_node.h"
#include "check.h"

#include <string.h>

typedef struct {
    unsigned handled;
    unsigned reported;
    unsigned kind;
    uint64_t timestamp;
    qset_can_frame_t message;
    qset_can_protocol_violation_t report;
} recorder_t;

typedef struct {
    qset_can_controller_t controller;
    qset_can_mock_t mock;
    qset_can_rx_t rx;
    recorder_t recorder;
} fixture_t;

/* Store callbacks as canonical frames so every field is checked without
 * comparing struct padding written on a successful ABI call. */
#define RECORD(name, type, tag)                                                  \
    static void record_##name(void *context, const type *message,                \
                               uint64_t timestamp)                              \
    {                                                                           \
        recorder_t *r = context;                                                \
        ++r->handled;                                                           \
        r->kind = tag;                                                          \
        r->timestamp = timestamp;                                               \
        CHECK(qset_can_encode_##name(message, &r->message) == QSET_CAN_OK);        \
    }

RECORD(heartbeat, qset_can_heartbeat_t, 1u)
RECORD(protocol_violation, qset_can_protocol_violation_t, 2u)
RECORD(request_status, qset_can_request_status_t, 3u)
RECORD(node_status, qset_can_node_status_t, 4u)

static void record_report(void *context, const qset_can_protocol_violation_t *report)
{
    recorder_t *r = context;
    ++r->reported;
    r->report = *report;
}

static void setup(fixture_t *f)
{
    const qset_can_controller_config_t config = {QSET_CAN_BUS_PRIMARY, 1000000u};
    const qset_can_rx_handlers_t handlers = {
        record_heartbeat, record_protocol_violation, record_request_status,
        record_node_status, record_report,
    };
    memset(f, 0, sizeof(*f));
    CHECK(qset_can_controller_init(&f->controller, &qset_can_mock_driver_ops,
                                   &f->mock, &config) == QSET_CAN_DRIVER_OK);
    CHECK(qset_can_controller_start(&f->controller) == QSET_CAN_DRIVER_OK);
    CHECK(qset_can_rx_init(&f->rx, &f->controller, &handlers, &f->recorder) == QSET_CAN_RX_OK);
}

static void same_frame(const qset_can_frame_t *a, const qset_can_frame_t *b)
{
    CHECK(a->id == b->id && a->dlc == b->dlc);
    CHECK(memcmp(a->data, b->data, sizeof(a->data)) == 0);
}

/* Independent routing oracle. Codecs determine validity; the specification's
 * consumer/error-ownership rules determine the expected effects. */
static qset_can_rx_result_t expected(const qset_can_frame_t *frame, recorder_t *out,
                                      uint64_t timestamp)
{
    uint8_t tier = 0, node = 0, index = 0;
    int32_t status;
    int owner = QSET_LOCAL_NODE_ID == QSET_CAN_NODE_OBC;
    if (frame->id > QSET_CAN_MAX_STANDARD_ID || frame->dlc > QSET_CAN_MAX_DLC) {
        return QSET_CAN_RX_DRIVER_ERROR;
    }
    status = qset_can_parse_id(frame->id, &tier, &node, &index);
    if (status == QSET_CAN_OK) {
        switch (tier) {
        case QSET_CAN_TIER_HEARTBEAT: {
            qset_can_heartbeat_t message;
            status = qset_can_decode_heartbeat(frame, &message);
            break;
        }
        case QSET_CAN_TIER_ERROR: {
            qset_can_protocol_violation_t message;
            status = qset_can_decode_protocol_violation(frame, &message);
            owner = owner && index != 0;
            break;
        }
        case QSET_CAN_TIER_COMMAND: {
            qset_can_request_status_t message;
            status = qset_can_decode_request_status(frame, &message);
            owner = node == QSET_LOCAL_NODE_ID;
            break;
        }
        case QSET_CAN_TIER_TELEMETRY: {
            qset_can_node_status_t message;
            status = qset_can_decode_node_status(frame, &message);
            break;
        }
        default:
            CHECK(0);
        }
    }
    if (status != QSET_CAN_OK) {
        if (owner) {
            out->reported = 1;
            out->report.source_node = QSET_LOCAL_NODE_ID;
            out->report.reason = status == QSET_CAN_BAD_DLC ? 2u :
                                status == QSET_CAN_BAD_VALUE ? 3u : 1u;
            out->report.offending_id = frame->id;
            out->report.observed_dlc = frame->dlc;
        }
        return QSET_CAN_RX_REJECTED;
    }
    if (tier == QSET_CAN_TIER_COMMAND) {
        if (node != QSET_LOCAL_NODE_ID) {
            return QSET_CAN_RX_IGNORED;
        }
        if (QSET_LOCAL_NODE_ID == QSET_CAN_NODE_OBC) {
            return QSET_CAN_RX_REJECTED;
        }
    } else if (node == QSET_LOCAL_NODE_ID ||
               (tier != QSET_CAN_TIER_HEARTBEAT && QSET_LOCAL_NODE_ID != QSET_CAN_NODE_OBC)) {
        return QSET_CAN_RX_IGNORED;
    }
    out->handled = 1;
    out->kind = (unsigned)tier + 1u;
    out->timestamp = timestamp;
    out->message = *frame;
    memset(out->message.data + frame->dlc, 0, 8u - frame->dlc);
    return QSET_CAN_RX_OK;
}

static void verify(const fixture_t *f, const recorder_t *want, uint32_t invalid)
{
    qset_can_diagnostics_t diag;
    const recorder_t *got = &f->recorder;
    CHECK(got->handled == want->handled && got->reported == want->reported);
    CHECK(got->kind == want->kind && got->timestamp == want->timestamp);
    same_frame(&got->message, &want->message);
    CHECK(got->report.source_node == want->report.source_node);
    CHECK(got->report.reason == want->report.reason);
    CHECK(got->report.offending_id == want->report.offending_id);
    CHECK(got->report.observed_dlc == want->report.observed_dlc);
    CHECK(qset_can_controller_get_diagnostics(&f->controller, &diag) == QSET_CAN_DRIVER_OK);
    CHECK(diag.invalid_frames == invalid);
    CHECK(diag.rx_controller_overruns == 0 && diag.controller_warning_events == 0);
    CHECK(diag.controller_passive_events == 0 && diag.bus_off_events == 0);
    CHECK(diag.recovery_attempts == 0 && diag.recovery_failures == 0);
    CHECK(diag.rx_queue_overflows == 0 && diag.tx_queue_full_failures == 0);
    CHECK(diag.late_responses == 0 && diag.duplicate_responses == 0);
    CHECK(diag.unexpected_sequences == 0 && diag.suppressed_violation_reports == 0);
    CHECK(diag.bus_state == QSET_CAN_CONTROLLER_ERROR_ACTIVE);
    CHECK(diag.latest_driver_fault == QSET_CAN_DRIVER_FAULT_NONE);
}

void QSET_TEST_DISPATCH(const qset_can_frame_t *frames, size_t count)
{
    fixture_t direct, polled;
    uint32_t invalid = 0;
    CHECK(count <= 16);
    setup(&direct);
    setup(&polled);
    for (size_t i = 0; i < count; ++i) {
        const qset_can_frame_t original = frames[i];
        const uint64_t timestamp = (uint64_t)i * 1000u;
        const qset_can_rx_item_t item = {frames[i], QSET_CAN_BUS_PRIMARY, timestamp};
        recorder_t want;
        qset_can_rx_result_t result;
        /* Sentinel fields expose accidental delivery/partial output changes. */
        memset(&want, 0xa5, sizeof(want));
        want.handled = want.reported = want.kind = 0;
        want.timestamp = 0;
        direct.recorder = polled.recorder = want;
        result = expected(&frames[i], &want, timestamp);
        invalid += result == QSET_CAN_RX_REJECTED || result == QSET_CAN_RX_DRIVER_ERROR;
        CHECK(qset_can_rx_process(&direct.rx, &item) == result);
        verify(&direct, &want, invalid);

        CHECK(qset_can_mock_set_time_us(&polled.mock, timestamp) == QSET_CAN_DRIVER_OK);
        if (frames[i].id > QSET_CAN_MAX_STANDARD_ID || frames[i].dlc > QSET_CAN_MAX_DLC) {
            qset_can_frame_t carrier = frames[i];
            carrier.id = 1;
            carrier.dlc = 8;
            CHECK(qset_can_mock_inject_receive(&polled.mock, &carrier) == QSET_CAN_DRIVER_OK);
            CHECK(qset_can_mock_corrupt_next_receive(&polled.mock, frames[i].id,
                                                     frames[i].dlc) == QSET_CAN_DRIVER_OK);
        } else {
            CHECK(qset_can_mock_inject_receive(&polled.mock, &frames[i]) == QSET_CAN_DRIVER_OK);
        }
        CHECK(qset_can_rx_poll(&polled.rx) == result);
        verify(&polled, &want, invalid);
        CHECK(qset_can_rx_poll(&polled.rx) == QSET_CAN_RX_NO_FRAME);
        verify(&polled, &want, invalid);
        same_frame(&frames[i], &original);
    }
    CHECK(qset_can_rx_poll(&direct.rx) == QSET_CAN_RX_NO_FRAME);
    CHECK(qset_can_rx_poll(&polled.rx) == QSET_CAN_RX_NO_FRAME);
}
