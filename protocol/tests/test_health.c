#include "qset_health.h"

#include <assert.h>
#include <stddef.h>
#include <stdio.h>

#define PERIOD QSET_HEALTH_HEARTBEAT_PERIOD_MS
#define OBC ((uint8_t)QSET_CAN_NODE_OBC)

/* Takes a heartbeat, discarding the state; for schedule-only tests. */
static qset_health_result_t take(qset_health_t *health, uint64_t now_ms)
{
    qset_can_node_state_t state;
    return qset_health_take_heartbeat(health, now_ms, &state);
}

static void test_init_and_argument_checks(void)
{
    qset_health_t health = {0};

    assert(QSET_HEALTH_HEARTBEAT_PERIOD_MS == 1000u);
    assert(qset_health_init(0, OBC, 0u) == QSET_HEALTH_NULL_POINTER);
    assert(take(0, 0u) == QSET_HEALTH_NULL_POINTER);
    assert(take(&health, 0u) == QSET_HEALTH_INVALID_STATE);

    assert(qset_health_init(&health, OBC, 0u) == QSET_HEALTH_OK);
    assert(qset_health_init(&health, OBC, 0u) == QSET_HEALTH_INVALID_STATE);
    assert(qset_health_take_heartbeat(&health, 0u, 0) == QSET_HEALTH_NULL_POINTER);
}

static void test_initial_state_is_starting(void)
{
    qset_health_t health = {0};
    qset_can_node_state_t state = QSET_CAN_NODE_STATE_SAFE;

    /* Before init there is no state, and the output is left unchanged. */
    assert(qset_health_get_state(&health, &state) == QSET_HEALTH_INVALID_STATE);
    assert(state == QSET_CAN_NODE_STATE_SAFE);
    assert(qset_health_get_state(0, &state) == QSET_HEALTH_NULL_POINTER);

    assert(qset_health_init(&health, OBC, 0u) == QSET_HEALTH_OK);
    assert(qset_health_get_state(&health, 0) == QSET_HEALTH_NULL_POINTER);
    assert(qset_health_get_state(&health, &state) == QSET_HEALTH_OK);
    assert(state == QSET_CAN_NODE_STATE_STARTING);

    /* The first heartbeat carries Starting. */
    state = QSET_CAN_NODE_STATE_SAFE;
    assert(qset_health_take_heartbeat(&health, 0u, &state) == QSET_HEALTH_OK);
    assert(state == QSET_CAN_NODE_STATE_STARTING);

    /* No heartbeat due: the output is left unchanged. */
    state = QSET_CAN_NODE_STATE_SAFE;
    assert(qset_health_take_heartbeat(&health, 500u, &state) == QSET_HEALTH_NO_DATA);
    assert(state == QSET_CAN_NODE_STATE_SAFE);

    /* With nothing else to change it, the node stays in Starting. */
    assert(qset_health_take_heartbeat(&health, PERIOD, &state) == QSET_HEALTH_OK);
    assert(state == QSET_CAN_NODE_STATE_STARTING);
}

static void test_first_heartbeat_is_immediate(void)
{
    qset_health_t health = {0};

    /* Time zero is valid, and so is a nonzero start. */
    assert(qset_health_init(&health, OBC, 0u) == QSET_HEALTH_OK);
    assert(take(&health, 0u) == QSET_HEALTH_OK);
    assert(take(&health, 0u) == QSET_HEALTH_NO_DATA);

    health = (qset_health_t){0};
    assert(qset_health_init(&health, OBC, 12345u) == QSET_HEALTH_OK);
    assert(take(&health, 12345u) == QSET_HEALTH_OK);
    assert(take(&health, 12345u + PERIOD - 1u) == QSET_HEALTH_NO_DATA);
    assert(take(&health, 12345u + PERIOD) == QSET_HEALTH_OK);
}

static void test_once_per_second_boundaries(void)
{
    qset_health_t health = {0};

    assert(qset_health_init(&health, OBC, 0u) == QSET_HEALTH_OK);
    assert(take(&health, 0u) == QSET_HEALTH_OK);
    assert(take(&health, 999u) == QSET_HEALTH_NO_DATA);
    assert(take(&health, 1000u) == QSET_HEALTH_OK);
    assert(take(&health, 1000u) == QSET_HEALTH_NO_DATA);
    assert(take(&health, 1999u) == QSET_HEALTH_NO_DATA);
    assert(take(&health, 2000u) == QSET_HEALTH_OK);
}

static void test_fast_polling_sends_one_per_second(void)
{
    qset_health_t health = {0};
    uint64_t now;
    uint32_t sent = 0u;

    assert(qset_health_init(&health, OBC, 0u) == QSET_HEALTH_OK);
    /* Poll every 10 ms for 60 s: [0, 60000) holds exactly 60 slots. */
    for (now = 0u; now < 60u * PERIOD; now += 10u) {
        qset_health_result_t result = take(&health, now);
        assert(result == QSET_HEALTH_OK || result == QSET_HEALTH_NO_DATA);
        if (result == QSET_HEALTH_OK) {
            assert(now % PERIOD == 0u);
            sent++;
        }
    }
    assert(sent == 60u);
}

static void test_late_poll_keeps_phase_without_burst(void)
{
    qset_health_t health = {0};

    assert(qset_health_init(&health, OBC, 0u) == QSET_HEALTH_OK);
    assert(take(&health, 0u) == QSET_HEALTH_OK);

    /* Slots 1000..3000 were missed: one heartbeat now, no catch-up burst. */
    assert(take(&health, 3500u) == QSET_HEALTH_OK);
    assert(take(&health, 3500u) == QSET_HEALTH_NO_DATA);
    assert(take(&health, 3999u) == QSET_HEALTH_NO_DATA);
    /* The original phase is kept. */
    assert(take(&health, 4000u) == QSET_HEALTH_OK);
}

static void test_init_rejects_unregistered_local_node(void)
{
    qset_health_t health = {0};

    assert(qset_health_init(&health, 0u, 0u) == QSET_HEALTH_INVALID_ARGUMENT);
    assert(qset_health_init(&health, 7u, 0u) == QSET_HEALTH_INVALID_ARGUMENT);
    /* A rejected init leaves the handle uninitialized and usable. */
    assert(take(&health, 0u) == QSET_HEALTH_INVALID_STATE);
    assert(qset_health_init(&health, OBC, 0u) == QSET_HEALTH_OK);
}

static void test_obc_monitors_every_subsystem(void)
{
    static const uint8_t subsystems[] = {
        QSET_CAN_NODE_ADCS, QSET_CAN_NODE_COMMS, QSET_CAN_NODE_PAYLOAD,
        QSET_CAN_NODE_BATT, QSET_CAN_NODE_MPPT,
    };
    qset_health_t health = {0};
    qset_health_peer_t peer;
    bool monitored = false;
    size_t i;

    assert(qset_health_is_monitored(&health, QSET_CAN_NODE_ADCS, &monitored) ==
           QSET_HEALTH_INVALID_STATE);
    assert(qset_health_init(&health, OBC, 0u) == QSET_HEALTH_OK);

    for (i = 0u; i < sizeof subsystems / sizeof subsystems[0]; i++) {
        monitored = false;
        assert(qset_health_is_monitored(&health, subsystems[i], &monitored) == QSET_HEALTH_OK);
        assert(monitored);
        /* Not heard from yet. */
        assert(qset_health_get_peer(&health, subsystems[i], &peer) == QSET_HEALTH_OK);
        assert(peer.monitored && !peer.heard);
    }

    /* The OBC does not monitor itself. */
    monitored = true;
    assert(qset_health_is_monitored(&health, OBC, &monitored) == QSET_HEALTH_OK);
    assert(!monitored);
    assert(qset_health_get_peer(&health, OBC, &peer) == QSET_HEALTH_INVALID_ARGUMENT);

    /* Unregistered nodes are rejected. */
    assert(qset_health_is_monitored(&health, 0u, &monitored) == QSET_HEALTH_INVALID_ARGUMENT);
    assert(qset_health_is_monitored(&health, 7u, &monitored) == QSET_HEALTH_INVALID_ARGUMENT);
    assert(qset_health_is_monitored(&health, QSET_CAN_NODE_ADCS, 0) == QSET_HEALTH_NULL_POINTER);
}

static void test_obc_records_subsystem_heartbeats(void)
{
    qset_health_t health = {0};
    qset_health_peer_t peer;
    uint8_t node;

    assert(qset_health_init(&health, OBC, 0u) == QSET_HEALTH_OK);

    /* Each subsystem's heartbeat is recorded separately. */
    for (node = QSET_CAN_NODE_ADCS; node <= QSET_CAN_NODE_MPPT; node++) {
        assert(qset_health_heartbeat_received(&health, node, QSET_CAN_NODE_STATE_NOMINAL,
                                              100u * node) == QSET_HEALTH_OK);
    }
    for (node = QSET_CAN_NODE_ADCS; node <= QSET_CAN_NODE_MPPT; node++) {
        assert(qset_health_get_peer(&health, node, &peer) == QSET_HEALTH_OK);
        assert(peer.heard);
        assert(peer.last_state == QSET_CAN_NODE_STATE_NOMINAL);
        assert(peer.last_heard_ms == 100u * node);
    }

    /* A later heartbeat replaces the earlier one. */
    assert(qset_health_heartbeat_received(&health, QSET_CAN_NODE_BATT,
                                          QSET_CAN_NODE_STATE_DEGRADED, 1500u) == QSET_HEALTH_OK);
    assert(qset_health_get_peer(&health, QSET_CAN_NODE_BATT, &peer) == QSET_HEALTH_OK);
    assert(peer.last_state == QSET_CAN_NODE_STATE_DEGRADED);
    assert(peer.last_heard_ms == 1500u);
    /* Other subsystems are unaffected. */
    assert(qset_health_get_peer(&health, QSET_CAN_NODE_MPPT, &peer) == QSET_HEALTH_OK);
    assert(peer.last_state == QSET_CAN_NODE_STATE_NOMINAL);
    assert(peer.last_heard_ms == 600u);

    /* The OBC's own heartbeat looped back is ignored. */
    assert(qset_health_heartbeat_received(&health, OBC, QSET_CAN_NODE_STATE_NOMINAL, 1600u) ==
           QSET_HEALTH_OK);
}

static void test_heartbeat_received_rejects_bad_input(void)
{
    qset_health_t health = {0};
    qset_health_peer_t peer;

    assert(qset_health_heartbeat_received(0, QSET_CAN_NODE_ADCS, QSET_CAN_NODE_STATE_NOMINAL,
                                          0u) == QSET_HEALTH_NULL_POINTER);
    assert(qset_health_heartbeat_received(&health, QSET_CAN_NODE_ADCS,
                                          QSET_CAN_NODE_STATE_NOMINAL, 0u) ==
           QSET_HEALTH_INVALID_STATE);
    assert(qset_health_init(&health, OBC, 1000u) == QSET_HEALTH_OK);

    assert(qset_health_heartbeat_received(&health, 0u, QSET_CAN_NODE_STATE_NOMINAL, 1000u) ==
           QSET_HEALTH_INVALID_ARGUMENT);
    assert(qset_health_heartbeat_received(&health, 7u, QSET_CAN_NODE_STATE_NOMINAL, 1000u) ==
           QSET_HEALTH_INVALID_ARGUMENT);
    assert(qset_health_heartbeat_received(&health, QSET_CAN_NODE_ADCS,
                                          (qset_can_node_state_t)5, 1000u) ==
           QSET_HEALTH_INVALID_ARGUMENT);
    assert(qset_health_heartbeat_received(&health, QSET_CAN_NODE_ADCS,
                                          QSET_CAN_NODE_STATE_NOMINAL, 999u) ==
           QSET_HEALTH_INVALID_ARGUMENT);

    /* None of the rejected heartbeats were recorded. */
    assert(qset_health_get_peer(&health, QSET_CAN_NODE_ADCS, &peer) == QSET_HEALTH_OK);
    assert(!peer.heard);
    assert(qset_health_get_peer(&health, QSET_CAN_NODE_ADCS, 0) == QSET_HEALTH_NULL_POINTER);
}

static void test_every_subsystem_monitors_the_obc(void)
{
    uint8_t local;

    for (local = QSET_CAN_NODE_ADCS; local <= QSET_CAN_NODE_MPPT; local++) {
        qset_health_t health = {0};
        qset_health_peer_t peer;
        bool monitored;
        uint8_t node;

        assert(qset_health_init(&health, local, 0u) == QSET_HEALTH_OK);

        /* The OBC is monitored and not heard from yet. */
        monitored = false;
        assert(qset_health_is_monitored(&health, OBC, &monitored) == QSET_HEALTH_OK);
        assert(monitored);
        assert(qset_health_get_peer(&health, OBC, &peer) == QSET_HEALTH_OK);
        assert(peer.monitored && !peer.heard);

        /* No subsystem, including this one, is monitored. */
        for (node = QSET_CAN_NODE_ADCS; node <= QSET_CAN_NODE_MPPT; node++) {
            monitored = true;
            assert(qset_health_is_monitored(&health, node, &monitored) == QSET_HEALTH_OK);
            assert(!monitored);
            assert(qset_health_get_peer(&health, node, &peer) == QSET_HEALTH_INVALID_ARGUMENT);
        }
    }
}

static void test_subsystem_records_only_obc_heartbeats(void)
{
    qset_health_t health = {0};
    qset_health_peer_t peer;

    assert(qset_health_init(&health, QSET_CAN_NODE_ADCS, 0u) == QSET_HEALTH_OK);

    assert(qset_health_heartbeat_received(&health, OBC, QSET_CAN_NODE_STATE_NOMINAL, 250u) ==
           QSET_HEALTH_OK);
    assert(qset_health_get_peer(&health, OBC, &peer) == QSET_HEALTH_OK);
    assert(peer.heard);
    assert(peer.last_state == QSET_CAN_NODE_STATE_NOMINAL);
    assert(peer.last_heard_ms == 250u);

    /* Heartbeats from other subsystems and from itself are ignored. */
    assert(qset_health_heartbeat_received(&health, QSET_CAN_NODE_COMMS,
                                          QSET_CAN_NODE_STATE_SAFE, 300u) == QSET_HEALTH_OK);
    assert(qset_health_heartbeat_received(&health, QSET_CAN_NODE_ADCS,
                                          QSET_CAN_NODE_STATE_SAFE, 300u) == QSET_HEALTH_OK);
    assert(qset_health_get_peer(&health, QSET_CAN_NODE_COMMS, &peer) ==
           QSET_HEALTH_INVALID_ARGUMENT);

    /* The OBC record is unaffected by them. */
    assert(qset_health_get_peer(&health, OBC, &peer) == QSET_HEALTH_OK);
    assert(peer.last_state == QSET_CAN_NODE_STATE_NOMINAL);
    assert(peer.last_heard_ms == 250u);
}

static void test_time_must_not_go_backwards(void)
{
    qset_health_t health = {0};

    assert(qset_health_init(&health, OBC, 5000u) == QSET_HEALTH_OK);
    assert(take(&health, 4999u) == QSET_HEALTH_INVALID_ARGUMENT);
    assert(take(&health, 5000u) == QSET_HEALTH_OK);
    assert(take(&health, 5500u) == QSET_HEALTH_NO_DATA);
    assert(take(&health, 5400u) == QSET_HEALTH_INVALID_ARGUMENT);
    /* A rejected time leaves the schedule unchanged. */
    assert(take(&health, 6000u) == QSET_HEALTH_OK);
}

int main(void)
{
    test_init_and_argument_checks();
    test_initial_state_is_starting();
    test_first_heartbeat_is_immediate();
    test_once_per_second_boundaries();
    test_fast_polling_sends_one_per_second();
    test_late_poll_keeps_phase_without_burst();
    test_time_must_not_go_backwards();
    test_init_rejects_unregistered_local_node();
    test_obc_monitors_every_subsystem();
    test_obc_records_subsystem_heartbeats();
    test_heartbeat_received_rejects_bad_input();
    test_every_subsystem_monitors_the_obc();
    test_subsystem_records_only_obc_heartbeats();
    puts("Portable C health manager: passed");
    return 0;
}
