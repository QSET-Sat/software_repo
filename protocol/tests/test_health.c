#include "qset_health.h"

#include <assert.h>
#include <stdio.h>

#define PERIOD QSET_HEALTH_HEARTBEAT_PERIOD_MS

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
    assert(qset_health_init(0, 0u) == QSET_HEALTH_NULL_POINTER);
    assert(take(0, 0u) == QSET_HEALTH_NULL_POINTER);
    assert(take(&health, 0u) == QSET_HEALTH_INVALID_STATE);

    assert(qset_health_init(&health, 0u) == QSET_HEALTH_OK);
    assert(qset_health_init(&health, 0u) == QSET_HEALTH_INVALID_STATE);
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

    assert(qset_health_init(&health, 0u) == QSET_HEALTH_OK);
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
    assert(qset_health_init(&health, 0u) == QSET_HEALTH_OK);
    assert(take(&health, 0u) == QSET_HEALTH_OK);
    assert(take(&health, 0u) == QSET_HEALTH_NO_DATA);

    health = (qset_health_t){0};
    assert(qset_health_init(&health, 12345u) == QSET_HEALTH_OK);
    assert(take(&health, 12345u) == QSET_HEALTH_OK);
    assert(take(&health, 12345u + PERIOD - 1u) == QSET_HEALTH_NO_DATA);
    assert(take(&health, 12345u + PERIOD) == QSET_HEALTH_OK);
}

static void test_once_per_second_boundaries(void)
{
    qset_health_t health = {0};

    assert(qset_health_init(&health, 0u) == QSET_HEALTH_OK);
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

    assert(qset_health_init(&health, 0u) == QSET_HEALTH_OK);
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

    assert(qset_health_init(&health, 0u) == QSET_HEALTH_OK);
    assert(take(&health, 0u) == QSET_HEALTH_OK);

    /* Slots 1000..3000 were missed: one heartbeat now, no catch-up burst. */
    assert(take(&health, 3500u) == QSET_HEALTH_OK);
    assert(take(&health, 3500u) == QSET_HEALTH_NO_DATA);
    assert(take(&health, 3999u) == QSET_HEALTH_NO_DATA);
    /* The original phase is kept. */
    assert(take(&health, 4000u) == QSET_HEALTH_OK);
}

static void test_time_must_not_go_backwards(void)
{
    qset_health_t health = {0};

    assert(qset_health_init(&health, 5000u) == QSET_HEALTH_OK);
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
    puts("Portable C health manager: passed");
    return 0;
}
