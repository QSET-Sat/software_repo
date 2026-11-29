/* Independent C callers and expected wire frames for the approved catalog.
 * The violation codec is already implemented; the pending reporter is not
 * part of this suite. Native Rust / ABI comparisons live in conformance.rs. */
#include "qset_can.h"

#include <assert.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

static const uint8_t nodes[] = {
    QSET_CAN_NODE_OBC, QSET_CAN_NODE_ADCS, QSET_CAN_NODE_COMMS,
    QSET_CAN_NODE_PAYLOAD, QSET_CAN_NODE_BATT, QSET_CAN_NODE_MPPT
};
static const uint32_t uptimes[] = {
    0, 1, 0xff, 0x100, 0xffff, 0x10000, 0xffffff, 0x1000000,
    0x01020304, UINT32_MAX - 1u, UINT32_MAX
};

static void assert_frame(const qset_can_frame_t *frame, const qset_can_frame_t *expected)
{
    assert(frame->id == expected->id);
    assert(frame->dlc == expected->dlc);
    assert(memcmp(frame->data, expected->data, sizeof(frame->data)) == 0);
}

/* All failure comparisons include struct padding. On success, compare only
 * defined fields; ABI padding is not part of the protocol. */
#define DEFINE_REJECTION_CHECKS(name, type) \
static void reject_##name(const qset_can_frame_t *frame, int32_t expected) \
{ \
    type output; \
    unsigned char before[sizeof(output)]; \
    memset(&output, 0xa5, sizeof(output)); \
    memcpy(before, &output, sizeof(output)); \
    assert(qset_can_decode_##name(frame, &output) == expected); \
    assert(memcmp(before, &output, sizeof(output)) == 0); \
} \
static void reject_encode_##name(const type *message, int32_t expected) \
{ \
    qset_can_frame_t output; \
    unsigned char before[sizeof(output)]; \
    memset(&output, 0xa5, sizeof(output)); \
    memcpy(before, &output, sizeof(output)); \
    assert(qset_can_encode_##name(message, &output) == expected); \
    assert(memcmp(before, &output, sizeof(output)) == 0); \
}

DEFINE_REJECTION_CHECKS(heartbeat, qset_can_heartbeat_t)
DEFINE_REJECTION_CHECKS(protocol_violation, qset_can_protocol_violation_t)
DEFINE_REJECTION_CHECKS(request_status, qset_can_request_status_t)
DEFINE_REJECTION_CHECKS(node_status, qset_can_node_status_t)

/* Each helper checks independently specified bytes, a dirty receive buffer,
 * and a second encode after decode. Output starts dirty to detect stale bytes. */
static void round_trip_heartbeat(qset_can_heartbeat_t message)
{
    qset_can_frame_t frame;
    qset_can_heartbeat_t decoded;
    qset_can_frame_t expected = {.id = message.source_node, .dlc = 2,
                                .data = {1, message.state}};
    memset(&frame, 0xa5, sizeof(frame));
    assert(qset_can_encode_heartbeat(&message, &frame) == QSET_CAN_OK);
    assert_frame(&frame, &expected);
    memset(frame.data + 2, 0xff, 6);
    assert(qset_can_decode_heartbeat(&frame, &decoded) == QSET_CAN_OK);
    assert(decoded.source_node == message.source_node && decoded.state == message.state);
    assert(qset_can_encode_heartbeat(&decoded, &frame) == QSET_CAN_OK);
    assert_frame(&frame, &expected);
}

static void round_trip_request(qset_can_request_status_t message)
{
    qset_can_frame_t frame;
    qset_can_request_status_t decoded;
    qset_can_frame_t expected = {.id = (uint16_t)(0x200u + message.destination_node * 16u),
                                .dlc = 1, .data = {message.sequence}};
    memset(&frame, 0xa5, sizeof(frame));
    assert(qset_can_encode_request_status(&message, &frame) == QSET_CAN_OK);
    assert_frame(&frame, &expected);
    memset(frame.data + 1, 0xff, 7);
    assert(qset_can_decode_request_status(&frame, &decoded) == QSET_CAN_OK);
    assert(decoded.destination_node == message.destination_node && decoded.sequence == message.sequence);
    assert(qset_can_encode_request_status(&decoded, &frame) == QSET_CAN_OK);
    assert_frame(&frame, &expected);
}

static void round_trip_status(qset_can_node_status_t message)
{
    qset_can_frame_t frame;
    qset_can_node_status_t decoded;
    qset_can_frame_t expected = {.id = (uint16_t)(0x400u + message.source_node * 16u), .dlc = 7,
        .data = {message.sequence, message.state, (uint8_t)message.uptime_s,
                 (uint8_t)(message.uptime_s >> 8), (uint8_t)(message.uptime_s >> 16),
                 (uint8_t)(message.uptime_s >> 24), message.active_faults}};
    memset(&frame, 0xa5, sizeof(frame));
    assert(qset_can_encode_node_status(&message, &frame) == QSET_CAN_OK);
    assert_frame(&frame, &expected);
    frame.data[7] = 0xff;
    assert(qset_can_decode_node_status(&frame, &decoded) == QSET_CAN_OK);
    assert(decoded.source_node == message.source_node && decoded.sequence == message.sequence);
    assert(decoded.state == message.state && decoded.uptime_s == message.uptime_s);
    assert(decoded.active_faults == message.active_faults);
    assert(qset_can_encode_node_status(&decoded, &frame) == QSET_CAN_OK);
    assert_frame(&frame, &expected);
}

static void round_trip_violation(qset_can_protocol_violation_t message)
{
    qset_can_frame_t frame;
    qset_can_protocol_violation_t decoded;
    qset_can_frame_t expected = {.id = (uint16_t)(0x100u + message.source_node * 16u), .dlc = 4,
        .data = {message.reason, (uint8_t)message.offending_id,
                 (uint8_t)(message.offending_id >> 8), message.observed_dlc}};
    memset(&frame, 0xa5, sizeof(frame));
    assert(qset_can_encode_protocol_violation(&message, &frame) == QSET_CAN_OK);
    assert_frame(&frame, &expected);
    memset(frame.data + 4, 0xff, 4);
    assert(qset_can_decode_protocol_violation(&frame, &decoded) == QSET_CAN_OK);
    assert(decoded.source_node == message.source_node && decoded.reason == message.reason);
    assert(decoded.offending_id == message.offending_id && decoded.observed_dlc == message.observed_dlc);
    assert(qset_can_encode_protocol_violation(&decoded, &frame) == QSET_CAN_OK);
    assert_frame(&frame, &expected);
}

static void test_valid_domains(void)
{
    static const uint16_t offending_ids[] = {0, 1, 0xff, 0x100, 0x220, 0x7fe, 0x7ff};
    size_t n, u, i;
    unsigned state, byte, reason, dlc;

    for (n = 0; n < sizeof(nodes); n++) {
        for (byte = 1; byte <= UINT8_MAX; byte++) {
            round_trip_request((qset_can_request_status_t){nodes[n], (uint8_t)byte});
        }
        for (state = 0; state <= 4; state++) {
            qset_can_node_status_t status = {nodes[n], 42, (uint8_t)state, 0x01020304, 0};
            round_trip_heartbeat((qset_can_heartbeat_t){nodes[n], (uint8_t)state});
            for (byte = 0; byte <= UINT8_MAX; byte++) {
                status.sequence = (uint8_t)byte;
                status.active_faults = 0;
                round_trip_status(status);
                status.sequence = 42;
                status.active_faults = (uint8_t)byte;
                round_trip_status(status);
            }
            status.sequence = 42;
            status.active_faults = 0;
            for (u = 0; u < sizeof(uptimes) / sizeof(uptimes[0]); u++) {
                status.uptime_s = uptimes[u];
                round_trip_status(status);
            }
        }
        for (reason = 1; reason <= 4; reason++) {
            for (i = 0; i < sizeof(offending_ids) / sizeof(offending_ids[0]); i++) {
                for (dlc = 0; dlc <= 15; dlc++) {
                    const qset_can_protocol_violation_t message = {
                        nodes[n], (uint8_t)reason, offending_ids[i], (uint8_t)dlc
                    };
                    round_trip_violation(message);
                }
            }
        }
    }
}

static void test_rejected_domains(void)
{
    unsigned value;
    qset_can_frame_t heartbeat = {.id = 0x002, .dlc = 2, .data = {1, 1}};
    qset_can_frame_t violation = {.id = 0x120, .dlc = 4, .data = {2, 0x20, 2, 9}};
    qset_can_frame_t request = {.id = 0x220, .dlc = 1, .data = {42}};
    qset_can_frame_t status = {.id = 0x420, .dlc = 7, .data = {42, 1, 4, 3, 2, 1, 0}};

    for (value = 0; value <= UINT8_MAX; value++) {
        qset_can_frame_t bad = heartbeat;
        qset_can_heartbeat_t hb = {QSET_CAN_NODE_ADCS, 1};
        qset_can_protocol_violation_t pv = {QSET_CAN_NODE_ADCS, 2, 0x220, 9};
        qset_can_request_status_t rs = {QSET_CAN_NODE_ADCS, 42};
        qset_can_node_status_t ns = {QSET_CAN_NODE_ADCS, 42, 1, 86400, 0};
        const uint8_t byte = (uint8_t)value;

        if (value != 2) { bad.dlc = byte; reject_heartbeat(&bad, QSET_CAN_BAD_DLC); }
        bad = violation;
        if (value != 4) { bad.dlc = byte; reject_protocol_violation(&bad, QSET_CAN_BAD_DLC); }
        bad = request;
        if (value != 1) { bad.dlc = byte; reject_request_status(&bad, QSET_CAN_BAD_DLC); }
        bad = status;
        if (value != 7) { bad.dlc = byte; reject_node_status(&bad, QSET_CAN_BAD_DLC); }
        if (value != 1) {
            bad = heartbeat; bad.data[0] = byte;
            reject_heartbeat(&bad, QSET_CAN_BAD_VALUE);
        }
        if (value > 4) {
            hb.state = byte; ns.state = byte;
            reject_encode_heartbeat(&hb, QSET_CAN_BAD_VALUE);
            reject_encode_node_status(&ns, QSET_CAN_BAD_VALUE);
            bad = heartbeat; bad.data[1] = byte; reject_heartbeat(&bad, QSET_CAN_BAD_VALUE);
            bad = status; bad.data[1] = byte; reject_node_status(&bad, QSET_CAN_BAD_VALUE);
        }
        if (value == 0 || value > 4) {
            pv.reason = byte;
            reject_encode_protocol_violation(&pv, QSET_CAN_BAD_VALUE);
            bad = violation; bad.data[0] = byte;
            reject_protocol_violation(&bad, QSET_CAN_BAD_VALUE);
        }
        if (value > 15) {
            pv.reason = 2; pv.observed_dlc = byte;
            reject_encode_protocol_violation(&pv, QSET_CAN_BAD_VALUE);
            bad = violation; bad.data[3] = byte;
            reject_protocol_violation(&bad, QSET_CAN_BAD_VALUE);
        }
        if (value < 1 || value > 6) {
            hb.source_node = byte; pv.source_node = byte;
            rs.destination_node = byte; ns.source_node = byte;
            /* Bad node wins even when enum/observed-DLC fields are invalid. */
            reject_encode_heartbeat(&hb, QSET_CAN_BAD_NODE);
            reject_encode_protocol_violation(&pv, QSET_CAN_BAD_NODE);
            reject_encode_request_status(&rs, QSET_CAN_BAD_NODE);
            reject_encode_node_status(&ns, QSET_CAN_BAD_NODE);
        }
    }
    {
        const qset_can_request_status_t zero = {QSET_CAN_NODE_ADCS, 0};
        const uint16_t invalid_ids[] = {0x800, 0x801, UINT16_MAX};
        size_t i;
        reject_encode_request_status(&zero, QSET_CAN_BAD_VALUE);
        request.data[0] = 0;
        reject_request_status(&request, QSET_CAN_BAD_VALUE);
        for (i = 0; i < sizeof(invalid_ids) / sizeof(invalid_ids[0]); i++) {
            const qset_can_protocol_violation_t pv = {QSET_CAN_NODE_ADCS, 2, invalid_ids[i], 9};
            reject_encode_protocol_violation(&pv, QSET_CAN_BAD_VALUE);
            violation.data[1] = (uint8_t)invalid_ids[i];
            violation.data[2] = (uint8_t)(invalid_ids[i] >> 8);
            reject_protocol_violation(&violation, QSET_CAN_BAD_VALUE);
        }
    }
}

static void test_id_categories_and_precedence(void)
{
    uint32_t id;
    /* All IDs fit uint16_t at the ABI, including values outside 11-bit CAN. */
    for (id = 0; id <= UINT16_MAX; id++) {
        uint8_t tier = 0xa5, node = 0xa5, index = 0xa5;
        uint8_t expected_tier = 0, expected_node = 0, expected_index = 0;
        int32_t expected = QSET_CAN_OK;
        qset_can_frame_t frame = {.id = (uint16_t)id, .dlc = 8, .data = {0}};
        if (id <= 0xfu) { expected_node = (uint8_t)id; }
        else if ((id >= 0x100u && id <= 0x2ffu) || (id >= 0x400u && id <= 0x4ffu)) {
            expected_tier = id < 0x200u ? 1 : (id < 0x300u ? 2 : 3);
            expected_node = (uint8_t)((id % 256u) / 16u);
            expected_index = (uint8_t)(id % 16u);
        } else { expected = QSET_CAN_BAD_ID; }
        if (expected == QSET_CAN_OK && (expected_node < 1 || expected_node > 6)) {
            expected = QSET_CAN_BAD_NODE;
        }
        assert(qset_can_parse_id((uint16_t)id, &tier, &node, &index) == expected);
        assert(qset_can_validate_frame(&frame) == expected);
        if (expected == QSET_CAN_OK) {
            uint16_t output = UINT16_MAX;
            assert(tier == expected_tier && node == expected_node && index == expected_index);
            assert(qset_can_make_id(tier, node, index, &output) == QSET_CAN_OK);
            assert(output == id);
        } else { assert(tier == 0xa5 && node == 0xa5 && index == 0xa5); }

        frame.dlc = 2; frame.data[0] = 1; frame.data[1] = 1;
        if (expected != QSET_CAN_OK) { reject_heartbeat(&frame, expected); }
        else if (tier != QSET_CAN_TIER_HEARTBEAT) { reject_heartbeat(&frame, QSET_CAN_BAD_TIER); }
        frame.dlc = 4; frame.data[0] = 2; frame.data[1] = 0x20; frame.data[2] = 2;
        if (expected != QSET_CAN_OK) { reject_protocol_violation(&frame, expected); }
        else if (tier != QSET_CAN_TIER_ERROR) { reject_protocol_violation(&frame, QSET_CAN_BAD_TIER); }
        else if (index != 0) { reject_protocol_violation(&frame, QSET_CAN_BAD_INDEX); }
        frame.dlc = 1; frame.data[0] = 42;
        if (expected != QSET_CAN_OK) { reject_request_status(&frame, expected); }
        else if (tier != QSET_CAN_TIER_COMMAND) { reject_request_status(&frame, QSET_CAN_BAD_TIER); }
        else if (index != 0) { reject_request_status(&frame, QSET_CAN_BAD_INDEX); }
        frame.dlc = 7; frame.data[1] = 1;
        if (expected != QSET_CAN_OK) { reject_node_status(&frame, expected); }
        else if (tier != QSET_CAN_TIER_TELEMETRY) { reject_node_status(&frame, QSET_CAN_BAD_TIER); }
        else if (index != 0) { reject_node_status(&frame, QSET_CAN_BAD_INDEX); }

        /* Bad ID/node precedes structural DLC failure. Once the ID is valid,
         * DLC > 8 precedes message tier, index, and payload checks. */
        frame.dlc = 9; memset(frame.data, 0xff, sizeof(frame.data));
        if (expected == QSET_CAN_OK) { expected = QSET_CAN_BAD_DLC; }
        assert(qset_can_validate_frame(&frame) == expected);
        reject_heartbeat(&frame, expected); reject_protocol_violation(&frame, expected);
        reject_request_status(&frame, expected); reject_node_status(&frame, expected);
    }
    {
        qset_can_frame_t frame = {.id = 0x121, .dlc = 8, .data = {0}};
        uint8_t tier = 0xa5, node = 0xa5, index = 0xa5;
        /* For an in-range DLC, tier/index precede exact-DLC/payload checks. */
        reject_heartbeat(&frame, QSET_CAN_BAD_TIER);
        reject_protocol_violation(&frame, QSET_CAN_BAD_INDEX);
        reject_request_status(&frame, QSET_CAN_BAD_TIER);
        frame.id = 0x221; reject_request_status(&frame, QSET_CAN_BAD_INDEX);
        frame.id = 0x421; reject_node_status(&frame, QSET_CAN_BAD_INDEX);
        assert(qset_can_parse_id(0x420, &tier, NULL, &index) == QSET_CAN_NULL_POINTER);
        assert(tier == 0xa5 && index == 0xa5);
        assert(qset_can_parse_id(0x420, &tier, &node, NULL) == QSET_CAN_NULL_POINTER);
        assert(tier == 0xa5 && node == 0xa5);
        assert(qset_can_parse_id(0x420, NULL, NULL, NULL) == QSET_CAN_NULL_POINTER);
    }
}

int main(void)
{
    test_valid_domains();
    test_rejected_domains();
    test_id_categories_and_precedence();
    puts("C protocol conformance: passed");
    return 0;
}
