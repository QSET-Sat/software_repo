#![no_main]
use libfuzzer_sys::fuzz_target;
use qset_can_test_support::check_dispatch_bytes;

fuzz_target!(|bytes: &[u8]| {
    check_dispatch_bytes(bytes);
});
