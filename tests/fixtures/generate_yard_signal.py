"""Build an editable multi-instrument fixture through the public KJ CLI."""

import argparse
import shlex
import shutil
import subprocess
import tempfile
import wave
from pathlib import Path

from generate_after_hours import RATE, clips

LENGTH = 3840


def build(executable, destination):
    with tempfile.TemporaryDirectory(prefix="kj-yard-signal-") as directory:
        work = Path(directory)
        seed, main = work / "seed.kj", work / "main.kj"
        batch = work / "edit.kje"

        def cli(*args):
            return subprocess.run([executable, *args], check=True, capture_output=True, text=True).stdout

        def preview(project, lines):
            batch.write_text("KJ-EDIT 1\n" + "\n".join(lines) + "\n", encoding="utf-8")
            return [shlex.split(line) for line in cli("preview", project, batch).splitlines()]

        def records(rows, name):
            return [row for row in rows if row and row[0] == name]

        cli("new", seed, "Yard Signal")
        for name, samples in list(clips())[:3]:
            path = work / f"{name}.wav"
            with wave.open(str(path), "wb") as file:
                file.setparams((1, 2, RATE, 0, "NONE", ""))
                file.writeframes(samples)
            cli("import-audio", seed, path, name)

        lanes = ("Kick", "Snare", "Hat", "Bass")
        edit = [f'tracks.add "{name}"' for name in lanes]
        edit.extend(["project.set-tempo 112000", f"tempo.add-point {8 * LENGTH} 116000",
                     "master.set-gain -370", f'patterns.add "Main Signal" {LENGTH}',
                     f'patterns.add "Answer" {LENGTH}'])
        rows = preview(seed, edit)
        tracks = [row[1] for row in records(rows, "track")]
        riff, answer = (row[1] for row in records(rows, "pattern"))
        for i, (track, name) in enumerate(zip(tracks, lanes)):
            provider = "kj.sampler" if i < 3 else "kj.poly-synth"
            edit.append(f'devices.assign-instrument {track} "{provider}"')
            if i < 3:
                edit.append(f'devices.bind-audio {track} "sample" {i + 1}')
            else:
                edit.append(f'devices.set-parameter {track} "waveform" "i:1"')
            edit.extend([f"tracks.set-pan {track} {(0, -180, 400, 0)[i]}",
                         f"tracks.set-gain {track} {(-200, -280, -540, -670)[i]}",
                         f'pattern-lanes.add {riff} {track} "{name}" 0',
                         f'pattern-lanes.add {answer} {track} "{name}" 0'])

        rows = preview(seed, edit)
        take = (
            [(0, 100, 60, 115), (1200, 120, 60, 84), (1920, 100, 60, 108), (3120, 90, 60, 107)],
            [(960, 120, 60, 112), (2390, 100, 60, 48), (2880, 120, 60, 106)],
            [(step * 240, 100, 60, 72 if step % 4 == 2 else 52) for step in (0, 2, 4, 6, 8, 10, 12, 14, 15)],
            [(0, 470, 38, 101), (720, 210, 38, 74), (1200, 580, 41, 98),
             (1920, 440, 43, 102), (2880, 380, 36, 90), (3355, 460, 36, 81)],
        )
        response = (*take[:3], [(0, 690, 34, 96), (960, 420, 41, 89), (1920, 660, 36, 102),
                                (2640, 210, 43, 92), (3120, 580, 38, 98)])
        for pattern, material in zip((riff, answer), (take, response)):
            source_ids = [row[-1] for row in records(rows, "pattern-lane")]
            if pattern == riff:
                source_ids = source_ids[:len(lanes)]
            else:
                source_ids = source_ids[len(lanes):]
            for source, notes in zip(source_ids, material):
                edit.extend(f"sources.add-note {source} {tick} {length} {pitch} {velocity}"
                            for tick, length, pitch, velocity in notes)
        edit.extend(f"pattern-placements.add {riff} {i * LENGTH}" for i in range(8))
        edit.extend(f"pattern-placements.add {answer} {i * LENGTH}" for i in range(8, 12))
        rows = preview(seed, edit)
        placement = records(rows, "pattern-placement")[7][1]
        cli("apply", seed, batch, main)
        fill = [f"pattern-placements.make-unique {placement}"]
        rows = preview(main, fill)
        variation = records(rows, "pattern")[-1][1]
        drum = records(rows, "pattern-lane")[-3][-1]
        fill.extend([f'patterns.rename {variation} "Turnaround"',
                     f"sources.add-note {drum} 3240 80 60 94",
                     f"sources.add-note {drum} 3480 80 60 84",
                     f"sources.add-note {drum} 3720 100 60 103"])
        preview(main, fill)
        produced = work / destination.name
        cli("apply", main, batch, produced)
        cli("validate", produced)
        shutil.copytree(Path(str(produced) + ".kj-assets"), Path(str(destination) + ".kj-assets"))
        shutil.copyfile(produced, destination)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("headless", type=lambda p: Path(p).resolve())
    parser.add_argument("output", type=lambda p: Path(p).resolve())
    args = parser.parse_args()
    if args.output.exists():
        parser.error("Choose a new output file.")
    args.output.parent.mkdir(exist_ok=True, parents=True)
    build(args.headless, args.output)
