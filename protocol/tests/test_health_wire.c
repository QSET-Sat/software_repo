/* Exercise implemented health policy through the real node-status and
 * heartbeat codecs. No transport, reporter, or FreeRTOS task is simulated.
 * Both this file and qset_health.c use QSET_HEALTH_MAX_FAULTS=300u. */
#include "qset_can.h"
#include "qset_health.h"

#include <assert.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

_Static_assert(QSET_HEALTH_MAX_FAULTS == 300u, "build with a 300-slot registry");

static const uint8_t nodes[] = {
    QSET_CAN_NODE_OBC, QSET_CAN_NODE_ADCS, QSET_CAN_NODE_COMMS,
    QSET_CAN_NODE_PAYLOAD, QSET_CAN_NODE_BATT, QSET_CAN_NODE_MPPT
};

static void check_snapshot(uint8_t node, const qset_health_status_t *snapshot,
                           uint8_t expected_state, uint32_t expected_uptime,
                           uint8_t expected_faults)
{
    static const uint8_t sequences[] = {0, 1, 254, 255};
    size_t i;
    assert(snapshot->state == expected_state);
    assert(snapshot->uptime_s == expected_uptime);
    assert(snapshot->active_fault_count == expected_faults);
    assert(snapshot->active_fault_count != 0xff);
    for (i = 0; i < sizeof(sequences); i++) {
        const qset_can_node_status_t message = {
            node, sequences[i], (uint8_t)snapshot->state,
            snapshot->uptime_s, snapshot->active_fault_count
        };
        qset_can_node_status_t decoded;
        qset_can_frame_t frame;
        const uint8_t expected[8] = {
            sequences[i], expected_state, (uint8_t)expected_uptime,
            (uint8_t)(expected_uptime >> 8), (uint8_t)(expected_uptime >> 16),
            (uint8_t)(expected_uptime >> 24), expected_faults, 0
        };
        memset(&frame, 0xa5, sizeof(frame));
        assert(qset_can_encode_node_status(&message, &frame) == QSET_CAN_OK);
        assert(frame.id == 0x400u + node * 16u && frame.dlc == 7);
        assert(memcmp(frame.data, expected, sizeof(expected)) == 0);
        frame.data[7] = 0xff;
        assert(qset_can_decode_node_status(&frame, &decoded) == QSET_CAN_OK);
        assert(decoded.source_node == node && decoded.sequence == sequences[i]);
        assert(decoded.state == expected_state && decoded.uptime_s == expected_uptime);
        assert(decoded.active_faults == expected_faults);
    }
}

static void check_status(const qset_health_t *health, uint8_t node, uint64_t now_ms,
                         uint8_t state, uint32_t uptime_s, uint8_t faults)
{
    qset_health_status_t snapshot;
    assert(qset_health_get_status(health, now_ms, &snapshot) == QSET_HEALTH_OK);
    check_snapshot(node, &snapshot, state, uptime_s, faults);
}

/* Keep monitored peers present when advancing to a fault-clear boundary,
 * so missing peers cannot hide an off-by-one in the local fault count. */
static void tick_present(qset_health_t *health, uint8_t local_node, uint64_t now_ms)
{
    size_t i;
    for (i = 0; i < sizeof(nodes); i++) {
        if (nodes[i] != local_node && (local_node == QSET_CAN_NODE_OBC || nodes[i] == QSET_CAN_NODE_OBC)) {
            assert(qset_health_heartbeat_received(health, nodes[i], QSET_CAN_NODE_STATE_NOMINAL,
                                                  now_ms) == QSET_HEALTH_OK);
        }
    }
    assert(qset_health_tick(health, now_ms) == QSET_HEALTH_OK);
}

static void check_published_state(qset_health_t *health, uint8_t node, uint64_t now_ms,
                                  uint8_t expected_state, uint8_t faults)
{
    qset_can_node_state_t state;
    qset_can_heartbeat_t decoded;
    qset_can_frame_t frame;
    const uint8_t expected[8] = {1, expected_state, 0, 0, 0, 0, 0, 0};
    assert(qset_health_take_heartbeat(health, now_ms, &state) == QSET_HEALTH_OK);
    assert((uint8_t)state == expected_state);
    {
        const qset_can_heartbeat_t heartbeat = {node, (uint8_t)state};
        memset(&frame, 0xa5, sizeof(frame));
        assert(qset_can_encode_heartbeat(&heartbeat, &frame) == QSET_CAN_OK);
    }
    assert(frame.id == node && frame.dlc == 2);
    assert(memcmp(frame.data, expected, sizeof(expected)) == 0);
    memset(frame.data + 2, 0xff, 6);
    assert(qset_can_decode_heartbeat(&frame, &decoded) == QSET_CAN_OK);
    assert(decoded.source_node == node && decoded.state == expected_state);
    check_status(health, node, now_ms, expected_state, (uint32_t)(now_ms / 1000u), faults);
}

static void test_real_state_transitions_cross_the_wire(void)
{
    size_t n;
    for (n = 0; n < sizeof(nodes); n++) {
        qset_health_t health = {0};
        qset_health_status_t unsolicited;
        const uint8_t node = nodes[n];
        assert(qset_health_init(&health, node, 0u) == QSET_HEALTH_OK);
        check_published_state(&health, node, 0u, QSET_CAN_NODE_STATE_STARTING, 0);
        assert(qset_health_take_unsolicited_status(&health, 0u, &unsolicited) == QSET_HEALTH_NO_DATA);

        assert(qset_health_initialization_complete(&health) == QSET_HEALTH_OK);
        tick_present(&health, node, 1000u);
        check_published_state(&health, node, 1000u, QSET_CAN_NODE_STATE_NOMINAL, 0);
        assert(qset_health_take_unsolicited_status(&health, 1000u, &unsolicited) == QSET_HEALTH_OK);
        check_snapshot(node, &unsolicited, QSET_CAN_NODE_STATE_NOMINAL, 1, 0);

        assert(qset_health_raise_fault(&health, 1u, QSET_HEALTH_FAULT_RECOVERABLE, 2000u) == QSET_HEALTH_OK);
        tick_present(&health, node, 2000u);
        check_published_state(&health, node, 2000u, QSET_CAN_NODE_STATE_DEGRADED, 1);
        assert(qset_health_raise_fault(&health, 2u, QSET_HEALTH_FAULT_CRITICAL, 3000u) == QSET_HEALTH_OK);
        tick_present(&health, node, 3000u);
        check_published_state(&health, node, 3000u, QSET_CAN_NODE_STATE_SAFE, 2);
        assert(qset_health_request_stopping(&health) == QSET_HEALTH_OK);
        tick_present(&health, node, 4000u);
        check_published_state(&health, node, 4000u, QSET_CAN_NODE_STATE_STOPPING, 2);

        /* Multiple changes before a status is taken produce the latest state
         * and count, and its caller supplies sequence zero. */
        assert(qset_health_take_unsolicited_status(&health, 4000u, &unsolicited) == QSET_HEALTH_OK);
        check_snapshot(node, &unsolicited, QSET_CAN_NODE_STATE_STOPPING, 4, 2);
        assert(qset_health_take_unsolicited_status(&health, 4000u, &unsolicited) == QSET_HEALTH_NO_DATA);
    }
}

static void test_snapshot_uptime_boundaries(void)
{
    const uint64_t wrap_ms = ((uint64_t)UINT32_MAX + 1u) * 1000u;
    const struct { uint64_t now_ms; uint32_t seconds; } cases[] = {
        {0, 0}, {999, 0}, {1000, 1}, {1999, 1}, {2000, 2},
        {255999, 255}, {256000, 256},
        {wrap_ms - 1001u, UINT32_MAX - 1u}, {wrap_ms - 1000u, UINT32_MAX},
        {wrap_ms - 1u, UINT32_MAX}, {wrap_ms, 0}, {wrap_ms + 999u, 0},
        {wrap_ms + 1000u, 1}, {UINT64_MAX, (uint32_t)(UINT64_MAX / 1000u)}
    };
    size_t n, i;
    for (n = 0; n < sizeof(nodes); n++) {
        qset_health_t health = {0};
        assert(qset_health_init(&health, nodes[n], 0u) == QSET_HEALTH_OK);
        /* get_status is read-only: these calls do not tick peer monitoring. */
        for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
            uint32_t uptime;
            assert(qset_health_get_uptime(&health, cases[i].now_ms, &uptime) == QSET_HEALTH_OK);
            assert(uptime == cases[i].seconds);
            check_status(&health, nodes[n], cases[i].now_ms, QSET_CAN_NODE_STATE_STARTING,
                         cases[i].seconds, 0);
        }
        health = (qset_health_t){0};
        assert(qset_health_init(&health, nodes[n], 4500u) == QSET_HEALTH_OK);
        check_status(&health, nodes[n], 4500u, QSET_CAN_NODE_STATE_STARTING, 4, 0);
    }
}

static void test_saturated_fault_snapshot_boundaries(void)
{
    const uint64_t stable = QSET_HEALTH_FAULT_CLEAR_STABILITY_MS;
    size_t n;
    for (n = 0; n < sizeof(nodes); n++) {
        qset_health_t health = {0};
        unsigned i;
        const uint8_t node = nodes[n];
        assert(qset_health_init(&health, node, 0u) == QSET_HEALTH_OK);
        assert(qset_health_initialization_complete(&health) == QSET_HEALTH_OK);
        tick_present(&health, node, 0u);
        check_status(&health, node, 0u, QSET_CAN_NODE_STATE_NOMINAL, 0, 0);
        for (i = 0; i < 300u; i++) {
            assert(qset_health_raise_fault(&health, (uint16_t)i, QSET_HEALTH_FAULT_RECOVERABLE, 0u) == QSET_HEALTH_OK);
            tick_present(&health, node, 0u);
            check_status(&health, node, 0u, QSET_CAN_NODE_STATE_DEGRADED, 0,
                         i < 254u ? (uint8_t)(i + 1u) : 254u);
        }
        /* Repeated occurrences at saturation still represent one fault. */
        assert(qset_health_raise_fault(&health, 0u, QSET_HEALTH_FAULT_RECOVERABLE, 0u) == QSET_HEALTH_OK);
        tick_present(&health, node, 0u);
        check_status(&health, node, 0u, QSET_CAN_NODE_STATE_DEGRADED, 0, 254);
        for (i = 0; i < 46u; i++) {
            assert(qset_health_clear_fault(&health, (uint16_t)i, 0u) == QSET_HEALTH_OK);
        }
        tick_present(&health, node, stable - 1u);
        check_status(&health, node, stable - 1u, QSET_CAN_NODE_STATE_DEGRADED,
                     (uint32_t)((stable - 1u) / 1000u), 254);
        tick_present(&health, node, stable);
        check_status(&health, node, stable, QSET_CAN_NODE_STATE_DEGRADED, (uint32_t)(stable / 1000u), 254);
        assert(qset_health_clear_fault(&health, 46u, stable) == QSET_HEALTH_OK);
        tick_present(&health, node, 2u * stable - 1u);
        check_status(&health, node, 2u * stable - 1u, QSET_CAN_NODE_STATE_DEGRADED,
                     (uint32_t)((2u * stable - 1u) / 1000u), 254);
        tick_present(&health, node, 2u * stable);
        check_status(&health, node, 2u * stable, QSET_CAN_NODE_STATE_DEGRADED,
                     (uint32_t)(2u * stable / 1000u), 253);
    }
}

int main(void)
{
    test_real_state_transitions_cross_the_wire();
    test_snapshot_uptime_boundaries();
    test_saturated_fault_snapshot_boundaries();
    puts("Health manager / protocol wire integration: passed");
    return 0;
}
