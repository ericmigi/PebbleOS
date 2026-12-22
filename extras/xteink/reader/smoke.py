# SPDX-License-Identifier: Apache-2.0
"""Check X4 Pro and Picco SD round trips or a paired T5 reader build."""

import argparse
import os
import re
import shutil
import socket
import subprocess
import tempfile
import time
from pathlib import Path


def run_reader(program, env, script, shot):
    output = subprocess.check_output(
        [program],
        env=dict(env, CROSSPOINT_SIM_INPUT_SCRIPT=script),
        stderr=subprocess.STDOUT,
        timeout=20,
    )
    if not shot.is_file() or b"Entering activity: EpubReader" not in output:
        raise RuntimeError(output[-2000:])
    return re.findall(rb"Progress saved: spine=(\d+) offset=(\d+) page=(\d+)", output)


def launch_from_pebble(root, env, folder, port, *, from_home, t5=False):
    # The native Reader returns to the caller when its child exits.
    profile = "simulator_t5" if t5 else "simulator_x4_pro"
    sim = root / "crosspoint/.pio/build" / profile / "program"
    board = "native_lilygo_t5_s3_pro" if t5 else "native_xteinkx4pro"
    script = "1000:SHOT:resume.bmp;1600:BACK;2800:BACK;5000:QUIT"
    if from_home:
        commands = (
            "app launch -69",
            "app active",
            "touch tap 400 730 70",
            "app active",
        )
        caller = b"TicToc"
    else:
        commands = ("button click 2", "app launch -107", "app active")
        caller = b"Launcher"
    if t5:
        # Exercise the actual 540x960 touch transform for both entry points.
        tap = "t5tap 448 872" if from_home else "t5tap 170 231"
        prefix = ("app launch -69", "app active") if from_home else ()
        commands = (*prefix, tap + " 1", tap + " 0", "app active")
    cmd = [
        root / board / "pebbleos",
        "-f",
        "test.flash",
        "-c",
        str(port),
        "-p",
        str(port + 1),
        "-t",
        "16",
    ]
    with subprocess.Popen(
        cmd,
        cwd=folder,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        env=dict(env, PBL_CROSSPOINT=str(sim), CROSSPOINT_SIM_INPUT_SCRIPT=script),
    ) as proc:
        try:
            time.sleep(5)
            with socket.create_connection(("localhost", port), timeout=2) as sock:
                for command in commands:
                    sock.sendall((command + "\r\n").encode())
                    time.sleep(0.12 if command.endswith(" 1") else 0.7)
                time.sleep(4)
                sock.sendall(b"app active\r\n")
                time.sleep(0.5)
            output, _ = proc.communicate(timeout=20)
        finally:
            if proc.poll() is None:
                proc.terminate()
    apps = re.findall(rb"app name: ([^\r\n]+)", output)
    expected = [b"CrossPoint", caller]
    if from_home:
        expected.insert(0, caller)
    if apps != expected:
        raise RuntimeError(output[-2000:])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("build", type=Path)
    parser.add_argument("stock", type=Path, nargs="?")
    parser.add_argument("--t5", action="store_true")
    parser.add_argument("epub", type=Path)
    parser.add_argument("--port", type=int, default=19642)
    args = parser.parse_args()
    root = args.build.resolve()
    if not args.t5 and not args.stock:
        parser.error("The X4 Pro test needs a stock reader executable")
    stock = args.stock.resolve() if args.stock else None
    with tempfile.TemporaryDirectory() as tmp:
        folder = Path(tmp)
        card = folder / "sd"
        card.mkdir()
        shutil.copy2(args.epub, card / "Treasure Island.epub")
        os.chdir(folder)
        env = dict(os.environ, SDL_VIDEODRIVER="dummy", CROSSPOINT_SIM_SD=str(card))
        if args.t5:
            sim = root / "crosspoint/.pio/build/simulator_t5/program"
            pages = run_reader(
                sim,
                env,
                "1000:ENTER;1800:ENTER;3300:DOWN;4200:TAP:468,500;"
                "4900:SWIPE:70,480,470,480,240;5700:SHOT:page.bmp;6300:BACK;7100:QUIT",
                Path("page.bmp"),
            )
            if len(pages) < 4 or pages[-1] != pages[-3] or pages[-2] == pages[-1]:
                raise RuntimeError(f"T5 page turns failed: {pages}")
            for from_home in (False, True):
                Path("resume.bmp").unlink(missing_ok=True)
                launch_from_pebble(
                    root, env, folder, args.port, from_home=from_home, t5=True
                )
                if not from_home:
                    Path("resume.bmp").rename("apps.bmp")
            if Path("apps.bmp").read_bytes() != Path("resume.bmp").read_bytes():
                raise RuntimeError("T5 Apps and Home resumed different pages")
            print("T5 tap, swipe, Apps and Home resume passed", pages[-1])
            return
        initial = run_reader(
            stock,
            env,
            "1000:ENTER;1700:ENTER;3200:DOWN;4000:SHOT:stock.bmp;4800:BACK;5700:QUIT",
            Path("stock.bmp"),
        )
        # A cold chapter reports an estimated page count. Compare two warm opens.
        run_reader(
            stock,
            env,
            "950:ENTER;1800:SHOT:warm.bmp;2400:BACK;3500:QUIT",
            Path("warm.bmp"),
        )
        for from_home in (False, True):
            Path("resume.bmp").unlink(missing_ok=True)
            launch_from_pebble(root, env, folder, args.port, from_home=from_home)
            if Path("warm.bmp").read_bytes() != Path("resume.bmp").read_bytes():
                raise RuntimeError(
                    f"Stock page and PebbleOS resume differ ({from_home=})"
                )
        next_page = run_reader(
            root / "crosspoint/.pio/build/simulator_picco/program",
            env,
            "1200:DOWN;2300:SHOT:picco.bmp;2600:BACK;3400:QUIT",
            Path("picco.bmp"),
        )
        resumed = run_reader(
            stock,
            env,
            "1300:ENTER;2500:SHOT:again.bmp;3200:BACK;4400:QUIT",
            Path("again.bmp"),
        )
        if (
            not initial
            or not next_page
            or not resumed
            or next_page[-1] == initial[-1]
            or resumed[-1] != next_page[-1]
        ):
            raise RuntimeError((initial, next_page, resumed))
        if Path("picco.bmp").read_bytes() != Path("again.bmp").read_bytes():
            raise RuntimeError("Picco page and stock resume differ")
        print("Both resume screenshots match. Stock reopened", resumed[-1])


if __name__ == "__main__":
    main()
