#!/usr/bin/env python3
"""Run fixed-seed, bounded campaigns from a fresh copy of tracked seeds."""

import argparse
import os
from pathlib import Path
import platform
import re
import shutil
import subprocess
import sys


def positive(value):
    number = int(value)
    if number <= 0:
        raise argparse.ArgumentTypeError("must be positive")
    return number


def compiler_environment(toolchain):
    environment = os.environ.copy()
    if sys.platform != "darwin":
        return environment

    version = subprocess.check_output(
        ["rustc", f"+{toolchain}", "-vV"], text=True,
    )
    match = re.search(r"LLVM version: (\d+)\.", version)
    if match is None:
        raise RuntimeError("could not determine the Rust toolchain's LLVM version")
    major = match.group(1)

    def compatible(command):
        if not command or not shutil.which(str(command)):
            return False
        result = subprocess.run(
            [str(command), "--version"], capture_output=True, text=True,
        )
        return (result.returncode == 0 and "Apple clang" not in result.stdout
                and re.search(rf"clang version {major}\.", result.stdout) is not None)

    # Rust links its own upstream ASan runtime. Apple Clang emits a different
    # runtime-version symbol; linking Apple's runtime as well would mix runtimes.
    # Pick upstream Clang with Rust's LLVM major instead of disabling ASan checks.
    candidates = []
    for prefix in (Path("/opt/homebrew"), Path("/usr/local")):
        candidates.extend([
            prefix / f"opt/llvm@{major}/bin/clang",
            prefix / "opt/llvm/bin/clang",
        ])
        # Versioned, keg-only installations can exist without an opt symlink.
        # Use the installed compiler directly; don't alter Homebrew's links.
        candidates.extend(sorted(
            (prefix / f"Cellar/llvm@{major}").glob("*/bin/clang"), reverse=True,
        ))
    candidates.extend([f"clang-{major}", "clang"])
    cc = environment.get("CC")
    if not cc:
        cc = next((str(path) for path in candidates if compatible(path)), None)
    if not compatible(cc):
        raise RuntimeError(
            f"macOS fuzzing requires upstream Clang {major}, matching Rust's LLVM; "
            f"Apple Clang cannot use Rust's AddressSanitizer runtime. "
            f"Install it with 'brew install llvm@{major}', then rerun this command. "
            "Unset an Apple CC override, or set CC and CXX to upstream clang/clang++."
        )
    cxx = environment.get("CXX") or str(Path(cc).with_name(Path(cc).name.replace("clang", "clang++", 1)))
    if not compatible(cxx):
        raise RuntimeError(f"CXX must select upstream Clang {major}; found {cxx!r}")
    environment["CC"] = cc
    environment["CXX"] = cxx
    if not environment.get("SDKROOT"):
        environment["SDKROOT"] = subprocess.check_output(
            ["xcrun", "--sdk", "macosx", "--show-sdk-path"], text=True,
        ).strip()
    if not Path(environment["SDKROOT"]).is_dir():
        raise RuntimeError(f"macOS SDK directory does not exist: {environment['SDKROOT']}")
    # Homebrew's default Clang config hard-codes the separate Command Line
    # Tools SDK. Let Clang honor SDKROOT, including full Xcode installations.
    environment["CLANG_NO_DEFAULT_CONFIG"] = "1"
    # Align C, libFuzzer C++, and Rust deployment targets. With a newer Xcode
    # SDK, cc otherwise builds objects for the SDK version rather than the host.
    environment.setdefault("MACOSX_DEPLOYMENT_TARGET", platform.mac_ver()[0])
    print(f"Compilers: CC={cc}, CXX={cxx}; "
          f"MACOSX_DEPLOYMENT_TARGET={environment['MACOSX_DEPLOYMENT_TARGET']}; "
          f"SDKROOT={environment['SDKROOT']}", flush=True)
    return environment


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--toolchain", required=True)
    parser.add_argument("--seconds", type=positive, required=True)
    parser.add_argument("--runs", type=positive)
    parser.add_argument("--seed", type=positive, default=7)
    args = parser.parse_args()
    try:
        environment = compiler_environment(args.toolchain)
    except (OSError, subprocess.CalledProcessError, RuntimeError) as error:
        print(error, file=sys.stderr)
        return 1
    root = Path(__file__).resolve().parent
    for target, length in [("ids", 2), ("codecs", 11), ("dispatch", 176)]:
        # Only remove this runner's disposable corpus, never tracked seeds or
        # artifacts from a failed campaign. No corpus cache changes replay order.
        corpus = root / "corpus" / target
        if corpus.exists():
            shutil.rmtree(corpus)
        shutil.copytree(root / "seeds" / target, corpus)
        artifacts = root / "artifacts" / target
        artifacts.mkdir(parents=True, exist_ok=True)
        logs = root / "logs"
        logs.mkdir(exist_ok=True)
        command = [
            "cargo", f"+{args.toolchain}", "fuzz", "run", "--fuzz-dir", str(root), target,
            str(corpus), "--sanitizer", "address", "--",
            f"-seed={args.seed}", f"-max_total_time={args.seconds}",
            "-timeout=2", "-rss_limit_mb=2048", f"-max_len={length}",
            f"-artifact_prefix={artifacts}/",
        ]
        if args.runs is not None:
            command.append(f"-runs={args.runs}")
        print("Running:", " ".join(command), flush=True)
        with (logs / f"{target}.log").open("w") as log:
            try:
                process = subprocess.Popen(
                    command, cwd=root.parent / "rust", stdout=subprocess.PIPE,
                    stderr=subprocess.STDOUT, text=True, env=environment,
                )
            except FileNotFoundError as error:
                print(error, file=sys.stderr)
                return 1
            for line in process.stdout:
                print(line, end="", flush=True)
                log.write(line)
            result = process.wait()
        if result != 0:
            return result if result > 0 else 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
