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
 * Watchdog: this module never touches watchdog hardware. It only answers
 * whether the watchdog may be serviced (qset_health_watchdog_may_service);
 * platform code does the servicing.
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

/* Capacity of the task-liveness table. Override at build time. */
#ifndef QSET_HEALTH_MAX_TASKS
#define QSET_HEALTH_MAX_TASKS 8u
#endif

/* A cleared fault stays counted until it has been clear this long.
 * Provisional (deferred decision 10); override at build time. */
#ifndef QSET_HEALTH_FAULT_CLEAR_STABILITY_MS
#define QSET_HEALTH_FAULT_CLEAR_STABILITY_MS 5000u
#endif

/* The active-fault count saturates here. 0xFF is the wire value for
 * "unavailable" and is never produced by this module. */
#define QSET_HEALTH_ACTIVE_FAULT_COUNT_MAX 254u

/* Minimum time between unsolicited status reports. State changes inside the
 * gap are coalesced into one report of the latest state. Provisional;
 * override at build time. */
#ifndef QSET_HEALTH_STATUS_MIN_GAP_MS
#define QSET_HEALTH_STATUS_MIN_GAP_MS 200u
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
    /* Cleared by the reporter, still counted until stable. */
    bool clearing;
    uint16_t id;
    uint64_t clear_since_ms;
} qset_health_fault_slot_t;

/* One registered task. */
typedef struct {
    bool in_use;
    /* Critical tasks gate the watchdog. */
    bool critical;
    /* Overdue at the last tick; counted as an active fault. */
    bool stalled;
    /* Checking in again after a stall, still counted until stable. */
    bool clearing;
    uint32_t timeout_ms;
    uint64_t last_checkin_ms;
    uint64_t clear_since_ms;
} qset_health_task_slot_t;

/* Snapshot for node-status telemetry. The caller adds the sequence (0 for
 * unsolicited) and encodes it with the node-status codec. */
typedef struct {
    qset_can_node_state_t state;
    /* Whole seconds since reset, wrapping modulo 2^32. */
    uint32_t uptime_s;
    /* Distinct active faults, 0..254. */
    uint8_t active_fault_count;
} qset_health_status_t;

/* Inputs to the pure state-transition rule, qset_health_next_state. */
typedef struct {
    qset_can_node_state_t current;
    bool initialization_complete;
    bool stop_requested;
    bool safe_latched;
    /* The active-fault count is nonzero. */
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
    uint8_t active_fault_count;
    uint64_t start_ms;
    uint64_t last_now_ms;
    uint64_t next_heartbeat_ms;
    /* The state changed since the last unsolicited status was taken. */
    bool status_pending;
    bool status_sent;
    uint64_t last_status_ms;
    bool initialization_complete;
    bool stop_requested;
    bool safe_latched;
    qset_health_safe_entry_fn_t safe_entry;
    void *safe_context;
    qset_health_peer_t peers[QSET_HEALTH_PEER_SLOTS];
    qset_health_fault_slot_t faults[QSET_HEALTH_MAX_FAULTS];
    qset_health_task_slot_t tasks[QSET_HEALTH_MAX_TASKS];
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
 * 4. Degraded while the active-fault count is nonzero.
 * 5. Nominal otherwise.
 * Returns Starting for a null pointer. */
qset_can_node_state_t qset_health_next_state(const qset_health_transition_inputs_t *inputs);

/* Uptime for node-status telemetry: whole seconds since processor/application
 * reset, from the same monotonic millisecond clock passed to every call. It
 * counts from reset, not from init, and wraps modulo 2^32 with no invalid
 * value. Wall-clock changes cannot affect it. INVALID_ARGUMENT if now_ms is
 * earlier than a previous call; INVALID_STATE before init. Does not change
 * the handle. */
qset_health_result_t qset_health_get_uptime(const qset_health_t *health,
                                            uint64_t now_ms,
                                            uint32_t *out_uptime_s);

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

/* Leaves Safe. Valid only in Safe with no critical fault counted, including
 * one cleared but not yet stable; otherwise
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

/* Evaluates, at now_ms and in this order: missing and recovered monitored
 * nodes, stalled and recovered tasks, cleared faults that have become stable,
 * the active-fault count, and the node state. Call periodically from the health task, well inside the
 * heartbeat period. Reports take effect on the count and state only here.
 *
 * Active-fault count: the number of distinct currently active faults, not
 * occurrences. Each registry fault counts once however often it is raised,
 * each missing monitored node counts once, and each stalled task counts once.
 * A task that checks in again after a stall leaves the count once it has
 * kept checking in for QSET_HEALTH_FAULT_CLEAR_STABILITY_MS. A cleared fault leaves the
 * count once it has been clear for QSET_HEALTH_FAULT_CLEAR_STABILITY_MS; a
 * missing node leaves it when it recovers (its stability requirement is the
 * recovery heartbeats). The count saturates at 254.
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
 * that raising it as critical makes it critical (it never becomes
 * recoverable again while active), and raising a fault that is clearing
 * cancels the clear. A critical raise latches Safe.
 * FULL when the registry has no free slot: the fault is not recorded and the
 * refusal is counted, but a critical raise still latches Safe.
 * INVALID_ARGUMENT for an unknown severity or a time earlier than a previous
 * call; INVALID_STATE before init. A rejected call changes nothing. */
qset_health_result_t qset_health_raise_fault(qset_health_t *health,
                                             uint16_t id,
                                             qset_health_fault_severity_t severity,
                                             uint64_t now_ms);

/* Clears fault id. It stays active and counted, and keeps its registry slot,
 * until it has been clear for QSET_HEALTH_FAULT_CLEAR_STABILITY_MS with no
 * new raise; qset_health_tick then removes it. Clearing a fault that is
 * already clearing keeps the original clear time. Clearing a fault that is
 * not active returns OK and changes nothing. Clearing a critical fault does
 * not leave Safe; see qset_health_request_exit_safe. INVALID_ARGUMENT if now_ms is earlier than
 * a previous call; INVALID_STATE before init. */
qset_health_result_t qset_health_clear_fault(qset_health_t *health,
                                             uint16_t id,
                                             uint64_t now_ms);

/* Whether fault id is active: raised, or cleared but not yet stable.
 * INVALID_STATE before init. */
qset_health_result_t qset_health_is_fault_active(const qset_health_t *health,
                                                 uint16_t id,
                                                 bool *out_active);

/* Registers a task that must check in at least every timeout_ms. Its first
 * deadline counts from now_ms. Critical tasks gate the watchdog. A task more
 * than timeout_ms late is stalled: at the next tick it is counted as an
 * active fault, which makes Nominal Degraded. Writes the task's ID, used for
 * check-ins. INVALID_ARGUMENT for a zero timeout or a time earlier than a
 * previous call; FULL when QSET_HEALTH_MAX_TASKS are registered;
 * INVALID_STATE before init. A rejected call changes nothing. */
qset_health_result_t qset_health_register_task(qset_health_t *health,
                                               uint32_t timeout_ms,
                                               bool critical,
                                               uint64_t now_ms,
                                               uint8_t *out_task_id);

/* Records that task_id is alive at now_ms. INVALID_ARGUMENT for an
 * unregistered task_id or a time earlier than a previous call; INVALID_STATE
 * before init. */
qset_health_result_t qset_health_task_checkin(qset_health_t *health,
                                              uint8_t task_id,
                                              uint64_t now_ms);

/* Whether the hardware watchdog may be serviced at now_ms: true only when
 * every registered critical task has checked in within its timeout.
 * Evaluated live at now_ms, not at the last tick, so a stalled critical task
 * stops servicing at once and a check-in restores it at once. Noncritical
 * tasks never block it. True when no critical task is registered. False for
 * a null or uninitialized handle or a time earlier than a previous call.
 * Does not change the handle. */
bool qset_health_watchdog_may_service(const qset_health_t *health, uint64_t now_ms);

/* Status snapshot at now_ms: the state and active-fault count as of the last
 * tick, and the uptime at now_ms. For answering status requests.
 * INVALID_ARGUMENT if now_ms is earlier than a previous call; INVALID_STATE
 * before init. Does not change the handle. */
qset_health_result_t qset_health_get_status(const qset_health_t *health,
                                            uint64_t now_ms,
                                            qset_health_status_t *out_status);

/* OK with a snapshot when an unsolicited status (sequence 0) should be sent,
 * NO_DATA otherwise; out_status is written only on OK. One becomes pending
 * when a tick changes the node state; taking it clears it.
 * Coalescing: a pending status is sent at once if none was sent in the last
 * QSET_HEALTH_STATUS_MIN_GAP_MS, otherwise it waits until the gap has passed.
 * Every change before it is sent is coalesced into one status with the latest
 * state, including when the state has changed back. The initial Starting state and fault-count changes without
 * a state change do not make one due. INVALID_ARGUMENT if now_ms is earlier
 * than a previous call; INVALID_STATE before init. */
qset_health_result_t qset_health_take_unsolicited_status(qset_health_t *health,
                                                         uint64_t now_ms,
                                                         qset_health_status_t *out_status);

/* Active-fault count as of the last tick, 0..254, for status telemetry.
 * INVALID_STATE before init. */
qset_health_result_t qset_health_get_active_fault_count(const qset_health_t *health,
                                                        uint8_t *out_count);

/* Number of raises refused because the registry was full. Saturates at
 * UINT32_MAX. INVALID_STATE before init. */
qset_health_result_t qset_health_get_fault_registry_full(const qset_health_t *health,
                                                         uint32_t *out_count);

#ifdef __cplusplus
}
#endif

#endif
