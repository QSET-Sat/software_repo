/* Protocol-violation reporter. The rules it follows, and the assumptions
 * still open (R1 to R4), are listed at the top of
 * qset_can_violation_reporter.h. */
#include "qset_can_violation_reporter.h"

#include <stdint.h>

/* R2: the states in which the controller transmits. */
static int bus_is_running(qset_can_controller_state_t state)
{
    return state == QSET_CAN_CONTROLLER_ERROR_ACTIVE ||
           state == QSET_CAN_CONTROLLER_ERROR_WARNING ||
           state == QSET_CAN_CONTROLLER_ERROR_PASSIVE;
}

/* An entry is recent while now - sent_us < one window. A clock that reads
 * earlier than sent_us is treated as recent (R4). */
static int entry_is_recent(const qset_can_violation_entry_t *entry, uint64_t now)
{
    if (entry->used == 0u) {
        return 0;
    }
    if (now < entry->sent_us) {
        return 1;
    }
    return (now - entry->sent_us) < QSET_CAN_VIOLATION_WINDOW_US;
}

qset_can_violation_result_t qset_can_violation_reporter_init(
    qset_can_violation_reporter_t *reporter,
    qset_can_controller_t *controller,
    qset_can_tx_t *tx,
    qset_can_clock_fn_t now_us,
    void *clock_context)
{
    uint32_t i;

    if (reporter == 0 || controller == 0 || tx == 0 || now_us == 0) {
        return QSET_CAN_VIOLATION_NULL_POINTER;
    }
    if (reporter->initialized != 0u || tx->initialized == 0u) {
        return QSET_CAN_VIOLATION_INVALID_STATE;
    }
    /* The suppressed counter and the bus state must come from the same
     * controller the reports are sent on. */
    if (tx->controller != controller) {
        return QSET_CAN_VIOLATION_INVALID_ARGUMENT;
    }

    reporter->controller = controller;
    reporter->tx = tx;
    reporter->now_us = now_us;
    reporter->clock_context = clock_context;
    for (i = 0u; i < QSET_CAN_VIOLATION_GLOBAL_LIMIT; i++) {
        reporter->recent[i].sent_us = 0u;
        reporter->recent[i].offending_id = 0u;
        reporter->recent[i].reason = 0u;
        reporter->recent[i].used = 0u;
    }
    reporter->initialized = 1u;
    return QSET_CAN_VIOLATION_OK;
}

qset_can_violation_result_t qset_can_violation_reporter_report(
    qset_can_violation_reporter_t *reporter,
    const qset_can_protocol_violation_t *report)
{
    qset_can_frame_t frame;
    qset_can_controller_state_t state = QSET_CAN_CONTROLLER_UNINITIALIZED;
    qset_can_driver_result_t driver_result;
    uint64_t now;
    uint32_t i;
    uint32_t recent_count = 0u;
    uint32_t free_index = QSET_CAN_VIOLATION_GLOBAL_LIMIT;
    int same_pair_is_recent = 0;

    if (reporter == 0 || report == 0) {
        return QSET_CAN_VIOLATION_NULL_POINTER;
    }
    if (reporter->initialized == 0u) {
        return QSET_CAN_VIOLATION_INVALID_STATE;
    }

    /* Step 1: encode. The encoder zeroes the unused data bytes and rejects a
     * report that is not a legal protocol-violation message. */
    if (qset_can_encode_protocol_violation(report, &frame) != QSET_CAN_OK) {
        return QSET_CAN_VIOLATION_INVALID_ARGUMENT;
    }

    /* Step 2: never queue while the bus is down (R2). Not a suppression. */
    driver_result = qset_can_controller_get_state(reporter->controller, &state);
    if (driver_result != QSET_CAN_DRIVER_OK) {
        return QSET_CAN_VIOLATION_DRIVER_ERROR;
    }
    if (!bus_is_running(state)) {
        return QSET_CAN_VIOLATION_BUS_UNAVAILABLE;
    }

    /* Step 3: rate limits. One pass over the five entries finds how many are
     * recent, whether this pair is one of them, and a free entry to reuse. */
    now = reporter->now_us(reporter->clock_context);
    for (i = 0u; i < QSET_CAN_VIOLATION_GLOBAL_LIMIT; i++) {
        const qset_can_violation_entry_t *entry = &reporter->recent[i];

        if (entry_is_recent(entry, now)) {
            recent_count++;
            if (entry->reason == report->reason &&
                entry->offending_id == report->offending_id) {
                same_pair_is_recent = 1;
            }
        } else if (free_index == QSET_CAN_VIOLATION_GLOBAL_LIMIT) {
            free_index = i;
        }
    }
    if ((same_pair_is_recent != 0) || (recent_count >= QSET_CAN_VIOLATION_GLOBAL_LIMIT)) {
        /* Cannot fail: init checked that the controller pointer is not null. */
        (void)qset_can_controller_record_suppressed_violation_report(reporter->controller);
        return QSET_CAN_VIOLATION_SUPPRESSED;
    }

    /* Step 4: hand it to the bounded TX scheduler. */
    driver_result = qset_can_tx_enqueue(reporter->tx, &frame);
    if (driver_result == QSET_CAN_DRIVER_QUEUE_FULL) {
        return QSET_CAN_VIOLATION_TX_FULL; /* Scheduler counted it. */
    }
    if (driver_result != QSET_CAN_DRIVER_OK) {
        return QSET_CAN_VIOLATION_DRIVER_ERROR;
    }

    /* Only an accepted report uses up an entry (R3). recent_count < 5, so at
     * least one entry was not recent and free_index is in range. */
    reporter->recent[free_index].sent_us = now;
    reporter->recent[free_index].offending_id = report->offending_id;
    reporter->recent[free_index].reason = report->reason;
    reporter->recent[free_index].used = 1u;
    return QSET_CAN_VIOLATION_OK;
}
