"""An unaccompanied vocal at 92 BPM becomes part of a short beat at 100 BPM, with the vocal file and the CLI alone (ADR-063)."""
import array
import json
import math
from pathlib import Path
import subprocess
import sys
import tempfile
import wave

RATE = 44_100
BEAT = 60 / 92
PICKUP = 0.3  # Seconds before the first beat
TICKS = 960
# Bars of (beat, beats, MIDI note) in A flat major, two phrases of two bars.
TUNE = [[(0, 1, 60), (1, 1, 63), (2, 2, 68)], [(0, 1.5, 67), (2, 2, 65)], [(0, 1, 65), (1, 1, 61), (2, 2, 63)], [(0, 3, 68)]]


def sing(path):
    audio = [0.0] * int((PICKUP + 16 * BEAT + 0.2) * RATE)
    for bar, notes in enumerate(TUNE):
        for beat, beats, pitch in notes:
            first, count = int((PICKUP + (4 * bar + beat) * BEAT) * RATE), int(beats * BEAT * 0.93 * RATE)
            phase = 0.0
            for i in range(count):
                t = i / RATE
                phase += 2 * math.pi * 440 * 2 ** ((pitch + 0.2 * math.sin(2 * math.pi * 5.3 * t) - 69) / 12) / RATE
                level = 0.22 * min(1, t / 0.03, (count - i) / RATE / 0.05)
                audio[first + i] = level * (math.sin(phase) + math.sin(2 * phase) / 2 + math.sin(3 * phase) / 3)
    with wave.open(str(path), "wb") as out:
        out.setparams((1, 2, RATE, 0, "NONE", ""))
        out.writeframes(array.array("h", [int(32767 * max(-1, min(1, x))) for x in audio]).tobytes())


def main(exe, work):
    def kj(*args):
        done = subprocess.run([exe, *map(str, args)], capture_output=True, text=True, encoding="utf-8")
        assert done.returncode == 0, (args, done.stderr)
        return done.stdout

    def edit(source, target, *operations):
        batch = work / f"{target}.kje"
        batch.write_text("KJ-EDIT 1\n" + "\n".join(operations) + "\n", encoding="utf-8")
        created = json.loads(kj("preview", work / source, batch, "--report"))["created"]
        kj("apply", work / source, batch, work / target)
        return created

    sing(work / "vocal.wav")
    kj("new", work / "beat.kj", "Beat")
    kj("import-audio", work / "beat.kj", work / "vocal.wav", "Vocal")
    asset = json.loads(kj("list-assets", work / "beat.kj"))["items"][0]["id"]

    # What does it hear? The tempo stays a proposal until someone confirms it.
    heard = json.loads(kj("analyze-asset", work / "beat.kj", asset, "--summary"))
    assert heard["tempo"]["confirmed"] is None and heard["summary"]["total"] >= 2, heard["summary"]
    assert any("Ab major" in s["names"] or "G# major" in s["names"] for s in heard["scales"]), heard["scales"]

    # "It is at 92, and it starts here."
    edit("beat.kj", "known.kj", f"assets.set-tempo {asset} 92000 {int(PICKUP * RATE)} 4", "project.set-tempo 100000")
    known = json.loads(kj("analyze-asset", work / "known.kj", asset, "--summary"))
    first = known["summary"]["items"][0]
    assert first["bar"] == 1 and abs(first["beat"] - 1) < 0.2, first
    assert first["bars"][0]["notes"][0]["note"] == 68, first  # The longest note of bar 1.

    # A minor third too high under it: Ab major moved to B major.
    one, five = [59, 63, 66], [54, 58, 61]
    chords = [one, one, five, five, one]  # A bar before the voice enters
    notes = [f"midi.add-note $clip {bar * 4 * TICKS} {4 * TICKS - 40} {pitch} 90"
             for bar in range(5) for pitch in chords[bar]]
    frames = json.loads(kj("list-assets", work / "known.kj"))["items"][0]["frames"]
    created = edit("known.kj", "placed.kj", "$keys = tracks.add \"Keys\"", "devices.assign-instrument $keys \"kj.poly-synth\"",
                   f"$clip = clips.add $keys \"Chords\" 0 {20 * TICKS}", *notes, "$voice = tracks.add \"Voice\"",
                   "devices.remove-instrument $voice", f"$item = audio-regions.add $voice {asset} {4 * TICKS} 0 {frames}")
    item, voice = created[-1], created[-2]
    before = (work / "placed.kj").read_bytes()
    fit = json.loads(kj("fit", work / "placed.kj", item))
    assert (work / "placed.kj").read_bytes() == before
    assert fit["tempo"]["basis"] == "confirmed" and fit["tempo"]["compared"], fit["tempo"]
    assert fit["advice"]["answer"] in ("some-clashes", "many-clashes"), fit["advice"]
    # The key of the base is offered. So can be a neighbouring key that clashes as little.
    offered = {row["semitones"]: row["set"] for row in fit["advice"]["proposals"]}
    assert 3 in offered and len(offered) <= 3, fit["advice"]
    change = offered[3]
    assert abs(change["stretch"] / 1_000_000 - 92 / 100) < 0.001, change

    edit("placed.kj", "fitted.kj", f"audio-regions.set-time-pitch {item} {change['stretch']} {change['pitch']}",
         f"audio-regions.move {item} {voice} {change['start']}")
    again = json.loads(kj("fit", work / "fitted.kj", item))
    assert again["advice"]["answer"] == "fits" and again["tempo"]["inTime"] and not again["advice"]["proposals"], again["advice"]
    # Its first beat falls on a bar of the project.
    lands = change["start"] + PICKUP * 92 / 100 * 100 / 60 * TICKS
    assert abs((lands + 2 * TICKS) % (4 * TICKS) - 2 * TICKS) < 30, lands
    kj("render", work / "fitted.kj", work / "beat.wav", "--stereo")
    assert (work / "beat.wav").stat().st_size > 1_000_000


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as folder:
        main(sys.argv[1], Path(folder))
