//! Native Rust / C ABI conformance to the approved version-1 wire contract.
//! Expected frames are specified here, independently of the encoders. The
//! compiled C tests separately exercise the header and linker boundary.

use core::fmt::Debug;
use qset_can_protocol::common::{NodeState, Status};
use qset_can_protocol::ffi::*;
use qset_can_protocol::{heartbeat as hb, node_status as ns, protocol_violation as pv};
use qset_can_protocol::{request_status as rs, *};

const NODES: [u8; 6] = [
    NODE_OBC,
    NODE_ADCS,
    NODE_COMMS,
    NODE_PAYLOAD,
    NODE_BATT,
    NODE_MPPT,
];
const STATES: [NodeState; 5] = [
    NodeState::Starting,
    NodeState::Nominal,
    NodeState::Degraded,
    NodeState::Safe,
    NodeState::Stopping,
];
const REASONS: [pv::ProtocolViolationReason; 4] = [
    pv::ProtocolViolationReason::UnassignedMessageIndex,
    pv::ProtocolViolationReason::WrongDlc,
    pv::ProtocolViolationReason::InvalidOrReservedFieldValue,
    pv::ProtocolViolationReason::UnauthorizedSender,
];
const UPTIMES: [u32; 11] = [
    0,
    1,
    0xff,
    0x100,
    0xffff,
    0x1_0000,
    0xff_ffff,
    0x100_0000,
    0x0102_0304,
    u32::MAX - 1,
    u32::MAX,
];

struct Codec<R, C> {
    encode: fn(R) -> Result<CanFrame, Status>,
    decode: fn(&CanFrame) -> Result<R, Status>,
    to_c: fn(R) -> C,
    c_encode: unsafe extern "C" fn(*const C, *mut CanFrame) -> i32,
    c_decode: unsafe extern "C" fn(*const CanFrame, *mut C) -> i32,
    sample: R,
}

impl<R: Copy + Debug + PartialEq, C: Copy + Debug + PartialEq> Codec<R, C> {
    fn round_trip(&self, message: R, expected: CanFrame) {
        let native = (self.encode)(message).unwrap();
        assert_eq!(native, expected, "message {message:?}");
        let c_message = (self.to_c)(message);
        let mut c_frame = CanFrame {
            id: 0xa5a5,
            dlc: 0xa5,
            data: [0xa5; 8],
        };
        // SAFETY: all ABI arguments point to live, aligned objects of the
        // declared types, with distinct input and output storage.
        assert_eq!(unsafe { (self.c_encode)(&c_message, &mut c_frame) }, 0);
        assert_eq!(c_frame, native, "message {message:?}");

        // Decode frames from either encoder, including nonzero unused bytes.
        let mut dirty = expected;
        dirty.data[usize::from(dirty.dlc)..].fill(0xff);
        for received in [native, c_frame, dirty] {
            assert_eq!((self.decode)(&received), Ok(message));
            let mut decoded = (self.to_c)(self.sample);
            assert_eq!(unsafe { (self.c_decode)(&received, &mut decoded) }, 0);
            assert_eq!(decoded, c_message);
            assert_eq!(unsafe { (self.c_encode)(&decoded, &mut c_frame) }, 0);
            assert_eq!(c_frame, expected);
        }
    }

    fn reject_decode(&self, frame: CanFrame, error: Status) {
        assert_eq!((self.decode)(&frame), Err(error), "frame {frame:?}");
        let sentinel = (self.to_c)(self.sample);
        let mut output = sentinel;
        assert_eq!(
            unsafe { (self.c_decode)(&frame, &mut output) },
            error as i32,
            "frame {frame:?}"
        );
        assert_eq!(output, sentinel);
    }

    fn reject_c_encode(&self, message: C, error: Status) {
        let sentinel = CanFrame {
            id: 0xa5a5,
            dlc: 0xa5,
            data: [0xa5; 8],
        };
        let mut output = sentinel;
        assert_eq!(
            unsafe { (self.c_encode)(&message, &mut output) },
            error as i32,
            "message {message:?}"
        );
        assert_eq!(output, sentinel);
    }

    fn reject_encode(&self, message: R, error: Status) {
        assert_eq!((self.encode)(message), Err(error), "message {message:?}");
        self.reject_c_encode((self.to_c)(message), error);
    }
}

const HEARTBEAT: Codec<hb::Heartbeat, CHeartbeat> = Codec {
    encode: hb::encode,
    decode: hb::decode,
    to_c: |m| CHeartbeat {
        source_node: m.source_node,
        state: m.state.into(),
    },
    c_encode: qset_can_encode_heartbeat,
    c_decode: qset_can_decode_heartbeat,
    sample: hb::Heartbeat {
        source_node: NODE_ADCS,
        state: NodeState::Nominal,
    },
};
const VIOLATION: Codec<pv::ProtocolViolation, CProtocolViolation> = Codec {
    encode: pv::encode,
    decode: pv::decode,
    to_c: |m| CProtocolViolation {
        source_node: m.source_node,
        reason: m.reason.into(),
        offending_id: m.offending_id,
        observed_dlc: m.observed_dlc,
    },
    c_encode: qset_can_encode_protocol_violation,
    c_decode: qset_can_decode_protocol_violation,
    sample: pv::ProtocolViolation {
        source_node: NODE_ADCS,
        reason: REASONS[1],
        offending_id: 0x220,
        observed_dlc: 9,
    },
};
const REQUEST: Codec<rs::RequestStatus, CRequestStatus> = Codec {
    encode: rs::encode,
    decode: rs::decode,
    to_c: |m| CRequestStatus {
        destination_node: m.destination_node,
        sequence: m.sequence,
    },
    c_encode: qset_can_encode_request_status,
    c_decode: qset_can_decode_request_status,
    sample: rs::RequestStatus {
        destination_node: NODE_ADCS,
        sequence: 42,
    },
};
const STATUS: Codec<ns::NodeStatus, CNodeStatus> = Codec {
    encode: ns::encode,
    decode: ns::decode,
    to_c: |m| CNodeStatus {
        source_node: m.source_node,
        sequence: m.sequence,
        state: m.state.into(),
        uptime_s: m.uptime_s,
        active_faults: m.active_faults.unwrap_or(255),
    },
    c_encode: qset_can_encode_node_status,
    c_decode: qset_can_decode_node_status,
    sample: ns::NodeStatus {
        source_node: NODE_ADCS,
        sequence: 42,
        state: NodeState::Nominal,
        uptime_s: 86400,
        active_faults: Some(0),
    },
};

#[test]
fn every_node_state_sequence_and_fault_value_crosses_both_apis() {
    assert_eq!(NODES, [1, 2, 3, 4, 5, 6]);
    assert_eq!(
        REGISTERED_NODES.iter().map(|n| n.id).collect::<Vec<_>>(),
        NODES
    );
    for node in NODES {
        for sequence in 1..=u8::MAX {
            REQUEST.round_trip(
                rs::RequestStatus {
                    destination_node: node,
                    sequence,
                },
                CanFrame {
                    id: 0x200 + u16::from(node) * 16,
                    dlc: 1,
                    data: [sequence, 0, 0, 0, 0, 0, 0, 0],
                },
            );
        }
        for state in STATES {
            HEARTBEAT.round_trip(
                hb::Heartbeat {
                    source_node: node,
                    state,
                },
                CanFrame {
                    id: u16::from(node),
                    dlc: 2,
                    data: [1, state.into(), 0, 0, 0, 0, 0, 0],
                },
            );
            // Exhaust each byte field independently rather than multiplying
            // sequences, uptimes, and counts into an unnecessary full product.
            for byte in 0..=u8::MAX {
                STATUS.round_trip(
                    ns::NodeStatus {
                        source_node: node,
                        state,
                        sequence: byte,
                        uptime_s: 0x0102_0304,
                        active_faults: Some(0),
                    },
                    CanFrame {
                        id: 0x400 + u16::from(node) * 16,
                        dlc: 7,
                        data: [byte, state.into(), 4, 3, 2, 1, 0, 0],
                    },
                );
                let faults = if byte == 255 { None } else { Some(byte) };
                STATUS.round_trip(
                    ns::NodeStatus {
                        source_node: node,
                        state,
                        sequence: 42,
                        uptime_s: 0x0102_0304,
                        active_faults: faults,
                    },
                    CanFrame {
                        id: 0x400 + u16::from(node) * 16,
                        dlc: 7,
                        data: [42, state.into(), 4, 3, 2, 1, byte, 0],
                    },
                );
            }
            for uptime_s in UPTIMES {
                STATUS.round_trip(
                    ns::NodeStatus {
                        source_node: node,
                        state,
                        uptime_s,
                        ..STATUS.sample
                    },
                    CanFrame {
                        id: 0x400 + u16::from(node) * 16,
                        dlc: 7,
                        data: [
                            42,
                            state.into(),
                            uptime_s as u8,
                            (uptime_s >> 8) as u8,
                            (uptime_s >> 16) as u8,
                            (uptime_s >> 24) as u8,
                            0,
                            0,
                        ],
                    },
                );
            }
        }
        for reason in REASONS {
            for offending_id in [0u16, 1, 0xff, 0x100, 0x220, 0x7fe, 0x7ff] {
                for observed_dlc in 0..=15 {
                    VIOLATION.round_trip(
                        pv::ProtocolViolation {
                            source_node: node,
                            reason,
                            offending_id,
                            observed_dlc,
                        },
                        CanFrame {
                            id: 0x100 + u16::from(node) * 16,
                            dlc: 4,
                            data: [
                                reason.into(),
                                offending_id as u8,
                                (offending_id >> 8) as u8,
                                observed_dlc,
                                0,
                                0,
                                0,
                                0,
                            ],
                        },
                    );
                }
            }
        }
    }
}

// Independent classification from the SPEC.md ranges and approved node table.
fn expected_id(id: u16) -> Result<IdParts, Status> {
    let (tier, node, index) = match id {
        0x000..=0x00f => (Tier::Heartbeat, id as u8, 0),
        0x100..=0x1ff => (Tier::Error, ((id % 256) / 16) as u8, (id % 16) as u8),
        0x200..=0x2ff => (Tier::Command, ((id % 256) / 16) as u8, (id % 16) as u8),
        0x400..=0x4ff => (Tier::Telemetry, ((id % 256) / 16) as u8, (id % 16) as u8),
        _ => return Err(Status::BadId),
    };
    if !(1..=6).contains(&node) {
        return Err(Status::BadNode);
    }
    Ok(IdParts { tier, node, index })
}

fn check_message_id<R: Copy + Debug + PartialEq, C: Copy + Debug + PartialEq>(
    codec: &Codec<R, C>,
    id: u16,
    tier: Tier,
) {
    let mut frame = (codec.encode)(codec.sample).unwrap();
    frame.id = id;
    let error = match expected_id(id) {
        Err(error) => error,
        Ok(parts) if parts.tier != tier => Status::BadTier,
        Ok(parts) if parts.index != 0 => Status::BadIndex,
        Ok(_) => {
            let decoded = (codec.decode)(&frame).unwrap();
            let mut output = (codec.to_c)(codec.sample);
            assert_eq!(unsafe { (codec.c_decode)(&frame, &mut output) }, 0);
            assert_eq!(output, (codec.to_c)(decoded));
            return;
        }
    };
    codec.reject_decode(frame, error);
}

#[test]
fn every_can_id_has_the_expected_category_in_rust_and_c() {
    for id in 0..=u16::MAX {
        let expected = expected_id(id);
        assert_eq!(parse_id(id), expected, "id {id:#x}");
        let (mut tier, mut node, mut index) = (0xa5, 0xa5, 0xa5);
        let status = unsafe { qset_can_parse_id(id, &mut tier, &mut node, &mut index) };
        match expected {
            Ok(parts) => {
                assert_eq!(status, 0);
                assert_eq!(
                    (tier, node, index),
                    (parts.tier as u8, parts.node, parts.index)
                );
                assert_eq!(make_id(parts), Ok(id));
                let mut output = 0xffff;
                assert_eq!(
                    unsafe { qset_can_make_id(tier, node, index, &mut output) },
                    0
                );
                assert_eq!(output, id);
            }
            Err(error) => {
                assert_eq!(status, error as i32, "id {id:#x}");
                assert_eq!((tier, node, index), (0xa5, 0xa5, 0xa5));
            }
        }
        for dlc in [0, 8, 9, 255] {
            let frame = CanFrame {
                id,
                dlc,
                data: [0xff; 8],
            };
            let validation = expected.and_then(|parts| {
                if dlc > 8 {
                    Err(Status::BadDlc)
                } else {
                    Ok(parts)
                }
            });
            assert_eq!(validate_frame(&frame), validation);
            assert_eq!(
                unsafe { qset_can_validate_frame(&frame) },
                validation.map_or_else(|e| e as i32, |_| 0)
            );
        }
        check_message_id(&HEARTBEAT, id, Tier::Heartbeat);
        check_message_id(&VIOLATION, id, Tier::Error);
        check_message_id(&REQUEST, id, Tier::Command);
        check_message_id(&STATUS, id, Tier::Telemetry);
    }
}

fn check_dlc<R: Copy + Debug + PartialEq, C: Copy + Debug + PartialEq>(codec: &Codec<R, C>) {
    let valid = (codec.encode)(codec.sample).unwrap();
    for dlc in 0..=u8::MAX {
        if dlc != valid.dlc {
            codec.reject_decode(CanFrame { dlc, ..valid }, Status::BadDlc);
        }
    }
    // Structural DLC rejection precedes message-tier/index checks; the exact
    // message DLC check follows tier/index checks for structurally valid DLCs.
    for (id, dlc, error) in [
        (0x300, 9, Status::BadId),
        (0x170, 9, Status::BadNode),
        (0x121, 9, Status::BadDlc),
        (0x221, 9, Status::BadDlc),
    ] {
        codec.reject_decode(
            CanFrame {
                id,
                dlc,
                data: [0xff; 8],
            },
            error,
        );
    }
}

#[test]
fn every_dlc_and_malformed_payload_returns_the_expected_error() {
    check_dlc(&HEARTBEAT);
    check_dlc(&VIOLATION);
    check_dlc(&REQUEST);
    check_dlc(&STATUS);
    for byte in 0..=u8::MAX {
        if !NODES.contains(&byte) {
            HEARTBEAT.reject_encode(
                hb::Heartbeat {
                    source_node: byte,
                    ..HEARTBEAT.sample
                },
                Status::BadNode,
            );
            VIOLATION.reject_encode(
                pv::ProtocolViolation {
                    source_node: byte,
                    ..VIOLATION.sample
                },
                Status::BadNode,
            );
            REQUEST.reject_encode(
                rs::RequestStatus {
                    destination_node: byte,
                    ..REQUEST.sample
                },
                Status::BadNode,
            );
            STATUS.reject_encode(
                ns::NodeStatus {
                    source_node: byte,
                    ..STATUS.sample
                },
                Status::BadNode,
            );
        }
        if byte != 1 {
            let mut frame = hb::encode(HEARTBEAT.sample).unwrap();
            frame.data[0] = byte;
            HEARTBEAT.reject_decode(frame, Status::BadValue);
        }
        if byte > 4 {
            let mut frame = hb::encode(HEARTBEAT.sample).unwrap();
            frame.data[1] = byte;
            HEARTBEAT.reject_decode(frame, Status::BadValue);
            let mut frame = ns::encode(STATUS.sample).unwrap();
            frame.data[1] = byte;
            STATUS.reject_decode(frame, Status::BadValue);
            HEARTBEAT.reject_c_encode(
                CHeartbeat {
                    source_node: NODE_ADCS,
                    state: byte,
                },
                Status::BadValue,
            );
            STATUS.reject_c_encode(
                CNodeStatus {
                    state: byte,
                    ..(STATUS.to_c)(STATUS.sample)
                },
                Status::BadValue,
            );
        }
        if !(1..=4).contains(&byte) {
            let mut frame = pv::encode(VIOLATION.sample).unwrap();
            frame.data[0] = byte;
            VIOLATION.reject_decode(frame, Status::BadValue);
            VIOLATION.reject_c_encode(
                CProtocolViolation {
                    reason: byte,
                    ..(VIOLATION.to_c)(VIOLATION.sample)
                },
                Status::BadValue,
            );
        }
        if byte > 15 {
            let message = pv::ProtocolViolation {
                observed_dlc: byte,
                ..VIOLATION.sample
            };
            VIOLATION.reject_encode(message, Status::BadValue);
            let mut frame = pv::encode(VIOLATION.sample).unwrap();
            frame.data[3] = byte;
            VIOLATION.reject_decode(frame, Status::BadValue);
        }
    }
    for offending_id in [0x800u16, 0x801, 0xffff] {
        VIOLATION.reject_encode(
            pv::ProtocolViolation {
                offending_id,
                ..VIOLATION.sample
            },
            Status::BadValue,
        );
        let mut frame = pv::encode(VIOLATION.sample).unwrap();
        frame.data[1] = offending_id as u8;
        frame.data[2] = (offending_id >> 8) as u8;
        VIOLATION.reject_decode(frame, Status::BadValue);
    }
    REQUEST.reject_encode(
        rs::RequestStatus {
            sequence: 0,
            ..REQUEST.sample
        },
        Status::BadValue,
    );
    REQUEST.reject_decode(
        CanFrame {
            id: 0x220,
            dlc: 1,
            data: [0; 8],
        },
        Status::BadValue,
    );
    // The native Option distinguishes invalid count 255 from unavailable;
    // the ABI uses the single byte 0xFF to represent unavailable.
    assert_eq!(
        ns::encode(ns::NodeStatus {
            active_faults: Some(255),
            ..STATUS.sample
        }),
        Err(Status::BadValue)
    );
}

#[test]
fn id_construction_checks_every_node_index_and_raw_tier() {
    for tier in [Tier::Heartbeat, Tier::Error, Tier::Command, Tier::Telemetry] {
        for node in 0..=u8::MAX {
            for index in 0..=u8::MAX {
                let expected_error = if !NODES.contains(&node) {
                    Some(Status::BadNode)
                } else if index > 15 || (tier == Tier::Heartbeat && index != 0) {
                    Some(Status::BadIndex)
                } else {
                    None
                };
                let parts = IdParts { tier, node, index };
                let native = make_id(parts);
                let mut output = 0xa5a5;
                let status = unsafe { qset_can_make_id(tier as u8, node, index, &mut output) };
                if let Some(error) = expected_error {
                    assert_eq!(native, Err(error));
                    assert_eq!(status, error as i32);
                    assert_eq!(output, 0xa5a5);
                } else {
                    assert_eq!(status, 0);
                    assert_eq!(native, Ok(output));
                    assert_eq!(expected_id(output), Ok(parts));
                }
            }
        }
    }
    for tier in 4..=u8::MAX {
        let mut output = 0xa5a5;
        assert_eq!(
            unsafe { qset_can_make_id(tier, 0, 255, &mut output) },
            Status::BadTier as i32
        );
        assert_eq!(output, 0xa5a5);
    }
}
