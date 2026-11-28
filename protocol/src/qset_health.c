#include "qset_health.h"

/* Rejects a time earlier than any previous call and records the new time. */
static qset_health_result_t advance_time(qset_health_t *health, uint64_t now_ms)
{
    if (now_ms < health->last_now_ms) {
        return QSET_HEALTH_INVALID_ARGUMENT;
    }
    health->last_now_ms = now_ms;
    return QSET_HEALTH_OK;
}

qset_health_result_t qset_health_init(qset_health_t *health, uint64_t now_ms)
{
    if (health == 0) {
        return QSET_HEALTH_NULL_POINTER;
    }
    if (health->initialized) {
        return QSET_HEALTH_INVALID_STATE;
    }

    health->state = QSET_CAN_NODE_STATE_STARTING;
    health->last_now_ms = now_ms;
    health->next_heartbeat_ms = now_ms;
    health->initialized = true;
    return QSET_HEALTH_OK;
}

qset_health_result_t qset_health_get_state(const qset_health_t *health,
                                           qset_can_node_state_t *out_state)
{
    if (health == 0 || out_state == 0) {
        return QSET_HEALTH_NULL_POINTER;
    }
    if (!health->initialized) {
        return QSET_HEALTH_INVALID_STATE;
    }
    *out_state = health->state;
    return QSET_HEALTH_OK;
}

qset_health_result_t qset_health_take_heartbeat(qset_health_t *health,
                                                uint64_t now_ms,
                                                qset_can_node_state_t *out_state)
{
    qset_health_result_t result;
    uint64_t late_periods;

    if (health == 0 || out_state == 0) {
        return QSET_HEALTH_NULL_POINTER;
    }
    if (!health->initialized) {
        return QSET_HEALTH_INVALID_STATE;
    }
    result = advance_time(health, now_ms);
    if (result != QSET_HEALTH_OK) {
        return result;
    }
    if (now_ms < health->next_heartbeat_ms) {
        return QSET_HEALTH_NO_DATA;
    }

    /* Move to the first slot after now_ms, skipping any missed slots. */
    late_periods = (now_ms - health->next_heartbeat_ms) / QSET_HEALTH_HEARTBEAT_PERIOD_MS;
    health->next_heartbeat_ms += (late_periods + 1u) * QSET_HEALTH_HEARTBEAT_PERIOD_MS;
    *out_state = health->state;
    return QSET_HEALTH_OK;
}
