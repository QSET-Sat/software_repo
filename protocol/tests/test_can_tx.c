#include "qset_can_tx.h"
#include "qset_can_mock.h"

#include <assert.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

/* Keep the mock first so its context pointer also converts back to this probe.
 * Unchanged mock callbacks use that first member; the two overrides below
 * observe driver access and can return precise transport errors. */
typedef struct {
    qset_can_mock_t mock;
    size_t state_calls;
    size_t transmit_calls;
    qset_can_driver_result_t transmit_result;
    qset_can_frame_t attempted;
} driver_probe_t;

typedef struct {
    qset_can_tx_t tx;
    qset_can_controller_t controller;
    driver_probe_t probe;
    qset_can_driver_ops_t ops;
} fixture_t;

static qset_can_driver_result_t probe_get_state(void *context,
                                                qset_can_controller_state_t *out_state)
{
    driver_probe_t *probe = (driver_probe_t *)context;

    probe->state_calls++;
    return qset_can_mock_driver_ops.get_state(&probe->mock, out_state);
}

static qset_can_driver_result_t probe_transmit(void *context, const qset_can_frame_t *frame)
{
    driver_probe_t *probe = (driver_probe_t *)context;

    probe->transmit_calls++;
    probe->attempted = *frame;
    if (probe->transmit_result != QSET_CAN_DRIVER_OK) {
        return probe->transmit_result;
    }
    return qset_can_mock_driver_ops.transmit(&probe->mock, frame);
}

static void init_controller(fixture_t *fixture, qset_can_bus_channel_t channel)
{
    qset_can_controller_config_t config = {
        .channel = channel,
        .nominal_bitrate = 1000000u,
    };

    fixture->ops = qset_can_mock_driver_ops;
    fixture->ops.get_state = probe_get_state;
    fixture->ops.transmit = probe_transmit;
    assert(qset_can_controller_init(&fixture->controller, &fixture->ops,
                                    &fixture->probe.mock, &config) == QSET_CAN_DRIVER_OK);
}

static void setup(fixture_t *fixture, qset_can_frame_t *storage, size_t capacity,
                  qset_can_bus_channel_t channel)
{
    memset(fixture, 0, sizeof(*fixture));
    init_controller(fixture, channel);
    assert(qset_can_controller_start(&fixture->controller) == QSET_CAN_DRIVER_OK);
    assert(qset_can_tx_init(&fixture->tx, &fixture->controller, storage, capacity) ==
           QSET_CAN_DRIVER_OK);
    fixture->probe.state_calls = 0u;
}

static qset_can_frame_t make_frame(uint16_t id, uint8_t dlc, uint8_t marker)
{
    qset_can_frame_t frame;
    size_t index;

    /* Include nonzero unused bytes: the scheduler must never normalize them. */
    memset(&frame, 0xa5, sizeof(frame));
    frame.id = id;
    frame.dlc = dlc;
    for (index = 0u; index < QSET_CAN_MAX_DLC; ++index) {
        frame.data[index] = (uint8_t)(marker + index);
    }
    return frame;
}

static void assert_frame(const qset_can_frame_t *actual, const qset_can_frame_t *expected)
{
    assert(actual->id == expected->id);
    assert(actual->dlc == expected->dlc);
    assert(memcmp(actual->data, expected->data, sizeof(actual->data)) == 0);
}

static void enqueue(fixture_t *fixture, const qset_can_frame_t *frame)
{
    unsigned char original[sizeof(*frame)];
    size_t states = fixture->probe.state_calls;
    size_t transmits = fixture->probe.transmit_calls;

    memcpy(original, frame, sizeof(original));
    assert(qset_can_tx_enqueue(&fixture->tx, frame) == QSET_CAN_DRIVER_OK);
    assert(memcmp(frame, original, sizeof(original)) == 0);
    assert(fixture->probe.state_calls == states);
    assert(fixture->probe.transmit_calls == transmits);
}

static void poll_expect(fixture_t *fixture, const qset_can_frame_t *expected)
{
    qset_can_rx_item_t item;
    size_t transmits = fixture->probe.transmit_calls;

    assert(qset_can_tx_poll(&fixture->tx) == QSET_CAN_DRIVER_OK);
    assert(fixture->probe.transmit_calls == transmits + 1u);
    assert(qset_can_controller_receive(&fixture->controller, &item) == QSET_CAN_DRIVER_OK);
    assert_frame(&item.frame, expected);
    assert(item.channel == fixture->controller.channel);
    assert(qset_can_controller_receive(&fixture->controller, &item) == QSET_CAN_DRIVER_NO_DATA);
}

static void expect_empty(fixture_t *fixture)
{
    size_t states = fixture->probe.state_calls;
    size_t transmits = fixture->probe.transmit_calls;

    assert(qset_can_tx_poll(&fixture->tx) == QSET_CAN_DRIVER_NO_DATA);
    assert(fixture->probe.state_calls == states);
    assert(fixture->probe.transmit_calls == transmits);
}

static void assert_full_count(fixture_t *fixture, uint32_t expected)
{
    qset_can_diagnostics_t diagnostics;

    assert(qset_can_controller_get_diagnostics(&fixture->controller, &diagnostics) ==
           QSET_CAN_DRIVER_OK);
    assert(diagnostics.tx_queue_full_failures == expected);
    assert(diagnostics.invalid_frames == 0u);
}

static void test_initialization_and_arguments(void)
{
    fixture_t fixture = {0};
    qset_can_frame_t storage[2];
    unsigned char original_storage[sizeof(storage)];
    unsigned char original_tx[sizeof(fixture.tx)];
    qset_can_frame_t frame = make_frame(0x321u, 0u, 1u);

    memset(storage, 0x5a, sizeof(storage));
    memcpy(original_storage, storage, sizeof(storage));
    memcpy(original_tx, &fixture.tx, sizeof(fixture.tx));
    assert(qset_can_tx_init(0, &fixture.controller, storage, 2u) ==
           QSET_CAN_DRIVER_NULL_POINTER);
    assert(qset_can_tx_init(&fixture.tx, 0, storage, 2u) == QSET_CAN_DRIVER_NULL_POINTER);
    assert(qset_can_tx_init(&fixture.tx, &fixture.controller, 0, 2u) ==
           QSET_CAN_DRIVER_NULL_POINTER);
    assert(qset_can_tx_init(&fixture.tx, &fixture.controller, storage, 0u) ==
           QSET_CAN_DRIVER_INVALID_ARGUMENT);
    assert(qset_can_tx_enqueue(0, &frame) == QSET_CAN_DRIVER_NULL_POINTER);
    assert(qset_can_tx_enqueue(&fixture.tx, 0) == QSET_CAN_DRIVER_NULL_POINTER);
    assert(qset_can_tx_enqueue(&fixture.tx, &frame) == QSET_CAN_DRIVER_INVALID_STATE);
    assert(qset_can_tx_poll(0) == QSET_CAN_DRIVER_NULL_POINTER);
    assert(qset_can_tx_poll(&fixture.tx) == QSET_CAN_DRIVER_INVALID_STATE);
    assert(memcmp(&fixture.tx, original_tx, sizeof(fixture.tx)) == 0);
    assert(memcmp(storage, original_storage, sizeof(storage)) == 0);

    /* Scheduler init does not require controller init or clear caller storage. */
    assert(qset_can_tx_init(&fixture.tx, &fixture.controller, storage, 2u) ==
           QSET_CAN_DRIVER_OK);
    assert(memcmp(storage, original_storage, sizeof(storage)) == 0);
    expect_empty(&fixture);
    enqueue(&fixture, &frame);
    memcpy(original_tx, &fixture.tx, sizeof(fixture.tx));
    memcpy(original_storage, storage, sizeof(storage));
    assert(qset_can_tx_init(&fixture.tx, &fixture.controller, storage, 2u) ==
           QSET_CAN_DRIVER_INVALID_STATE);
    assert(memcmp(&fixture.tx, original_tx, sizeof(fixture.tx)) == 0);
    assert(memcmp(storage, original_storage, sizeof(storage)) == 0);
    assert(qset_can_tx_poll(&fixture.tx) == QSET_CAN_DRIVER_INVALID_STATE);
    assert(memcmp(storage, original_storage, sizeof(storage)) == 0);

    init_controller(&fixture, QSET_CAN_BUS_PRIMARY);
    assert(qset_can_controller_start(&fixture.controller) == QSET_CAN_DRIVER_OK);
    poll_expect(&fixture, &frame);
    expect_empty(&fixture);
}

static void test_priority_all_standard_ids(void)
{
    enum { FRAME_COUNT = QSET_CAN_MAX_STANDARD_ID + 1u };
    qset_can_frame_t storage[FRAME_COUNT];
    fixture_t fixture;
    unsigned int pattern;
    unsigned int index;

    for (pattern = 0u; pattern < 3u; ++pattern) {
        setup(&fixture, storage, FRAME_COUNT, QSET_CAN_BUS_PRIMARY);
        for (index = 0u; index < FRAME_COUNT; ++index) {
            /* Ascending, descending, then a permutation spanning all 11 bits. */
            uint16_t id = (uint16_t)(pattern == 0u ? index :
                pattern == 1u ? QSET_CAN_MAX_STANDARD_ID - index :
                (index * 73u + 17u) % FRAME_COUNT);
            qset_can_frame_t frame = make_frame(id, (uint8_t)(id % 9u), (uint8_t)id);

            enqueue(&fixture, &frame);
        }
        assert(fixture.probe.state_calls == 0u);
        assert(fixture.probe.transmit_calls == 0u);
        for (index = 0u; index < FRAME_COUNT; ++index) {
            qset_can_frame_t expected = make_frame((uint16_t)index,
                                                   (uint8_t)(index % 9u), (uint8_t)index);

            poll_expect(&fixture, &expected);
        }
        expect_empty(&fixture);
        assert_full_count(&fixture, 0u);
    }
}

static void test_equal_id_fifo_and_interleaving(void)
{
    fixture_t fixture;
    qset_can_frame_t storage[8];
    const qset_can_frame_t frames[] = {
        {0x300u, 1u, {1u}}, {0x100u, 2u, {2u}},
        {0x300u, 3u, {3u}}, {0x200u, 4u, {4u}},
        {0x300u, 5u, {5u}}, {0x100u, 6u, {6u}},
        {0x100u, 7u, {7u}}, {0x300u, 8u, {8u}},
    };
    const size_t order[] = {5u, 6u, 3u, 0u, 2u, 4u, 7u};
    size_t index;

    setup(&fixture, storage, 8u, QSET_CAN_BUS_PRIMARY);
    for (index = 0u; index < 6u; ++index) {
        enqueue(&fixture, &frames[index]);
    }
    poll_expect(&fixture, &frames[1]);
    enqueue(&fixture, &frames[6]);
    enqueue(&fixture, &frames[7]);
    for (index = 0u; index < sizeof(order) / sizeof(order[0]); ++index) {
        poll_expect(&fixture, &frames[order[index]]);
    }
    expect_empty(&fixture);

    /* Drain/refill must reset neither ordering nor available capacity. */
    enqueue(&fixture, &frames[7]);
    enqueue(&fixture, &frames[0]);
    poll_expect(&fixture, &frames[7]);
    poll_expect(&fixture, &frames[0]);
    expect_empty(&fixture);
}

static void test_capacity_validation_and_diagnostics(void)
{
    fixture_t fixture;
    qset_can_frame_t storage[1];
    qset_can_frame_t accepted = make_frame(0x321u, 1u, 0x20u);
    qset_can_frame_t refused = make_frame(0u, 0u, 0x80u);
    qset_can_frame_t invalid = make_frame(0x800u, 8u, 0x90u);
    unsigned char original_storage[sizeof(storage)];
    unsigned char original_refused[sizeof(refused)];
    unsigned char original_invalid[sizeof(invalid)];
    size_t index;

    setup(&fixture, storage, 1u, QSET_CAN_BUS_PRIMARY);
    /* Invalid shape is a caller error, even when the queue would be full. */
    memcpy(original_invalid, &invalid, sizeof(invalid));
    assert(qset_can_tx_enqueue(&fixture.tx, &invalid) == QSET_CAN_DRIVER_INVALID_ARGUMENT);
    assert(memcmp(&invalid, original_invalid, sizeof(invalid)) == 0);
    enqueue(&fixture, &accepted);
    memcpy(original_storage, storage, sizeof(storage));
    invalid.id = 1u;
    invalid.dlc = 9u;
    memcpy(original_invalid, &invalid, sizeof(invalid));
    assert(qset_can_tx_enqueue(&fixture.tx, &invalid) == QSET_CAN_DRIVER_INVALID_ARGUMENT);
    assert(memcmp(&invalid, original_invalid, sizeof(invalid)) == 0);
    invalid.id = 0xffffu;
    invalid.dlc = 8u;
    assert(qset_can_tx_enqueue(&fixture.tx, &invalid) == QSET_CAN_DRIVER_INVALID_ARGUMENT);
    assert(qset_can_tx_enqueue(&fixture.tx, 0) == QSET_CAN_DRIVER_NULL_POINTER);
    assert_full_count(&fixture, 0u);

    memcpy(original_refused, &refused, sizeof(refused));
    for (index = 1u; index <= 3u; ++index) {
        size_t states = fixture.probe.state_calls;
        size_t transmits = fixture.probe.transmit_calls;

        assert(qset_can_tx_enqueue(&fixture.tx, &refused) == QSET_CAN_DRIVER_QUEUE_FULL);
        assert(fixture.probe.state_calls == states);
        assert(fixture.probe.transmit_calls == transmits);
        assert(memcmp(storage, original_storage, sizeof(storage)) == 0);
        assert(memcmp(&refused, original_refused, sizeof(refused)) == 0);
        assert_full_count(&fixture, (uint32_t)index);
    }
    fixture.controller.diagnostics.tx_queue_full_failures = UINT32_MAX - 1u;
    assert(qset_can_tx_enqueue(&fixture.tx, &refused) == QSET_CAN_DRIVER_QUEUE_FULL);
    assert_full_count(&fixture, UINT32_MAX);
    assert(qset_can_tx_enqueue(&fixture.tx, &refused) == QSET_CAN_DRIVER_QUEUE_FULL);
    assert_full_count(&fixture, UINT32_MAX);
    poll_expect(&fixture, &accepted);
    enqueue(&fixture, &refused);
    poll_expect(&fixture, &refused);
    expect_empty(&fixture);
    assert_full_count(&fixture, UINT32_MAX);
}

static void test_frame_copy_and_independent_controllers(void)
{
    fixture_t primary;
    fixture_t backup;
    qset_can_frame_t primary_storage[1];
    qset_can_frame_t backup_storage[1];
    qset_can_frame_t frame = make_frame(0x7ffu, 0u, 0x70u);
    qset_can_frame_t original = frame;
    qset_can_frame_t other = make_frame(0u, 8u, 0x30u);

    setup(&primary, primary_storage, 1u, QSET_CAN_BUS_PRIMARY);
    setup(&backup, backup_storage, 1u, QSET_CAN_BUS_BACKUP);
    enqueue(&primary, &frame);
    /* Reusing caller memory after acceptance cannot change the queued copy. */
    memset(&frame, 0, sizeof(frame));
    enqueue(&backup, &other);
    assert(qset_can_tx_enqueue(&primary.tx, &other) == QSET_CAN_DRIVER_QUEUE_FULL);
    assert_full_count(&primary, 1u);
    assert_full_count(&backup, 0u);
    poll_expect(&backup, &other);
    expect_empty(&backup);
    poll_expect(&primary, &original);
    expect_empty(&primary);
}

static void test_submission_errors_and_new_priorities(void)
{
    const qset_can_driver_result_t errors[] = {
        QSET_CAN_DRIVER_BUSY, QSET_CAN_DRIVER_QUEUE_FULL, QSET_CAN_DRIVER_FAILURE,
        QSET_CAN_DRIVER_INVALID_STATE, QSET_CAN_DRIVER_INVALID_ARGUMENT,
        QSET_CAN_DRIVER_NULL_POINTER, QSET_CAN_DRIVER_NO_DATA,
    };
    fixture_t fixture;
    qset_can_frame_t storage[4];
    qset_can_frame_t frames[] = {
        {0x300u, 1u, {1u}}, {0x200u, 2u, {2u}},
        {0x200u, 3u, {3u}}, {0x100u, 4u, {4u}},
    };
    size_t index;

    for (index = 0u; index < sizeof(errors) / sizeof(errors[0]); ++index) {
        unsigned char original_storage[sizeof(storage)];
        unsigned char original_tx[sizeof(fixture.tx)];
        size_t transmits;

        setup(&fixture, storage, 4u, QSET_CAN_BUS_PRIMARY);
        enqueue(&fixture, &frames[0]);
        enqueue(&fixture, &frames[1]);
        enqueue(&fixture, &frames[2]);
        memcpy(original_storage, storage, sizeof(storage));
        memcpy(original_tx, &fixture.tx, sizeof(fixture.tx));
        fixture.probe.transmit_result = errors[index];
        transmits = fixture.probe.transmit_calls;
        assert(qset_can_tx_poll(&fixture.tx) == errors[index]);
        assert(fixture.probe.transmit_calls == transmits + 1u);
        assert_frame(&fixture.probe.attempted, &frames[1]);
        assert(memcmp(storage, original_storage, sizeof(storage)) == 0);
        assert(memcmp(&fixture.tx, original_tx, sizeof(fixture.tx)) == 0);
        assert_full_count(&fixture, 0u);

        /* The failed choice is still pending, not pinned ahead of new priority. */
        enqueue(&fixture, &frames[3]);
        fixture.probe.transmit_result = QSET_CAN_DRIVER_OK;
        poll_expect(&fixture, &frames[3]);
        poll_expect(&fixture, &frames[1]);
        poll_expect(&fixture, &frames[2]);
        poll_expect(&fixture, &frames[0]);
        expect_empty(&fixture);
    }
}

static void test_real_controller_backpressure(void)
{
    fixture_t fixture;
    qset_can_frame_t storage[QSET_CAN_MOCK_QUEUE_CAPACITY + 2u];
    qset_can_frame_t filler = make_frame(0x500u, 1u, 0x50u);
    qset_can_frame_t first = make_frame(0x300u, 2u, 0x30u);
    qset_can_frame_t later = make_frame(0x100u, 3u, 0x10u);
    qset_can_rx_item_t item;
    size_t index;

    setup(&fixture, storage, QSET_CAN_MOCK_QUEUE_CAPACITY + 2u, QSET_CAN_BUS_PRIMARY);
    /* Fill the mock's controller buffer through the scheduler's sole TX owner. */
    for (index = 0u; index < QSET_CAN_MOCK_QUEUE_CAPACITY; ++index) {
        enqueue(&fixture, &filler);
        assert(qset_can_tx_poll(&fixture.tx) == QSET_CAN_DRIVER_OK);
    }
    enqueue(&fixture, &first);
    assert(qset_can_tx_poll(&fixture.tx) == QSET_CAN_DRIVER_QUEUE_FULL);
    assert_full_count(&fixture, 0u);
    enqueue(&fixture, &later);
    for (index = 0u; index < QSET_CAN_MOCK_QUEUE_CAPACITY; ++index) {
        assert(qset_can_controller_receive(&fixture.controller, &item) == QSET_CAN_DRIVER_OK);
        assert_frame(&item.frame, &filler);
    }
    poll_expect(&fixture, &later);
    poll_expect(&fixture, &first);
    expect_empty(&fixture);
}

static void test_states_faults_and_recovery(void)
{
    fixture_t fixture;
    qset_can_frame_t storage[4];
    qset_can_frame_t frames[] = {
        {0x400u, 1u, {1u}}, {0x300u, 2u, {2u}},
        {0x200u, 3u, {3u}}, {0x100u, 4u, {4u}},
    };
    size_t transmits;
    size_t index;

    setup(&fixture, storage, 4u, QSET_CAN_BUS_PRIMARY);
    assert(qset_can_controller_stop(&fixture.controller) == QSET_CAN_DRIVER_OK);
    enqueue(&fixture, &frames[0]);
    transmits = fixture.probe.transmit_calls;
    assert(qset_can_tx_poll(&fixture.tx) == QSET_CAN_DRIVER_INVALID_STATE);
    assert(fixture.probe.transmit_calls == transmits);
    assert(qset_can_controller_start(&fixture.controller) == QSET_CAN_DRIVER_OK);

    /* A failed state read must also preserve the selected frame. */
    assert(qset_can_mock_fail_next(&fixture.probe.mock, QSET_CAN_MOCK_OP_GET_STATE,
                                   QSET_CAN_DRIVER_FAULT_INTERNAL) == QSET_CAN_DRIVER_OK);
    assert(qset_can_tx_poll(&fixture.tx) == QSET_CAN_DRIVER_FAILURE);
    assert(fixture.probe.transmit_calls == transmits);
    assert(qset_can_mock_fail_next(&fixture.probe.mock, QSET_CAN_MOCK_OP_TRANSMIT,
                                   QSET_CAN_DRIVER_FAULT_TX_FAILURE) == QSET_CAN_DRIVER_OK);
    assert(qset_can_tx_poll(&fixture.tx) == QSET_CAN_DRIVER_FAILURE);

    assert(qset_can_mock_force_state(&fixture.probe.mock, QSET_CAN_CONTROLLER_BUS_OFF) ==
           QSET_CAN_DRIVER_OK);
    enqueue(&fixture, &frames[1]);
    transmits = fixture.probe.transmit_calls;
    assert(qset_can_tx_poll(&fixture.tx) == QSET_CAN_DRIVER_INVALID_STATE);
    assert(fixture.probe.transmit_calls == transmits);
    assert(fixture.controller.diagnostics.recovery_attempts == 0u);

    /* Recovery belongs to another service. Poll never starts it by itself. */
    assert(qset_can_controller_recover_bus_off(&fixture.controller) == QSET_CAN_DRIVER_OK);
    enqueue(&fixture, &frames[2]);
    assert(qset_can_tx_poll(&fixture.tx) == QSET_CAN_DRIVER_INVALID_STATE);
    assert(fixture.probe.transmit_calls == transmits);
    assert(qset_can_mock_complete_recovery(&fixture.probe.mock, QSET_CAN_DRIVER_FAULT_NONE) ==
           QSET_CAN_DRIVER_OK);
    enqueue(&fixture, &frames[3]);
    for (index = 4u; index > 0u; --index) {
        poll_expect(&fixture, &frames[index - 1u]);
    }
    expect_empty(&fixture);
    assert_full_count(&fixture, 0u);

    /* Warning and passive states still allow normal controller submissions. */
    assert(qset_can_mock_force_state(&fixture.probe.mock,
                                     QSET_CAN_CONTROLLER_ERROR_WARNING) == QSET_CAN_DRIVER_OK);
    enqueue(&fixture, &frames[0]);
    poll_expect(&fixture, &frames[0]);
    assert(qset_can_mock_force_state(&fixture.probe.mock,
                                     QSET_CAN_CONTROLLER_ERROR_PASSIVE) == QSET_CAN_DRIVER_OK);
    enqueue(&fixture, &frames[1]);
    poll_expect(&fixture, &frames[1]);
}

int main(void)
{
    test_initialization_and_arguments();
    test_priority_all_standard_ids();
    test_equal_id_fifo_and_interleaving();
    test_capacity_validation_and_diagnostics();
    test_frame_copy_and_independent_controllers();
    test_submission_errors_and_new_priorities();
    test_real_controller_backpressure();
    test_states_faults_and_recovery();
    puts("Portable C CAN TX scheduler: passed");
    return 0;
}
