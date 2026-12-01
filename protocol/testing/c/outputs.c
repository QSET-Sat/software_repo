#include "qset_can.h"
#include "check.h"

#include <string.h>

/* Snapshot C-initialized storage without passing the snapshot through Rust:
 * Rust values can have uninitialized padding after a move, even when every
 * named field is initialized. Read object representations only as bytes. */
#define CHECK_OUTPUT(name, type)                                                 \
    do {                                                                        \
        struct {                                                                \
            unsigned char before[16];                                           \
            type message;                                                       \
            unsigned char after[16];                                            \
        } storage;                                                              \
        unsigned char snapshot[sizeof(storage)];                                \
        qset_can_frame_t encoded;                                               \
        int32_t status;                                                         \
        memset(&storage, 0xa5, sizeof(storage));                                 \
        memcpy(snapshot, &storage, sizeof(storage));                             \
        status = qset_can_decode_##name(frame, &storage.message);                \
        CHECK(memcmp(storage.before, snapshot, sizeof(storage.before)) == 0);    \
        for (size_t i = 0; i < sizeof(storage.after); ++i) {                       \
            CHECK(storage.after[i] == 0xa5);                                     \
        }                                                                       \
        if (status != QSET_CAN_OK) {                                             \
            CHECK(memcmp(&storage, snapshot, sizeof(storage)) == 0);              \
        } else {                                                                \
            CHECK(qset_can_encode_##name(&storage.message, &encoded) == 0);       \
            CHECK(encoded.id == frame->id && encoded.dlc == frame->dlc);         \
            CHECK(memcmp(encoded.data, frame->data, frame->dlc) == 0);            \
            for (size_t i = frame->dlc; i < 8; ++i) {                             \
                CHECK(encoded.data[i] == 0);                                     \
            }                                                                   \
        }                                                                       \
        memset(&storage, 0x5a, sizeof(storage));                                 \
        memcpy(snapshot, &storage, sizeof(storage));                             \
        CHECK(qset_can_decode_##name(NULL, &storage.message) ==                   \
              QSET_CAN_NULL_POINTER);                                           \
        CHECK(memcmp(&storage, snapshot, sizeof(storage)) == 0);                  \
        CHECK(qset_can_decode_##name(frame, NULL) == QSET_CAN_NULL_POINTER);      \
        CHECK(qset_can_decode_##name(NULL, NULL) == QSET_CAN_NULL_POINTER);       \
    } while (0)

void qset_test_outputs(const qset_can_frame_t *frame)
{
    CHECK_OUTPUT(heartbeat, qset_can_heartbeat_t);
    CHECK_OUTPUT(protocol_violation, qset_can_protocol_violation_t);
    CHECK_OUTPUT(request_status, qset_can_request_status_t);
    CHECK_OUTPUT(node_status, qset_can_node_status_t);
}
