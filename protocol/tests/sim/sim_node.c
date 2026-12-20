/* Multi-node simulation: building the nodes. See sim_node.h.
 *
 * Built once. It never reads QSET_LOCAL_NODE_ID: each node's identity comes
 * from its ID and its own copy of the RX path (sim_rx_node.c).
 */
#include "sim_node.h"

#include <stddef.h>
#include <stdio.h>
#include <string.h>

_Static_assert(SIM_NODE_COUNT == (unsigned)QSET_CAN_NODE_MPPT,
               "the simulation holds every registered node, 0x1 to 0x6");

#define MS UINT64_C(1000)

#define SIM_RX_OPS(NODE)                                                       \
    {                                                                          \
        qset_can_rx_init_##NODE, qset_can_rx_poll_##NODE,                      \
            qset_can_rx_process_##NODE                                         \
    }

/* Indexed by node ID - 1, in QSET_CAN_NODE_* order. */
static const sim_rx_ops_t rx_ops[SIM_NODE_COUNT] = {
    SIM_RX_OPS(OBC),  SIM_RX_OPS(ADCS), SIM_RX_OPS(COMMS),
    SIM_RX_OPS(PAYLOAD), SIM_RX_OPS(BATT), SIM_RX_OPS(MPPT),
};

static const char *const node_names[SIM_NODE_COUNT] = {
    "OBC", "ADCS", "COMMS", "PAYLOAD", "BATT", "MPPT",
};

/* ---- Clock ---- */

static uint64_t bus_clock(void *context)
{
    return ((const sim_bus_t *)context)->now_us;
}

static uint64_t node_clock(void *context)
{
    return ((const sim_node_t *)context)->bus->now_us;
}

/* ---- RX handlers: one table for every node; context is the sim_node_t ---- */

static void on_heartbeat(void *context, const qset_can_heartbeat_t *message,
                         uint64_t timestamp_us)
{
    sim_node_t *node = (sim_node_t *)context;

    (void)timestamp_us;
    node->seen.heartbeats++;
    node->seen.last_heartbeat = *message;
    node->seen.last_heartbeat_result =
        qset_health_heartbeat_received(&node->health, message->source_node,
                                       (qset_can_node_state_t)message->state,
                                       node->bus->now_us / MS);
}

static void on_protocol_violation(void *context,
                                  const qset_can_protocol_violation_t *message,
                                  uint64_t timestamp_us)
{
    sim_node_t *node = (sim_node_t *)context;

    (void)timestamp_us;
    node->seen.violations++;
    node->seen.last_violation = *message;
}

static void on_request_status(void *context, const qset_can_request_status_t *message,
                              uint64_t timestamp_us)
{
    sim_node_t *node = (sim_node_t *)context;

    (void)timestamp_us;
    node->seen.requests++;
    node->seen.last_request = *message;
}

static void on_node_status(void *context, const qset_can_node_status_t *message,
                           uint64_t timestamp_us)
{
    sim_node_t *node = (sim_node_t *)context;

    (void)timestamp_us;
    node->seen.statuses++;
    node->seen.last_status = *message;
    node->seen.last_status_result =
        qset_can_correlator_handle_status(&node->correlator, message);
}

static void report_violation(void *context, const qset_can_protocol_violation_t *report)
{
    sim_node_t *node = (sim_node_t *)context;

    node->seen.reports++;
    node->seen.last_report = *report;
    node->seen.last_report_result = qset_can_violation_reporter_report(&node->reporter, report);
}

static const qset_can_rx_handlers_t handlers = {
    .on_heartbeat = on_heartbeat,
    .on_protocol_violation = on_protocol_violation,
    .on_request_status = on_request_status,
    .on_node_status = on_node_status,
    .report_violation = report_violation,
};

/* ---- Correlator callbacks (OBC only) ---- */

static void raise_comm_fault(void *context, uint8_t peer, uint64_t now_us)
{
    sim_node_t *node = (sim_node_t *)context;

    node->seen.comm_faults_raised++;
    (void)qset_health_raise_fault(&node->health, (uint16_t)(SIM_COMM_FAULT_BASE + peer),
                                  QSET_HEALTH_FAULT_RECOVERABLE, now_us / MS);
}

static void clear_comm_fault(void *context, uint8_t peer, uint64_t now_us)
{
    sim_node_t *node = (sim_node_t *)context;

    node->seen.comm_faults_cleared++;
    (void)qset_health_clear_fault(&node->health, (uint16_t)(SIM_COMM_FAULT_BASE + peer),
                                  now_us / MS);
}

static const qset_can_correlator_callbacks_t correlator_callbacks = {
    .now_us = node_clock,
    .raise_comm_fault = raise_comm_fault,
    .clear_comm_fault = clear_comm_fault,
};

/* ---- Setup ---- */

static bool step_failed(const sim_node_t *node, const char *step, int result)
{
    fprintf(stderr, "sim: %s: %s failed (%d)\n", node->name, step, result);
    return false;
}

static bool node_init(sim_bus_t *bus, uint8_t index)
{
    static const qset_can_controller_config_t config = {
        .channel = QSET_CAN_BUS_PRIMARY,
        .nominal_bitrate = SIM_BITRATE,
    };
    sim_node_t *node = &bus->nodes[index];
    int result;

    node->bus = bus;
    node->id = (uint8_t)(index + 1u);
    node->name = node_names[index];
    node->rx_ops = &rx_ops[index];

    result = (int)qset_can_controller_init(&node->controller, &qset_can_mock_driver_ops,
                                           &node->mock, &config);
    if (result != (int)QSET_CAN_DRIVER_OK) {
        return step_failed(node, "controller init", result);
    }
    result = (int)qset_can_mock_set_time_us(&node->mock, bus->now_us);
    if (result != (int)QSET_CAN_DRIVER_OK) {
        return step_failed(node, "mock clock", result);
    }
    result = (int)qset_can_controller_start(&node->controller);
    if (result != (int)QSET_CAN_DRIVER_OK) {
        return step_failed(node, "controller start", result);
    }
    result = (int)qset_can_tx_init(&node->tx, &node->controller, node->tx_storage,
                                   SIM_TX_CAPACITY);
    if (result != (int)QSET_CAN_DRIVER_OK) {
        return step_failed(node, "TX scheduler init", result);
    }
    result = (int)qset_can_violation_reporter_init(&node->reporter, &node->controller,
                                                   &node->tx, bus_clock, bus);
    if (result != (int)QSET_CAN_VIOLATION_OK) {
        return step_failed(node, "violation reporter init", result);
    }
    result = (int)qset_health_init(&node->health, node->id, bus->now_us / MS);
    if (result != (int)QSET_HEALTH_OK) {
        return step_failed(node, "health init", result);
    }
    if (node->id == (uint8_t)QSET_CAN_NODE_OBC) {
        result = (int)qset_can_correlator_init(&node->correlator, &node->controller,
                                               &node->tx, &correlator_callbacks, node);
        if (result != (int)QSET_CAN_CORRELATOR_OK) {
            return step_failed(node, "correlator init", result);
        }
    }
    result = (int)node->rx_ops->init(&node->rx, &node->controller, &handlers, node);
    if (result != (int)QSET_CAN_RX_OK) {
        return step_failed(node, "RX init", result);
    }
    return true;
}

bool sim_bus_init(sim_bus_t *bus, uint64_t start_us)
{
    uint8_t index;

    if (bus == NULL) {
        return false;
    }
    memset(bus, 0, sizeof(*bus));
    bus->now_us = start_us;
    for (index = 0u; index < SIM_NODE_COUNT; index++) {
        if (!node_init(bus, index)) {
            return false;
        }
    }
    return true;
}

sim_node_t *sim_bus_node(sim_bus_t *bus, uint8_t node_id)
{
    if (bus == NULL || node_id < (uint8_t)QSET_CAN_NODE_OBC ||
        node_id > (uint8_t)QSET_CAN_NODE_MPPT) {
        return NULL;
    }
    return &bus->nodes[node_id - 1u];
}

qset_can_rx_result_t sim_node_poll(sim_node_t *node)
{
    if (node == NULL) {
        return QSET_CAN_RX_NULL_POINTER;
    }
    return node->rx_ops->poll(&node->rx);
}
