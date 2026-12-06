"""Verify exact KJ endpoints against Python's independent rational arithmetic."""

import bisect
from fractions import Fraction
import random
import subprocess
import sys

MAX_TICK = 1_000_000_000


def verify(probe, points, rate, locations):
    starts = [tick for tick, _ in points]
    slopes = [Fraction(60_000, 960 * bpm) for _, bpm in points]
    prefixes = [Fraction(0)]
    for i, (left, right) in enumerate(zip(starts, starts[1:])):
        prefixes.append(prefixes[-1] + (right - left) * slopes[i])

    def at(tick):
        i = bisect.bisect_right(starts, tick) - 1
        return prefixes[i] + (tick - starts[i]) * slopes[i]

    records = [
        str(rate),
        "KJ-PROJECT 3",
        f'project "Oracle" 5 2 {len(points) + 2}',
        *(f"tempo {1 if i == 0 else i + 2} {tick} {bpm}" for i, (tick, bpm) in enumerate(points)),
        "meter 2 0 4 4",
        'source 1 "Phrase" 3840',
        "note 4 23 3711 69 96",
        'track 1 "Keys"',
        'clip 2 "Phrase" 0 3840 1',
        'clip 3 "Phrase" 3840 3840 1',
        "end",
    ]
    data = "\n".join([*records, "", *map(str, locations), ""])
    result = subprocess.run([probe], input=data, text=True, capture_output=True, check=True, timeout=30)
    print(result.stderr.strip(), flush=True)
    rows = result.stdout.splitlines()
    assert len(rows) == len(locations)
    for tick, row in zip(locations, rows):
        frame, inverse, inverse_before, milliseconds = map(int, row.split())
        elapsed = at(tick)
        assert frame == int(elapsed * rate), (rate, tick, frame, int(elapsed * rate))
        assert milliseconds == int(elapsed * 1000), (tick, milliseconds, int(elapsed * 1000))
        for input_frame, chosen in ((frame, inverse), (max(0, frame - 1), inverse_before)):
            assert 0 <= chosen <= MAX_TICK and int(at(chosen) * rate) <= input_frame, (rate, tick, chosen)
            assert chosen == MAX_TICK or int(at(chosen + 1) * rate) > input_frame, (rate, tick, chosen)
    return len(rows)


def main(probe):
    rng = random.Random(0x24B80)
    random_short = [(i, rng.randint(10_000, 999_000)) for i in range(512)]
    alternating = [(i * 244_139, 10_000 if i % 2 == 0 else 999_000) for i in range(4096)]
    dense = [(0, 120_001), *zip(sorted(rng.sample(range(1, MAX_TICK), 4095)),
                                 rng.sample(range(10_000, 999_001), 4095))]
    projects = [
        ([(0, 10_000)], 192_000), ([(0, 132_501)], 44_100), ([(0, 999_000)], 8000),
        ([(0, 60_000), (1, 120_000), (2, 60_000), (3, 240_000), (MAX_TICK, 10_000)], 8000),
        (random_short, 8000), (alternating, 192_000), (dense, 44_100),
    ]
    checks = 0
    for points, rate in projects:
        boundaries = (min(MAX_TICK, max(0, tick + nearby)) for tick, _ in points for nearby in (-1, 0, 1))
        locations = sorted({0, 1, MAX_TICK - 1, MAX_TICK, *boundaries, *rng.sample(range(MAX_TICK), 500)})
        checks += verify(probe, points, rate, locations)
    print(f"PASS: {checks} exact frame and millisecond endpoints and {2 * checks} independent inverse bounds.")


if __name__ == "__main__":
    main(sys.argv[1])
