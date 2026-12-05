# Protocol property tests and fuzzing

Run these commands from the repository root. Nothing stages or commits files.

## Stable tests

```sh
make test
# Include formatting and linting for all three Rust crates:
PROPTEST_CASES=256 PROPTEST_RNG_SEED=7 make check
# Only the new generated properties and checked-in fuzz seed replay:
cargo test --manifest-path protocol/rust/Cargo.toml --test properties
# More generated cases, with a repeatable seed:
PROPTEST_CASES=4096 PROPTEST_RNG_SEED=7 cargo test --manifest-path protocol/rust/Cargo.toml --test properties
```

The normal test suite needs stable Rust, Cargo, a C11 compiler and Make.
`make check` also needs Rustfmt, Clippy, and a C++ compiler; see the
[quality gate commands](../README.md#build-and-test). It lints the fuzz harnesses
on stable without running a sanitizer campaign or requiring cargo-fuzz.
Cargo downloads development dependencies on the first run. Property tests
default to 256 cases per property; they mix completely arbitrary frames,
plausible headers, valid messages with dirty unused bytes, and mutations of
valid frames. Every valid-message property covers all six registered nodes.
Failures shrink for up to five seconds and persist in
`protocol/rust/tests/proptest-regressions/properties.txt`. Retain that file as a
regression input when preparing a commit. It is deliberately not ignored.

## Fuzz setup

Fuzzing additionally needs Python 3, Clang/Clang++, cargo-fuzz, and a dated
nightly toolchain. Install them explicitly; the Make targets never install tools
or change your default toolchain:

```sh
rustup toolchain install nightly-2026-07-15 --profile minimal
cargo install cargo-fuzz --version 0.13.2 --locked
```

On macOS, install **upstream LLVM 22** in addition to Xcode Command Line Tools:

```sh
brew install llvm@22
```

The runner automatically selects Homebrew's upstream `clang` and `clang++`
matching the pinned Rust toolchain's LLVM major. Apple's Clang uses an
Apple-specific AddressSanitizer runtime-version symbol, which Rust's upstream
runtime does not supply. Mixing those compilers produces an undefined
`__asan_version_mismatch_check_apple_clang_*` linker symbol. The build now rejects
that combination before compilation instead of disabling sanitizer checks.
Versioned Cellar installations are also discovered when Homebrew's `opt` link
is absent; the runner does not change Homebrew links or your shell PATH.

The runner also defaults `MACOSX_DEPLOYMENT_TARGET` to the host macOS version
for all C, C++, and Rust compilation. This prevents a newer Xcode SDK from
building libFuzzer objects for a newer deployment target than Rust's linker.
An explicit deployment-target override is preserved.
The runner selects the active macOS SDK with `xcrun` (or honors an explicit
`SDKROOT`) and disables Clang's default configuration files for this process.
This supports full Xcode installations, including on external drives, without
requiring a separate SDK under `/Library/Developer/CommandLineTools`.

On Ubuntu install the `clang` package. If upstream Clang is outside the searched
Homebrew directories and PATH, export `CC` and `CXX` with its absolute paths.
The support crate instruments the C transport, mock, RX code, and harness with
AddressSanitizer and sanitizer coverage whenever cargo-fuzz sets `cfg(fuzzing)`.
Rust and the actual C path are instrumented in the same fuzz binary; no ordinary
release static library is substituted. Use the default address sanitizer when
running these targets directly as well.

```sh
make fuzz-smoke  # Three targets, <=10,000 runs and ~20 seconds per target
make fuzz-ci     # Three targets, ~300 seconds per target (~15 minutes total)
# Customize the seed, toolchain, and per-target budget:
python3 protocol/fuzz/run.py --toolchain nightly-2026-07-15 --seconds 60 --runs 100000 --seed 42
```

First-run dependency downloads and compilation add to these execution times.
Each target has a two-second per-input timeout and 2 GiB RSS limit. A crash,
assertion failure, sanitizer error, or timeout fails the command immediately.
Generated corpora are reset from checked-in seeds before each campaign.
Logs and crash inputs are retained under `protocol/fuzz/logs/` and
`protocol/fuzz/artifacts/`; these and generated corpora/build products are ignored.

`ids` fuzzes the complete 16-bit ID domain. `codecs` tests all four native and C
ABI decoders on raw frames and generated valid messages, checking native/ABI
agreement, canonical encoding, input preservation, null-pointer handling, and
unchanged C output storage (including padding) on failure.

`dispatch` feeds sequences of up to 16 frames to the real receive path compiled
for OBC, ADCS, COMMS, PAYLOAD, BATT, and MPPT. It checks direct processing and mock
transport polling against the protocol's routing/error-ownership rules,
including callback contents and timestamps, rejection counts, and empty polls.
Impossible ID/DLC combinations reach polling through the mock's driver-corruption
hook. Fixtures reset between fuzz inputs and retain state within each sequence.
TX scheduling, violation-report transmission/rate limiting, hardware behavior,
and concurrent tasks remain covered separately.

## Reproduce and retain a failure

Inputs are raw bytes: a frame is 11 bytes (`id` little-endian, `dlc`, eight data
bytes). Short inputs are zero-padded, and DLC is never clamped. Dispatch inputs
concatenate up to 16 frames; ID inputs use the first two bytes.

From the repository root, substitute the actual artifact filename:

```sh
cargo +nightly-2026-07-15 fuzz run --fuzz-dir protocol/fuzz codecs protocol/fuzz/artifacts/codecs/crash-HASH
cargo +nightly-2026-07-15 fuzz tmin --fuzz-dir protocol/fuzz codecs protocol/fuzz/artifacts/codecs/crash-HASH
```

For direct cargo-fuzz commands on macOS, first export the same environment that
the Make runner selects automatically:

```sh
export CC="$(brew --prefix llvm@22)/bin/clang"
export CXX="$(brew --prefix llvm@22)/bin/clang++"
export MACOSX_DEPLOYMENT_TARGET="$(sw_vers -productVersion)"
export SDKROOT="$(xcrun --sdk macosx --show-sdk-path)"
export CLANG_NO_DEFAULT_CONFIG=1
```

Copy a minimized artifact into `protocol/fuzz/seeds/<target>/` with a descriptive
name, then add an explicit regression assertion if it exposes a production bug.
`make test` replays all checked-in seeds on stable Rust, without cargo-fuzz.

## CI and repeatability

The stable macOS/Ubuntu matrix checks formatting and linting for all three Rust
crates, then runs `make test`, including properties and seed replay with
`PROPTEST_CASES=256` and `PROPTEST_RNG_SEED=7`. `Protocol fuzzing` runs a bounded
Linux smoke campaign on pushes and pull requests. Use its **Run workflow** action to select the current
branch and run the longer campaign manually. The job is capped at 30 minutes
including setup/build time and uploads logs, crash inputs, and its resolved fuzz
lockfile for 14 days, including on failure.

After the one-time tool setup, reproduce the full PR suite from the repository
root with `PROPTEST_CASES=256 PROPTEST_RNG_SEED=7 make check fuzz-smoke`.

Both campaigns use seed 7, a dated nightly, a pinned cargo-fuzz release, and fresh
tracked seed corpora. Run-count bounds make the smoke job repeatable on the same
toolchain and dependency versions; time limits bound slower machines, so a
time-limited run need not execute the same number of cases. Replaying a saved
artifact is the reliable way to reproduce a particular failure.

After dependency resolution, retain `protocol/rust/Cargo.lock` and
`protocol/fuzz/Cargo.lock` in the change. To resolve the fuzz lockfile without
running a campaign:

```sh
cargo generate-lockfile --manifest-path protocol/fuzz/Cargo.toml
```

Passing bounded campaigns is evidence against panics, hangs, and memory errors,
not an exhaustive proof that every possible frame is safe.
