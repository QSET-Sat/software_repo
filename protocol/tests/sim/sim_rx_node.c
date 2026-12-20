/* Builds the real RX path (src/qset_can_rx.c) for one simulated node.
 *
 * make sim-test compiles this file once per node with
 *     -Ibuild/node/<NODE> -DSIM_NODE=<NODE>
 * The node's generated config sets QSET_LOCAL_NODE_ID, and the defines below
 * rename the RX path's public functions to qset_can_rx_init_<NODE> and so on,
 * so the six copies can link into one test (see sim_node.h). The RX code
 * itself is included unchanged.
 */
#ifndef SIM_NODE
#error "SIM_NODE must name the node, e.g. -DSIM_NODE=ADCS"
#endif

#define SIM_CAT(a, b) a##b
#define SIM_XCAT(a, b) SIM_CAT(a, b)

#define qset_can_rx_init SIM_XCAT(qset_can_rx_init_, SIM_NODE)
#define qset_can_rx_poll SIM_XCAT(qset_can_rx_poll_, SIM_NODE)
#define qset_can_rx_process SIM_XCAT(qset_can_rx_process_, SIM_NODE)

/* Included before the RX code so its renamed definitions are checked against
 * the declarations sim_node.c uses. */
#include "sim_node.h"

#include "../../src/qset_can_rx.c"

_Static_assert(QSET_LOCAL_NODE_ID == SIM_XCAT(QSET_CAN_NODE_, SIM_NODE),
               "SIM_NODE and the node config in -Ibuild/node/<NODE> must name the same node");
