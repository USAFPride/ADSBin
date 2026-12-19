"""Synthetic 2 MS/s production scanner checks. No private captures or Git history required."""
import argparse
import os
from pathlib import Path
import tempfile

from run_unified_tests import packet
from stream_compare import compile_one, replay


def boundaries(exe, path, df):
    word = packet(df)
    chips = [60 if k in (0, 2, 7, 9) else 0 for k in range(16)]
    for byte in word:
        for shift in reversed(range(8)):
            chips.extend((60, 0) if byte & (1 << shift) else (0, 60))
    message = bytes(v + 127 for v in chips for _ in range(2))
    block = 1024
    data = bytearray([127]) * (2 * block * len(chips))
    expected = []
    for split in range(1, len(chips)):
        origin = block * split - split
        data[2*origin:2*origin+len(message)] = message
        expected.append((origin, word))
    path.write_bytes(data)
    for pressure in (0, 1, 2):
        events, _ = replay(exe, path, pressure=pressure, block=block)
        if [(s, v[0]) for s, v in events.items()] != expected:
            raise AssertionError('split or pressure regression')
    print('DF', df, len(expected), 'splits passed at all three pressures')


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('--noise', action='store_true')
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as tmp:
        work = Path(tmp)
        exe = compile_one(work, 'control')
        for df in (11, 17):
            boundaries(exe, work/'synthetic.iq', df)
        if args.noise:
            for family in range(1, 5):
                events, stats = replay(exe, Path(os.devnull), family)
                if events:
                    raise AssertionError('unexpected acceptance on noise')
                print('noise family', family, stats['pairs'], 'pairs, zero emissions')
