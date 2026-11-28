#ifndef QSET_HEALTH_H
#define QSET_HEALTH_H

/* Portable node health manager. Allocation-free, nonblocking, and free of
 * RTOS and hardware calls. Time is passed in by the caller as monotonic
 * milliseconds since processor/application reset and must never go
 * backwards. The module never builds CAN frames; the caller encodes and
 * sends them with the qset_can_* codecs and transport.
 *
 * Central ownership: the handle is the single owner of this node's published
 * state and its active-fault registry. Nothing outside this module writes
 * either one; other code reports events (faults, heartbeats, ...) through
 * these calls and reads the results back.
 *
 * One health-manager task owns the handle; callers serialize all access.
 * Reports from other tasks are forwarded to the health task, for example
 * through a queue, or wrapped in the caller's own lock. */

#include "qset_can.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Every node sends a heartbeat once per second. */
#define QSET_HEALTH_HEARTBEAT_PERIOD_MS 1000u

/* A monitored node is missing once more than this many heartbeat periods
 * pass without a heartbeat from it. */
#define QSET_HEALTH_MISSED_HEARTBEATS 3u

/* No monitored node is declared missing until this long after init. */
#define QSET_HEALTH_STARTUP_GRACE_MS 10000u

/* Capacity of the active-fault registry. Override at build time. */
#ifndef QSET_HEALTH_MAX_FAULTS
#define QSET_HEALTH_MAX_FAULTS 32u
#endif

/* Heartbeats a missing node must send, without timing out again, before it
 * counts as present. Provisional (deferred decision 9); override at build
 * time. */
#ifndef QSET_HEALTH_RECOVERY_HEARTBEATS
#define QSET_HEALTH_RECOVERY_HEARTBEATS 3u
#endif

typedef enum {
    QSET_HEALTH_OK = 0,
    QSET_HEALTH_NULL_POINTER = -1,
    QSET_HEALTH_INVALID_ARGUMENT = -2,
    QSET_HEALTH_INVALID_STATE = -3,
    QSET_HEALTH_NO_DATA = -4,
    QSET_HEALTH_FULL = -5
} qset_health_result_t;

typedef enum {
    /* Recoverable capability loss: Nominal becomes Degraded. */
    QSET_HEALTH_FAULT_RECOVERABLE = 0,
    /* Locally detected critical fault: Safe from any state but Stopping. */
    QSET_HEALTH_FAULT_CRITICAL = 1
} qset_health_fault_severity_t;

/* One active fault. Fault IDs are assigned by the firmware; every uint16_t
 * value is allowed. */
typedef struct {
    bool in_use;
    bool critical;
    uint16_t id;
} qset_health_fault_slot_t;

/* Inputs to the pure state-transition rule, qset_health_next_state. */
typedef struct {
    qset_can_node_state_t current;
    bool initialization_complete;
    bool stop_requested;
    bool safe_latched;
    /* Any active fault or missing monitored node. */
    bool any_active_fault;
} qset_health_transition_inputs_t;

/* Subsystem-specific Safe action; see qset_health_set_safe_entry. */
typedef void (*qset_health_safe_entry_fn_t)(void *context);

/* What this node knows about one peer it monitors. */
typedef struct {
    bool monitored;
    /* False until the first heartbeat; last_state and last_heard_ms are
     * meaningful only when true. */
    bool heard;
    qset_can_node_state_t last_state;
    uint64_t last_heard_ms;
    /* Declared missing by qset_health_tick. */
    bool missing;
    /* While missing: heartbeats received since the node last timed out. */
    uint8_t recovery_heartbeats;
} qset_health_peer_t;

/* Indexed by node ID; index 0 is unused. */
#define QSET_HEALTH_PEER_SLOTS ((uint8_t)QSET_CAN_NODE_MPPT + 1u)

/* Statically allocate and zero-initialize this handle, then call init.
 * Fields are private to qset_health.c. */
typedef struct {
    bool initialized;
    uint8_t local_node;
    qset_can_node_state_t state;
    uint64_t start_ms;
    uint64_t last_now_ms;
    uint64_t next_heartbeat_ms;
    bool initialization_complete;
    bool stop_requested;
    bool safe_latched;
    qset_health_safe_entry_fn_t safe_entry;
    void *safe_context;
    qset_health_peer_t peers[QSET_HEALTH_PEER_SLOTS];
    qset_health_fault_slot_t faults[QSET_HEALTH_MAX_FAULTS];
    /* Raises refused because the registry was full; saturates. */
    uint32_t fault_registry_full;
} qset_health_t;

/* Initializes a zeroed handle for local_node at now_ms, normally right after
 * successful CAN initialization. The node starts in Starting and the first
 * heartbeat is due immediately. When local_node is the OBC, every other
 * registered node (every subsystem) is monitored; any other local_node
 * monitors only the OBC. INVALID_ARGUMENT for an
 * unregistered local_node; INVALID_STATE if already initialized. */
qset_health_result_t qset_health_init(qset_health_t *health,
                                      uint8_t local_node,
                                      uint64_t now_ms);

/* The pure transition rule applied by qset_health_tick. In priority order:
 * 1. Stopping is terminal; a stop request enters it from any state.
 * 2. Safe while latched by a critical fault, from any other state.
 * 3. Starting until required initialization completes.
 * 4. Degraded while any fault is active or a monitored node is missing.
 * 5. Nominal otherwise.
 * Returns Starting for a null pointer. */
qset_can_node_state_t qset_health_next_state(const qset_health_transition_inputs_t *inputs);

/* Current node state. INVALID_STATE before init. */
qset_health_result_t qset_health_get_state(const qset_health_t *health,
                                           qset_can_node_state_t *out_state);

/* OK with the state to send when this node's heartbeat is due at now_ms,
 * NO_DATA otherwise; out_state is written only on OK. Each OK
 * consumes one slot, so polling more often than once per period still yields
 * exactly one heartbeat per second. If the caller is late by one or more
 * periods, it gets one heartbeat and the schedule skips the missed slots,
 * keeping its original phase instead of sending a burst. INVALID_STATE before
 * init; INVALID_ARGUMENT if now_ms is earlier than a previous call. */
qset_health_result_t qset_health_take_heartbeat(qset_health_t *health,
                                                uint64_t now_ms,
                                                qset_can_node_state_t *out_state);

/* Whether this node monitors node. INVALID_ARGUMENT for an unregistered
 * node; INVALID_STATE before init. */
qset_health_result_t qset_health_is_monitored(const qset_health_t *health,
                                              uint8_t node,
                                              bool *out_monitored);

/* Records a valid decoded heartbeat from source_node. Heartbeats from
 * registered nodes this node does not monitor, including itself, are ignored
 * and return OK. INVALID_ARGUMENT for an unregistered source, an invalid
 * state, or a time earlier than a previous call; a rejected call changes
 * nothing. INVALID_STATE before init. */
qset_health_result_t qset_health_heartbeat_received(qset_health_t *health,
                                                    uint8_t source_node,
                                                    qset_can_node_state_t state,
                                                    uint64_t now_ms);

/* Reports that required initialization succeeded. Starting is left at the
 * next tick. INVALID_STATE before init. */
qset_health_result_t qset_health_initialization_complete(qset_health_t *health);

/* Reports an imminent controlled reset or shutdown. Stopping is entered at
 * the next tick and is never left. INVALID_STATE before init. */
qset_health_result_t qset_health_request_stopping(qset_health_t *health);

/* Leaves Safe. Valid only in Safe with no critical fault active; otherwise
 * INVALID_STATE and nothing changes. The next tick re-evaluates the state.
 * Nothing calls this in version 1: Safe is left by reset. A future command or
 * automatic policy may call it. */
qset_health_result_t qset_health_request_exit_safe(qset_health_t *health);

/* Installs the subsystem's Safe-entry action, or removes it with fn null.
 * Exact Safe behavior is subsystem-specific and deferred, so this module only
 * calls fn(context) once from qset_health_tick each time the node enters
 * Safe. fn must not block and must not call back into this module.
 * INVALID_STATE before init. */
qset_health_result_t qset_health_set_safe_entry(qset_health_t *health,
                                                qset_health_safe_entry_fn_t fn,
                                                void *context);

/* Evaluates missing and recovered monitored nodes, then the node state, at
 * now_ms. Call periodically from the health task, well inside the heartbeat
 * period. Reports take effect on the state only here.
 * - Before QSET_HEALTH_STARTUP_GRACE_MS has passed since init, no node is
 *   declared missing. From then on the rules below apply, so a node silent
 *   through the whole grace period is missing as soon as it ends.
 * - A present node becomes missing when more than QSET_HEALTH_MISSED_HEARTBEATS
 *   periods have passed since its last heartbeat, or since init if it has
 *   never been heard.
 * - A missing node becomes present once it has sent
 *   QSET_HEALTH_RECOVERY_HEARTBEATS heartbeats with no gap longer than that
 *   timeout; a longer gap restarts the count.
 * INVALID_ARGUMENT if now_ms is earlier than a previous call; INVALID_STATE
 * before init. */
qset_health_result_t qset_health_tick(qset_health_t *health, uint64_t now_ms);

/* Copies what is known about a monitored peer. INVALID_ARGUMENT for a node
 * this node does not monitor; INVALID_STATE before init. */
qset_health_result_t qset_health_get_peer(const qset_health_t *health,
                                          uint8_t node,
                                          qset_health_peer_t *out_peer);

/* Raises fault id. Raising an already active fault changes nothing, except
 * that raising it as critical makes it critical; it never becomes
 * recoverable again while active. A critical raise latches Safe.
 * FULL when the registry has no free slot: the fault is not recorded and the
 * refusal is counted, but a critical raise still latches Safe.
 * INVALID_ARGUMENT for an unknown severity or a time earlier than a previous
 * call; INVALID_STATE before init. A rejected call changes nothing. */
qset_health_result_t qset_health_raise_fault(qset_health_t *health,
                                             uint16_t id,
                                             qset_health_fault_severity_t severity,
                                             uint64_t now_ms);

/* Clears fault id and frees its slot. Clearing a fault that is not active
 * returns OK and changes nothing. Clearing a critical fault does not leave
 * Safe; see qset_health_request_exit_safe. INVALID_ARGUMENT if now_ms is earlier than
 * a previous call; INVALID_STATE before init. */
qset_health_result_t qset_health_clear_fault(qset_health_t *health,
                                             uint16_t id,
                                             uint64_t now_ms);

/* Whether fault id is active. INVALID_STATE before init. */
qset_health_result_t qset_health_is_fault_active(const qset_health_t *health,
                                                 uint16_t id,
                                                 bool *out_active);

/* Number of raises refused because the registry was full. Saturates at
 * UINT32_MAX. INVALID_STATE before init. */
qset_health_result_t qset_health_get_fault_registry_full(const qset_health_t *health,
                                                         uint32_t *out_count);

#ifdef __cplusplus
}
#endif

#endif
