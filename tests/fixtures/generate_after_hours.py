"""Generate the original After Hours demonstration using the public headless workflow."""

import argparse
import math
import random
import shutil
import struct
import subprocess
import tempfile
import wave
from pathlib import Path

RATE = 24000
BEAT = 960
BAR = BEAT * 4
PHRASE = BAR * 2


def clips():
    noise = random.Random(5321)
    last = 0.0
    for instrument, length in (("Kick", 0.28), ("Snare", 0.22), ("Closed Hat", 0.075), ("Open Hat", 0.34)):
        samples = []
        for frame in range(round(length * RATE)):
            t = frame / RATE
            envelope = min(1.0, frame / 20) * min(1.0, (length - t) * 400)
            white = noise.uniform(-1.0, 1.0)
            bright = (white - last) * 0.5
            last = white
            if instrument == "Kick":
                phase = 53 * t + 2.7 * (1 - math.exp(-t * 44))
                signal = math.sin(math.tau * phase) * math.exp(-t * 19) * 0.9 + bright * math.exp(-t * 160) * 0.12
            elif instrument == "Snare":
                signal = bright * math.exp(-t * 22) * 0.83 + math.sin(math.tau * 178 * t) * math.exp(-t * 45) * 0.23
            else:
                ring = sum(math.sin(math.tau * pitch * t) for pitch in (3113, 4483, 6269, 8281)) / 4
                signal = (bright * 0.63 + ring * 0.37) * math.exp(-t * (54 if length < 0.1 else 12))
            samples.append(round(32767 * signal * envelope))
        yield instrument, struct.pack(f"<{len(samples)}h", *samples)


def build(executable, destination):
    with tempfile.TemporaryDirectory(prefix="kj-after-hours-") as directory:
        work = Path(directory)

        def cli(*args):
            subprocess.run([executable, *args], check=True, capture_output=True, text=True)

        seed = work / "seed.kj"
        project = work / "after-hours.kj"
        batch = work / "arrangement.kje"
        cli("new", seed, "After Hours")
        for name, samples in clips():
            path = work / (name + ".wav")
            with wave.open(str(path), "wb") as file:
                file.setparams((1, 2, RATE, 0, "NONE", ""))
                file.writeframes(samples)
            cli("import-audio", seed, path, name)
        edit = ["KJ-EDIT 1", "project.set-tempo 104000", f"tempo.add-point {BAR * 4} 108000", "master.set-gain -200"]
        names = ("Kick", "Snare", "Closed Hat", "Open Hat", "Bass")
        for name in names:
            edit.append(f'tracks.add "{name}"')
        notes = [
            [(i, 60, v, 120) for i, v in zip((0, 7, 10, 16, 22, 27), (119, 90, 110, 117, 92, 111))],
            [(i, 60, v, 120) for i, v in zip((4, 12, 19, 20, 28), (111, 121, 51, 112, 121))],
            [(i, 60, 87 if i % 4 == 2 else 56, 90) for i in range(0, 32, 2) if i not in (14, 30)],
            [(i, 60, v, 160) for i, v in ((6, 79), (14, 88), (22, 76), (30, 94))],
            [(i, pitch, 91, length) for i, pitch, length in (
                (0, 36, 490), (5, 36, 340), (8, 39, 405), (12, 43, 560),
                (16, 41, 500), (21, 41, 410), (24, 34, 610), (28, 31, 430))],
        ]
        for index, name in enumerate(names, 1):
            if index < 5:
                edit.extend([f'devices.assign-instrument {index} "kj.sampler"',
                             f'devices.bind-audio {index} "sample" {index}'])
            else:
                edit.extend(['devices.assign-instrument 5 "kj.poly-synth"',
                             'devices.set-parameter 5 "waveform" "i:1"'])
            edit.extend([f"tracks.set-gain {index} {(-100, -90, -500, -480, -500)[index - 1]}",
                         f"tracks.set-pan {index} {(0, 20, -360, 370, 0)[index - 1]}"])
            main, variation = 2 * index - 1, 2 * index
            edit.extend([f'sources.add "{name} Main" {PHRASE}', f'sources.add "{name} Turn" {PHRASE}'])
            for step, pitch, velocity, duration in notes[index - 1]:
                edit.append(f"sources.add-note {main} {step * 240} {duration} {pitch} {velocity}")
                edit.append(f"sources.add-note {variation} {step * 240} {duration} {pitch} {velocity}")
            edit.append(f"sources.add-note {variation} {31 * 240} 120 {43 if index == 5 else 60} 79")
            for phrase in range(4):
                source = variation if phrase == 3 else main
                edit.append(f'clips.place-source {source} {index} "{name}" {phrase * PHRASE}')
        batch.write_text("\n".join(edit) + "\n", encoding="utf-8")
        cli("apply", seed, batch, project)
        cli("validate", project)
        destination.mkdir(parents=True, exist_ok=False)
        shutil.copyfile(project, destination / project.name)
        shutil.copytree(work / "after-hours.kj.kj-assets", destination / "after-hours.kj.kj-assets")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("headless", type=lambda p: Path(p).resolve())
    parser.add_argument("destination", type=lambda p: Path(p).resolve())
    args = parser.parse_args()
    build(args.headless, args.destination)
