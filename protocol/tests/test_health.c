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

    assert(qset_health_raise_fault(&health, 7u, 100u) == QSET_HEALTH_OK);
    assert(fault_active(&health, 7u));
    /* Other IDs are independent; 0 and 0xFFFF are ordinary IDs. */
    assert(!fault_active(&health, 8u));
    assert(qset_health_raise_fault(&health, 0u, 100u) == QSET_HEALTH_OK);
    assert(qset_health_raise_fault(&health, 0xffffu, 100u) == QSET_HEALTH_OK);
    assert(fault_active(&health, 0u));
    assert(fault_active(&health, 0xffffu));

    assert(qset_health_clear_fault(&health, 7u, 200u) == QSET_HEALTH_OK);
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
        assert(qset_health_raise_fault(&health, 42u, 0u) == QSET_HEALTH_OK);
    }
    for (i = 0u; i < QSET_HEALTH_MAX_FAULTS - 1u; i++) {
        assert(qset_health_raise_fault(&health, (uint16_t)(1000u + i), 0u) == QSET_HEALTH_OK);
    }
    /* One clear removes it, however often it was raised. */
    assert(qset_health_clear_fault(&health, 42u, 0u) == QSET_HEALTH_OK);
    assert(!fault_active(&health, 42u));

    /* Clearing a fault that is not active is harmless. */
    assert(qset_health_clear_fault(&health, 42u, 0u) == QSET_HEALTH_OK);
    assert(qset_health_clear_fault(&health, 999u, 0u) == QSET_HEALTH_OK);
    assert(fault_active(&health, 1000u));
}

static void test_fault_registry_full(void)
{
    qset_health_t health = {0};
    uint32_t refused = 99u;
    uint32_t i;

    assert(qset_health_init(&health, OBC, 0u) == QSET_HEALTH_OK);
    for (i = 0u; i < QSET_HEALTH_MAX_FAULTS; i++) {
        assert(qset_health_raise_fault(&health, (uint16_t)i, 0u) == QSET_HEALTH_OK);
    }
    assert(qset_health_get_fault_registry_full(&health, &refused) == QSET_HEALTH_OK);
    assert(refused == 0u);

    /* A new fault is refused and counted; an active one still raises fine. */
    assert(qset_health_raise_fault(&health, 500u, 0u) == QSET_HEALTH_FULL);
    assert(qset_health_raise_fault(&health, 501u, 0u) == QSET_HEALTH_FULL);
    assert(!fault_active(&health, 500u));
    assert(qset_health_raise_fault(&health, 3u, 0u) == QSET_HEALTH_OK);
    assert(qset_health_get_fault_registry_full(&health, &refused) == QSET_HEALTH_OK);
    assert(refused == 2u);

    /* A cleared slot is reused. */
    assert(qset_health_clear_fault(&health, 3u, 0u) == QSET_HEALTH_OK);
    assert(qset_health_raise_fault(&health, 500u, 0u) == QSET_HEALTH_OK);
    assert(fault_active(&health, 500u));

    /* The refusal counter saturates. */
    health.fault_registry_full = UINT32_MAX;
    assert(qset_health_raise_fault(&health, 502u, 0u) == QSET_HEALTH_FULL);
    assert(qset_health_get_fault_registry_full(&health, &refused) == QSET_HEALTH_OK);
    assert(refused == UINT32_MAX);
}

static void test_fault_argument_checks(void)
{
    qset_health_t health = {0};
    bool active = true;
    uint32_t refused = 99u;

    assert(qset_health_raise_fault(0, 1u, 0u) == QSET_HEALTH_NULL_POINTER);
    assert(qset_health_clear_fault(0, 1u, 0u) == QSET_HEALTH_NULL_POINTER);
    assert(qset_health_is_fault_active(0, 1u, &active) == QSET_HEALTH_NULL_POINTER);
    assert(qset_health_get_fault_registry_full(0, &refused) == QSET_HEALTH_NULL_POINTER);

    assert(qset_health_raise_fault(&health, 1u, 0u) == QSET_HEALTH_INVALID_STATE);
    assert(qset_health_clear_fault(&health, 1u, 0u) == QSET_HEALTH_INVALID_STATE);
    assert(qset_health_is_fault_active(&health, 1u, &active) == QSET_HEALTH_INVALID_STATE);
    assert(qset_health_get_fault_registry_full(&health, &refused) == QSET_HEALTH_INVALID_STATE);
    assert(active && refused == 99u);

    assert(qset_health_init(&health, OBC, 1000u) == QSET_HEALTH_OK);
    assert(qset_health_is_fault_active(&health, 1u, 0) == QSET_HEALTH_NULL_POINTER);
    assert(qset_health_get_fault_registry_full(&health, 0) == QSET_HEALTH_NULL_POINTER);

    /* A time in the past is rejected and changes nothing. */
    assert(qset_health_raise_fault(&health, 1u, 999u) == QSET_HEALTH_INVALID_ARGUMENT);
    assert(!fault_active(&health, 1u));
    assert(qset_health_raise_fault(&health, 1u, 1000u) == QSET_HEALTH_OK);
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
    assert(qset_health_raise_fault(&health, 1u, 0u) == QSET_HEALTH_OK);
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
    puts("Portable C health manager: passed");
    return 0;
}
