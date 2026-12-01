#ifndef QSET_TEST_CHECK_H
#define QSET_TEST_CHECK_H

#include <stdio.h>
#include <stdlib.h>

/* Unlike assert(), checks must still execute in optimized fuzz builds. */
#define CHECK(condition)                                                        \
    do {                                                                        \
        if (!(condition)) {                                                     \
            fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition);       \
            abort();                                                            \
        }                                                                       \
    } while (0)

#endif
