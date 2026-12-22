# SPDX-License-Identifier: Apache-2.0
"""Build pinned CrossPoint sources outside the two working trees."""

import argparse
import shutil
import subprocess
import sys
import tarfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
READER = "ebccd997ba873d83fd23da11cb7820085d55e247"
SDK = "f588436f25c226d4d9e9de53ab042d1871a885ac"
SIM = "0cbacf8a59edf5a8927ff8d4792c9196c7ba635e"


def export(repo, rev, out):
    with subprocess.Popen(
        ["git", "-C", repo, "archive", rev], stdout=subprocess.PIPE
    ) as proc:
        with tarfile.open(fileobj=proc.stdout, mode="r|") as archive:
            archive.extractall(out, filter="data")
        if proc.wait():
            raise RuntimeError(f"Missing {rev} in {repo}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("out", type=Path)
    parser.add_argument(
        "--source", type=Path, default=ROOT.parent / "crosspoint-reader"
    )
    parser.add_argument("--sim", action="store_true")
    parser.add_argument(
        "--t5", action="store_true", help="Build the native T5 simulator pair"
    )
    args = parser.parse_args()
    if args.t5 and not args.sim:
        parser.error("The T5 reader port is native only")
    out = args.out.resolve()
    tree = out / "crosspoint"
    tree.mkdir(parents=True, exist_ok=True)
    stamp = tree / ".pebble-reader"
    if not stamp.exists() and any(tree.iterdir()):
        parser.error("Use an empty build directory")
    stamp.touch()
    export(args.source, READER, tree)
    export(args.source / "freeink-sdk", SDK, tree / "freeink-sdk")
    subprocess.run(
        ["git", "apply", "--no-index", HERE / "offline.patch"], cwd=tree, check=True
    )
    targets = {"x4pro": "xteink_x4_pro", "picco": "boox_picco"}
    if args.sim:
        sim = out / "simulator"
        if not sim.exists():
            subprocess.run(
                [
                    "git",
                    "clone",
                    "https://github.com/crosspoint-reader/crosspoint-simulator",
                    sim,
                ],
                check=True,
            )
        ini = subprocess.check_output(
            ["git", "-C", sim, "show", SIM + ":sample-platformio-macos.ini"], text=True
        )
        (tree / "platformio.local.ini").write_text(
            ini.replace(
                "crosspoint-reader/crosspoint-simulator\n",
                "crosspoint-reader/crosspoint-simulator#" + SIM + "\n",
            )
        )
        targets = {"simulator_x4_pro": "native_xteinkx4pro", "simulator_picco": None}
        if args.t5:
            # The exported reader copy is disposable. Preserve user settings
            # on the simulated SD card across rebuilds.
            subprocess.run(
                ["git", "apply", "--no-index", HERE / "t5-reader.patch"],
                cwd=tree,
                check=True,
            )
            profile = out / "t5-profile"
            export(sim, SIM, profile)
            subprocess.run(
                ["git", "apply", "--no-index", HERE / "t5-sim.patch"],
                cwd=profile,
                check=True,
            )
            ini = ini.replace(
                "simulator=https://github.com/crosspoint-reader/crosspoint-simulator",
                "simulator=file://../t5-profile",
            )
            ini = ini.replace("simulator_x4_pro", "simulator_t5")
            (tree / "platformio.local.ini").write_text(ini)
            targets = {"simulator_t5": "native_lilygo_t5_s3_pro"}
    subprocess.run(
        ["pio", "run", *[item for env in targets for item in ("-e", env)]],
        cwd=tree,
        check=True,
    )
    for env, board in targets.items():
        if not board:
            continue
        build = out / board
        cp = tree / ".pio" / "build" / env
        flags = [] if args.sim else [f"-DCROSSPOINT_DIR={cp}"]
        subprocess.run(
            [
                "cmake",
                "-GNinja",
                "-S",
                ROOT / "pebble",
                "-B",
                build,
                f"-DBOARD={board}/reader",
                f"-DPython3_EXECUTABLE={sys.executable}",
                *flags,
            ],
            check=True,
        )
        subprocess.run(["cmake", "--build", build], check=True)
        if args.t5:
            (out / "data").mkdir(exist_ok=True)
            run = out / "run-t5"
            run.write_text("""#!/bin/sh
set -eu
root=$(cd "$(dirname "$0")" && pwd)
export PBL_CROSSPOINT="$root/crosspoint/.pio/build/simulator_t5/program"
export CROSSPOINT_SIM_SD="$root/data"
exec "$root/native_lilygo_t5_s3_pro/pebbleos" -f "$root/t5-flash.bin" "$@"
""")
            run.chmod(0o755)
        if not args.sim:
            if (cp / "firmware.bin").stat().st_size > 0x500000:
                raise ValueError("Reader exceeds flash partition")
            shutil.copyfile(cp / "firmware.bin", build / "crosspoint.bin")


if __name__ == "__main__":
    main()
