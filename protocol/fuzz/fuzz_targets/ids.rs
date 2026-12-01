#![no_main]
use libfuzzer_sys::fuzz_target;
use qset_can_test_support::{check_id, frame_from_bytes};

fuzz_target!(|bytes: &[u8]| {
    check_id(frame_from_bytes(bytes).id);
});
