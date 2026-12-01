//! Host-only assertions shared by property tests and coverage-guided fuzzing.

use core::fmt::Debug;
use qset_can_protocol::common::{NodeState, Status};
use qset_can_protocol::ffi::*;
use qset_can_protocol::{heartbeat as hb, node_status as ns, protocol_violation as pv};
use qset_can_protocol::{request_status as rs, *};

pub const FRAME_BYTES: usize = 11;
pub const MAX_FRAMES: usize = 16;

extern "C" {
    fn qset_test_outputs(frame: *const CanFrame);
    fn qset_test_OBC(frames: *const CanFrame, count: usize);
    fn qset_test_ADCS(frames: *const CanFrame, count: usize);
    fn qset_test_COMMS(frames: *const CanFrame, count: usize);
    fn qset_test_PAYLOAD(frames: *const CanFrame, count: usize);
    fn qset_test_BATT(frames: *const CanFrame, count: usize);
    fn qset_test_MPPT(frames: *const CanFrame, count: usize);
}

/// Zero-pad short inputs; arbitrary bytes always exercise a frame, not a
/// rejected fuzz-input format. DLC is deliberately never clamped.
pub fn frame_from_bytes(bytes: &[u8]) -> CanFrame {
    let mut raw = [0; FRAME_BYTES];
    let count = bytes.len().min(raw.len());
    raw[..count].copy_from_slice(&bytes[..count]);
    CanFrame {
        id: u16::from_le_bytes([raw[0], raw[1]]),
        dlc: raw[2],
        data: raw[3..].try_into().unwrap(),
    }
}

pub fn check_id(id: u16) {
    let mut tier = 0xa5;
    let mut node = 0x5a;
    let mut index = 0xff;
    // SAFETY: distinct, live, correctly aligned output objects.
    let status = unsafe { qset_can_parse_id(id, &mut tier, &mut node, &mut index) };
    match parse_id(id) {
        Ok(parts) => {
            assert_eq!(status, 0);
            assert_eq!(
                (tier, node, index),
                (parts.tier as u8, parts.node, parts.index)
            );
            assert_eq!(make_id(parts), Ok(id));
            let mut encoded = 0xffff;
            assert_eq!(
                unsafe { qset_can_make_id(tier, node, index, &mut encoded) },
                0
            );
            assert_eq!(encoded, id);
        }
        Err(error) => {
            assert_eq!(status, error as i32);
            assert_eq!((tier, node, index), (0xa5, 0x5a, 0xff));
        }
    }
    // A missing required output must not change any other output.
    for missing in 0..3 {
        let mut outputs = [0xa5u8; 3];
        let [a, b, c] = &mut outputs;
        let mut pointers = [a as *mut u8, b as *mut u8, c as *mut u8];
        pointers[missing] = core::ptr::null_mut();
        assert_eq!(
            unsafe { qset_can_parse_id(id, pointers[0], pointers[1], pointers[2]) },
            Status::NullPointer as i32
        );
        assert_eq!(outputs, [0xa5; 3]);
    }
}

fn codec<R: Copy + Debug + Eq, C: Copy + Debug + Eq>(
    frame: &CanFrame,
    encode: fn(R) -> Result<CanFrame, Status>,
    decode: fn(&CanFrame) -> Result<R, Status>,
    to_c: fn(R) -> C,
    c_decode: unsafe extern "C" fn(*const CanFrame, *mut C) -> i32,
    c_encode: unsafe extern "C" fn(*const C, *mut CanFrame) -> i32,
    sentinel: C,
) {
    let original = *frame;
    let mut output = sentinel;
    // SAFETY: live aligned input/output objects of the declared types.
    let status = unsafe { c_decode(frame, &mut output) };
    match decode(frame) {
        Ok(message) => {
            assert_eq!(status, 0);
            assert_eq!(output, to_c(message));
            let canonical = encode(message).unwrap();
            let mut expected = *frame;
            expected.data[usize::from(expected.dlc)..].fill(0);
            assert_eq!(canonical, expected);
            assert_eq!(decode(&canonical), Ok(message));
            assert_eq!(encode(decode(&canonical).unwrap()), Ok(canonical));
            let mut encoded = original;
            assert_eq!(unsafe { c_encode(&output, &mut encoded) }, 0);
            assert_eq!(encoded, canonical);
        }
        Err(error) => {
            assert_eq!(status, error as i32);
            assert_eq!(output, sentinel);
        }
    }
    assert_eq!(*frame, original);
}

pub fn check_frame(frame: &CanFrame) {
    check_id(frame.id);
    let original = *frame;
    let expected = validate_frame(frame).map_or_else(|e| e as i32, |_| 0);
    assert_eq!(unsafe { qset_can_validate_frame(frame) }, expected);
    codec(
        frame,
        hb::encode,
        hb::decode,
        |m| CHeartbeat {
            source_node: m.source_node,
            state: m.state.into(),
        },
        qset_can_decode_heartbeat,
        qset_can_encode_heartbeat,
        CHeartbeat {
            source_node: 0xa5,
            state: 0x5a,
        },
    );
    codec(
        frame,
        pv::encode,
        pv::decode,
        |m| CProtocolViolation {
            source_node: m.source_node,
            reason: m.reason.into(),
            offending_id: m.offending_id,
            observed_dlc: m.observed_dlc,
        },
        qset_can_decode_protocol_violation,
        qset_can_encode_protocol_violation,
        CProtocolViolation {
            source_node: 0xa5,
            reason: 0x5a,
            offending_id: 0xa55a,
            observed_dlc: 0xff,
        },
    );
    codec(
        frame,
        rs::encode,
        rs::decode,
        |m| CRequestStatus {
            destination_node: m.destination_node,
            sequence: m.sequence,
        },
        qset_can_decode_request_status,
        qset_can_encode_request_status,
        CRequestStatus {
            destination_node: 0xa5,
            sequence: 0x5a,
        },
    );
    codec(
        frame,
        ns::encode,
        ns::decode,
        |m| CNodeStatus {
            source_node: m.source_node,
            sequence: m.sequence,
            state: m.state.into(),
            uptime_s: m.uptime_s,
            active_faults: m.active_faults.unwrap_or(255),
        },
        qset_can_decode_node_status,
        qset_can_encode_node_status,
        CNodeStatus {
            source_node: 0xa5,
            sequence: 0x5a,
            state: 0xff,
            uptime_s: 0xa55aff00,
            active_faults: 0xff,
        },
    );
    // Byte-level failure preservation is checked in C, where memset followed
    // by an unsigned-char snapshot safely includes ABI padding bytes.
    unsafe { qset_test_outputs(frame) };
    assert_eq!(*frame, original);
}

/// Derive legal messages without rejection/filtering. All payload byte
/// domains (including the full 32-bit uptime) remain reachable.
pub fn valid_frames(raw: [u8; 8], node: u8) -> [CanFrame; 4] {
    let state = NodeState::try_from(raw[0] % 5).unwrap();
    let reason = pv::ProtocolViolationReason::try_from(raw[0] % 4 + 1).unwrap();
    macro_rules! round_trip {
        ($module:ident, $message:expr) => {{
            let message = $message;
            let frame = $module::encode(message).unwrap();
            assert_eq!($module::decode(&frame), Ok(message));
            frame
        }};
    }
    [
        round_trip!(
            hb,
            hb::Heartbeat {
                source_node: node,
                state
            }
        ),
        round_trip!(
            pv,
            pv::ProtocolViolation {
                source_node: node,
                reason,
                offending_id: u16::from_le_bytes([raw[1], raw[2]]) & 0x7ff,
                observed_dlc: raw[3] & 15,
            }
        ),
        round_trip!(
            rs,
            rs::RequestStatus {
                destination_node: node,
                sequence: raw[1].max(1)
            }
        ),
        round_trip!(
            ns,
            ns::NodeStatus {
                source_node: node,
                sequence: raw[1],
                state,
                uptime_s: u32::from_le_bytes(raw[2..6].try_into().unwrap()),
                active_faults: (raw[6] != 255).then_some(raw[6]),
            }
        ),
    ]
}

pub fn check_dispatch(frames: &[CanFrame]) {
    assert!(frames.len() <= MAX_FRAMES);
    for entry in [
        qset_test_OBC,
        qset_test_ADCS,
        qset_test_COMMS,
        qset_test_PAYLOAD,
        qset_test_BATT,
        qset_test_MPPT,
    ] {
        // SAFETY: the bounded slice remains live and immutable for each call.
        unsafe { entry(frames.as_ptr(), frames.len()) };
    }
}

pub fn check_dispatch_bytes(bytes: &[u8]) {
    let frames: Vec<_> = bytes
        .chunks(FRAME_BYTES)
        .take(MAX_FRAMES)
        .map(frame_from_bytes)
        .collect();
    check_dispatch(&frames);
}
