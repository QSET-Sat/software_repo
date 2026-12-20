#ifndef SIM_NODE_H
#define SIM_NODE_H

/* Multi-node simulation for host tests (issue 16). This part builds the
 * nodes; later parts add the bus between them and simulated time.
 *
 * One test process holds all six registered nodes. Each node is built from
 * the same parts its firmware uses: its own mock CAN controller, plus the
 * real transport, TX scheduler, RX path, violation reporter and health
 * manager, and on the OBC the request correlator. Only the CAN controller is
 * fake.
 *
 * ONE RX PATH PER NODE
 * qset_can_rx.c reads QSET_LOCAL_NODE_ID at compile time, so a normal build
 * holds a single node. sim_rx_node.c compiles it once per node and renames
 * its three public functions with the node's name (qset_can_rx_init becomes
 * qset_can_rx_init_ADCS, and so on), so all six copies link into one test.
 * sim_node.c reaches each node's copy through sim_rx_ops_t and never reads
 * QSET_LOCAL_NODE_ID itself.
 *
 * TIME
 * sim_bus_t.now_us is the one simulated clock, in microseconds. Every node
 * reads it: the violation reporter and the correlator through their clock
 * callbacks, and the health manager in milliseconds (now_us / 1000). Each
 * mock's receive timestamp is set to the same value at init.
 *
 * NOT HANDLED YET (later steps)
 * - Moving frames between nodes. The mock is a loopback: a frame a node
 *   transmits comes back into its own receive queue. Until the bus exists,
 *   tests put frames into a node with qset_can_mock_inject_receive, and
 *   nothing calls qset_can_tx_poll.
 * - Advancing the clock, and ticking health and the correlator.
 * - Replying to status requests and sending heartbeats.
 */

#include "qset_can.h"
#include "qset_can_correlator.h"
#include "qset_can_mock.h"
#include "qset_can_rx.h"
#include "qset_can_transport.h"
#include "qset_can_tx.h"
#include "qset_can_violation_reporter.h"
#include "qset_health.h"

#include <stdbool.h>
#include <stdint.h>

/* Nodes 0x1 (OBC) to 0x6 (MPPT); nodes[i] holds node ID i + 1. */
#define SIM_NODE_COUNT 6u
#define SIM_TX_CAPACITY 16u
#define SIM_BITRATE 1000000u

/* Health-manager fault ID for "the OBC got no reply from node": base + node
 * ID, as in the correlator tests. */
#define SIM_COMM_FAULT_BASE 0x0100u

/* Each node's copy of the RX path, built by sim_rx_node.c. */
typedef struct {
    qset_can_rx_result_t (*init)(qset_can_rx_t *rx,
                                 qset_can_controller_t *controller,
                                 const qset_can_rx_handlers_t *handlers,
                                 void *context);
    qset_can_rx_result_t (*poll)(qset_can_rx_t *rx);
    qset_can_rx_result_t (*process)(qset_can_rx_t *rx, const qset_can_rx_item_t *item);
} sim_rx_ops_t;

/* Declares one node's renamed RX functions. sim_rx_node.c includes this
 * header, so the compiler checks each definition against these declarations.
 * The list must match NODES in the Makefile. */
#define SIM_DECLARE_RX(NODE)                                                   \
    qset_can_rx_result_t qset_can_rx_init_##NODE(                              \
        qset_can_rx_t *rx,                                                     \
        qset_can_controller_t *controller,                                     \
        const qset_can_rx_handlers_t *handlers,                                \
        void *context);                                                        \
    qset_can_rx_result_t qset_can_rx_poll_##NODE(qset_can_rx_t *rx);           \
    qset_can_rx_result_t qset_can_rx_process_##NODE(qset_can_rx_t *rx,         \
                                                    const qset_can_rx_item_t *item)

SIM_DECLARE_RX(OBC);
SIM_DECLARE_RX(ADCS);
SIM_DECLARE_RX(COMMS);
SIM_DECLARE_RX(PAYLOAD);
SIM_DECLARE_RX(BATT);
SIM_DECLARE_RX(MPPT);

/* What a node's handlers and callbacks have seen, for tests to check. Each
 * count goes up once per call; last_* holds the most recent one. */
typedef struct {
    uint32_t heartbeats; /* on_heartbeat */
    qset_can_heartbeat_t last_heartbeat;
    qset_health_result_t last_heartbeat_result; /* from qset_health_heartbeat_received */

    uint32_t requests; /* on_request_status (subsystems) */
    qset_can_request_status_t last_request;

    uint32_t statuses; /* on_node_status (OBC) */
    qset_can_node_status_t last_status;
    qset_can_correlator_result_t last_status_result; /* from the correlator */

    uint32_t violations; /* on_protocol_violation (OBC) */
    qset_can_protocol_violation_t last_violation;

    uint32_t reports; /* report_violation: errors this node owns */
    qset_can_protocol_violation_t last_report;
    qset_can_violation_result_t last_report_result; /* from the reporter */

    uint32_t comm_faults_raised; /* correlator callbacks (OBC) */
    uint32_t comm_faults_cleared;
} sim_node_seen_t;

struct sim_bus;

/* One logical node. Tests may read every field, and may use the mock
 * controls (qset_can_mock_*) on mock directly. Everything else is changed
 * only through the parts' own APIs. */
typedef struct {
    struct sim_bus *bus;
    uint8_t id;       /* QSET_CAN_NODE_* */
    const char *name; /* "OBC", "ADCS", ... */
    const sim_rx_ops_t *rx_ops;

    qset_can_mock_t mock;
    qset_can_controller_t controller;
    qset_can_tx_t tx;
    qset_can_frame_t tx_storage[SIM_TX_CAPACITY];
    qset_can_rx_t rx;
    qset_can_violation_reporter_t reporter;
    qset_health_t health;
    qset_can_correlator_t correlator; /* initialized on the OBC only */

    sim_node_seen_t seen;
} sim_node_t;

typedef struct sim_bus {
    uint64_t now_us;
    sim_node_t nodes[SIM_NODE_COUNT];
} sim_bus_t;

/* Zeroes the bus, sets the clock to start_us and brings up every node: mock
 * and controller initialized and started (ERROR_ACTIVE), TX scheduler,
 * violation reporter and RX path bound to it, and the health manager started
 * for that node (state Starting). The OBC's correlator is also initialized.
 * Returns false, after printing which node and step failed, if any step
 * fails. */
bool sim_bus_init(sim_bus_t *bus, uint64_t start_us);

/* The node with this ID, or null if node_id is not a registered node. */
sim_node_t *sim_bus_node(sim_bus_t *bus, uint8_t node_id);

/* Takes one frame from the node's controller and runs it through the node's
 * own RX path (qset_can_rx_poll for that node). */
qset_can_rx_result_t sim_node_poll(sim_node_t *node);

#endif
