#include "qset_can_tx.h"

qset_can_driver_result_t qset_can_tx_init(qset_can_tx_t *tx,
                                          qset_can_controller_t *controller,
                                          qset_can_frame_t *storage,
                                          size_t capacity)
{
    if (tx == 0 || controller == 0 || storage == 0) {
        return QSET_CAN_DRIVER_NULL_POINTER;
    }
    if (tx->initialized != 0u) {
        return QSET_CAN_DRIVER_INVALID_STATE;
    }
    if (capacity == 0u) {
        return QSET_CAN_DRIVER_INVALID_ARGUMENT;
    }

    tx->controller = controller;
    tx->storage = storage;
    tx->capacity = capacity;
    tx->count = 0u;
    tx->initialized = 1u;
    return QSET_CAN_DRIVER_OK;
}

qset_can_driver_result_t qset_can_tx_enqueue(qset_can_tx_t *tx,
                                             const qset_can_frame_t *frame)
{
    if (tx == 0 || frame == 0) {
        return QSET_CAN_DRIVER_NULL_POINTER;
    }
    if (tx->initialized == 0u) {
        return QSET_CAN_DRIVER_INVALID_STATE;
    }
    if (frame->id > QSET_CAN_MAX_STANDARD_ID || frame->dlc > QSET_CAN_MAX_DLC) {
        return QSET_CAN_DRIVER_INVALID_ARGUMENT;
    }
    if (tx->count == tx->capacity) {
        /* Only a refused enqueue counts. The caller serializes this increment
         * with the full check so concurrent producers cannot lose counts. */
        (void)qset_can_controller_record_tx_queue_full(tx->controller);
        return QSET_CAN_DRIVER_QUEUE_FULL;
    }

    /* Arrival order in storage is the FIFO tie-breaker; no sequence can wrap. */
    tx->storage[tx->count] = *frame;
    tx->count++;
    return QSET_CAN_DRIVER_OK;
}

qset_can_driver_result_t qset_can_tx_poll(qset_can_tx_t *tx)
{
    size_t selected = 0u;
    size_t index;
    qset_can_driver_result_t result;

    if (tx == 0) {
        return QSET_CAN_DRIVER_NULL_POINTER;
    }
    if (tx->initialized == 0u) {
        return QSET_CAN_DRIVER_INVALID_STATE;
    }
    if (tx->count == 0u) {
        return QSET_CAN_DRIVER_NO_DATA;
    }

    for (index = 1u; index < tx->count; ++index) {
        /* Strictly lower keeps the first arrival when IDs are equal. */
        if (tx->storage[index].id < tx->storage[selected].id) {
            selected = index;
        }
    }

    result = qset_can_controller_transmit(tx->controller, &tx->storage[selected]);
    if (result != QSET_CAN_DRIVER_OK) {
        /* Keep every frame on failure, including controller backpressure.
         * New arrivals can change the selected priority before the next poll. */
        return result;
    }

    /* Controller acceptance is the only removal point. Shift rather than
     * swapping with the tail so remaining equal-ID frames stay in FIFO order. */
    for (index = selected; index + 1u < tx->count; ++index) {
        tx->storage[index] = tx->storage[index + 1u];
    }
    tx->count--;
    return QSET_CAN_DRIVER_OK;
}
