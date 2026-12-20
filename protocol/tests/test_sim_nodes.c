/* Host tests for the multi-node simulation's nodes (issue 16, sim_node.h).
 * `make sim-test` builds the RX path once per node and links all six nodes
 * into this one test.
 *
 * These cases check the nodes themselves before the bus exists: every node
 * comes up with its own controller, health manager and identity, frames
 * given to one node's mock reach only that node, and each node's RX path
 * makes that node's routing decisions. Frames are encoded with the real
 * codecs and injected straight into a node's mock.
 *
 * CHECK is used instead of assert(): assert() calls disappear when NDEBUG is
 * defined, so the tests would "pass" without running (JPL Rule 5).
 */
#include "sim_node.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define START_US UINT64_C(1000000)

#define CHECK(condition) check((condition) != 0, #condition, __LINE__)

static const char *current_case = "setup";

static void check(int passed, const char *text, int line)
{
    if (!passed) {
        fprintf(stderr, "FAILED  sim nodes case \"%s\", line %d: %s\n", current_case, line,
                text);
        exit(1);
    }
}

/* Large, so kept out of the stack. Each case starts it fresh. */
static sim_bus_t bus;

static void start_case(const char *name)
{
    current_case = name;
    CHECK(sim_bus_init(&bus, START_US));
}

static sim_node_t *node(uint8_t id)
{
    sim_node_t *found = sim_bus_node(&bus, id);

    CHECK(found != NULL);
    return found;
}

static bool is_subsystem(uint8_t id)
{
    return id != (uint8_t)QSET_CAN_NODE_OBC;
}

static void inject(sim_node_t *target, const qset_can_frame_t *frame)
{
    CHECK(qset_can_mock_inject_receive(&target->mock, frame) == QSET_CAN_DRIVER_OK);
}

static qset_can_frame_t request_frame(uint8_t destination, uint8_t sequence)
{
    const qset_can_request_status_t request = {
        .destination_node = destination,
        .sequence = sequence,
    };
    qset_can_frame_t frame;

    CHECK(qset_can_encode_request_status(&request, &frame) == QSET_CAN_OK);
    return frame;
}

static qset_can_frame_t heartbeat_frame(uint8_t source, qset_can_node_state_t state)
{
    const qset_can_heartbeat_t heartbeat = {
        .source_node = source,
        .state = (uint8_t)state,
    };
    qset_can_frame_t frame;

    CHECK(qset_can_encode_heartbeat(&heartbeat, &frame) == QSET_CAN_OK);
    return frame;
}

static uint32_t invalid_frames(const sim_node_t *n)
{
    qset_can_diagnostics_t diagnostics;

    CHECK(qset_can_controller_get_diagnostics(&n->controller, &diagnostics) ==
          QSET_CAN_DRIVER_OK);
    return diagnostics.invalid_frames;
}

/* ---- Cases ---- */

static void test_every_node_starts(void)
{
    static const char *const names[SIM_NODE_COUNT] = {
        "OBC", "ADCS", "COMMS", "PAYLOAD", "BATT", "MPPT",
    };
    uint8_t id;

    start_case("every registered node starts with its own parts");
    CHECK(bus.now_us == START_US);
    CHECK(sim_bus_node(&bus, 0u) == NULL);
    CHECK(sim_bus_node(&bus, (uint8_t)(QSET_CAN_NODE_MPPT + 1u)) == NULL);

    for (id = (uint8_t)QSET_CAN_NODE_OBC; id <= (uint8_t)QSET_CAN_NODE_MPPT; id++) {
        sim_node_t *n = node(id);
        qset_can_controller_state_t controller_state;
        qset_can_node_state_t health_state;
        qset_can_correlator_node_info_t info;
        uint8_t peer;

        CHECK(n->id == id);
        CHECK(n->bus == &bus);
        CHECK(strcmp(n->name, names[id - 1u]) == 0);
        CHECK(n->controller.driver_context == &n->mock);

        CHECK(qset_can_controller_get_state(&n->controller, &controller_state) ==
              QSET_CAN_DRIVER_OK);
        CHECK(controller_state == QSET_CAN_CONTROLLER_ERROR_ACTIVE);

        CHECK(qset_health_get_state(&n->health, &health_state) == QSET_HEALTH_OK);
        CHECK(health_state == QSET_CAN_NODE_STATE_STARTING);

        /* The OBC watches every subsystem; a subsystem watches only the OBC. */
        for (peer = (uint8_t)QSET_CAN_NODE_OBC; peer <= (uint8_t)QSET_CAN_NODE_MPPT; peer++) {
            bool monitored;
            bool expected = is_subsystem(id) ? peer == (uint8_t)QSET_CAN_NODE_OBC
                                             : peer != (uint8_t)QSET_CAN_NODE_OBC;

            CHECK(qset_health_is_monitored(&n->health, peer, &monitored) == QSET_HEALTH_OK);
            CHECK(monitored == expected);
        }

        /* Only the OBC has a correlator; every destination starts idle at
         * sequence 1. */
        if (is_subsystem(id)) {
            CHECK(qset_can_correlator_get_node(&n->correlator, (uint8_t)QSET_CAN_NODE_ADCS,
                                               &info) == QSET_CAN_CORRELATOR_INVALID_STATE);
        } else {
            for (peer = (uint8_t)QSET_CAN_NODE_ADCS; peer <= (uint8_t)QSET_CAN_NODE_MPPT;
                 peer++) {
                CHECK(qset_can_correlator_get_node(&n->correlator, peer, &info) ==
                      QSET_CAN_CORRELATOR_OK);
                CHECK(info.outstanding == 0u);
                CHECK(info.next_sequence == 1u);
                CHECK(info.comm_fault == 0u);
            }
        }
    }
}

static void test_each_node_has_its_own_mock(void)
{
    const qset_can_frame_t frame = request_frame((uint8_t)QSET_CAN_NODE_COMMS, 7u);
    uint8_t id;

    start_case("a frame given to one node's mock reaches only that node");
    inject(node((uint8_t)QSET_CAN_NODE_COMMS), &frame);

    for (id = (uint8_t)QSET_CAN_NODE_OBC; id <= (uint8_t)QSET_CAN_NODE_MPPT; id++) {
        qset_can_rx_result_t expected =
            id == (uint8_t)QSET_CAN_NODE_COMMS ? QSET_CAN_RX_OK : QSET_CAN_RX_NO_FRAME;

        CHECK(sim_node_poll(node(id)) == expected);
    }
    CHECK(node((uint8_t)QSET_CAN_NODE_COMMS)->seen.requests == 1u);
    CHECK(node((uint8_t)QSET_CAN_NODE_COMMS)->seen.last_request.sequence == 7u);
    CHECK(sim_node_poll(node((uint8_t)QSET_CAN_NODE_COMMS)) == QSET_CAN_RX_NO_FRAME);
}

/* If two nodes shared one RX build, they would agree on who a command is
 * for. Each copy must accept only its own node's commands. */
static void test_each_node_routes_as_itself(void)
{
    uint8_t destination;

    start_case("each node's RX path accepts only commands for that node");
    for (destination = (uint8_t)QSET_CAN_NODE_ADCS; destination <= (uint8_t)QSET_CAN_NODE_MPPT;
         destination++) {
        const qset_can_frame_t frame = request_frame(destination, destination);
        uint8_t id;

        for (id = (uint8_t)QSET_CAN_NODE_OBC; id <= (uint8_t)QSET_CAN_NODE_MPPT; id++) {
            sim_node_t *n = node(id);
            uint32_t before = n->seen.requests;
            qset_can_rx_result_t expected =
                id == destination ? QSET_CAN_RX_OK : QSET_CAN_RX_IGNORED;

            inject(n, &frame);
            CHECK(sim_node_poll(n) == expected);
            CHECK(n->seen.requests == before + (id == destination ? 1u : 0u));
        }
        CHECK(node(destination)->seen.last_request.destination_node == destination);
        CHECK(node(destination)->seen.last_request.sequence == destination);
    }

    /* A command addressed to the OBC came from some other node (A2): rejected
     * and counted by the OBC only. */
    {
        const qset_can_frame_t frame = request_frame((uint8_t)QSET_CAN_NODE_OBC, 1u);
        sim_node_t *obc = node((uint8_t)QSET_CAN_NODE_OBC);

        inject(obc, &frame);
        CHECK(sim_node_poll(obc) == QSET_CAN_RX_REJECTED);
        CHECK(invalid_frames(obc) == 1u);
        CHECK(obc->seen.reports == 0u);
        CHECK(invalid_frames(node((uint8_t)QSET_CAN_NODE_ADCS)) == 0u);
    }
}

static void test_heartbeats_reach_health(void)
{
    const qset_can_frame_t from_obc =
        heartbeat_frame((uint8_t)QSET_CAN_NODE_OBC, QSET_CAN_NODE_STATE_NOMINAL);
    sim_node_t *adcs;
    sim_node_t *obc;
    qset_health_peer_t peer;

    start_case("a heartbeat reaches the receiving node's health manager");
    adcs = node((uint8_t)QSET_CAN_NODE_ADCS);
    obc = node((uint8_t)QSET_CAN_NODE_OBC);

    inject(adcs, &from_obc);
    CHECK(sim_node_poll(adcs) == QSET_CAN_RX_OK);
    CHECK(adcs->seen.heartbeats == 1u);
    CHECK(adcs->seen.last_heartbeat_result == QSET_HEALTH_OK);
    CHECK(qset_health_get_peer(&adcs->health, (uint8_t)QSET_CAN_NODE_OBC, &peer) ==
          QSET_HEALTH_OK);
    CHECK(peer.heard);
    CHECK(peer.last_state == QSET_CAN_NODE_STATE_NOMINAL);
    CHECK(peer.last_heard_ms == START_US / 1000u);

    /* A frame that claims to come from the receiving node is ignored (A1). */
    inject(obc, &from_obc);
    CHECK(sim_node_poll(obc) == QSET_CAN_RX_IGNORED);
    CHECK(obc->seen.heartbeats == 0u);
}

static void test_obc_routes_status_to_its_correlator(void)
{
    const qset_can_node_status_t status = {
        .source_node = (uint8_t)QSET_CAN_NODE_BATT,
        .sequence = 0u, /* unsolicited */
        .state = (uint8_t)QSET_CAN_NODE_STATE_NOMINAL,
        .uptime_s = 1u,
        .active_faults = 0u,
    };
    qset_can_frame_t frame;
    sim_node_t *obc;
    sim_node_t *adcs;

    start_case("node status reaches the OBC's correlator and no other node");
    obc = node((uint8_t)QSET_CAN_NODE_OBC);
    adcs = node((uint8_t)QSET_CAN_NODE_ADCS);
    CHECK(qset_can_encode_node_status(&status, &frame) == QSET_CAN_OK);

    inject(obc, &frame);
    CHECK(sim_node_poll(obc) == QSET_CAN_RX_OK);
    CHECK(obc->seen.statuses == 1u);
    CHECK(obc->seen.last_status.source_node == (uint8_t)QSET_CAN_NODE_BATT);
    CHECK(obc->seen.last_status_result == QSET_CAN_CORRELATOR_UNSOLICITED);

    inject(adcs, &frame);
    CHECK(sim_node_poll(adcs) == QSET_CAN_RX_IGNORED);
    CHECK(adcs->seen.statuses == 0u);
}

int main(void)
{
    test_every_node_starts();
    test_each_node_has_its_own_mock();
    test_each_node_routes_as_itself();
    test_heartbeats_reach_health();
    test_obc_routes_status_to_its_correlator();
    printf("PASSED  sim node tests (%u nodes)\n", (unsigned)SIM_NODE_COUNT);
    return 0;
}
