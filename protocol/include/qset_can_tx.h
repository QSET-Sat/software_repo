#ifndef QSET_CAN_TX_H
#define QSET_CAN_TX_H

#include "qset_can_transport.h"

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Portable, bounded TX scheduler. Allocate and zero-initialize the handle;
 * provide a separate array of capacity frames that outlives the scheduler.
 * The array need not be initialized. Treat the handle and array as private
 * after init; neither may overlap frames supplied to enqueue.
 *
 * Bind one scheduler to each controller, with one logical owner calling poll.
 * Producers only enqueue; they must not bypass the owner with direct controller
 * transmit calls. Ownership is a caller contract, not checked at runtime.
 * Callers serialize all scheduler calls, including the whole poll, and shared
 * controller access. There are no internal locks or RTOS dependencies. A future
 * FreeRTOS wrapper provides serialization and calls poll from its TX task.
 *
 * Enqueue is O(1); poll is O(capacity), with at most one controller submission.
 * Neither allocates, blocks, nor loops waiting for space or controller readiness.
 * Priority applies to software-pending frames, not frames already submitted to
 * the controller. Continuous lower-ID traffic may delay higher-ID frames. */
typedef struct {
    qset_can_controller_t *controller;
    qset_can_frame_t *storage;
    size_t capacity;
    size_t count;
    uint8_t initialized;
} qset_can_tx_t;

/* Initialize once with nonnull pointers and capacity > 0. storage must address
 * at least capacity frames. The controller may be initialized before or after
 * this call. Failure leaves the handle and storage unchanged. */
qset_can_driver_result_t qset_can_tx_init(qset_can_tx_t *tx,
                                          qset_can_controller_t *controller,
                                          qset_can_frame_t *storage,
                                          size_t capacity);

/* Copy a complete frame, preserving ID, DLC, and all eight data bytes, including
 * those beyond DLC. The caller can reuse its frame after this call. Check only
 * raw Classic CAN shape (ID <= 0x7FF, DLC <= 8), not protocol assignments or
 * payload rules. Validate before checking for full.
 *
 * OK means accepted into this queue, not submitted or delivered. No controller
 * state is read: frames may queue before controller init, while stopped, during
 * bus-off, or while recovering. QUEUE_FULL refuses the new frame immediately,
 * preserves the queue, and increments tx_queue_full_failures once (saturating).
 * The caller's serialization must cover this diagnostic increment as well as
 * the full check. Other errors change neither the queue nor diagnostics. */
qset_can_driver_result_t qset_can_tx_enqueue(qset_can_tx_t *tx,
                                             const qset_can_frame_t *frame);

/* Owner only: select the lowest pending CAN ID, preserving FIFO for equal IDs,
 * and try one qset_can_controller_transmit. Empty returns NO_DATA without
 * accessing the controller. OK removes that frame and means controller
 * acceptance, not delivery. Every transport error is returned unchanged and
 * keeps all frames queued; a later poll selects priority again.
 *
 * Controller BUSY/QUEUE_FULL is backpressure, not a refused enqueue, so it does
 * not increment tx_queue_full_failures. There are no automatic retries,
 * recovery requests, delivery notifications, or drops on driver failure. */
qset_can_driver_result_t qset_can_tx_poll(qset_can_tx_t *tx);

#ifdef __cplusplus
}
#endif

#endif
