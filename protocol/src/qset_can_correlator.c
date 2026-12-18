/* Status-request correlator for the OBC. The rules it follows, and the
 * assumptions still open (C1 to C5), are listed at the top of
 * qset_can_correlator.h. */
#include "qset_can_correlator.h"

#include <stdint.h>

_Static_assert(QSET_CAN_CORRELATOR_TIMEOUT_US > 0u, "the reply timeout must be positive");
_Static_assert(QSET_CAN_CORRELATOR_MAX_ATTEMPTS >= 1u && QSET_CAN_CORRELATOR_MAX_ATTEMPTS <= 255u,
               "attempts are counted in a uint8_t");
_Static_assert(QSET_CAN_NODE_OBC == 1 && QSET_CAN_NODE_ADCS == 2 && QSET_CAN_NODE_MPPT == 6,
               "destinations are ADCS..MPPT; update the slot range with the registry");

/* Every registered node except the OBC, which sends the requests. */
static int is_destination(uint8_t node)
{
    return node >= (uint8_t)QSET_CAN_NODE_ADCS && node <= (uint8_t)QSET_CAN_NODE_MPPT;
}

/* C2: the states in which the controller transmits. */
static int bus_is_running(qset_can_controller_state_t state)
{
    return state == QSET_CAN_CONTROLLER_ERROR_ACTIVE ||
           state == QSET_CAN_CONTROLLER_ERROR_WARNING ||
           state == QSET_CAN_CONTROLLER_ERROR_PASSIVE;
}

/* 1, 2, ..., 255, then back to 1. Never 0. */
static uint8_t sequence_after(uint8_t sequence)
{
    if (sequence >= QSET_CAN_CORRELATOR_LAST_SEQUENCE) {
        return (uint8_t)QSET_CAN_CORRELATOR_FIRST_SEQUENCE;
    }
    return (uint8_t)(sequence + 1u);
}

/* Encodes one request-status command and hands it to the TX scheduler,
 * unless the bus is not running (C2). Changes no correlator state. */
static qset_can_correlator_result_t send_request(qset_can_correlator_t *correlator,
                                                 uint8_t node,
                                                 uint8_t sequence)
{
    const qset_can_request_status_t message = {
        .destination_node = node,
        .sequence = sequence,
    };
    qset_can_frame_t frame;
    qset_can_controller_state_t state = QSET_CAN_CONTROLLER_UNINITIALIZED;
    qset_can_driver_result_t driver_result;

    /* The encoder zeroes the unused data bytes. It cannot fail for a
     * destination node and a nonzero sequence; checked anyway. */
    if (qset_can_encode_request_status(&message, &frame) != QSET_CAN_OK) {
        return QSET_CAN_CORRELATOR_INVALID_ARGUMENT;
    }
    driver_result = qset_can_controller_get_state(correlator->controller, &state);
    if (driver_result != QSET_CAN_DRIVER_OK) {
        return QSET_CAN_CORRELATOR_DRIVER_ERROR;
    }
    if (!bus_is_running(state)) {
        return QSET_CAN_CORRELATOR_BUS_UNAVAILABLE;
    }
    driver_result = qset_can_tx_enqueue(correlator->tx, &frame);
    if (driver_result == QSET_CAN_DRIVER_QUEUE_FULL) {
        return QSET_CAN_CORRELATOR_TX_FULL; /* The scheduler counted it. */
    }
    if (driver_result != QSET_CAN_DRIVER_OK) {
        return QSET_CAN_CORRELATOR_DRIVER_ERROR;
    }
    return QSET_CAN_CORRELATOR_OK;
}

/* The final attempt timed out: free the slot, remember the sequence so later
 * replies to it count as late, and raise the node's fault once (C3). */
static void fail_request(qset_can_correlator_t *correlator,
                         qset_can_correlator_slot_t *slot,
                         uint8_t node,
                         uint64_t now_us)
{
    slot->last_failed = slot->sequence;
    if (slot->last_answered == slot->sequence) {
        slot->last_answered = 0u; /* Older use of the same sequence (C4). */
    }
    slot->outstanding = 0u;
    slot->sequence = 0u;
    slot->attempts = 0u;
    if (slot->comm_fault == 0u) {
        slot->comm_fault = 1u;
        correlator->callbacks.raise_comm_fault(correlator->context, node, now_us);
    }
}

/* The outstanding request was answered: free the slot, remember the sequence
 * so later replies to it count as duplicates, and clear the fault (C3). */
static void complete_request(qset_can_correlator_t *correlator,
                             qset_can_correlator_slot_t *slot,
                             uint8_t node)
{
    slot->last_answered = slot->sequence;
    if (slot->last_failed == slot->sequence) {
        slot->last_failed = 0u; /* Older use of the same sequence (C4). */
    }
    slot->outstanding = 0u;
    slot->sequence = 0u;
    slot->attempts = 0u;
    if (slot->comm_fault != 0u) {
        slot->comm_fault = 0u;
        correlator->callbacks.clear_comm_fault(
            correlator->context, node, correlator->callbacks.now_us(correlator->context));
    }
}

/* A reply that is not accepted is counted exactly once (C4). The sequence is
 * nonzero, so it can never equal a "none" (0) record. */
static qset_can_correlator_result_t count_ignored(qset_can_correlator_t *correlator,
                                                  const qset_can_correlator_slot_t *slot,
                                                  uint8_t sequence)
{
    /* The record_* calls cannot fail: init checked the controller pointer. */
    if (sequence == slot->last_failed) {
        (void)qset_can_controller_record_late_response(correlator->controller);
        return QSET_CAN_CORRELATOR_LATE;
    }
    if (sequence == slot->last_answered) {
        (void)qset_can_controller_record_duplicate_response(correlator->controller);
        return QSET_CAN_CORRELATOR_DUPLICATE;
    }
    (void)qset_can_controller_record_unexpected_sequence(correlator->controller);
    return QSET_CAN_CORRELATOR_UNEXPECTED;
}

/* One poll step for one outstanding request. */
static void check_timeout(qset_can_correlator_t *correlator,
                          qset_can_correlator_slot_t *slot,
                          uint8_t node,
                          uint64_t now_us)
{
    if (now_us < slot->attempt_us) {
        slot->attempt_us = now_us; /* The clock went backwards (C5). */
        return;
    }
    if (now_us - slot->attempt_us < QSET_CAN_CORRELATOR_TIMEOUT_US) {
        return;
    }
    if (slot->attempts >= QSET_CAN_CORRELATOR_MAX_ATTEMPTS) {
        fail_request(correlator, slot, node, now_us);
        return;
    }
    /* Retry with the same sequence. It counts as an attempt even if it cannot
     * be queued (C2); the scheduler counts a full queue itself. */
    slot->attempts++;
    slot->attempt_us = now_us;
    (void)send_request(correlator, node, slot->sequence);
}

qset_can_correlator_result_t qset_can_correlator_init(
    qset_can_correlator_t *correlator,
    qset_can_controller_t *controller,
    qset_can_tx_t *tx,
    const qset_can_correlator_callbacks_t *callbacks,
    void *context)
{
    uint8_t node;

    if (correlator == 0 || controller == 0 || tx == 0 || callbacks == 0) {
        return QSET_CAN_CORRELATOR_NULL_POINTER;
    }
    if (correlator->initialized != 0u || tx->initialized == 0u) {
        return QSET_CAN_CORRELATOR_INVALID_STATE;
    }
    /* The bus state and the correlation counters must come from the same
     * controller the requests are sent on. */
    if (tx->controller != controller || callbacks->now_us == 0 ||
        callbacks->raise_comm_fault == 0 || callbacks->clear_comm_fault == 0) {
        return QSET_CAN_CORRELATOR_INVALID_ARGUMENT;
    }

    correlator->controller = controller;
    correlator->tx = tx;
    correlator->callbacks = *callbacks;
    correlator->context = context;
    for (node = 0u; node < QSET_CAN_CORRELATOR_SLOTS; node++) {
        qset_can_correlator_slot_t *slot = &correlator->slots[node];

        slot->attempt_us = 0u;
        slot->outstanding = 0u;
        slot->sequence = 0u;
        slot->attempts = 0u;
        slot->next_sequence = (uint8_t)QSET_CAN_CORRELATOR_FIRST_SEQUENCE;
        slot->last_answered = 0u;
        slot->last_failed = 0u;
        slot->comm_fault = 0u;
    }
    correlator->initialized = 1u;
    return QSET_CAN_CORRELATOR_OK;
}

qset_can_correlator_result_t qset_can_correlator_start(qset_can_correlator_t *correlator,
                                                       uint8_t node)
{
    qset_can_correlator_slot_t *slot;
    qset_can_correlator_result_t result;

    if (correlator == 0) {
        return QSET_CAN_CORRELATOR_NULL_POINTER;
    }
    if (correlator->initialized == 0u) {
        return QSET_CAN_CORRELATOR_INVALID_STATE;
    }
    if (!is_destination(node)) {
        return QSET_CAN_CORRELATOR_INVALID_ARGUMENT;
    }
    slot = &correlator->slots[node];
    if (slot->outstanding != 0u) {
        return QSET_CAN_CORRELATOR_BUSY;
    }

    /* Nothing changes unless attempt 1 is queued (C2). */
    result = send_request(correlator, node, slot->next_sequence);
    if (result != QSET_CAN_CORRELATOR_OK) {
        return result;
    }
    slot->outstanding = 1u;
    slot->sequence = slot->next_sequence;
    slot->attempts = 1u;
    slot->attempt_us = correlator->callbacks.now_us(correlator->context);
    slot->next_sequence = sequence_after(slot->next_sequence);
    return QSET_CAN_CORRELATOR_OK;
}

qset_can_correlator_result_t qset_can_correlator_poll(qset_can_correlator_t *correlator)
{
    uint64_t now_us;
    uint8_t node;

    if (correlator == 0) {
        return QSET_CAN_CORRELATOR_NULL_POINTER;
    }
    if (correlator->initialized == 0u) {
        return QSET_CAN_CORRELATOR_INVALID_STATE;
    }

    now_us = correlator->callbacks.now_us(correlator->context);
    /* Fixed bound: one pass over the destination slots. */
    for (node = (uint8_t)QSET_CAN_NODE_ADCS; node <= (uint8_t)QSET_CAN_NODE_MPPT; node++) {
        qset_can_correlator_slot_t *slot = &correlator->slots[node];

        if (slot->outstanding != 0u) {
            check_timeout(correlator, slot, node, now_us);
        }
    }
    return QSET_CAN_CORRELATOR_OK;
}

qset_can_correlator_result_t qset_can_correlator_handle_status(
    qset_can_correlator_t *correlator,
    const qset_can_node_status_t *status)
{
    qset_can_correlator_slot_t *slot;

    if (correlator == 0 || status == 0) {
        return QSET_CAN_CORRELATOR_NULL_POINTER;
    }
    if (correlator->initialized == 0u) {
        return QSET_CAN_CORRELATOR_INVALID_STATE;
    }
    if (!is_destination(status->source_node)) {
        return QSET_CAN_CORRELATOR_INVALID_ARGUMENT;
    }
    /* Sequence 0 is unsolicited status: not a reply, so not counted. */
    if (status->sequence == 0u) {
        return QSET_CAN_CORRELATOR_UNSOLICITED;
    }

    slot = &correlator->slots[status->source_node];
    /* Accepted whichever attempt it answers. */
    if (slot->outstanding != 0u && status->sequence == slot->sequence) {
        complete_request(correlator, slot, status->source_node);
        return QSET_CAN_CORRELATOR_ACCEPTED;
    }
    return count_ignored(correlator, slot, status->sequence);
}

qset_can_correlator_result_t qset_can_correlator_get_node(
    const qset_can_correlator_t *correlator,
    uint8_t node,
    qset_can_correlator_node_info_t *out_info)
{
    const qset_can_correlator_slot_t *slot;
    qset_can_correlator_node_info_t info;

    if (correlator == 0 || out_info == 0) {
        return QSET_CAN_CORRELATOR_NULL_POINTER;
    }
    if (correlator->initialized == 0u) {
        return QSET_CAN_CORRELATOR_INVALID_STATE;
    }
    if (!is_destination(node)) {
        return QSET_CAN_CORRELATOR_INVALID_ARGUMENT;
    }

    slot = &correlator->slots[node];
    info.outstanding = slot->outstanding;
    info.sequence = slot->sequence;
    info.attempts = slot->attempts;
    info.next_sequence = slot->next_sequence;
    info.comm_fault = slot->comm_fault;
    *out_info = info;
    return QSET_CAN_CORRELATOR_OK;
}
