#ifndef QSET_CAN_VIOLATION_REPORTER_H
#define QSET_CAN_VIOLATION_REPORTER_H

/* Protocol-violation reporter. The RX path (qset_can_rx.h) decides whether
 * this node owns a protocol error and hands each owned report to its
 * report_violation handler. That handler calls qset_can_violation_reporter_report,
 * which, in order:
 *   1. encodes the report (error index 0 from this node)
 *   2. drops it if the bus is not running, so nothing piles up during bus-off
 *   3. applies the rate limits, counting every report it skips
 *   4. hands the frame to the bounded TX scheduler (qset_can_tx.h)
 * The same code runs on every node. It runs inside the FreeRTOS firmware
 * (called from the RX task), but calls no FreeRTOS functions itself, so the
 * host tests can build it without a kernel. It does not read
 * QSET_LOCAL_NODE_ID: the source node comes from the report itself.
 *
 * WHERE THE RULES COME FROM (IMPLEMENTATION_DECISIONS.md, "Protocol-error
 * ownership and authorization")
 * - One report per reason/offending-ID pair per second.
 * - At most five reports per second per node, across all pairs.
 * - Suppressed counts remain diagnostic data: every report skipped by either
 *   limit calls qset_can_controller_record_suppressed_violation_report once.
 * - Errors are not queued without bound while the bus is unavailable.
 * - Reports lost to bus-off or a full TX queue are not counted as suppressed
 *   (FREERTOS_DESIGN.md). A full TX queue is counted by the scheduler itself
 *   as tx_queue_full_failures.
 *
 * HOW THE LIMITS WORK
 * The reporter remembers the last five reports it actually sent (reason,
 * offending ID, send time). A remembered report is "recent" while
 * now - sent_us < QSET_CAN_VIOLATION_WINDOW_US. A new report is skipped if a
 * recent one has the same reason and offending ID, or if all five are recent.
 * Five entries are enough for both rules: the global limit means no more than
 * five reports can be recent at once, so any pair not in the table was not
 * sent in the last second.
 *
 * ASSUMPTIONS STILL OPEN (confirm with the team, then record in
 * IMPLEMENTATION_DECISIONS.md)
 * R1. The one-second limits use a sliding window, not fixed one-second
 *     buckets. Fixed buckets would allow ten reports in a few milliseconds
 *     around a bucket boundary.
 * R2. "Bus unavailable" means any controller state other than ERROR_ACTIVE,
 *     ERROR_WARNING, or ERROR_PASSIVE (the states in which the controller
 *     transmits). A report raised then is dropped, not queued, and not
 *     counted as suppressed. If the state cannot be read, the report is also
 *     dropped.
 * R3. Only a report the TX scheduler accepts uses up a rate-limit entry. A
 *     dropped or refused report does not stop the same pair being reported
 *     as soon as the bus or queue allows.
 * R4. If the clock ever reads earlier than a remembered send time, that entry
 *     is treated as recent, so a clock fault suppresses reports rather than
 *     flooding the bus.
 *
 * THREADING
 * Call qset_can_violation_reporter_report from one task only (normally the RX
 * task, through the report_violation handler). It calls qset_can_tx_enqueue,
 * so the caller's TX-scheduler serialization (the lock every producer and the
 * TX task share) must cover the whole call.
 *
 * WIRING IT TO THE RX PATH
 * qset_can_rx_init takes one context pointer for every handler, so put the
 * reporter inside the node's own context struct and forward to it:
 *
 *   static void node_report_violation(void *context,
 *                                     const qset_can_protocol_violation_t *report)
 *   {
 *       node_services_t *node = (node_services_t *)context;
 *
 *       (void)qset_can_violation_reporter_report(&node->reporter, report);
 *   }
 */

#include "qset_can.h"
#include "qset_can_transport.h"
#include "qset_can_tx.h"

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Length of both rate-limit windows, in microseconds (one second). */
#define QSET_CAN_VIOLATION_WINDOW_US UINT64_C(1000000)

/* Most reports one node may send in any one window. */
#define QSET_CAN_VIOLATION_GLOBAL_LIMIT 5u

/* Returns monotonic microseconds. On a board this is the same clock the
 * adapter uses for receive timestamps; in host tests it is a variable the
 * test moves by hand. Must be nonblocking and must never go backwards. */
typedef uint64_t (*qset_can_clock_fn_t)(void *context);

/* Result of every reporter call. Negative values are caller mistakes. */
typedef enum {
    QSET_CAN_VIOLATION_OK = 0,              /* Init done, or report accepted by
                                               the TX queue (not yet on the
                                               bus). */
    QSET_CAN_VIOLATION_SUPPRESSED = 1,      /* Skipped by a rate limit; counted
                                               in suppressed_violation_reports. */
    QSET_CAN_VIOLATION_BUS_UNAVAILABLE = 2, /* Bus not running (R2); dropped,
                                               not counted as suppressed. */
    QSET_CAN_VIOLATION_TX_FULL = 3,         /* TX queue refused it; the
                                               scheduler counted it. */
    QSET_CAN_VIOLATION_DRIVER_ERROR = 4,    /* Controller state could not be
                                               read, or the TX queue failed
                                               another way; dropped. */
    QSET_CAN_VIOLATION_NULL_POINTER = -1,
    QSET_CAN_VIOLATION_INVALID_ARGUMENT = -2, /* Report cannot be encoded, or
                                                 tx is bound to a different
                                                 controller. */
    QSET_CAN_VIOLATION_INVALID_STATE = -3     /* Not initialized, initialized
                                                 twice, or tx not initialized. */
} qset_can_violation_result_t;

/* One remembered report. Private. A separate used flag is needed because
 * zero is a valid timestamp. */
typedef struct {
    uint64_t sent_us;
    uint16_t offending_id;
    uint8_t reason;
    uint8_t used;
} qset_can_violation_entry_t;

/* Statically allocate and zero-initialize this before init. Treat the fields
 * as private. */
typedef struct {
    qset_can_controller_t *controller;
    qset_can_tx_t *tx;
    qset_can_clock_fn_t now_us;
    void *clock_context;
    qset_can_violation_entry_t recent[QSET_CAN_VIOLATION_GLOBAL_LIMIT];
    uint8_t initialized;
} qset_can_violation_reporter_t;

/* Sets up the reporter once. tx must already be initialized with
 * qset_can_tx_init and bound to controller; controller may be initialized
 * and started before or after this call. All pointers must outlive the
 * reporter. Failure leaves the reporter unchanged. */
qset_can_violation_result_t qset_can_violation_reporter_init(
    qset_can_violation_reporter_t *reporter,
    qset_can_controller_t *controller,
    qset_can_tx_t *tx,
    qset_can_clock_fn_t now_us,
    void *clock_context);

/* Reports one protocol violation this node owns, following the steps and
 * rules at the top of this file. report->source_node must be this node. A
 * report that cannot be encoded (for example reason 0) returns
 * INVALID_ARGUMENT and changes nothing. Nonblocking; never loops waiting. */
qset_can_violation_result_t qset_can_violation_reporter_report(
    qset_can_violation_reporter_t *reporter,
    const qset_can_protocol_violation_t *report);

#ifdef __cplusplus
}
#endif

#endif
