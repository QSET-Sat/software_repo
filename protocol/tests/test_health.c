#include "qset_health.h"

#include <assert.h>
#include <stddef.h>
#include <stdio.h>

#define PERIOD QSET_HEALTH_HEARTBEAT_PERIOD_MS
#define STABLE ((uint64_t)QSET_HEALTH_FAULT_CLEAR_STABILITY_MS)
#define OBC ((uint8_t)QSET_CAN_NODE_OBC)

/* Takes a heartbeat, discarding the state; for schedule-only tests. */
static qset_health_result_t take(qset_health_t *health, uint64_t now_ms)
{
    qset_can_node_state_t state;
    return qset_health_take_heartbeat(health, now_ms, &state);
}

static void beat(qset_health_t *health, uint8_t node, uint64_t now_ms)
{
    assert(qset_health_heartbeat_received(health, node, QSET_CAN_NODE_STATE_NOMINAL, now_ms) ==
           QSET_HEALTH_OK);
}

static void tick(qset_health_t *health, uint64_t now_ms)
{
    assert(qset_health_tick(health, now_ms) == QSET_HEALTH_OK);
}

static bool is_missing(const qset_health_t *health, uint8_t node)
{
    qset_health_peer_t peer;
    assert(qset_health_get_peer(health, node, &peer) == QSET_HEALTH_OK);
    return peer.missing;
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

/* Missing-node tests below run after the grace period: GRACE marks its end
 * for a handle initialized at time 0. */
#define GRACE ((uint64_t)QSET_HEALTH_STARTUP_GRACE_MS)

static void test_three_missed_heartbeats_declare_missing(void)
{
    qset_health_t health = {0};

    assert(QSET_HEALTH_MISSED_HEARTBEATS == 3u);
    assert(qset_health_init(&health, OBC, 0u) == QSET_HEALTH_OK);
    beat(&health, QSET_CAN_NODE_ADCS, GRACE);
    beat(&health, QSET_CAN_NODE_ADCS, GRACE + 1000u);
    beat(&health, QSET_CAN_NODE_ADCS, GRACE + 2000u);

    /* Heartbeats at +3000, +4000 and +5000 are missed. One or two missed is
     * not missing; the node is missing as soon as the third is overdue. */
    tick(&health, GRACE + 3001u);
    assert(!is_missing(&health, QSET_CAN_NODE_ADCS));
    tick(&health, GRACE + 4001u);
    assert(!is_missing(&health, QSET_CAN_NODE_ADCS));
    tick(&health, GRACE + 5000u);
    assert(!is_missing(&health, QSET_CAN_NODE_ADCS));
    tick(&health, GRACE + 5001u);
    assert(is_missing(&health, QSET_CAN_NODE_ADCS));

    /* It stays missing while silent. */
    tick(&health, GRACE + 20000u);
    assert(is_missing(&health, QSET_CAN_NODE_ADCS));
}

static void test_regular_heartbeats_never_missing(void)
{
    qset_health_t health = {0};
    uint64_t now;
    uint8_t node;

    assert(qset_health_init(&health, OBC, 0u) == QSET_HEALTH_OK);
    /* Every subsystem beats once per second for 60 s; tick every 100 ms. */
    for (now = 0u; now < 60u * PERIOD; now += 100u) {
        if (now % PERIOD == 0u) {
            for (node = QSET_CAN_NODE_ADCS; node <= QSET_CAN_NODE_MPPT; node++) {
                beat(&health, node, now);
            }
        }
        tick(&health, now);
        for (node = QSET_CAN_NODE_ADCS; node <= QSET_CAN_NODE_MPPT; node++) {
            assert(!is_missing(&health, node));
        }
    }
}

static void test_each_node_is_judged_separately(void)
{
    qset_health_t health = {0};
    uint64_t now;

    assert(qset_health_init(&health, OBC, 0u) == QSET_HEALTH_OK);
    /* Only BATT keeps beating. */
    for (now = 0u; now <= GRACE + 6000u; now += PERIOD) {
        beat(&health, QSET_CAN_NODE_BATT, now);
        tick(&health, now);
    }
    assert(!is_missing(&health, QSET_CAN_NODE_BATT));
    assert(is_missing(&health, QSET_CAN_NODE_ADCS));
    assert(is_missing(&health, QSET_CAN_NODE_COMMS));
    assert(is_missing(&health, QSET_CAN_NODE_PAYLOAD));
    assert(is_missing(&health, QSET_CAN_NODE_MPPT));
}

static void test_late_tick_still_declares_missing(void)
{
    qset_health_t health = {0};

    assert(qset_health_init(&health, OBC, 0u) == QSET_HEALTH_OK);
    beat(&health, QSET_CAN_NODE_PAYLOAD, GRACE);
    /* No tick until long after the deadline. */
    tick(&health, GRACE + 9000u);
    assert(is_missing(&health, QSET_CAN_NODE_PAYLOAD));
}

static void test_subsystem_declares_obc_missing(void)
{
    qset_health_t health = {0};

    assert(qset_health_init(&health, QSET_CAN_NODE_MPPT, 0u) == QSET_HEALTH_OK);
    beat(&health, OBC, GRACE + 500u);
    tick(&health, GRACE + 3500u);
    assert(!is_missing(&health, OBC));
    tick(&health, GRACE + 3501u);
    assert(is_missing(&health, OBC));
}

static void test_grace_period_holds_off_missing(void)
{
    qset_health_t health = {0};
    uint8_t node;

    assert(QSET_HEALTH_STARTUP_GRACE_MS == 10000u);
    assert(qset_health_init(&health, OBC, 0u) == QSET_HEALTH_OK);

    /* Nothing is heard, but no node is missing during the grace period, even
     * well past the normal three-heartbeat timeout. */
    tick(&health, 3001u);
    tick(&health, GRACE - 1u);
    for (node = QSET_CAN_NODE_ADCS; node <= QSET_CAN_NODE_MPPT; node++) {
        assert(!is_missing(&health, node));
    }

    /* A node silent through the whole grace period is missing when it ends. */
    tick(&health, GRACE);
    for (node = QSET_CAN_NODE_ADCS; node <= QSET_CAN_NODE_MPPT; node++) {
        assert(is_missing(&health, node));
    }
}

static void test_grace_period_on_a_subsystem(void)
{
    qset_health_t health = {0};

    assert(qset_health_init(&health, QSET_CAN_NODE_ADCS, 0u) == QSET_HEALTH_OK);
    tick(&health, GRACE - 1u);
    assert(!is_missing(&health, OBC));
    tick(&health, GRACE);
    assert(is_missing(&health, OBC));
}

static void test_node_lost_during_grace_is_missing_when_it_ends(void)
{
    qset_health_t health = {0};

    assert(qset_health_init(&health, OBC, 0u) == QSET_HEALTH_OK);
    /* ADCS beats early, then stops; normally it would be missing at 3001. */
    beat(&health, QSET_CAN_NODE_ADCS, 0u);
    tick(&health, 3001u);
    assert(!is_missing(&health, QSET_CAN_NODE_ADCS));
    tick(&health, GRACE - 1u);
    assert(!is_missing(&health, QSET_CAN_NODE_ADCS));
    tick(&health, GRACE);
    assert(is_missing(&health, QSET_CAN_NODE_ADCS));
}

static void test_node_heard_late_in_grace_gets_full_timeout(void)
{
    qset_health_t health = {0};

    assert(qset_health_init(&health, OBC, 0u) == QSET_HEALTH_OK);
    beat(&health, QSET_CAN_NODE_COMMS, GRACE - 2000u);
    /* At the end of grace it is only 2000 ms since COMMS was heard. */
    tick(&health, GRACE);
    assert(!is_missing(&health, QSET_CAN_NODE_COMMS));
    tick(&health, GRACE + 1000u);
    assert(!is_missing(&health, QSET_CAN_NODE_COMMS));
    tick(&health, GRACE + 1001u);
    assert(is_missing(&health, QSET_CAN_NODE_COMMS));
}

static void test_grace_period_counts_from_init(void)
{
    qset_health_t health = {0};

    assert(qset_health_init(&health, OBC, 5000u) == QSET_HEALTH_OK);
    tick(&health, 5000u + GRACE - 1u);
    assert(!is_missing(&health, QSET_CAN_NODE_BATT));
    tick(&health, 5000u + GRACE);
    assert(is_missing(&health, QSET_CAN_NODE_BATT));
}

static void test_missing_node_recovers_after_good_heartbeats(void)
{
    qset_health_t health = {0};
    qset_health_peer_t peer;

    assert(QSET_HEALTH_RECOVERY_HEARTBEATS == 3u);
    assert(qset_health_init(&health, OBC, 0u) == QSET_HEALTH_OK);
    tick(&health, GRACE);
    assert(is_missing(&health, QSET_CAN_NODE_ADCS));

    /* One or two good heartbeats are not enough. */
    beat(&health, QSET_CAN_NODE_ADCS, GRACE + 1000u);
    tick(&health, GRACE + 1000u);
    assert(is_missing(&health, QSET_CAN_NODE_ADCS));
    assert(qset_health_get_peer(&health, QSET_CAN_NODE_ADCS, &peer) == QSET_HEALTH_OK);
    assert(peer.recovery_heartbeats == 1u);
    beat(&health, QSET_CAN_NODE_ADCS, GRACE + 2000u);
    tick(&health, GRACE + 2000u);
    assert(is_missing(&health, QSET_CAN_NODE_ADCS));

    /* The third recovers it at the next tick. */
    beat(&health, QSET_CAN_NODE_ADCS, GRACE + 3000u);
    assert(is_missing(&health, QSET_CAN_NODE_ADCS));
    tick(&health, GRACE + 3000u);
    assert(!is_missing(&health, QSET_CAN_NODE_ADCS));
    assert(qset_health_get_peer(&health, QSET_CAN_NODE_ADCS, &peer) == QSET_HEALTH_OK);
    assert(peer.recovery_heartbeats == 0u);

    /* Once present, it is judged by the normal timeout again. */
    tick(&health, GRACE + 6000u);
    assert(!is_missing(&health, QSET_CAN_NODE_ADCS));
    tick(&health, GRACE + 6001u);
    assert(is_missing(&health, QSET_CAN_NODE_ADCS));
}

static void test_recovery_restarts_after_another_timeout(void)
{
    qset_health_t health = {0};
    qset_health_peer_t peer;

    assert(qset_health_init(&health, OBC, 0u) == QSET_HEALTH_OK);
    tick(&health, GRACE);
    beat(&health, QSET_CAN_NODE_COMMS, GRACE + 1000u);
    beat(&health, QSET_CAN_NODE_COMMS, GRACE + 2000u);
    tick(&health, GRACE + 2000u);
    assert(is_missing(&health, QSET_CAN_NODE_COMMS));

    /* Silent again past the timeout: the count restarts. */
    tick(&health, GRACE + 5001u);
    assert(qset_health_get_peer(&health, QSET_CAN_NODE_COMMS, &peer) == QSET_HEALTH_OK);
    assert(peer.missing && peer.recovery_heartbeats == 0u);

    beat(&health, QSET_CAN_NODE_COMMS, GRACE + 5500u);
    beat(&health, QSET_CAN_NODE_COMMS, GRACE + 6500u);
    tick(&health, GRACE + 6500u);
    assert(is_missing(&health, QSET_CAN_NODE_COMMS));
    beat(&health, QSET_CAN_NODE_COMMS, GRACE + 7500u);
    tick(&health, GRACE + 7500u);
    assert(!is_missing(&health, QSET_CAN_NODE_COMMS));
}

static void test_long_gap_without_tick_restarts_recovery(void)
{
    qset_health_t health = {0};
    qset_health_peer_t peer;

    assert(qset_health_init(&health, OBC, 0u) == QSET_HEALTH_OK);
    tick(&health, GRACE);
    beat(&health, QSET_CAN_NODE_BATT, GRACE + 1000u);
    beat(&health, QSET_CAN_NODE_BATT, GRACE + 2000u);
    /* A gap over the timeout between heartbeats restarts the count even if no
     * tick ran in between. */
    beat(&health, QSET_CAN_NODE_BATT, GRACE + 5001u);
    assert(qset_health_get_peer(&health, QSET_CAN_NODE_BATT, &peer) == QSET_HEALTH_OK);
    assert(peer.recovery_heartbeats == 1u);
    tick(&health, GRACE + 5001u);
    assert(is_missing(&health, QSET_CAN_NODE_BATT));
}

static bool fault_active(const qset_health_t *health, uint16_t id)
{
    bool active;
    assert(qset_health_is_fault_active(health, id, &active) == QSET_HEALTH_OK);
    return active;
}

static void test_fault_raise_and_clear(void)
{
    qset_health_t health = {0};

    assert(qset_health_init(&health, OBC, 0u) == QSET_HEALTH_OK);
    assert(!fault_active(&health, 7u));

    assert(qset_health_raise_fault(&health, 7u, QSET_HEALTH_FAULT_RECOVERABLE, 100u) == QSET_HEALTH_OK);
    assert(fault_active(&health, 7u));
    /* Other IDs are independent; 0 and 0xFFFF are ordinary IDs. */
    assert(!fault_active(&health, 8u));
    assert(qset_health_raise_fault(&health, 0u, QSET_HEALTH_FAULT_RECOVERABLE, 100u) == QSET_HEALTH_OK);
    assert(qset_health_raise_fault(&health, 0xffffu, QSET_HEALTH_FAULT_RECOVERABLE, 100u) == QSET_HEALTH_OK);
    assert(fault_active(&health, 0u));
    assert(fault_active(&health, 0xffffu));

    /* A cleared fault stays active until it has been clear long enough. */
    assert(qset_health_clear_fault(&health, 7u, 200u) == QSET_HEALTH_OK);
    assert(fault_active(&health, 7u));
    tick(&health, 200u + STABLE - 1u);
    assert(fault_active(&health, 7u));
    tick(&health, 200u + STABLE);
    assert(!fault_active(&health, 7u));
    assert(fault_active(&health, 0u));
    assert(fault_active(&health, 0xffffu));
}

static void test_fault_repeats_and_unknown_clears(void)
{
    qset_health_t health = {0};
    uint32_t i;

    assert(qset_health_init(&health, OBC, 0u) == QSET_HEALTH_OK);
    /* Raising the same fault many times uses one slot. */
    for (i = 0u; i < 3u * QSET_HEALTH_MAX_FAULTS; i++) {
        assert(qset_health_raise_fault(&health, 42u, QSET_HEALTH_FAULT_RECOVERABLE, 0u) == QSET_HEALTH_OK);
    }
    for (i = 0u; i < QSET_HEALTH_MAX_FAULTS - 1u; i++) {
        assert(qset_health_raise_fault(&health, (uint16_t)(1000u + i), QSET_HEALTH_FAULT_RECOVERABLE, 0u) == QSET_HEALTH_OK);
    }
    /* One clear removes it, however often it was raised. */
    assert(qset_health_clear_fault(&health, 42u, 0u) == QSET_HEALTH_OK);
    tick(&health, STABLE);
    assert(!fault_active(&health, 42u));

    /* Clearing a fault that is not active is harmless. */
    assert(qset_health_clear_fault(&health, 42u, STABLE) == QSET_HEALTH_OK);
    assert(qset_health_clear_fault(&health, 999u, STABLE) == QSET_HEALTH_OK);
    tick(&health, 2u * STABLE);
    assert(!fault_active(&health, 42u));
    assert(fault_active(&health, 1000u));
}

static void test_fault_registry_full(void)
{
    qset_health_t health = {0};
    uint32_t refused = 99u;
    uint32_t i;

    assert(qset_health_init(&health, OBC, 0u) == QSET_HEALTH_OK);
    for (i = 0u; i < QSET_HEALTH_MAX_FAULTS; i++) {
        assert(qset_health_raise_fault(&health, (uint16_t)i, QSET_HEALTH_FAULT_RECOVERABLE, 0u) == QSET_HEALTH_OK);
    }
    assert(qset_health_get_fault_registry_full(&health, &refused) == QSET_HEALTH_OK);
    assert(refused == 0u);

    /* A new fault is refused and counted; an active one still raises fine. */
    assert(qset_health_raise_fault(&health, 500u, QSET_HEALTH_FAULT_RECOVERABLE, 0u) == QSET_HEALTH_FULL);
    assert(qset_health_raise_fault(&health, 501u, QSET_HEALTH_FAULT_RECOVERABLE, 0u) == QSET_HEALTH_FULL);
    assert(!fault_active(&health, 500u));
    assert(qset_health_raise_fault(&health, 3u, QSET_HEALTH_FAULT_RECOVERABLE, 0u) == QSET_HEALTH_OK);
    assert(qset_health_get_fault_registry_full(&health, &refused) == QSET_HEALTH_OK);
    assert(refused == 2u);

    /* A clearing fault keeps its slot; once stable, the slot is reused. */
    assert(qset_health_clear_fault(&health, 3u, 0u) == QSET_HEALTH_OK);
    assert(qset_health_raise_fault(&health, 500u, QSET_HEALTH_FAULT_RECOVERABLE, 0u) == QSET_HEALTH_FULL);
    tick(&health, STABLE);
    assert(qset_health_raise_fault(&health, 500u, QSET_HEALTH_FAULT_RECOVERABLE, STABLE) == QSET_HEALTH_OK);
    assert(fault_active(&health, 500u));
    assert(qset_health_get_fault_registry_full(&health, &refused) == QSET_HEALTH_OK);
    assert(refused == 3u);

    /* The refusal counter saturates. */
    health.fault_registry_full = UINT32_MAX;
    assert(qset_health_raise_fault(&health, 502u, QSET_HEALTH_FAULT_RECOVERABLE, STABLE) == QSET_HEALTH_FULL);
    assert(qset_health_get_fault_registry_full(&health, &refused) == QSET_HEALTH_OK);
    assert(refused == UINT32_MAX);
}

static void test_fault_argument_checks(void)
{
    qset_health_t health = {0};
    bool active = true;
    uint32_t refused = 99u;

    assert(qset_health_raise_fault(0, 1u, QSET_HEALTH_FAULT_RECOVERABLE, 0u) == QSET_HEALTH_NULL_POINTER);
    assert(qset_health_clear_fault(0, 1u, 0u) == QSET_HEALTH_NULL_POINTER);
    assert(qset_health_is_fault_active(0, 1u, &active) == QSET_HEALTH_NULL_POINTER);
    assert(qset_health_get_fault_registry_full(0, &refused) == QSET_HEALTH_NULL_POINTER);

    assert(qset_health_raise_fault(&health, 1u, QSET_HEALTH_FAULT_RECOVERABLE, 0u) == QSET_HEALTH_INVALID_STATE);
    assert(qset_health_clear_fault(&health, 1u, 0u) == QSET_HEALTH_INVALID_STATE);
    assert(qset_health_is_fault_active(&health, 1u, &active) == QSET_HEALTH_INVALID_STATE);
    assert(qset_health_get_fault_registry_full(&health, &refused) == QSET_HEALTH_INVALID_STATE);
    assert(active && refused == 99u);

    assert(qset_health_init(&health, OBC, 1000u) == QSET_HEALTH_OK);
    assert(qset_health_is_fault_active(&health, 1u, 0) == QSET_HEALTH_NULL_POINTER);
    assert(qset_health_get_fault_registry_full(&health, 0) == QSET_HEALTH_NULL_POINTER);

    /* A time in the past is rejected and changes nothing. */
    assert(qset_health_raise_fault(&health, 1u, QSET_HEALTH_FAULT_RECOVERABLE, 999u) == QSET_HEALTH_INVALID_ARGUMENT);
    assert(!fault_active(&health, 1u));
    assert(qset_health_raise_fault(&health, 1u, QSET_HEALTH_FAULT_RECOVERABLE, 1000u) == QSET_HEALTH_OK);
    assert(qset_health_clear_fault(&health, 1u, 999u) == QSET_HEALTH_INVALID_ARGUMENT);
    assert(fault_active(&health, 1u));
}

static void test_state_is_owned_by_the_handle(void)
{
    qset_health_t health = {0};
    qset_can_node_state_t state;

    assert(qset_health_init(&health, OBC, 0u) == QSET_HEALTH_OK);
    /* Fault reports and heartbeats are recorded but do not change the state
     * by themselves; only the health manager's own rules will. */
    assert(qset_health_raise_fault(&health, 1u, QSET_HEALTH_FAULT_RECOVERABLE, 0u) == QSET_HEALTH_OK);
    beat(&health, QSET_CAN_NODE_ADCS, 0u);
    tick(&health, 0u);
    assert(qset_health_get_state(&health, &state) == QSET_HEALTH_OK);
    assert(state == QSET_CAN_NODE_STATE_STARTING);
    /* The heartbeat publishes that same state. */
    assert(qset_health_take_heartbeat(&health, 0u, &state) == QSET_HEALTH_OK);
    assert(state == QSET_CAN_NODE_STATE_STARTING);
}

static void test_tick_argument_checks(void)
{
    qset_health_t health = {0};

    assert(qset_health_tick(0, 0u) == QSET_HEALTH_NULL_POINTER);
    assert(qset_health_tick(&health, 0u) == QSET_HEALTH_INVALID_STATE);
    assert(qset_health_init(&health, OBC, 1000u) == QSET_HEALTH_OK);
    assert(qset_health_tick(&health, 999u) == QSET_HEALTH_INVALID_ARGUMENT);
    tick(&health, 1000u);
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

/* ---- State transitions ---- */

#define ST_STARTING QSET_CAN_NODE_STATE_STARTING
#define ST_NOMINAL QSET_CAN_NODE_STATE_NOMINAL
#define ST_DEGRADED QSET_CAN_NODE_STATE_DEGRADED
#define ST_SAFE QSET_CAN_NODE_STATE_SAFE
#define ST_STOPPING QSET_CAN_NODE_STATE_STOPPING

static qset_can_node_state_t state_of(const qset_health_t *health)
{
    qset_can_node_state_t state;
    assert(qset_health_get_state(health, &state) == QSET_HEALTH_OK);
    return state;
}

static void raise_fault(qset_health_t *health, uint16_t id,
                        qset_health_fault_severity_t severity, uint64_t now_ms)
{
    assert(qset_health_raise_fault(health, id, severity, now_ms) == QSET_HEALTH_OK);
}

static void clear_fault(qset_health_t *health, uint16_t id, uint64_t now_ms)
{
    assert(qset_health_clear_fault(health, id, now_ms) == QSET_HEALTH_OK);
}

/* An initialized OBC handle that has reached Nominal at time 0. */
static void start_nominal(qset_health_t *health)
{
    *health = (qset_health_t){0};
    assert(qset_health_init(health, OBC, 0u) == QSET_HEALTH_OK);
    assert(qset_health_initialization_complete(health) == QSET_HEALTH_OK);
    tick(health, 0u);
    assert(state_of(health) == ST_NOMINAL);
}

static void test_next_state_rule(void)
{
    static const qset_can_node_state_t states[] = {
        ST_STARTING, ST_NOMINAL, ST_DEGRADED, ST_SAFE, ST_STOPPING,
    };
    qset_health_transition_inputs_t in;
    unsigned combo;
    size_t i;

    /* Every state and every combination of inputs, against the priority
     * order: Stopping, Safe, Starting, Degraded, Nominal. */
    for (i = 0u; i < sizeof states / sizeof states[0]; i++) {
        for (combo = 0u; combo < 16u; combo++) {
            qset_can_node_state_t expected;

            in.current = states[i];
            in.initialization_complete = (combo & 1u) != 0u;
            in.stop_requested = (combo & 2u) != 0u;
            in.safe_latched = (combo & 4u) != 0u;
            in.any_active_fault = (combo & 8u) != 0u;

            if (in.current == ST_STOPPING || in.stop_requested) {
                expected = ST_STOPPING;
            } else if (in.safe_latched) {
                expected = ST_SAFE;
            } else if (!in.initialization_complete) {
                expected = ST_STARTING;
            } else if (in.any_active_fault) {
                expected = ST_DEGRADED;
            } else {
                expected = ST_NOMINAL;
            }
            assert(qset_health_next_state(&in) == expected);
            /* Deterministic: the same inputs give the same answer. */
            assert(qset_health_next_state(&in) == expected);
        }
    }
    assert(qset_health_next_state(0) == ST_STARTING);
}

static void test_starting_until_initialization_completes(void)
{
    qset_health_t health = {0};

    assert(qset_health_init(&health, OBC, 0u) == QSET_HEALTH_OK);
    tick(&health, 0u);
    tick(&health, 5000u);
    assert(state_of(&health) == ST_STARTING);

    /* Takes effect at the next tick, not at the call. */
    assert(qset_health_initialization_complete(&health) == QSET_HEALTH_OK);
    assert(state_of(&health) == ST_STARTING);
    tick(&health, 5000u);
    assert(state_of(&health) == ST_NOMINAL);
}

static void test_recoverable_fault_holds_starting_then_degraded(void)
{
    qset_health_t health = {0};

    assert(qset_health_init(&health, OBC, 0u) == QSET_HEALTH_OK);
    raise_fault(&health, 1u, QSET_HEALTH_FAULT_RECOVERABLE, 0u);
    tick(&health, 0u);
    /* A recoverable fault does not leave Starting early. */
    assert(state_of(&health) == ST_STARTING);

    assert(qset_health_initialization_complete(&health) == QSET_HEALTH_OK);
    tick(&health, 100u);
    assert(state_of(&health) == ST_DEGRADED);
}

static void test_nominal_degraded_nominal(void)
{
    qset_health_t health;

    start_nominal(&health);
    raise_fault(&health, 5u, QSET_HEALTH_FAULT_RECOVERABLE, 100u);
    assert(state_of(&health) == ST_NOMINAL);
    tick(&health, 100u);
    assert(state_of(&health) == ST_DEGRADED);

    /* Every fault must clear before Nominal. */
    raise_fault(&health, 6u, QSET_HEALTH_FAULT_RECOVERABLE, 200u);
    clear_fault(&health, 5u, 300u);
    tick(&health, 300u);
    assert(state_of(&health) == ST_DEGRADED);
    clear_fault(&health, 6u, 400u);
    tick(&health, 400u);
    assert(state_of(&health) == ST_DEGRADED);

    /* Nominal only after the last fault has been clear for the stability
     * interval. Fault 5 was stable earlier; fault 6 at 400 + STABLE. */
    tick(&health, 400u + STABLE - 1u);
    assert(state_of(&health) == ST_DEGRADED);
    tick(&health, 400u + STABLE);
    assert(state_of(&health) == ST_NOMINAL);
}

static void test_missing_node_degrades_and_recovery_restores(void)
{
    qset_health_t health;
    uint64_t now;
    uint8_t node;

    start_nominal(&health);
    /* Every subsystem beats through grace, then ADCS goes silent. */
    for (now = 0u; now <= GRACE; now += PERIOD) {
        for (node = QSET_CAN_NODE_ADCS; node <= QSET_CAN_NODE_MPPT; node++) {
            beat(&health, node, now);
        }
        tick(&health, now);
        assert(state_of(&health) == ST_NOMINAL);
    }
    for (; now <= GRACE + 4000u; now += PERIOD) {
        for (node = QSET_CAN_NODE_COMMS; node <= QSET_CAN_NODE_MPPT; node++) {
            beat(&health, node, now);
        }
        tick(&health, now);
    }
    assert(is_missing(&health, QSET_CAN_NODE_ADCS));
    assert(state_of(&health) == ST_DEGRADED);

    /* ADCS returns; after its recovery heartbeats the node is Nominal. */
    for (; now <= GRACE + 7000u; now += PERIOD) {
        for (node = QSET_CAN_NODE_ADCS; node <= QSET_CAN_NODE_MPPT; node++) {
            beat(&health, node, now);
        }
        tick(&health, now);
    }
    assert(!is_missing(&health, QSET_CAN_NODE_ADCS));
    assert(state_of(&health) == ST_NOMINAL);
}

static void test_subsystem_degrades_when_obc_missing(void)
{
    qset_health_t health = {0};

    assert(qset_health_init(&health, QSET_CAN_NODE_BATT, 0u) == QSET_HEALTH_OK);
    assert(qset_health_initialization_complete(&health) == QSET_HEALTH_OK);
    tick(&health, 0u);
    assert(state_of(&health) == ST_NOMINAL);
    /* The OBC is never heard; when grace ends it is missing. */
    tick(&health, GRACE);
    assert(state_of(&health) == ST_DEGRADED);
}

static void test_critical_fault_enters_safe_from_any_state(void)
{
    qset_health_t health = {0};

    /* From Starting. */
    assert(qset_health_init(&health, OBC, 0u) == QSET_HEALTH_OK);
    raise_fault(&health, 9u, QSET_HEALTH_FAULT_CRITICAL, 0u);
    tick(&health, 0u);
    assert(state_of(&health) == ST_SAFE);

    /* From Nominal. */
    start_nominal(&health);
    raise_fault(&health, 9u, QSET_HEALTH_FAULT_CRITICAL, 10u);
    assert(state_of(&health) == ST_NOMINAL);
    tick(&health, 10u);
    assert(state_of(&health) == ST_SAFE);

    /* From Degraded. */
    start_nominal(&health);
    raise_fault(&health, 1u, QSET_HEALTH_FAULT_RECOVERABLE, 10u);
    tick(&health, 10u);
    assert(state_of(&health) == ST_DEGRADED);
    raise_fault(&health, 9u, QSET_HEALTH_FAULT_CRITICAL, 20u);
    tick(&health, 20u);
    assert(state_of(&health) == ST_SAFE);
}

static void test_recoverable_fault_raised_again_as_critical(void)
{
    qset_health_t health;

    start_nominal(&health);
    raise_fault(&health, 3u, QSET_HEALTH_FAULT_RECOVERABLE, 10u);
    tick(&health, 10u);
    assert(state_of(&health) == ST_DEGRADED);
    raise_fault(&health, 3u, QSET_HEALTH_FAULT_CRITICAL, 20u);
    tick(&health, 20u);
    assert(state_of(&health) == ST_SAFE);
    /* A later recoverable raise does not make it recoverable again. */
    raise_fault(&health, 3u, QSET_HEALTH_FAULT_RECOVERABLE, 30u);
    assert(qset_health_request_exit_safe(&health) == QSET_HEALTH_INVALID_STATE);
}

static void test_safe_is_sticky_until_exit_requested(void)
{
    qset_health_t health;

    start_nominal(&health);
    raise_fault(&health, 9u, QSET_HEALTH_FAULT_CRITICAL, 10u);
    tick(&health, 10u);

    /* Exit is refused while the critical fault is active. */
    assert(qset_health_request_exit_safe(&health) == QSET_HEALTH_INVALID_STATE);
    tick(&health, 20u);
    assert(state_of(&health) == ST_SAFE);

    /* Clearing it does not leave Safe on its own. */
    clear_fault(&health, 9u, 30u);
    tick(&health, 30u);
    /* Still counted until stable, so exit is still refused. */
    assert(qset_health_request_exit_safe(&health) == QSET_HEALTH_INVALID_STATE);
    tick(&health, 60000u);
    assert(state_of(&health) == ST_SAFE);

    /* An explicit exit re-evaluates at the next tick: Nominal here. */
    assert(qset_health_request_exit_safe(&health) == QSET_HEALTH_OK);
    assert(state_of(&health) == ST_SAFE);
    tick(&health, 60000u);
    assert(state_of(&health) != ST_SAFE);
}

static void test_exit_safe_goes_to_degraded_or_nominal(void)
{
    qset_health_t health;

    start_nominal(&health);
    raise_fault(&health, 1u, QSET_HEALTH_FAULT_RECOVERABLE, 10u);
    raise_fault(&health, 9u, QSET_HEALTH_FAULT_CRITICAL, 10u);
    tick(&health, 10u);
    clear_fault(&health, 9u, 20u);
    clear_fault(&health, 1u, 30u);
    tick(&health, 20u + STABLE);
    assert(qset_health_request_exit_safe(&health) == QSET_HEALTH_OK);
    tick(&health, 20u + STABLE);
    /* The recoverable fault is still counted until its own clear is stable. */
    assert(state_of(&health) == ST_DEGRADED);
    tick(&health, 30u + STABLE);
    assert(state_of(&health) == ST_NOMINAL);
}

static void test_exit_safe_requires_safe(void)
{
    qset_health_t health = {0};

    assert(qset_health_request_exit_safe(0) == QSET_HEALTH_NULL_POINTER);
    assert(qset_health_request_exit_safe(&health) == QSET_HEALTH_INVALID_STATE);
    start_nominal(&health);
    assert(qset_health_request_exit_safe(&health) == QSET_HEALTH_INVALID_STATE);
    /* Latched but not yet entered: the tick has not run. */
    raise_fault(&health, 9u, QSET_HEALTH_FAULT_CRITICAL, 10u);
    clear_fault(&health, 9u, 10u);
    assert(qset_health_request_exit_safe(&health) == QSET_HEALTH_INVALID_STATE);
    tick(&health, 10u);
    assert(state_of(&health) == ST_SAFE);
}

static void test_critical_raise_on_full_registry_still_enters_safe(void)
{
    qset_health_t health;
    uint32_t i;

    start_nominal(&health);
    for (i = 0u; i < QSET_HEALTH_MAX_FAULTS; i++) {
        raise_fault(&health, (uint16_t)i, QSET_HEALTH_FAULT_RECOVERABLE, 10u);
    }
    assert(qset_health_raise_fault(&health, 999u, QSET_HEALTH_FAULT_CRITICAL, 10u) ==
           QSET_HEALTH_FULL);
    tick(&health, 10u);
    assert(state_of(&health) == ST_SAFE);
}

static void test_stopping_from_every_state_and_terminal(void)
{
    qset_health_t health = {0};

    /* From Starting. */
    assert(qset_health_init(&health, OBC, 0u) == QSET_HEALTH_OK);
    assert(qset_health_request_stopping(&health) == QSET_HEALTH_OK);
    assert(state_of(&health) == ST_STARTING);
    tick(&health, 0u);
    assert(state_of(&health) == ST_STOPPING);

    /* From Nominal. */
    start_nominal(&health);
    assert(qset_health_request_stopping(&health) == QSET_HEALTH_OK);
    tick(&health, 10u);
    assert(state_of(&health) == ST_STOPPING);

    /* From Degraded. */
    start_nominal(&health);
    raise_fault(&health, 1u, QSET_HEALTH_FAULT_RECOVERABLE, 10u);
    tick(&health, 10u);
    assert(qset_health_request_stopping(&health) == QSET_HEALTH_OK);
    tick(&health, 20u);
    assert(state_of(&health) == ST_STOPPING);

    /* From Safe. */
    start_nominal(&health);
    raise_fault(&health, 9u, QSET_HEALTH_FAULT_CRITICAL, 10u);
    tick(&health, 10u);
    assert(qset_health_request_stopping(&health) == QSET_HEALTH_OK);
    tick(&health, 20u);
    assert(state_of(&health) == ST_STOPPING);

    /* Nothing leaves Stopping, including a new critical fault, a clear, or an
     * exit-safe request. */
    raise_fault(&health, 10u, QSET_HEALTH_FAULT_CRITICAL, 30u);
    clear_fault(&health, 9u, 30u);
    clear_fault(&health, 10u, 30u);
    assert(qset_health_request_exit_safe(&health) == QSET_HEALTH_INVALID_STATE);
    tick(&health, 30u);
    tick(&health, 60000u);
    assert(state_of(&health) == ST_STOPPING);
}

static void test_heartbeat_publishes_current_state(void)
{
    qset_health_t health = {0};
    qset_can_node_state_t state;

    assert(qset_health_init(&health, OBC, 0u) == QSET_HEALTH_OK);
    assert(qset_health_take_heartbeat(&health, 0u, &state) == QSET_HEALTH_OK);
    assert(state == ST_STARTING);
    assert(qset_health_initialization_complete(&health) == QSET_HEALTH_OK);
    tick(&health, 500u);
    assert(qset_health_take_heartbeat(&health, 1000u, &state) == QSET_HEALTH_OK);
    assert(state == ST_NOMINAL);
    raise_fault(&health, 9u, QSET_HEALTH_FAULT_CRITICAL, 1500u);
    tick(&health, 1500u);
    assert(qset_health_take_heartbeat(&health, 2000u, &state) == QSET_HEALTH_OK);
    assert(state == ST_SAFE);
    assert(qset_health_request_stopping(&health) == QSET_HEALTH_OK);
    tick(&health, 2500u);
    /* Heartbeats continue in Stopping. */
    assert(qset_health_take_heartbeat(&health, 3000u, &state) == QSET_HEALTH_OK);
    assert(state == ST_STOPPING);
}

static unsigned safe_entry_calls;
static void *safe_entry_context;

static void record_safe_entry(void *context)
{
    safe_entry_calls++;
    safe_entry_context = context;
}

static void test_safe_entry_callback(void)
{
    qset_health_t health;
    int marker = 0;

    safe_entry_calls = 0u;
    safe_entry_context = 0;
    start_nominal(&health);
    assert(qset_health_set_safe_entry(&health, record_safe_entry, &marker) == QSET_HEALTH_OK);

    /* Called once on entry, with its context, and not again while in Safe. */
    raise_fault(&health, 9u, QSET_HEALTH_FAULT_CRITICAL, 10u);
    assert(safe_entry_calls == 0u);
    tick(&health, 10u);
    assert(safe_entry_calls == 1u);
    assert(safe_entry_context == &marker);
    raise_fault(&health, 10u, QSET_HEALTH_FAULT_CRITICAL, 20u);
    tick(&health, 20u);
    tick(&health, 30u);
    assert(safe_entry_calls == 1u);

    /* Called again on a new entry after leaving Safe. */
    clear_fault(&health, 9u, 40u);
    clear_fault(&health, 10u, 40u);
    tick(&health, 40u + STABLE);
    assert(qset_health_request_exit_safe(&health) == QSET_HEALTH_OK);
    tick(&health, 40u + STABLE);
    raise_fault(&health, 9u, QSET_HEALTH_FAULT_CRITICAL, 50u + STABLE);
    tick(&health, 50u + STABLE);
    assert(safe_entry_calls == 2u);

    /* Removed: no further calls. */
    clear_fault(&health, 9u, 60u + STABLE);
    tick(&health, 60u + 2u * STABLE);
    assert(qset_health_request_exit_safe(&health) == QSET_HEALTH_OK);
    tick(&health, 60u + 2u * STABLE);
    assert(qset_health_set_safe_entry(&health, 0, &marker) == QSET_HEALTH_OK);
    raise_fault(&health, 9u, QSET_HEALTH_FAULT_CRITICAL, 70u + 2u * STABLE);
    tick(&health, 70u + 2u * STABLE);
    assert(state_of(&health) == ST_SAFE);
    assert(safe_entry_calls == 2u);
}

static void test_transition_argument_checks(void)
{
    qset_health_t health = {0};

    assert(qset_health_initialization_complete(0) == QSET_HEALTH_NULL_POINTER);
    assert(qset_health_request_stopping(0) == QSET_HEALTH_NULL_POINTER);
    assert(qset_health_set_safe_entry(0, record_safe_entry, 0) == QSET_HEALTH_NULL_POINTER);
    assert(qset_health_initialization_complete(&health) == QSET_HEALTH_INVALID_STATE);
    assert(qset_health_request_stopping(&health) == QSET_HEALTH_INVALID_STATE);
    assert(qset_health_set_safe_entry(&health, record_safe_entry, 0) ==
           QSET_HEALTH_INVALID_STATE);

    assert(qset_health_init(&health, OBC, 0u) == QSET_HEALTH_OK);
    assert(qset_health_raise_fault(&health, 1u, (qset_health_fault_severity_t)2, 0u) ==
           QSET_HEALTH_INVALID_ARGUMENT);
    assert(!fault_active(&health, 1u));
    tick(&health, 0u);
    assert(state_of(&health) == ST_STARTING);
}

/* ---- Active-fault count ---- */

static uint8_t count_of(const qset_health_t *health)
{
    uint8_t count;
    assert(qset_health_get_active_fault_count(health, &count) == QSET_HEALTH_OK);
    return count;
}

static void test_count_is_distinct_faults_not_occurrences(void)
{
    qset_health_t health;
    unsigned i;

    start_nominal(&health);
    assert(count_of(&health) == 0u);

    /* Updated at the tick, together with the state. */
    raise_fault(&health, 1u, QSET_HEALTH_FAULT_RECOVERABLE, 10u);
    assert(count_of(&health) == 0u);
    tick(&health, 10u);
    assert(count_of(&health) == 1u);

    /* Repeated occurrences do not add to it. */
    for (i = 0u; i < 100u; i++) {
        raise_fault(&health, 1u, QSET_HEALTH_FAULT_RECOVERABLE, 20u);
    }
    tick(&health, 20u);
    assert(count_of(&health) == 1u);

    /* Distinct faults do, whatever their severity. */
    raise_fault(&health, 2u, QSET_HEALTH_FAULT_RECOVERABLE, 30u);
    raise_fault(&health, 3u, QSET_HEALTH_FAULT_CRITICAL, 30u);
    tick(&health, 30u);
    assert(count_of(&health) == 3u);
    /* Raising an active fault as critical does not add to it. */
    raise_fault(&health, 2u, QSET_HEALTH_FAULT_CRITICAL, 40u);
    tick(&health, 40u);
    assert(count_of(&health) == 3u);
}

static void test_cleared_fault_counted_until_stable(void)
{
    qset_health_t health;

    assert(STABLE == 5000u);
    start_nominal(&health);
    raise_fault(&health, 1u, QSET_HEALTH_FAULT_RECOVERABLE, 0u);
    raise_fault(&health, 2u, QSET_HEALTH_FAULT_RECOVERABLE, 0u);
    tick(&health, 0u);
    assert(count_of(&health) == 2u);

    clear_fault(&health, 1u, 1000u);
    tick(&health, 1000u);
    assert(count_of(&health) == 2u);
    tick(&health, 1000u + STABLE - 1u);
    assert(count_of(&health) == 2u);
    tick(&health, 1000u + STABLE);
    assert(count_of(&health) == 1u);
}

/* Beats every subsystem at now_ms, then ticks, so no node goes missing. */
static void tick_all_present(qset_health_t *health, uint64_t now_ms)
{
    uint8_t node;

    for (node = QSET_CAN_NODE_ADCS; node <= QSET_CAN_NODE_MPPT; node++) {
        beat(health, node, now_ms);
    }
    tick(health, now_ms);
}

static void test_reraise_while_clearing_cancels_clear(void)
{
    qset_health_t health;

    start_nominal(&health);
    raise_fault(&health, 1u, QSET_HEALTH_FAULT_RECOVERABLE, 0u);
    clear_fault(&health, 1u, 0u);
    /* The fault returns before it is stable. */
    raise_fault(&health, 1u, QSET_HEALTH_FAULT_RECOVERABLE, 2000u);
    tick_all_present(&health, STABLE);
    tick_all_present(&health, 2000u + STABLE);
    assert(count_of(&health) == 1u);
    assert(state_of(&health) == ST_DEGRADED);

    /* A new clear starts a new stability window. */
    clear_fault(&health, 1u, 9000u);
    tick_all_present(&health, 9000u + STABLE - 1u);
    assert(count_of(&health) == 1u);
    tick_all_present(&health, 9000u + STABLE);
    assert(count_of(&health) == 0u);
    assert(state_of(&health) == ST_NOMINAL);
}

static void test_repeated_clear_keeps_first_clear_time(void)
{
    qset_health_t health;

    start_nominal(&health);
    raise_fault(&health, 1u, QSET_HEALTH_FAULT_RECOVERABLE, 0u);
    clear_fault(&health, 1u, 1000u);
    clear_fault(&health, 1u, 3000u);
    clear_fault(&health, 1u, 5000u);
    tick(&health, 1000u + STABLE);
    assert(count_of(&health) == 0u);
}

static void test_missing_nodes_are_counted(void)
{
    qset_health_t health;
    uint64_t now;
    uint8_t node;

    start_nominal(&health);
    /* Nothing is heard: every subsystem goes missing when grace ends. */
    tick(&health, GRACE - 1u);
    assert(count_of(&health) == 0u);
    tick(&health, GRACE);
    assert(count_of(&health) == 5u);
    raise_fault(&health, 1u, QSET_HEALTH_FAULT_RECOVERABLE, GRACE);
    tick(&health, GRACE);
    assert(count_of(&health) == 6u);

    /* Each missing node counts once; it leaves the count when it recovers. */
    for (now = GRACE + 1000u; now <= GRACE + 3000u; now += PERIOD) {
        for (node = QSET_CAN_NODE_ADCS; node <= QSET_CAN_NODE_BATT; node++) {
            beat(&health, node, now);
        }
        tick(&health, now);
    }
    assert(count_of(&health) == 2u);
    assert(is_missing(&health, QSET_CAN_NODE_MPPT));
}

static void test_subsystem_counts_missing_obc(void)
{
    qset_health_t health = {0};

    assert(qset_health_init(&health, QSET_CAN_NODE_PAYLOAD, 0u) == QSET_HEALTH_OK);
    tick(&health, GRACE);
    assert(count_of(&health) == 1u);
}

static void test_count_argument_checks(void)
{
    qset_health_t health = {0};
    uint8_t count = 77u;

    assert(qset_health_get_active_fault_count(0, &count) == QSET_HEALTH_NULL_POINTER);
    assert(qset_health_get_active_fault_count(&health, &count) == QSET_HEALTH_INVALID_STATE);
    assert(count == 77u);
    assert(qset_health_init(&health, OBC, 0u) == QSET_HEALTH_OK);
    assert(qset_health_get_active_fault_count(&health, 0) == QSET_HEALTH_NULL_POINTER);
    assert(count_of(&health) == 0u);
}

/* ---- Uptime ---- */

static uint32_t uptime_at(const qset_health_t *health, uint64_t now_ms)
{
    uint32_t uptime_s;
    assert(qset_health_get_uptime(health, now_ms, &uptime_s) == QSET_HEALTH_OK);
    return uptime_s;
}

static void test_uptime_whole_seconds_since_reset(void)
{
    qset_health_t health = {0};

    assert(qset_health_init(&health, OBC, 0u) == QSET_HEALTH_OK);
    assert(uptime_at(&health, 0u) == 0u);
    assert(uptime_at(&health, 999u) == 0u);
    assert(uptime_at(&health, 1000u) == 1u);
    assert(uptime_at(&health, 1999u) == 1u);
    assert(uptime_at(&health, 2000u) == 2u);
    assert(uptime_at(&health, 86400000u) == 86400u);
}

static void test_uptime_counts_from_reset_not_init(void)
{
    qset_health_t health = {0};

    /* The health manager starts 4.5 s after reset. */
    assert(qset_health_init(&health, OBC, 4500u) == QSET_HEALTH_OK);
    assert(uptime_at(&health, 4500u) == 4u);
    assert(uptime_at(&health, 5000u) == 5u);
}

static void test_uptime_is_monotonic_and_wraps(void)
{
    qset_health_t health = {0};
    const uint64_t wrap_ms = (uint64_t)UINT32_MAX * 1000u + 1000u;  /* 2^32 s */
    uint64_t now;
    uint32_t previous = 0u;

    assert(qset_health_init(&health, OBC, 0u) == QSET_HEALTH_OK);
    /* Never decreases while time advances. */
    for (now = 0u; now <= 10000u; now += 7u) {
        uint32_t uptime_s = uptime_at(&health, now);
        assert(uptime_s >= previous);
        previous = uptime_s;
    }

    /* Wraps naturally at 2^32 seconds. */
    assert(uptime_at(&health, wrap_ms - 1u) == UINT32_MAX);
    assert(uptime_at(&health, wrap_ms) == 0u);
    assert(uptime_at(&health, wrap_ms + 5999u) == 5u);
    assert(uptime_at(&health, UINT64_MAX) == (uint32_t)(UINT64_MAX / 1000u));
}

static void test_uptime_argument_checks(void)
{
    qset_health_t health = {0};
    uint32_t uptime_s = 77u;

    assert(qset_health_get_uptime(0, 0u, &uptime_s) == QSET_HEALTH_NULL_POINTER);
    assert(qset_health_get_uptime(&health, 0u, &uptime_s) == QSET_HEALTH_INVALID_STATE);
    assert(uptime_s == 77u);
    assert(qset_health_init(&health, OBC, 0u) == QSET_HEALTH_OK);
    assert(qset_health_get_uptime(&health, 0u, 0) == QSET_HEALTH_NULL_POINTER);

    /* A time before the latest call is rejected and the output untouched. */
    tick(&health, 3000u);
    assert(qset_health_get_uptime(&health, 2999u, &uptime_s) == QSET_HEALTH_INVALID_ARGUMENT);
    assert(uptime_s == 77u);
    assert(uptime_at(&health, 3000u) == 3u);
    /* Reading uptime does not move the clock: an earlier valid time still
     * works for other calls. */
    assert(uptime_at(&health, 9000u) == 9u);
    tick(&health, 3500u);
}

/* ---- Task liveness and watchdog ---- */

static uint8_t register_task(qset_health_t *health, uint32_t timeout_ms, bool critical,
                             uint64_t now_ms)
{
    uint8_t id = 0xffu;
    assert(qset_health_register_task(health, timeout_ms, critical, now_ms, &id) ==
           QSET_HEALTH_OK);
    return id;
}

static void checkin(qset_health_t *health, uint8_t id, uint64_t now_ms)
{
    assert(qset_health_task_checkin(health, id, now_ms) == QSET_HEALTH_OK);
}

static void test_watchdog_with_no_critical_tasks(void)
{
    qset_health_t health;

    start_nominal(&health);
    assert(qset_health_watchdog_may_service(&health, 0u));
    /* A noncritical task never blocks the watchdog, even when stalled. */
    (void)register_task(&health, 100u, false, 0u);
    assert(qset_health_watchdog_may_service(&health, 5000u));
}

static void test_stalled_critical_task_prevents_watchdog(void)
{
    qset_health_t health;
    uint8_t id;

    start_nominal(&health);
    id = register_task(&health, 500u, true, 0u);

    /* Healthy up to and including its timeout; the deadline counts from
     * registration. */
    assert(qset_health_watchdog_may_service(&health, 0u));
    assert(qset_health_watchdog_may_service(&health, 500u));
    /* One millisecond late: stalled, no watchdog service. */
    assert(!qset_health_watchdog_may_service(&health, 501u));
    assert(!qset_health_watchdog_may_service(&health, 60000u));

    /* Live evaluation: a check-in restores service at once, without a tick. */
    checkin(&health, id, 60000u);
    assert(qset_health_watchdog_may_service(&health, 60000u));
    assert(qset_health_watchdog_may_service(&health, 60500u));
    assert(!qset_health_watchdog_may_service(&health, 60501u));
}

static void test_regular_checkins_keep_watchdog_serviced(void)
{
    qset_health_t health;
    uint8_t fast;
    uint8_t slow;
    uint64_t now;

    start_nominal(&health);
    fast = register_task(&health, 100u, true, 0u);
    slow = register_task(&health, 1000u, true, 0u);
    for (now = 0u; now <= 9000u; now += 50u) {
        checkin(&health, fast, now);
        if (now % 1000u == 0u) {
            checkin(&health, slow, now);
        }
        assert(qset_health_watchdog_may_service(&health, now));
    }
}

static void test_every_critical_task_must_be_healthy(void)
{
    qset_health_t health;
    uint8_t a;
    uint8_t b;
    uint8_t c;

    start_nominal(&health);
    a = register_task(&health, 1000u, true, 0u);
    b = register_task(&health, 1000u, true, 0u);
    c = register_task(&health, 1000u, false, 0u);

    /* Only b stalls: service stops. */
    checkin(&health, a, 1000u);
    checkin(&health, c, 1000u);
    assert(!qset_health_watchdog_may_service(&health, 1500u));
    checkin(&health, b, 1500u);
    assert(qset_health_watchdog_may_service(&health, 1500u));

    /* Only the noncritical c stalls: service continues. */
    checkin(&health, a, 2400u);
    checkin(&health, b, 2400u);
    assert(qset_health_watchdog_may_service(&health, 3000u));
}

static void test_watchdog_query_rejects_bad_input(void)
{
    qset_health_t health = {0};

    assert(!qset_health_watchdog_may_service(0, 0u));
    assert(!qset_health_watchdog_may_service(&health, 0u));
    assert(qset_health_init(&health, OBC, 0u) == QSET_HEALTH_OK);
    tick(&health, 1000u);
    /* A time earlier than a previous call is refused. */
    assert(!qset_health_watchdog_may_service(&health, 999u));
    assert(qset_health_watchdog_may_service(&health, 1000u));
}

static void test_stalled_task_degrades_and_is_counted(void)
{
    qset_health_t health;
    uint8_t critical;
    uint8_t other;
    uint64_t now;

    start_nominal(&health);
    critical = register_task(&health, 500u, true, 0u);
    other = register_task(&health, 500u, false, 0u);

    /* Both healthy at their deadline. */
    checkin(&health, other, 400u);
    tick_all_present(&health, 500u);
    assert(count_of(&health) == 0u);
    assert(state_of(&health) == ST_NOMINAL);

    /* The critical task stalls: an active fault at the tick, so Degraded.
     * Not Safe: the withheld watchdog deals with a stalled critical task. */
    tick_all_present(&health, 501u);
    assert(count_of(&health) == 1u);
    assert(state_of(&health) == ST_DEGRADED);

    /* The noncritical task stalls too: two distinct faults. */
    checkin(&health, other, 800u);
    tick_all_present(&health, 1301u);
    assert(count_of(&health) == 2u);

    /* Both check in again. The watchdog may be serviced at once, but they stay
     * counted until they have kept checking in for the stability time. */
    for (now = 1400u; now < 1400u + STABLE; now += 100u) {
        checkin(&health, critical, now);
        checkin(&health, other, now);
        tick_all_present(&health, now);
        assert(count_of(&health) == 2u);
        assert(qset_health_watchdog_may_service(&health, now));
    }
    checkin(&health, critical, 1400u + STABLE);
    checkin(&health, other, 1400u + STABLE);
    tick_all_present(&health, 1400u + STABLE);
    assert(count_of(&health) == 0u);
    assert(state_of(&health) == ST_NOMINAL);
}

static void test_stall_during_recovery_restarts_it(void)
{
    qset_health_t health;
    uint8_t id;

    start_nominal(&health);
    id = register_task(&health, 500u, false, 0u);
    tick_all_present(&health, 501u);
    assert(count_of(&health) == 1u);

    checkin(&health, id, 1000u);
    tick_all_present(&health, 1000u);
    /* Stalls again before it is stable. */
    tick_all_present(&health, 1501u);
    tick_all_present(&health, 1000u + STABLE);
    assert(count_of(&health) == 1u);
}

static void test_task_registration(void)
{
    qset_health_t health = {0};
    uint8_t id = 0xffu;
    uint32_t i;

    assert(qset_health_register_task(0, 100u, true, 0u, &id) == QSET_HEALTH_NULL_POINTER);
    assert(qset_health_register_task(&health, 100u, true, 0u, &id) == QSET_HEALTH_INVALID_STATE);
    assert(qset_health_init(&health, OBC, 1000u) == QSET_HEALTH_OK);
    assert(qset_health_register_task(&health, 100u, true, 1000u, 0) == QSET_HEALTH_NULL_POINTER);
    assert(qset_health_register_task(&health, 0u, true, 1000u, &id) ==
           QSET_HEALTH_INVALID_ARGUMENT);
    assert(qset_health_register_task(&health, 100u, true, 999u, &id) ==
           QSET_HEALTH_INVALID_ARGUMENT);
    assert(id == 0xffu);

    /* IDs are assigned in order until the table is full. */
    for (i = 0u; i < QSET_HEALTH_MAX_TASKS; i++) {
        assert(register_task(&health, 100u, false, 1000u) == (uint8_t)i);
    }
    assert(qset_health_register_task(&health, 100u, false, 1000u, &id) == QSET_HEALTH_FULL);
    assert(id == 0xffu);
}

static void test_task_checkin_argument_checks(void)
{
    qset_health_t health = {0};
    uint8_t id;

    assert(qset_health_task_checkin(0, 0u, 0u) == QSET_HEALTH_NULL_POINTER);
    assert(qset_health_task_checkin(&health, 0u, 0u) == QSET_HEALTH_INVALID_STATE);
    assert(qset_health_init(&health, OBC, 0u) == QSET_HEALTH_OK);
    /* Not registered yet, or out of range. */
    assert(qset_health_task_checkin(&health, 0u, 0u) == QSET_HEALTH_INVALID_ARGUMENT);
    assert(qset_health_task_checkin(&health, QSET_HEALTH_MAX_TASKS, 0u) ==
           QSET_HEALTH_INVALID_ARGUMENT);
    id = register_task(&health, 500u, true, 1000u);
    /* A time in the past is rejected and does not count as a check-in. */
    assert(qset_health_task_checkin(&health, id, 999u) == QSET_HEALTH_INVALID_ARGUMENT);
    assert(!qset_health_watchdog_may_service(&health, 1501u));
}

/* ---- Unsolicited status ---- */

static qset_health_result_t take_status(qset_health_t *health, uint64_t now_ms,
                                        qset_health_status_t *out_status)
{
    return qset_health_take_unsolicited_status(health, now_ms, out_status);
}

static void expect_status(qset_health_t *health, uint64_t now_ms, qset_can_node_state_t state)
{
    qset_health_status_t status;
    assert(take_status(health, now_ms, &status) == QSET_HEALTH_OK);
    assert(status.state == state);
    assert(take_status(health, now_ms, &status) == QSET_HEALTH_NO_DATA);
}

static void test_no_unsolicited_status_without_change(void)
{
    qset_health_t health = {0};
    qset_health_status_t status;
    uint64_t now;

    assert(qset_health_init(&health, OBC, 0u) == QSET_HEALTH_OK);
    /* The initial Starting state is not a change. */
    assert(take_status(&health, 0u, &status) == QSET_HEALTH_NO_DATA);
    for (now = 0u; now < 5000u; now += 100u) {
        tick(&health, now);
        assert(take_status(&health, now, &status) == QSET_HEALTH_NO_DATA);
    }
}

static void test_state_change_sends_one_status(void)
{
    qset_health_t health = {0};
    qset_health_status_t status = {ST_SAFE, 77u, 77u};

    assert(qset_health_init(&health, OBC, 0u) == QSET_HEALTH_OK);
    assert(qset_health_initialization_complete(&health) == QSET_HEALTH_OK);
    raise_fault(&health, 1u, QSET_HEALTH_FAULT_RECOVERABLE, 2500u);
    tick(&health, 2500u);
    assert(state_of(&health) == ST_DEGRADED);

    /* One status, with the new state, the uptime when taken, and the count. */
    assert(take_status(&health, 3700u, &status) == QSET_HEALTH_OK);
    assert(status.state == ST_DEGRADED);
    assert(status.uptime_s == 3u);
    assert(status.active_fault_count == 1u);

    /* Only once; the output is untouched when nothing is due. */
    status = (qset_health_status_t){ST_SAFE, 77u, 77u};
    assert(take_status(&health, 3700u, &status) == QSET_HEALTH_NO_DATA);
    assert(status.state == ST_SAFE && status.uptime_s == 77u && status.active_fault_count == 77u);
    tick(&health, 4000u);
    assert(take_status(&health, 4000u, &status) == QSET_HEALTH_NO_DATA);
}

static void test_every_transition_sends_status(void)
{
    qset_health_t health = {0};

    assert(qset_health_init(&health, OBC, 0u) == QSET_HEALTH_OK);
    assert(qset_health_initialization_complete(&health) == QSET_HEALTH_OK);
    tick(&health, 0u);
    expect_status(&health, 0u, ST_NOMINAL);

    /* Changes are spaced past the minimum gap, so none is coalesced. */
    raise_fault(&health, 1u, QSET_HEALTH_FAULT_RECOVERABLE, 300u);
    tick(&health, 300u);
    expect_status(&health, 300u, ST_DEGRADED);

    clear_fault(&health, 1u, 400u);
    tick(&health, 400u + STABLE);
    expect_status(&health, 400u + STABLE, ST_NOMINAL);

    raise_fault(&health, 2u, QSET_HEALTH_FAULT_CRITICAL, 6000u);
    tick(&health, 6000u);
    expect_status(&health, 6000u, ST_SAFE);

    assert(qset_health_request_stopping(&health) == QSET_HEALTH_OK);
    tick(&health, 6300u);
    expect_status(&health, 6300u, ST_STOPPING);
}

static void test_changes_before_take_send_latest_state(void)
{
    qset_health_t health;
    qset_health_status_t status;

    start_nominal(&health);
    assert(take_status(&health, 0u, &status) == QSET_HEALTH_OK);

    /* Nominal -> Degraded -> Safe before anything is taken: one status. */
    raise_fault(&health, 1u, QSET_HEALTH_FAULT_RECOVERABLE, 100u);
    tick(&health, 100u);
    raise_fault(&health, 2u, QSET_HEALTH_FAULT_CRITICAL, 200u);
    tick(&health, 200u);
    expect_status(&health, 300u, ST_SAFE);
}

static void test_change_and_back_still_sends(void)
{
    qset_health_t health;
    qset_health_status_t status;

    start_nominal(&health);
    assert(take_status(&health, 0u, &status) == QSET_HEALTH_OK);
    raise_fault(&health, 1u, QSET_HEALTH_FAULT_RECOVERABLE, 100u);
    tick(&health, 100u);
    clear_fault(&health, 1u, 100u);
    tick(&health, 100u + STABLE);
    assert(state_of(&health) == ST_NOMINAL);
    /* Back where it started, but it did change: one status is still sent. */
    assert(take_status(&health, 100u + STABLE, &status) == QSET_HEALTH_OK);
    assert(status.state == ST_NOMINAL);
    assert(status.active_fault_count == 0u);
}

static void test_count_change_without_state_change_sends_nothing(void)
{
    qset_health_t health;
    qset_health_status_t status;

    start_nominal(&health);
    raise_fault(&health, 1u, QSET_HEALTH_FAULT_RECOVERABLE, 100u);
    tick(&health, 100u);
    expect_status(&health, 100u, ST_DEGRADED);
    /* Still Degraded with more faults: no new status. */
    raise_fault(&health, 2u, QSET_HEALTH_FAULT_RECOVERABLE, 200u);
    raise_fault(&health, 3u, QSET_HEALTH_FAULT_RECOVERABLE, 200u);
    tick(&health, 200u);
    assert(count_of(&health) == 3u);
    assert(take_status(&health, 200u, &status) == QSET_HEALTH_NO_DATA);
}

static void test_get_status_snapshot(void)
{
    qset_health_t health = {0};
    qset_health_status_t status = {ST_SAFE, 77u, 77u};

    assert(qset_health_get_status(0, 0u, &status) == QSET_HEALTH_NULL_POINTER);
    assert(qset_health_get_status(&health, 0u, &status) == QSET_HEALTH_INVALID_STATE);
    assert(qset_health_init(&health, OBC, 0u) == QSET_HEALTH_OK);
    assert(qset_health_get_status(&health, 0u, 0) == QSET_HEALTH_NULL_POINTER);

    assert(qset_health_get_status(&health, 0u, &status) == QSET_HEALTH_OK);
    assert(status.state == ST_STARTING && status.uptime_s == 0u &&
           status.active_fault_count == 0u);

    assert(qset_health_initialization_complete(&health) == QSET_HEALTH_OK);
    raise_fault(&health, 1u, QSET_HEALTH_FAULT_RECOVERABLE, 1000u);
    raise_fault(&health, 2u, QSET_HEALTH_FAULT_RECOVERABLE, 1000u);
    tick(&health, 1000u);
    assert(qset_health_get_status(&health, 4200u, &status) == QSET_HEALTH_OK);
    assert(status.state == ST_DEGRADED && status.uptime_s == 4u &&
           status.active_fault_count == 2u);

    /* Reading the snapshot does not consume the unsolicited status. */
    expect_status(&health, 4200u, ST_DEGRADED);
    /* A time in the past is rejected. */
    assert(qset_health_get_status(&health, 4199u, &status) == QSET_HEALTH_INVALID_ARGUMENT);
}

static void test_unsolicited_status_argument_checks(void)
{
    qset_health_t health = {0};
    qset_health_status_t status;

    assert(take_status(0, 0u, &status) == QSET_HEALTH_NULL_POINTER);
    assert(take_status(&health, 0u, &status) == QSET_HEALTH_INVALID_STATE);
    start_nominal(&health);
    assert(take_status(&health, 0u, 0) == QSET_HEALTH_NULL_POINTER);
    tick(&health, 500u);
    /* A time in the past is rejected and the status stays due. */
    assert(take_status(&health, 499u, &status) == QSET_HEALTH_INVALID_ARGUMENT);
    expect_status(&health, 500u, ST_NOMINAL);
}

/* ---- Coalescing ---- */

#define GAP ((uint64_t)QSET_HEALTH_STATUS_MIN_GAP_MS)

static void test_first_status_is_not_delayed(void)
{
    qset_health_t health;
    qset_health_status_t status;

    assert(GAP == 200u);
    start_nominal(&health);
    /* No status has been sent yet, so the first goes at once. */
    assert(take_status(&health, 0u, &status) == QSET_HEALTH_OK);
    assert(status.state == ST_NOMINAL);
}

static void test_change_inside_gap_waits_for_gap(void)
{
    qset_health_t health;
    qset_health_status_t status;

    start_nominal(&health);
    assert(take_status(&health, 1000u, &status) == QSET_HEALTH_OK);

    raise_fault(&health, 1u, QSET_HEALTH_FAULT_RECOVERABLE, 1050u);
    tick(&health, 1050u);
    /* Held until GAP after the last status sent, not after the change. */
    assert(take_status(&health, 1050u, &status) == QSET_HEALTH_NO_DATA);
    assert(take_status(&health, 1000u + GAP - 1u, &status) == QSET_HEALTH_NO_DATA);
    assert(take_status(&health, 1000u + GAP, &status) == QSET_HEALTH_OK);
    assert(status.state == ST_DEGRADED);
    assert(take_status(&health, 1000u + GAP, &status) == QSET_HEALTH_NO_DATA);
}

static void test_burst_is_coalesced_to_latest_state(void)
{
    qset_health_t health = {0};
    qset_health_status_t status;
    uint64_t now;

    /* Starting -> Nominal -> Degraded -> Safe -> Stopping within 30 ms. */
    assert(qset_health_init(&health, OBC, 0u) == QSET_HEALTH_OK);
    assert(qset_health_initialization_complete(&health) == QSET_HEALTH_OK);
    tick(&health, 0u);
    expect_status(&health, 0u, ST_NOMINAL);
    raise_fault(&health, 1u, QSET_HEALTH_FAULT_RECOVERABLE, 10u);
    tick(&health, 10u);
    assert(take_status(&health, 10u, &status) == QSET_HEALTH_NO_DATA);
    raise_fault(&health, 2u, QSET_HEALTH_FAULT_CRITICAL, 20u);
    tick(&health, 20u);
    assert(take_status(&health, 20u, &status) == QSET_HEALTH_NO_DATA);
    assert(qset_health_request_stopping(&health) == QSET_HEALTH_OK);
    tick(&health, 30u);

    /* Polled every millisecond: nothing until the gap ends, then one status
     * with the latest state, then nothing more. */
    for (now = 30u; now < GAP; now++) {
        assert(take_status(&health, now, &status) == QSET_HEALTH_NO_DATA);
    }
    assert(take_status(&health, GAP, &status) == QSET_HEALTH_OK);
    assert(status.state == ST_STOPPING);
    for (now = GAP; now < 10u * GAP; now++) {
        tick(&health, now);
        assert(take_status(&health, now, &status) == QSET_HEALTH_NO_DATA);
    }
}

static void test_change_and_back_inside_gap_sends_once(void)
{
    qset_health_t health;
    qset_health_status_t status;
    uint32_t i;

    /* Degraded -> Safe -> Degraded inside one gap. A critical raise refused
     * by a full registry latches Safe without leaving a counted critical
     * fault, so Safe can be exited at once. */
    start_nominal(&health);
    for (i = 0u; i < QSET_HEALTH_MAX_FAULTS; i++) {
        raise_fault(&health, (uint16_t)i, QSET_HEALTH_FAULT_RECOVERABLE, 1000u);
    }
    tick(&health, 1000u);
    expect_status(&health, 1000u, ST_DEGRADED);

    assert(qset_health_raise_fault(&health, 999u, QSET_HEALTH_FAULT_CRITICAL, 1010u) ==
           QSET_HEALTH_FULL);
    tick(&health, 1010u);
    assert(state_of(&health) == ST_SAFE);
    assert(take_status(&health, 1010u, &status) == QSET_HEALTH_NO_DATA);
    assert(qset_health_request_exit_safe(&health) == QSET_HEALTH_OK);
    tick(&health, 1020u);
    assert(state_of(&health) == ST_DEGRADED);

    /* Back where it was, but it changed: one status when the gap ends. */
    assert(take_status(&health, 1000u + GAP - 1u, &status) == QSET_HEALTH_NO_DATA);
    assert(take_status(&health, 1000u + GAP, &status) == QSET_HEALTH_OK);
    assert(status.state == ST_DEGRADED);
    assert(take_status(&health, 2000u, &status) == QSET_HEALTH_NO_DATA);
}

static void test_spaced_changes_are_each_sent_at_once(void)
{
    qset_health_t health;
    qset_health_status_t status;

    start_nominal(&health);
    assert(take_status(&health, 0u, &status) == QSET_HEALTH_OK);

    raise_fault(&health, 1u, QSET_HEALTH_FAULT_RECOVERABLE, GAP);
    tick(&health, GAP);
    expect_status(&health, GAP, ST_DEGRADED);
    raise_fault(&health, 2u, QSET_HEALTH_FAULT_CRITICAL, 2u * GAP);
    tick(&health, 2u * GAP);
    expect_status(&health, 2u * GAP, ST_SAFE);
    assert(qset_health_request_stopping(&health) == QSET_HEALTH_OK);
    tick(&health, 3u * GAP);
    expect_status(&health, 3u * GAP, ST_STOPPING);
}

static void test_held_status_reports_values_when_sent(void)
{
    qset_health_t health;
    qset_health_status_t status;

    start_nominal(&health);
    assert(take_status(&health, 1000u, &status) == QSET_HEALTH_OK);
    raise_fault(&health, 1u, QSET_HEALTH_FAULT_RECOVERABLE, 1050u);
    tick(&health, 1050u);
    raise_fault(&health, 2u, QSET_HEALTH_FAULT_RECOVERABLE, 1100u);
    tick(&health, 1100u);
    /* Sent at 2000 ms: uptime and count as of then, not as of the change. */
    assert(take_status(&health, 2000u, &status) == QSET_HEALTH_OK);
    assert(status.state == ST_DEGRADED);
    assert(status.uptime_s == 2u);
    assert(status.active_fault_count == 2u);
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
    test_three_missed_heartbeats_declare_missing();
    test_regular_heartbeats_never_missing();
    test_each_node_is_judged_separately();
    test_late_tick_still_declares_missing();
    test_subsystem_declares_obc_missing();
    test_grace_period_holds_off_missing();
    test_grace_period_on_a_subsystem();
    test_node_lost_during_grace_is_missing_when_it_ends();
    test_node_heard_late_in_grace_gets_full_timeout();
    test_grace_period_counts_from_init();
    test_missing_node_recovers_after_good_heartbeats();
    test_recovery_restarts_after_another_timeout();
    test_long_gap_without_tick_restarts_recovery();
    test_tick_argument_checks();
    test_fault_raise_and_clear();
    test_fault_repeats_and_unknown_clears();
    test_fault_registry_full();
    test_fault_argument_checks();
    test_state_is_owned_by_the_handle();
    test_next_state_rule();
    test_starting_until_initialization_completes();
    test_recoverable_fault_holds_starting_then_degraded();
    test_nominal_degraded_nominal();
    test_missing_node_degrades_and_recovery_restores();
    test_subsystem_degrades_when_obc_missing();
    test_critical_fault_enters_safe_from_any_state();
    test_recoverable_fault_raised_again_as_critical();
    test_safe_is_sticky_until_exit_requested();
    test_exit_safe_goes_to_degraded_or_nominal();
    test_exit_safe_requires_safe();
    test_critical_raise_on_full_registry_still_enters_safe();
    test_stopping_from_every_state_and_terminal();
    test_heartbeat_publishes_current_state();
    test_safe_entry_callback();
    test_transition_argument_checks();
    test_count_is_distinct_faults_not_occurrences();
    test_cleared_fault_counted_until_stable();
    test_reraise_while_clearing_cancels_clear();
    test_repeated_clear_keeps_first_clear_time();
    test_missing_nodes_are_counted();
    test_subsystem_counts_missing_obc();
    test_count_argument_checks();
    test_uptime_whole_seconds_since_reset();
    test_uptime_counts_from_reset_not_init();
    test_uptime_is_monotonic_and_wraps();
    test_uptime_argument_checks();
    test_watchdog_with_no_critical_tasks();
    test_stalled_critical_task_prevents_watchdog();
    test_regular_checkins_keep_watchdog_serviced();
    test_every_critical_task_must_be_healthy();
    test_watchdog_query_rejects_bad_input();
    test_stalled_task_degrades_and_is_counted();
    test_stall_during_recovery_restarts_it();
    test_task_registration();
    test_task_checkin_argument_checks();
    test_no_unsolicited_status_without_change();
    test_state_change_sends_one_status();
    test_every_transition_sends_status();
    test_changes_before_take_send_latest_state();
    test_change_and_back_still_sends();
    test_count_change_without_state_change_sends_nothing();
    test_get_status_snapshot();
    test_unsolicited_status_argument_checks();
    test_first_status_is_not_delayed();
    test_change_inside_gap_waits_for_gap();
    test_burst_is_coalesced_to_latest_state();
    test_change_and_back_inside_gap_sends_once();
    test_spaced_changes_are_each_sent_at_once();
    test_held_status_reports_values_when_sent();
    puts("Portable C health manager: passed");
    return 0;
}
