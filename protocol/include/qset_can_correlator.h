#ifndef QSET_CAN_CORRELATOR_H
#define QSET_CAN_CORRELATOR_H

/* Status-request correlator for the OBC. It sends request-status commands,
 * retries them, and matches node-status replies to them. Only the OBC
 * application sends commands, so only OBC firmware uses this module. It does
 * not read QSET_LOCAL_NODE_ID and calls no FreeRTOS functions, so the host
 * tests build it without a kernel.
 *
 * WHERE THE RULES COME FROM (IMPLEMENTATION_DECISIONS.md, "Request
 * correlation and retry", and qset_can_transport.h)
 * - Each destination has its own sequence counter, 1 to 255, wrapping to 1.
 *   Sequence 0 is never sent; in a reply it means unsolicited status.
 * - One outstanding request per destination. Requests to different nodes may
 *   be outstanding at the same time.
 * - Replies match on source node plus sequence.
 * - Nonblocking: a stuck node never blocks communication with other nodes.
 * - 500 ms timeout (provisional). Two retries with the same sequence, three
 *   attempts in total, then the request fails and its slot is cleared.
 * - A failed request is a local OBC communication fault, not a protocol
 *   violation: nothing is sent on the bus for it.
 * - The first matching reply is accepted. Every other reply with a nonzero
 *   sequence is ignored and counted exactly once in the transport
 *   diagnostics: late (it matches the node's last failed request),
 *   duplicate (it matches the node's last answered request), or unexpected
 *   (anything else). A reply to an earlier attempt that arrives while the same
 *   sequence is still outstanding is accepted, not late.
 *
 * HOW IT WORKS
 * Every destination has a slot. qset_can_correlator_start queues attempt 1
 * and marks the slot outstanding. qset_can_correlator_poll, called often from
 * the owning task, checks every outstanding slot: once
 * QSET_CAN_CORRELATOR_TIMEOUT_US has passed since its last attempt it queues
 * the same frame again, or, after the third attempt, fails the request and
 * raises the node's communication fault. qset_can_correlator_handle_status
 * sorts each reply. With T = 500 ms and a request started at t0, attempts
 * are made at t0, t0 + T and t0 + 2T, and the request fails at t0 + 3T.
 *
 * ASSUMPTIONS STILL OPEN (confirm with the team, then record in
 * IMPLEMENTATION_DECISIONS.md)
 * C1. Each attempt's timeout runs from the call that made it (start, or the
 *     poll that retried), which is when its frame is handed to the TX
 *     scheduler; the scheduler does not report when a frame reaches the bus.
 *     A retry is made at the first poll at or after the timeout, so a late
 *     poll delays the remaining attempts instead of bunching them together.
 * C2. Like the violation reporter (R2), no request frame is queued while the
 *     controller is not ERROR_ACTIVE, ERROR_WARNING or ERROR_PASSIVE. If the
 *     first attempt cannot be queued (bus not running, TX queue full, state
 *     unreadable), start fails, nothing becomes outstanding and the sequence
 *     is not used. A retry that cannot be queued still counts as an attempt,
 *     so every request ends within three timeouts of its start.
 * C3. raise_comm_fault is called when a request fails and the node's fault is
 *     not already raised. clear_comm_fault is called when a later request to
 *     that node is answered. Late, duplicate, unexpected and unsolicited
 *     replies do not clear it.
 * C4. "Last failed" and "last answered" mean the node's single most recent
 *     request of that kind. A reply to any older request is unexpected. When
 *     a sequence comes round again after wrapping, its newest outcome replaces
 *     the older one.
 * C5. If the clock ever reads earlier than the current attempt's time, that
 *     attempt's timeout restarts from the new reading, so a clock fault never
 *     causes an early retry and never leaves a request stuck until the clock
 *     catches up.
 *
 * THREADING
 * One task owns the correlator and makes every call; it is also the only
 * task that may record the late/duplicate/unexpected counters. start and poll
 * call qset_can_tx_enqueue, so the TX scheduler's serialization (the lock
 * every producer and the TX task share) must cover those calls. If the RX
 * task owns the correlator, process the frames waiting in the RX queue before
 * each poll, so a reply that has already arrived is matched before its
 * request can time out. Other tasks ask the owner to start requests.
 * Callbacks run inside correlator calls: keep them short, never block, and
 * never call the correlator from one.
 *
 * WIRING IT UP
 * Put the correlator in the OBC's own context struct and give the same
 * context to qset_can_rx_init, as for the violation reporter:
 *
 *   static void obc_on_node_status(void *context,
 *                                  const qset_can_node_status_t *status,
 *                                  uint64_t timestamp_us)
 *   {
 *       obc_services_t *obc = (obc_services_t *)context;
 *
 *       (void)timestamp_us;
 *       switch (qset_can_correlator_handle_status(&obc->correlator, status)) {
 *       case QSET_CAN_CORRELATOR_ACCEPTED:    use the reply;               break;
 *       case QSET_CAN_CORRELATOR_UNSOLICITED: use the state-change status; break;
 *       default:                              ignored and counted;         break;
 *       }
 *   }
 *
 * The fault callbacks raise and clear one recoverable health-manager fault
 * per node, for example with an ID of OBC_COMM_FAULT_BASE + node:
 *
 *   qset_health_raise_fault(&obc->health, OBC_COMM_FAULT_BASE + node,
 *                           QSET_HEALTH_FAULT_RECOVERABLE, now_us / 1000u);
 *   qset_health_clear_fault(&obc->health, OBC_COMM_FAULT_BASE + node,
 *                           now_us / 1000u);
 *
 * The health manager has a single owner too, so forward these to the health
 * task if it is not the task that owns the correlator.
 */

#include "qset_can.h"
#include "qset_can_transport.h"
#include "qset_can_tx.h"

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Time allowed for a reply to each attempt, in microseconds. Provisional;
 * override at build time. */
#ifndef QSET_CAN_CORRELATOR_TIMEOUT_US
#define QSET_CAN_CORRELATOR_TIMEOUT_US UINT64_C(500000)
#endif

/* The first attempt plus two retries with the same sequence. */
#define QSET_CAN_CORRELATOR_MAX_ATTEMPTS 3u

/* Request sequences run 1..255 and wrap back to 1; 0 is never sent. */
#define QSET_CAN_CORRELATOR_FIRST_SEQUENCE 1u
#define QSET_CAN_CORRELATOR_LAST_SEQUENCE 255u

/* Slots are indexed by node ID. Destinations are the registered subsystems,
 * ADCS (0x2) through MPPT (0x6); slots 0 and 1 (the OBC) are unused. Update
 * together with the node registry. */
#define QSET_CAN_CORRELATOR_SLOTS ((uint8_t)QSET_CAN_NODE_MPPT + 1u)

/* Result of every correlator call. Negative values are caller mistakes. */
typedef enum {
    QSET_CAN_CORRELATOR_OK = 0,              /* init or poll done; start: attempt 1
                                                accepted by the TX queue (not yet on
                                                the bus). */
    QSET_CAN_CORRELATOR_ACCEPTED = 1,        /* The reply matched the outstanding
                                                request, which is now complete. */
    QSET_CAN_CORRELATOR_UNSOLICITED = 2,     /* Sequence 0: not a reply to a request.
                                                Not correlated and not counted. */
    QSET_CAN_CORRELATOR_LATE = 3,            /* Ignored; counted in late_responses. */
    QSET_CAN_CORRELATOR_DUPLICATE = 4,       /* Ignored; counted in duplicate_responses. */
    QSET_CAN_CORRELATOR_UNEXPECTED = 5,      /* Ignored; counted in unexpected_sequences. */
    QSET_CAN_CORRELATOR_BUSY = 6,            /* start: a request to this node is
                                                already outstanding. Nothing sent. */
    QSET_CAN_CORRELATOR_BUS_UNAVAILABLE = 7, /* start: bus not running (C2). Nothing
                                                sent. */
    QSET_CAN_CORRELATOR_TX_FULL = 8,         /* start: the TX queue refused the frame;
                                                the scheduler counted it. */
    QSET_CAN_CORRELATOR_DRIVER_ERROR = 9,    /* start: the controller state could not
                                                be read, or the TX queue failed another
                                                way. Nothing sent. */
    QSET_CAN_CORRELATOR_NULL_POINTER = -1,
    QSET_CAN_CORRELATOR_INVALID_ARGUMENT = -2, /* Not a destination node, a callback is
                                                  missing, or tx is bound to a
                                                  different controller. */
    QSET_CAN_CORRELATOR_INVALID_STATE = -3     /* Not initialized, initialized twice, or
                                                  tx not initialized. */
} qset_can_correlator_result_t;

/* Functions the OBC firmware supplies. All three are required. context is the
 * pointer given to qset_can_correlator_init. */
typedef struct {
    /* Monotonic microseconds: on a board the clock the adapter uses for
     * receive timestamps, in host tests a variable the test moves by hand.
     * Must be nonblocking and should never go backwards (C5). */
    uint64_t (*now_us)(void *context);

    /* A request to node failed after its final attempt. Raise this node's
     * local communication fault. Called from qset_can_correlator_poll, only
     * when the fault is not already raised (C3). */
    void (*raise_comm_fault)(void *context, uint8_t node, uint64_t now_us);

    /* node answered a request while its fault was raised. Clear the fault.
     * Called from qset_can_correlator_handle_status (C3). */
    void (*clear_comm_fault)(void *context, uint8_t node, uint64_t now_us);
} qset_can_correlator_callbacks_t;

/* One destination. Private. Sequence 0 means "none" in the last_* fields,
 * because no request ever uses it. */
typedef struct {
    uint64_t attempt_us;   /* When the current attempt was made. */
    uint8_t outstanding;   /* 1 while a request waits for its reply. */
    uint8_t sequence;      /* Sequence of the outstanding request. */
    uint8_t attempts;      /* Attempts made for it so far. */
    uint8_t next_sequence; /* Sequence the next new request will use. */
    uint8_t last_answered; /* Sequence of the last answered request, or 0. */
    uint8_t last_failed;   /* Sequence of the last failed request, or 0. */
    uint8_t comm_fault;    /* 1 while this node's communication fault is raised. */
} qset_can_correlator_slot_t;

/* Statically allocate and zero-initialize this before init. Treat the fields
 * as private. */
typedef struct {
    qset_can_controller_t *controller;
    qset_can_tx_t *tx;
    qset_can_correlator_callbacks_t callbacks;
    void *context;
    qset_can_correlator_slot_t slots[QSET_CAN_CORRELATOR_SLOTS];
    uint8_t initialized;
} qset_can_correlator_t;

/* What the correlator knows about one destination. */
typedef struct {
    uint8_t outstanding;   /* 1 while a request waits for its reply. */
    uint8_t sequence;      /* Its sequence, or 0 when none is outstanding. */
    uint8_t attempts;      /* Attempts made for it, 1..3, or 0 when none. */
    uint8_t next_sequence; /* Sequence the next new request will use, 1..255. */
    uint8_t comm_fault;    /* 1 while this node's communication fault is raised. */
} qset_can_correlator_node_info_t;

/* Sets up the correlator once. tx must already be initialized with
 * qset_can_tx_init and bound to controller; the controller may be initialized
 * and started before or after this call. The callbacks table is copied, so
 * it need not outlive this call; controller, tx and context must outlive the
 * correlator. Every destination starts idle, with no fault and sequence 1.
 * Failure leaves the correlator unchanged. */
qset_can_correlator_result_t qset_can_correlator_init(
    qset_can_correlator_t *correlator,
    qset_can_controller_t *controller,
    qset_can_tx_t *tx,
    const qset_can_correlator_callbacks_t *callbacks,
    void *context);

/* Sends a status request to node (ADCS, COMMS, PAYLOAD, BATT or MPPT) using
 * that node's next sequence, which then advances (255 wraps to 1). OK means
 * attempt 1 was accepted by the TX queue and the request is outstanding.
 * BUSY, BUS_UNAVAILABLE, TX_FULL and DRIVER_ERROR send nothing, start no
 * request and leave the sequence unused (C2). Nonblocking. */
qset_can_correlator_result_t qset_can_correlator_start(qset_can_correlator_t *correlator,
                                                       uint8_t node);

/* Handles timeouts for every outstanding request: queues the next attempt
 * with the same sequence, or, after the final attempt, fails the request,
 * clears its slot, and raises the node's communication fault (C1 to C3).
 * Each destination advances at most one step per call. Reads the clock once.
 * Call often, well inside the timeout (for example every 10 ms). Returns OK
 * unless the arguments are bad. Nonblocking. */
qset_can_correlator_result_t qset_can_correlator_poll(qset_can_correlator_t *correlator);

/* Sorts one decoded node-status message from the RX path (call it from the
 * on_node_status handler). Returns ACCEPTED, UNSOLICITED, LATE, DUPLICATE or
 * UNEXPECTED as described above; the last three are counted in the transport
 * diagnostics. INVALID_ARGUMENT, with nothing counted, if source_node is not
 * a destination node. Never sends anything. */
qset_can_correlator_result_t qset_can_correlator_handle_status(
    qset_can_correlator_t *correlator,
    const qset_can_node_status_t *status);

/* Copies what the correlator knows about one destination node.
 * INVALID_ARGUMENT if node is not a destination. Changes nothing. */
qset_can_correlator_result_t qset_can_correlator_get_node(
    const qset_can_correlator_t *correlator,
    uint8_t node,
    qset_can_correlator_node_info_t *out_info);

#ifdef __cplusplus
}
#endif

#endif
