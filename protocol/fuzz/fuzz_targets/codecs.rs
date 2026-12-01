#![no_main]
use libfuzzer_sys::fuzz_target;
use qset_can_protocol::REGISTERED_NODES;
use qset_can_test_support::{check_frame, frame_from_bytes, valid_frames};

fuzz_target!(|bytes: &[u8]| {
    let raw = frame_from_bytes(bytes);
    check_frame(&raw);
    // Exercise successful decoding on every input, alongside unmodified raw
    // frames. Mutations still reach every legal field value.
    let node = REGISTERED_NODES[usize::from(raw.data[7]) % REGISTERED_NODES.len()].id;
    for mut frame in valid_frames(raw.data, node) {
        frame.data[usize::from(frame.dlc)..].fill(raw.data[7]);
        check_frame(&frame);
    }
});
