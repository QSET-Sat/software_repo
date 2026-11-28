#ifndef QSET_HEALTH_H
#define QSET_HEALTH_H

/* Portable node health manager. Allocation-free, nonblocking, and free of
 * RTOS and hardware calls. Time is passed in by the caller as monotonic
 * milliseconds since processor/application reset and must never go
 * backwards. The module never builds CAN frames; the caller encodes and
 * sends them with the qset_can_* codecs and transport.
 *
 * One health-manager task owns the handle; callers serialize all access. */

#include "qset_can.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Every node sends a heartbeat once per second. */
#define QSET_HEALTH_HEARTBEAT_PERIOD_MS 1000u

typedef enum {
    QSET_HEALTH_OK = 0,
    QSET_HEALTH_NULL_POINTER = -1,
    QSET_HEALTH_INVALID_ARGUMENT = -2,
    QSET_HEALTH_INVALID_STATE = -3,
    QSET_HEALTH_NO_DATA = -4
} qset_health_result_t;

/* Statically allocate and zero-initialize this handle, then call init.
 * Fields are private to qset_health.c. */
typedef struct {
    bool initialized;
    qset_can_node_state_t state;
    uint64_t last_now_ms;
    uint64_t next_heartbeat_ms;
} qset_health_t;

/* Initializes a zeroed handle at now_ms, normally right after successful CAN
 * initialization. The node starts in Starting and the first heartbeat is due
 * immediately. INVALID_STATE if already initialized. */
qset_health_result_t qset_health_init(qset_health_t *health, uint64_t now_ms);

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

#ifdef __cplusplus
}
#endif

#endif
