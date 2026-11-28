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

/* Decides missing and recovered monitored nodes. */
static void evaluate_peers(qset_health_t *health, uint64_t now_ms)
{
    uint8_t node;

    if (now_ms - health->start_ms < QSET_HEALTH_STARTUP_GRACE_MS) {
        return;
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
}

static bool task_overdue(const qset_health_task_slot_t *task, uint64_t now_ms)
{
    return now_ms - task->last_checkin_ms > task->timeout_ms;
}

/* Decides stalled and recovered tasks. */
static void evaluate_tasks(qset_health_t *health, uint64_t now_ms)
{
    uint32_t i;

    for (i = 0u; i < QSET_HEALTH_MAX_TASKS; i++) {
        qset_health_task_slot_t *task = &health->tasks[i];

        if (!task->in_use) {
            continue;
        }
        if (task_overdue(task, now_ms)) {
            /* A stall during recovery cancels it. */
            task->stalled = true;
            task->clearing = false;
        } else if (task->stalled && !task->clearing) {
            task->clearing = true;
            task->clear_since_ms = task->last_checkin_ms;
        }
        if (task->clearing &&
            now_ms - task->clear_since_ms >= QSET_HEALTH_FAULT_CLEAR_STABILITY_MS) {
            task->stalled = false;
            task->clearing = false;
        }
    }
}

/* Removes cleared faults that have stayed clear for the stability time. */
static void retire_stable_faults(qset_health_t *health, uint64_t now_ms)
{
    uint32_t i;

    for (i = 0u; i < QSET_HEALTH_MAX_FAULTS; i++) {
        qset_health_fault_slot_t *slot = &health->faults[i];

        if (slot->in_use && slot->clearing &&
            now_ms - slot->clear_since_ms >= QSET_HEALTH_FAULT_CLEAR_STABILITY_MS) {
            *slot = (qset_health_fault_slot_t){0};
        }
    }
}

/* Distinct active faults: registry entries plus missing monitored nodes,
 * saturated at QSET_HEALTH_ACTIVE_FAULT_COUNT_MAX. */
static uint8_t count_active_faults(const qset_health_t *health)
{
    uint32_t count = 0u;
    uint32_t i;
    uint8_t node;

    for (i = 0u; i < QSET_HEALTH_MAX_FAULTS; i++) {
        if (health->faults[i].in_use) {
            count++;
        }
    }
    for (node = (uint8_t)QSET_CAN_NODE_OBC; node <= (uint8_t)QSET_CAN_NODE_MPPT; node++) {
        if (health->peers[node].monitored && health->peers[node].missing) {
            count++;
        }
    }
    for (i = 0u; i < QSET_HEALTH_MAX_TASKS; i++) {
        if (health->tasks[i].in_use && health->tasks[i].stalled) {
            count++;
        }
    }
    return count > QSET_HEALTH_ACTIVE_FAULT_COUNT_MAX ? (uint8_t)QSET_HEALTH_ACTIVE_FAULT_COUNT_MAX
                                                       : (uint8_t)count;
}

static bool any_critical_fault(const qset_health_t *health)
{
    uint32_t i;

    for (i = 0u; i < QSET_HEALTH_MAX_FAULTS; i++) {
        if (health->faults[i].in_use && health->faults[i].critical) {
            return true;
        }
    }
    return false;
}

qset_can_node_state_t qset_health_next_state(const qset_health_transition_inputs_t *inputs)
{
    if (inputs == 0) {
        return QSET_CAN_NODE_STATE_STARTING;
    }
    if (inputs->current == QSET_CAN_NODE_STATE_STOPPING || inputs->stop_requested) {
        return QSET_CAN_NODE_STATE_STOPPING;
    }
    if (inputs->safe_latched) {
        return QSET_CAN_NODE_STATE_SAFE;
    }
    if (!inputs->initialization_complete) {
        return QSET_CAN_NODE_STATE_STARTING;
    }
    if (inputs->any_active_fault) {
        return QSET_CAN_NODE_STATE_DEGRADED;
    }
    return QSET_CAN_NODE_STATE_NOMINAL;
}

qset_health_result_t qset_health_tick(qset_health_t *health, uint64_t now_ms)
{
    qset_health_result_t result;
    qset_health_transition_inputs_t inputs;
    qset_can_node_state_t previous;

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

    evaluate_peers(health, now_ms);
    evaluate_tasks(health, now_ms);
    retire_stable_faults(health, now_ms);
    health->active_fault_count = count_active_faults(health);

    inputs.current = health->state;
    inputs.initialization_complete = health->initialization_complete;
    inputs.stop_requested = health->stop_requested;
    inputs.safe_latched = health->safe_latched;
    inputs.any_active_fault = health->active_fault_count > 0u;

    previous = health->state;
    health->state = qset_health_next_state(&inputs);
    if (health->state != previous) {
        health->status_pending = true;
    }
    if (health->state == QSET_CAN_NODE_STATE_SAFE && previous != QSET_CAN_NODE_STATE_SAFE &&
        health->safe_entry != 0) {
        health->safe_entry(health->safe_context);
    }
    return QSET_HEALTH_OK;
}

qset_health_result_t qset_health_initialization_complete(qset_health_t *health)
{
    if (health == 0) {
        return QSET_HEALTH_NULL_POINTER;
    }
    if (!health->initialized) {
        return QSET_HEALTH_INVALID_STATE;
    }
    health->initialization_complete = true;
    return QSET_HEALTH_OK;
}

qset_health_result_t qset_health_request_stopping(qset_health_t *health)
{
    if (health == 0) {
        return QSET_HEALTH_NULL_POINTER;
    }
    if (!health->initialized) {
        return QSET_HEALTH_INVALID_STATE;
    }
    health->stop_requested = true;
    return QSET_HEALTH_OK;
}

qset_health_result_t qset_health_request_exit_safe(qset_health_t *health)
{
    if (health == 0) {
        return QSET_HEALTH_NULL_POINTER;
    }
    if (!health->initialized || health->state != QSET_CAN_NODE_STATE_SAFE ||
        any_critical_fault(health)) {
        return QSET_HEALTH_INVALID_STATE;
    }
    health->safe_latched = false;
    return QSET_HEALTH_OK;
}

qset_health_result_t qset_health_set_safe_entry(qset_health_t *health,
                                                qset_health_safe_entry_fn_t fn,
                                                void *context)
{
    if (health == 0) {
        return QSET_HEALTH_NULL_POINTER;
    }
    if (!health->initialized) {
        return QSET_HEALTH_INVALID_STATE;
    }
    health->safe_entry = fn;
    health->safe_context = fn != 0 ? context : 0;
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
                                             qset_health_fault_severity_t severity,
                                             uint64_t now_ms)
{
    qset_health_result_t result;
    bool critical;
    uint32_t i;

    if (health == 0) {
        return QSET_HEALTH_NULL_POINTER;
    }
    if (!health->initialized) {
        return QSET_HEALTH_INVALID_STATE;
    }
    if (severity != QSET_HEALTH_FAULT_RECOVERABLE && severity != QSET_HEALTH_FAULT_CRITICAL) {
        return QSET_HEALTH_INVALID_ARGUMENT;
    }
    result = advance_time(health, now_ms);
    if (result != QSET_HEALTH_OK) {
        return result;
    }

    critical = severity == QSET_HEALTH_FAULT_CRITICAL;
    if (critical) {
        health->safe_latched = true;
    }

    i = find_fault(health, id);
    if (i < QSET_HEALTH_MAX_FAULTS) {
        health->faults[i].critical = health->faults[i].critical || critical;
        health->faults[i].clearing = false;
        return QSET_HEALTH_OK;
    }
    for (i = 0u; i < QSET_HEALTH_MAX_FAULTS; i++) {
        if (!health->faults[i].in_use) {
            health->faults[i].in_use = true;
            health->faults[i].critical = critical;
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
    if (i < QSET_HEALTH_MAX_FAULTS && !health->faults[i].clearing) {
        health->faults[i].clearing = true;
        health->faults[i].clear_since_ms = now_ms;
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

qset_health_result_t qset_health_get_active_fault_count(const qset_health_t *health,
                                                        uint8_t *out_count)
{
    if (health == 0 || out_count == 0) {
        return QSET_HEALTH_NULL_POINTER;
    }
    if (!health->initialized) {
        return QSET_HEALTH_INVALID_STATE;
    }
    *out_count = health->active_fault_count;
    return QSET_HEALTH_OK;
}

qset_health_result_t qset_health_get_uptime(const qset_health_t *health,
                                            uint64_t now_ms,
                                            uint32_t *out_uptime_s)
{
    if (health == 0 || out_uptime_s == 0) {
        return QSET_HEALTH_NULL_POINTER;
    }
    if (!health->initialized) {
        return QSET_HEALTH_INVALID_STATE;
    }
    if (now_ms < health->last_now_ms) {
        return QSET_HEALTH_INVALID_ARGUMENT;
    }
    /* Truncation to 32 bits is the specified wrap modulo 2^32. */
    *out_uptime_s = (uint32_t)(now_ms / 1000u);
    return QSET_HEALTH_OK;
}

qset_health_result_t qset_health_register_task(qset_health_t *health,
                                               uint32_t timeout_ms,
                                               bool critical,
                                               uint64_t now_ms,
                                               uint8_t *out_task_id)
{
    qset_health_result_t result;
    uint32_t i;

    if (health == 0 || out_task_id == 0) {
        return QSET_HEALTH_NULL_POINTER;
    }
    if (!health->initialized) {
        return QSET_HEALTH_INVALID_STATE;
    }
    if (timeout_ms == 0u || now_ms < health->last_now_ms) {
        return QSET_HEALTH_INVALID_ARGUMENT;
    }
    for (i = 0u; i < QSET_HEALTH_MAX_TASKS && health->tasks[i].in_use; i++) {
    }
    if (i == QSET_HEALTH_MAX_TASKS) {
        return QSET_HEALTH_FULL;
    }
    result = advance_time(health, now_ms);
    if (result != QSET_HEALTH_OK) {
        return result;
    }

    health->tasks[i] = (qset_health_task_slot_t){0};
    health->tasks[i].in_use = true;
    health->tasks[i].critical = critical;
    health->tasks[i].timeout_ms = timeout_ms;
    health->tasks[i].last_checkin_ms = now_ms;
    *out_task_id = (uint8_t)i;
    return QSET_HEALTH_OK;
}

qset_health_result_t qset_health_task_checkin(qset_health_t *health,
                                              uint8_t task_id,
                                              uint64_t now_ms)
{
    qset_health_result_t result;

    if (health == 0) {
        return QSET_HEALTH_NULL_POINTER;
    }
    if (!health->initialized) {
        return QSET_HEALTH_INVALID_STATE;
    }
    if (task_id >= QSET_HEALTH_MAX_TASKS || !health->tasks[task_id].in_use) {
        return QSET_HEALTH_INVALID_ARGUMENT;
    }
    result = advance_time(health, now_ms);
    if (result != QSET_HEALTH_OK) {
        return result;
    }
    health->tasks[task_id].last_checkin_ms = now_ms;
    return QSET_HEALTH_OK;
}

bool qset_health_watchdog_may_service(const qset_health_t *health, uint64_t now_ms)
{
    uint32_t i;

    if (health == 0 || !health->initialized || now_ms < health->last_now_ms) {
        return false;
    }
    for (i = 0u; i < QSET_HEALTH_MAX_TASKS; i++) {
        const qset_health_task_slot_t *task = &health->tasks[i];

        if (task->in_use && task->critical && task_overdue(task, now_ms)) {
            return false;
        }
    }
    return true;
}

static void fill_status(const qset_health_t *health, uint64_t now_ms,
                        qset_health_status_t *out_status)
{
    out_status->state = health->state;
    /* Truncation to 32 bits is the specified wrap modulo 2^32. */
    out_status->uptime_s = (uint32_t)(now_ms / 1000u);
    out_status->active_fault_count = health->active_fault_count;
}

/* The whole coalescing policy: send a pending status unless one was sent less
 * than QSET_HEALTH_STATUS_MIN_GAP_MS ago. Change this function alone to change
 * the policy. */
static bool status_send_due(const qset_health_t *health, uint64_t now_ms)
{
    if (!health->status_pending) {
        return false;
    }
    return !health->status_sent ||
           now_ms - health->last_status_ms >= QSET_HEALTH_STATUS_MIN_GAP_MS;
}

qset_health_result_t qset_health_get_status(const qset_health_t *health,
                                            uint64_t now_ms,
                                            qset_health_status_t *out_status)
{
    if (health == 0 || out_status == 0) {
        return QSET_HEALTH_NULL_POINTER;
    }
    if (!health->initialized) {
        return QSET_HEALTH_INVALID_STATE;
    }
    if (now_ms < health->last_now_ms) {
        return QSET_HEALTH_INVALID_ARGUMENT;
    }
    fill_status(health, now_ms, out_status);
    return QSET_HEALTH_OK;
}

qset_health_result_t qset_health_take_unsolicited_status(qset_health_t *health,
                                                         uint64_t now_ms,
                                                         qset_health_status_t *out_status)
{
    qset_health_result_t result;

    if (health == 0 || out_status == 0) {
        return QSET_HEALTH_NULL_POINTER;
    }
    if (!health->initialized) {
        return QSET_HEALTH_INVALID_STATE;
    }
    result = advance_time(health, now_ms);
    if (result != QSET_HEALTH_OK) {
        return result;
    }
    if (!status_send_due(health, now_ms)) {
        return QSET_HEALTH_NO_DATA;
    }
    health->status_pending = false;
    health->status_sent = true;
    health->last_status_ms = now_ms;
    fill_status(health, now_ms, out_status);
    return QSET_HEALTH_OK;
}
