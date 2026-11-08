"""Keeps a growing, dehashed copy of a watch's flash logs, pulled through the phone over CloudPebble.

Flash logs only hold the last few boots, so every reflash pushes older ones out. This polls them
and appends lines it hasn't seen to OUT, dehashed with the dictionary of the build each boot ran
(found by build ID among the build dirs under ROOT).

Run with the firmware venv's python; the pebble tool supplies the CloudPebble transport:
  .venv/bin/python3 tools/index_logwatch.py OUT [--once] [--every 120]
"""
import argparse
import glob
import json
import os
import queue
import random
import re
import shutil
import subprocess
import sys
import time

from libpebble2.communication import PebbleConnection
from libpebble2.protocol.logs import LogDumpShipping, LogMessage, RequestLogs

try:
    from pebble_tool.sdk.cloudpebble import CloudPebbleTransport
except ImportError:
    sys.path += glob.glob(os.path.expanduser(
        '~/.local/share/uv/tools/pebble-tool/lib/python3*/site-packages'))
    from pebble_tool.sdk.cloudpebble import CloudPebbleTransport

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path[:0] = [os.path.join(ROOT, p) for p in ('tools', 'tools/log_hashing',
                                                 'tools/libs/pebble-loghash')]
from log_hashing.logdehash import LogDehash  # noqa: E402

DICTS = os.path.expanduser('~/.cache/index_logwatch/dicts')


def build_dicts():
    """Build ID -> loghash dict path. Each build dir's dict is kept under DICTS by build ID, so a
    rebuild doesn't lose the one an older boot needs."""
    os.makedirs(DICTS, exist_ok=True)
    for elf in glob.glob(os.path.join(ROOT, 'build*', 'pebbleos.elf')):
        notes = subprocess.run(['arm-none-eabi-readelf', '-n', elf], capture_output=True,
                               text=True).stdout
        m = re.search(r'Build ID: (\w+)', notes)
        d = os.path.join(os.path.dirname(elf), 'fw', 'loghash_dict.json')
        kept = os.path.join(DICTS, f'{m.group(1)}.json') if m else None
        if kept and os.path.exists(d) and not os.path.exists(kept):
            shutil.copyfile(d, kept)
    return {os.path.basename(p)[:-5]: p for p in glob.glob(os.path.join(DICTS, '*.json'))}


def pull(generations):
    p = PebbleConnection(CloudPebbleTransport())
    p.connect()
    p.run_async()
    gens = []
    for gen in range(generations):
        q = p.get_endpoint_queue(LogDumpShipping)
        p.send_packet(LogDumpShipping(data=RequestLogs(generation=gen,
                                                       cookie=random.randint(0, 2**32 - 1))))
        lines = []
        while True:
            try:
                m = q.get(timeout=15).data
            except queue.Empty:
                break
            if not isinstance(m, LogMessage):
                break
            lines.append((m.timestamp, m.level, m.filename, m.line, m.message))
        q.close()
        gens.append(lines)
    try:
        p.transport.ws.close()
    except Exception:  # already closed by the reader thread
        pass
    return gens


def dehash(lines, dicts, cache):
    build = next((re.search(r'Build ID: (\w+)', l[4]).group(1) for l in lines
                  if 'Build ID:' in l[4]), None)
    path = dicts.get(build)
    if path and path not in cache:
        d = LogDehash(justify='small', color=False, bold=-1, print_core=False, dict_path=path)
        d.load_log_strings()
        cache[path] = d
    d = cache.get(path)
    out = []
    for ts, level, filename, lineno, msg in lines:
        if d and msg.startswith('NL:'):
            r = d.dehash(':0> ' + msg)
            msg = r.get('formatted_msg', r) if isinstance(r, dict) else r
        out.append(f'{ts} {build[:8] if build else "?"} {msg}'.rstrip())
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('out')
    ap.add_argument('--once', action='store_true')
    ap.add_argument('--every', type=int, default=120)
    ap.add_argument('--generations', type=int, default=4)
    args = ap.parse_args()

    seen_path = args.out + '.seen'
    seen = set(json.load(open(seen_path))) if os.path.exists(seen_path) else set()
    cache = {}
    while True:
        try:
            dicts = build_dicts()
            new = []
            for lines in reversed(pull(args.generations)):  # oldest boot first
                for raw, text in zip(lines, dehash(lines, dicts, cache)):
                    key = f'{raw[0]}|{raw[4]}'
                    if key not in seen and 'Build ID:' not in raw[4]:
                        seen.add(key)
                        new.append(text)
            if new:
                with open(args.out, 'a') as f:
                    f.write('\n'.join(new) + '\n')
                json.dump(sorted(seen), open(seen_path, 'w'))
            print(f'{time.strftime("%H:%M:%S")} +{len(new)} lines', flush=True)
        except Exception as e:  # the phone or the watch is away: try again later
            print(f'{time.strftime("%H:%M:%S")} pull failed: {e}', flush=True)
        if args.once:
            return
        time.sleep(args.every)


if __name__ == '__main__':
    main()
