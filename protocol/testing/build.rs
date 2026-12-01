use std::{env, fs, path::PathBuf};

fn compiler() -> cc::Build {
    let mut build = cc::Build::new();
    build
        .include("../include")
        .std("c11")
        .warnings_into_errors(true)
        .flag("-Wall")
        .flag("-Wextra");
    // cargo-fuzz instruments Rust dependencies via --cfg fuzzing. C needs
    // explicit instrumentation too, rather than an ordinary release archive.
    let flags = env::var("CARGO_ENCODED_RUSTFLAGS").unwrap_or_default();
    if flags.contains("fuzzing") {
        let compiler = env::var("CC").unwrap_or_else(|_| "clang".into());
        if env::var("CARGO_CFG_TARGET_OS").as_deref() == Ok("macos") {
            let version = std::process::Command::new(&compiler)
                .arg("--version")
                .output()
                .expect("cannot inspect the fuzz C compiler");
            assert!(
                version.status.success()
                    && !String::from_utf8_lossy(&version.stdout).contains("Apple clang"),
                "Apple Clang's ASan runtime is incompatible with Rust's runtime. \
                 Use make fuzz-smoke to select upstream LLVM, or set CC/CXX to \
                 upstream Clang matching rustc -vV's LLVM major. See docs/FUZZING.md."
            );
        }
        build
            .compiler(compiler)
            .flag("-fsanitize=address")
            .flag("-fsanitize-coverage=inline-8bit-counters,trace-cmp,pc-table")
            .flag("-fno-omit-frame-pointer");
    }
    build
}

fn main() {
    println!("cargo:rerun-if-env-changed=CARGO_ENCODED_RUSTFLAGS");
    println!("cargo:rerun-if-changed=../include");
    println!("cargo:rerun-if-changed=../src/qset_can_rx.c");
    println!("cargo:rerun-if-changed=../src/qset_can_transport.c");
    println!("cargo:rerun-if-changed=../src/qset_can_mock.c");
    println!("cargo:rerun-if-changed=c");
    let out = PathBuf::from(env::var_os("OUT_DIR").unwrap());
    for node in ["OBC", "ADCS", "COMMS", "PAYLOAD", "BATT", "MPPT"] {
        let directory = out.join(node);
        fs::create_dir_all(&directory).unwrap();
        fs::write(
            directory.join("qset_node_config.h"),
            format!("#include \"qset_can.h\"\n#define QSET_LOCAL_NODE_ID QSET_CAN_NODE_{node}\n"),
        )
        .unwrap();
        let mut build = compiler();
        build.include(directory);
        // Each object contains the real RX implementation with distinct public
        // names, so all six build-time node configurations coexist in one test.
        for name in ["init", "poll", "process"] {
            build.define(
                &format!("qset_can_rx_{name}"),
                Some(format!("qset_test_{node}_rx_{name}").as_str()),
            );
        }
        build.define(
            "QSET_TEST_DISPATCH",
            Some(format!("qset_test_{node}").as_str()),
        );
        build
            .file("../src/qset_can_rx.c")
            .file("c/dispatch.c")
            .compile(&format!("qset_test_{node}"));
    }
    compiler()
        .file("../src/qset_can_transport.c")
        .file("../src/qset_can_mock.c")
        .file("c/outputs.c")
        .compile("qset_test_common");
}
