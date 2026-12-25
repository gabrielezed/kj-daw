"""Generate synthetic MIDI sessions and check repeatable stereo renders."""
import hashlib
import json
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile
import wave


def build(executable, folder, name, lanes, patterns):
    seed = folder / f"{name}-seed.kj"
    project = folder / f"{name}.kj"
    batch = folder / f"{name}.kje"

    def run(*args):
        return subprocess.check_output([executable, *args], text=True)

    def preview():
        batch.write_text("KJ-EDIT 1\n" + "\n".join(commands) + "\n", encoding="utf-8")
        return [shlex.split(line) for line in run("preview", seed, batch).splitlines()]

    run("new", seed, name)
    commands = [f'tracks.add "{label}"' for label, _ in lanes]
    commands += ['groups.add "Main bed"', 'groups.add "Parallel"', "master.set-gain -600"]
    rows = preview()
    tracks = [r[1] for r in rows if r[0] == "track"]
    bed, parallel = [r[1] for r in rows if r[0] == "group"]
    commands += [f'inserts.add {bed} "kj.drive" 900', f'inserts.add {bed} "kj.drive" -800',
                 f'inserts.add {parallel} "kj.drive" 1600', f"groups.set-gain {parallel} -1400"]
    for i, track in enumerate(tracks):
        commands += [f"tracks.set-gain {track} {-500-i*100}", f"tracks.set-pan {track} {(-1)**i * (i%9)*115}",
                     f'inserts.add {track} "kj.drive" {(i%9)*100}']
        if i % 2:
            commands.append(f'devices.assign-instrument {track} "kj.poly-synth"')
        if i < len(tracks)-1:
            commands.append(f"routing.output {track} {bed}")
    commands.append(f"routing.send {tracks[0]} {parallel} -300")
    if patterns:
        commands.append('patterns.add "Orbit" 3840')
        pattern, = [r[1] for r in preview() if r[0] == "pattern"]
        commands.extend(f'pattern-lanes.add {pattern} {track} "{label}" 0'
                        for track, (label, _) in zip(tracks, lanes))
        sources = [r[-1] for r in preview() if r[0] == "pattern-lane"]
        commands.extend(f"pattern-placements.add {pattern} {i*3840}" for i in range(4))
    else:
        commands.extend(f'clips.add {track} "Take" 0 15360' for track in tracks)
        sources = [r[-1] for r in preview() if r[0] == "clip"]
    for i, (source, (_, pitch)) in enumerate(zip(sources, lanes)):
        step = (240, 960, 3840, 480)[i % 4] if patterns else (480, 960, 480, 480, 480, 1920)[i % 6]
        if i >= 6:
            step *= 2
        for j, tick in enumerate(range(0, 3840 if patterns else 15360, step)):
            if not patterns and i == 1 and j % 2 == 0:
                continue
            note = pitch + (0 if i < 2 else (0, 3, 5, 0)[(tick // 960) % 4])
            commands.append(f"sources.add-note {source} {tick} {step-20} {note} {110-j%3*9}")
    expected = preview()
    run("apply", seed, batch, project)
    assert expected == [shlex.split(line) for line in run("inspect", project).splitlines()]
    hashes = []
    for i in range(2):
        output = folder / f"{name}-{i}.wav"
        run("render", project, output, "--stereo")
        with wave.open(str(output)) as wav:
            assert wav.getnchannels() == 2 and wav.getnframes() > 0
            assert any(wav.readframes(48000))
        hashes.append(hashlib.sha256(output.read_bytes()).hexdigest())
    assert hashes[0] == hashes[1]
    print(name, hashes[0])


def verify(folder):
    exe = Path(sys.argv[1]).resolve()
    assert len(json.loads(subprocess.check_output([exe, "discover-routing"]))["commands"]) == 128
    build(exe, folder, "Concrete", [("Kick", 35), ("Snare", 51), ("Bass", 38),
                                    ("Guitar L", 50), ("Guitar R", 57), ("Vocals", 62)], False)
    if "--dense" in sys.argv:
        parts = [("Kick", 35), ("Snare", 51), ("Bass", 38), ("Guitar L", 50), ("Guitar R", 57), ("Voice", 62)]
        build(exe, folder, "Concrete36", [(f"{label} {layer}", pitch + layer)
                                         for layer in range(1, 7) for label, pitch in parts], False)
    build(exe, folder, "Arc", [("Pulse", 42), ("Sub", 30), ("Pad", 57), ("Sequence", 69)], True)


if __name__ == "__main__":
    if len(sys.argv) > 2:
        target = Path(sys.argv[2])
        target.mkdir(parents=True)
        verify(target)
    else:
        with tempfile.TemporaryDirectory(prefix="kj-routing-") as work:
            verify(Path(work))
