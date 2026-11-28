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

#define MISSING_TIMEOUT_MS \
    ((uint64_t)QSET_HEALTH_MISSED_HEARTBEATS * QSET_HEALTH_HEARTBEAT_PERIOD_MS)

static bool is_registered_node(uint8_t node)
{
    return node >= (uint8_t)QSET_CAN_NODE_OBC && node <= (uint8_t)QSET_CAN_NODE_MPPT;
}

static bool is_valid_state(qset_can_node_state_t state)
{
    return (unsigned)state <= (unsigned)QSET_CAN_NODE_STATE_STOPPING;
}

qset_health_result_t qset_health_init(qset_health_t *health,
                                      uint8_t local_node,
                                      uint64_t now_ms)
{
    uint8_t node;

    if (health == 0) {
        return QSET_HEALTH_NULL_POINTER;
    }
    if (health->initialized) {
        return QSET_HEALTH_INVALID_STATE;
    }
    if (!is_registered_node(local_node)) {
        return QSET_HEALTH_INVALID_ARGUMENT;
    }

    /* The OBC monitors every subsystem; every subsystem monitors the OBC.
     * Subsystems do not monitor one another. */
    if (local_node == (uint8_t)QSET_CAN_NODE_OBC) {
        for (node = (uint8_t)QSET_CAN_NODE_OBC; node <= (uint8_t)QSET_CAN_NODE_MPPT; node++) {
            health->peers[node].monitored = node != local_node;
        }
    } else {
        health->peers[QSET_CAN_NODE_OBC].monitored = true;
    }

    health->local_node = local_node;
    health->state = QSET_CAN_NODE_STATE_STARTING;
    health->start_ms = now_ms;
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

qset_health_result_t qset_health_is_monitored(const qset_health_t *health,
                                              uint8_t node,
                                              bool *out_monitored)
{
    if (health == 0 || out_monitored == 0) {
        return QSET_HEALTH_NULL_POINTER;
    }
    if (!health->initialized) {
        return QSET_HEALTH_INVALID_STATE;
    }
    if (!is_registered_node(node)) {
        return QSET_HEALTH_INVALID_ARGUMENT;
    }
    *out_monitored = health->peers[node].monitored;
    return QSET_HEALTH_OK;
}

qset_health_result_t qset_health_heartbeat_received(qset_health_t *health,
                                                    uint8_t source_node,
                                                    qset_can_node_state_t state,
                                                    uint64_t now_ms)
{
    qset_health_result_t result;
    qset_health_peer_t *peer;

    if (health == 0) {
        return QSET_HEALTH_NULL_POINTER;
    }
    if (!health->initialized) {
        return QSET_HEALTH_INVALID_STATE;
    }
    if (!is_registered_node(source_node) || !is_valid_state(state)) {
        return QSET_HEALTH_INVALID_ARGUMENT;
    }
    result = advance_time(health, now_ms);
    if (result != QSET_HEALTH_OK) {
        return result;
    }

    peer = &health->peers[source_node];
    if (!peer->monitored) {
        return QSET_HEALTH_OK;
    }
    if (peer->missing) {
        /* A gap longer than the timeout restarts the recovery count. */
        if (!peer->heard || now_ms - peer->last_heard_ms > MISSING_TIMEOUT_MS) {
            peer->recovery_heartbeats = 1u;
        } else if (peer->recovery_heartbeats < UINT8_MAX) {
            peer->recovery_heartbeats++;
        }
    }
    peer->heard = true;
    peer->last_state = state;
    peer->last_heard_ms = now_ms;
    return QSET_HEALTH_OK;
}

qset_health_result_t qset_health_get_peer(const qset_health_t *health,
                                          uint8_t node,
                                          qset_health_peer_t *out_peer)
{
    if (health == 0 || out_peer == 0) {
        return QSET_HEALTH_NULL_POINTER;
    }
    if (!health->initialized) {
        return QSET_HEALTH_INVALID_STATE;
    }
    if (!is_registered_node(node) || !health->peers[node].monitored) {
        return QSET_HEALTH_INVALID_ARGUMENT;
    }
    *out_peer = health->peers[node];
    return QSET_HEALTH_OK;
}

qset_health_result_t qset_health_tick(qset_health_t *health, uint64_t now_ms)
{
    qset_health_result_t result;
    uint8_t node;

    if (health == 0) {
        return QSET_HEALTH_NULL_POINTER;
    }
    if (!health->initialized) {
        return QSET_HEALTH_INVALID_STATE;
    }
    result = advance_time(health, now_ms);
    if (result != QSET_HEALTH_OK) {
        return result;
    }
    if (now_ms - health->start_ms < QSET_HEALTH_STARTUP_GRACE_MS) {
        return QSET_HEALTH_OK;
    }

    for (node = (uint8_t)QSET_CAN_NODE_OBC; node <= (uint8_t)QSET_CAN_NODE_MPPT; node++) {
        qset_health_peer_t *peer = &health->peers[node];
        uint64_t since_ms = peer->heard ? peer->last_heard_ms : health->start_ms;
        bool timed_out = now_ms - since_ms > MISSING_TIMEOUT_MS;

        if (!peer->monitored) {
            continue;
        }
        if (!peer->missing) {
            if (timed_out) {
                peer->missing = true;
                peer->recovery_heartbeats = 0u;
            }
        } else if (timed_out) {
            peer->recovery_heartbeats = 0u;
        } else if (peer->recovery_heartbeats >= QSET_HEALTH_RECOVERY_HEARTBEATS) {
            peer->missing = false;
            peer->recovery_heartbeats = 0u;
        }
    }
    return QSET_HEALTH_OK;
}

/* Index of active fault id, or QSET_HEALTH_MAX_FAULTS when it is not active. */
static uint32_t find_fault(const qset_health_t *health, uint16_t id)
{
    uint32_t i;

    for (i = 0u; i < QSET_HEALTH_MAX_FAULTS; i++) {
        if (health->faults[i].in_use && health->faults[i].id == id) {
            return i;
        }
    }
    return QSET_HEALTH_MAX_FAULTS;
}

qset_health_result_t qset_health_raise_fault(qset_health_t *health,
                                             uint16_t id,
                                             uint64_t now_ms)
{
    qset_health_result_t result;
    uint32_t i;

    if (health == 0) {
        return QSET_HEALTH_NULL_POINTER;
    }
    if (!health->initialized) {
        return QSET_HEALTH_INVALID_STATE;
    }
    result = advance_time(health, now_ms);
    if (result != QSET_HEALTH_OK) {
        return result;
    }
    if (find_fault(health, id) < QSET_HEALTH_MAX_FAULTS) {
        return QSET_HEALTH_OK;
    }

    for (i = 0u; i < QSET_HEALTH_MAX_FAULTS; i++) {
        if (!health->faults[i].in_use) {
            health->faults[i].in_use = true;
            health->faults[i].id = id;
            return QSET_HEALTH_OK;
        }
    }
    if (health->fault_registry_full < UINT32_MAX) {
        health->fault_registry_full++;
    }
    return QSET_HEALTH_FULL;
}

qset_health_result_t qset_health_clear_fault(qset_health_t *health,
                                             uint16_t id,
                                             uint64_t now_ms)
{
    qset_health_result_t result;
    uint32_t i;

    if (health == 0) {
        return QSET_HEALTH_NULL_POINTER;
    }
    if (!health->initialized) {
        return QSET_HEALTH_INVALID_STATE;
    }
    result = advance_time(health, now_ms);
    if (result != QSET_HEALTH_OK) {
        return result;
    }

    i = find_fault(health, id);
    if (i < QSET_HEALTH_MAX_FAULTS) {
        health->faults[i].in_use = false;
        health->faults[i].id = 0u;
    }
    return QSET_HEALTH_OK;
}

qset_health_result_t qset_health_is_fault_active(const qset_health_t *health,
                                                 uint16_t id,
                                                 bool *out_active)
{
    if (health == 0 || out_active == 0) {
        return QSET_HEALTH_NULL_POINTER;
    }
    if (!health->initialized) {
        return QSET_HEALTH_INVALID_STATE;
    }
    *out_active = find_fault(health, id) < QSET_HEALTH_MAX_FAULTS;
    return QSET_HEALTH_OK;
}

qset_health_result_t qset_health_get_fault_registry_full(const qset_health_t *health,
                                                         uint32_t *out_count)
{
    if (health == 0 || out_count == 0) {
        return QSET_HEALTH_NULL_POINTER;
    }
    if (!health->initialized) {
        return QSET_HEALTH_INVALID_STATE;
    }
    *out_count = health->fault_registry_full;
    return QSET_HEALTH_OK;
}
