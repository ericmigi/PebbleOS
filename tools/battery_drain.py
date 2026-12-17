# SPDX-FileCopyrightText: 2026 Core Devices LLC
# SPDX-License-Identifier: Apache-2.0

"""Report uninterrupted discharge runs from one PebbleOS 'battery log' dump."""

import argparse
import json
import sys
from datetime import UTC, datetime
from typing import NamedTuple


class Sample(NamedTuple):
    utc: int
    mv: int
    percent: int
    usb: int
    boot: int


def samples(lines):
    """Accept the firmware CSV or a serial transcript containing a single dump."""
    started = False
    for number, line in enumerate(lines, 1):
        line = line.strip()
        if line == "utc,mv,percent,usb,boot":
            if started:
                raise ValueError("use one battery log dump per file")
            started = True
        elif started and line.startswith("pebble>"):
            break
        elif started and line:
            try:
                row = Sample(*map(int, line.split(",")))
            except (TypeError, ValueError):
                raise ValueError(f"malformed battery record at line {number}") from None
            if not (
                0 <= row.utc < 0xFFFFFFFF
                and 0 < row.mv < 0xFFFF
                and 0 <= row.percent <= 100
                and row.usb in (0, 1)
                and row.boot in (0, 1)
            ):
                raise ValueError(f"invalid battery record at line {number}")
            yield row
    if not started:
        raise ValueError("missing battery log header (utc,mv,percent,usb,boot)")


def runs(records):
    # Preserve flash order. A reset RTC can reuse timestamps from an earlier boot.
    run = []
    for sample in records:
        if run and (
            sample.usb or sample.boot or not 0 < sample.utc - run[-1].utc <= 150
        ):
            yield run
            run = []
        if not sample.usb:
            run.append(sample)
    if run:
        yield run


def summarize(run):
    start, end = run[0], run[-1]
    seconds = end.utc - start.utc
    drop = start.percent - end.percent
    # The gauge reports whole percentages. Avoid extrapolating a single step.
    rate = round(3600 * drop / seconds, 2) if seconds >= 1800 and drop >= 2 else None
    return {
        "start_utc": datetime.fromtimestamp(start.utc, UTC).isoformat(),
        "elapsed_s": seconds,
        "samples": len(run),
        "start_percent": start.percent,
        "end_percent": end.percent,
        "start_mv": start.mv,
        "end_mv": end.mv,
        "points_per_hour": rate,
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "file", nargs="?", type=argparse.FileType("r"), default=sys.stdin
    )
    parser.add_argument("--json", action="store_true")
    args = parser.parse_args()
    try:
        records = list(samples(args.file))
    except ValueError as exc:
        parser.error(str(exc))
    unplugged = sum(not sample.usb for sample in records)
    summaries = [summarize(run) for run in runs(records)]
    if args.json:
        print(
            json.dumps(
                {"samples": len(records), "unplugged": unplugged, "runs": summaries}
            )
        )
        return

    print(f"{unplugged} of {len(records)} samples unplugged, {len(summaries)} runs")
    for run in summaries:
        rate = run["points_per_hour"]
        label = f"{rate:.2f} points/h" if rate is not None else "no estimate"
        print(
            f"{run['start_utc']}  {run['elapsed_s'] / 60:6.1f} min  "
            f"{run['start_percent']:3}% to {run['end_percent']:3}%  "
            f"{run['start_mv']} to {run['end_mv']} mV  {label}"
        )
    if summaries:
        print("Rate requires at least 30 minutes and a drop of two percentage points.")


if __name__ == "__main__":
    main()
