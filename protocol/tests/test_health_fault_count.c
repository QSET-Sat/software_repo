/* Built with a registry larger than the count limit, so saturation at 254
 * can be reached:
 *   -DQSET_HEALTH_MAX_FAULTS=300u for this file and qset_health.c. */
#include "qset_health.h"

#include <assert.h>
#include <stdio.h>

_Static_assert(QSET_HEALTH_MAX_FAULTS == 300u, "build with -DQSET_HEALTH_MAX_FAULTS=300u");

#define STABLE ((uint64_t)QSET_HEALTH_FAULT_CLEAR_STABILITY_MS)

static uint8_t count_after_tick(qset_health_t *health, uint64_t now_ms)
{
    uint8_t count;
    assert(qset_health_tick(health, now_ms) == QSET_HEALTH_OK);
    assert(qset_health_get_active_fault_count(health, &count) == QSET_HEALTH_OK);
    return count;
}

int main(void)
{
    static qset_health_t health;
    uint32_t i;

    assert(QSET_HEALTH_ACTIVE_FAULT_COUNT_MAX == 254u);
    assert(qset_health_init(&health, QSET_CAN_NODE_OBC, 0u) == QSET_HEALTH_OK);

    /* Counts exactly up to 254. */
    for (i = 0u; i < 253u; i++) {
        assert(qset_health_raise_fault(&health, (uint16_t)i, QSET_HEALTH_FAULT_RECOVERABLE,
                                       0u) == QSET_HEALTH_OK);
    }
    assert(count_after_tick(&health, 0u) == 253u);
    assert(qset_health_raise_fault(&health, 253u, QSET_HEALTH_FAULT_RECOVERABLE, 0u) ==
           QSET_HEALTH_OK);
    assert(count_after_tick(&health, 0u) == 254u);

    /* More distinct faults saturate at 254 and never reach 0xFF. */
    for (i = 254u; i < 300u; i++) {
        assert(qset_health_raise_fault(&health, (uint16_t)i, QSET_HEALTH_FAULT_RECOVERABLE,
                                       0u) == QSET_HEALTH_OK);
        assert(count_after_tick(&health, 0u) == 254u);
    }
    /* Missing nodes on top still saturate. */
    assert(count_after_tick(&health, (uint64_t)QSET_HEALTH_STARTUP_GRACE_MS) == 254u);

    /* The true count is kept: 300 faults + 5 missing nodes = 305. Clearing
     * 51 leaves 254, still saturated; clearing one more shows 253. */
    for (i = 0u; i < 51u; i++) {
        assert(qset_health_clear_fault(&health, (uint16_t)i, QSET_HEALTH_STARTUP_GRACE_MS) ==
               QSET_HEALTH_OK);
    }
    assert(count_after_tick(&health, QSET_HEALTH_STARTUP_GRACE_MS + STABLE) == 254u);
    assert(qset_health_clear_fault(&health, 51u, QSET_HEALTH_STARTUP_GRACE_MS + STABLE) ==
           QSET_HEALTH_OK);
    assert(count_after_tick(&health, QSET_HEALTH_STARTUP_GRACE_MS + 2u * STABLE) == 253u);

    puts("Portable C health manager fault-count saturation: passed");
    return 0;
}
