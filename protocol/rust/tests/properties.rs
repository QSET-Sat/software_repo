//! Generated properties complement the exhaustive small-domain conformance
//! tests. Failures shrink and persist under tests/proptest-regressions.
use proptest::prelude::*;
use qset_can_protocol::{CanFrame, REGISTERED_NODES};
use qset_can_test_support::{check_dispatch, check_frame, check_id, valid_frames, MAX_FRAMES};

fn frames() -> impl Strategy<Value = CanFrame> {
    let raw = (any::<u16>(), any::<u8>(), any::<[u8; 8]>()).prop_map(|(id, dlc, data)| CanFrame {
        id,
        dlc,
        data,
    });
    let valid = (any::<[u8; 8]>(), 0..REGISTERED_NODES.len(), 0usize..4)
        .prop_map(|(data, node, kind)| valid_frames(data, REGISTERED_NODES[node].id)[kind]);
    let dirty = (valid.clone(), any::<[u8; 8]>()).prop_map(|(mut frame, bytes)| {
        let end = usize::from(frame.dlc);
        frame.data[end..].copy_from_slice(&bytes[end..]);
        frame
    });
    let mutated = (valid, 0usize..11, any::<u8>()).prop_map(|(mut frame, position, value)| {
        match position {
            0 => frame.id = (frame.id & 0xff00) | u16::from(value),
            1 => frame.id = (frame.id & 0x00ff) | (u16::from(value) << 8),
            2 => frame.dlc = value,
            _ => frame.data[position - 3] = value,
        }
        frame
    });
    let structural = (
        0u16..=0x7ff,
        prop::sample::select(vec![0, 1, 2, 4, 7, 8, 9, 15, 255]),
        any::<[u8; 8]>(),
    )
        .prop_map(|(id, dlc, data)| CanFrame { id, dlc, data });
    prop_oneof![4 => raw, 2 => structural, 3 => dirty, 3 => mutated]
}

proptest! {
    #![proptest_config(ProptestConfig {
        max_shrink_time: 5_000,
        failure_persistence: Some(Box::new(proptest::test_runner::FileFailurePersistence::Direct(
            "tests/proptest-regressions/properties.txt",
        ))),
        ..ProptestConfig::default()
    })]

    #[test]
    fn structural_ids_round_trip_or_preserve_all_outputs(id in any::<u16>()) {
        check_id(id);
    }

    #[test]
    fn every_decoder_is_atomic_and_canonical(frame in frames()) {
        check_frame(&frame);
    }

    #[test]
    fn valid_messages_round_trip_for_every_node(raw in any::<[u8; 8]>()) {
        for node in REGISTERED_NODES {
            for mut frame in valid_frames(raw, node.id) {
                check_frame(&frame);
                frame.data[usize::from(frame.dlc)..].fill(0xff);
                check_frame(&frame);
            }
        }
    }

    #[test]
    fn arbitrary_sequences_route_safely_on_every_node(
        input in prop::collection::vec(frames(), 0..=MAX_FRAMES)
    ) {
        check_dispatch(&input);
    }
}

#[test]
fn checked_in_fuzz_seeds_replay_on_stable() {
    let root = std::path::Path::new(env!("CARGO_MANIFEST_DIR")).join("../fuzz/seeds");
    for target in ["ids", "codecs", "dispatch"] {
        let mut entries: Vec<_> = std::fs::read_dir(root.join(target))
            .unwrap()
            .map(|entry| entry.unwrap().path())
            .collect();
        entries.sort();
        assert!(!entries.is_empty(), "empty {target} seed corpus");
        for path in entries {
            let bytes = std::fs::read(path).unwrap();
            match target {
                "ids" => check_id(qset_can_test_support::frame_from_bytes(&bytes).id),
                "codecs" => check_frame(&qset_can_test_support::frame_from_bytes(&bytes)),
                _ => qset_can_test_support::check_dispatch_bytes(&bytes),
            }
        }
    }
}
