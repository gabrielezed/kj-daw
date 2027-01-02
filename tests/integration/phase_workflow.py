"""MIX-013: kj-headless analyze-phase returns the shared phase result for a generated two-microphone project."""
import json
import math
import pathlib
import random
import shutil
import struct
import subprocess
import sys
import tempfile
import wave


def tone_drums(frames, rate=48000, seed=1):
    rng = random.Random(seed)
    out = [0.0] * frames
    at = 2000.0
    while at < frames:
        start = int(at)
        for i in range(min(int(rate / 4), frames - start)):
            t = i / rate
            out[start + i] += 0.45 * math.sin(2 * math.pi * 180 * t) * math.exp(-t / 0.06)
            out[start + i] += 0.35 * rng.uniform(-1, 1) * math.exp(-t / 0.04)
        at += rate / 2 + rng.uniform(-500, 500)
    return out


def write_wave(path, samples, rate=48000):
    with wave.open(str(path), "wb") as wav:
        wav.setnchannels(1)
        wav.setsampwidth(2)
        wav.setframerate(rate)
        wav.writeframes(b"".join(struct.pack("<h", int(max(-1, min(1, x)) * 32000)) for x in samples))


def run(exe, *args, check=True):
    result = subprocess.run([str(exe), *map(str, args)], text=True, capture_output=True)
    if check and result.returncode != 0:
        raise SystemExit(f"kj-headless {' '.join(map(str, args))} failed: {result.stderr}")
    return result


def main():
    exe = pathlib.Path(sys.argv[1]).resolve()
    work = pathlib.Path(tempfile.mkdtemp(prefix="kj-phase-"))
    try:
        rate = 48000
        frames = rate * 2
        a = tone_drums(frames, rate, 1)
        # The second microphone is opposite polarity and 48 frames (1 ms) later, with bleed and noise.
        b = [0.0] * frames
        for i in range(frames):
            delayed = a[i - 48] if i >= 48 else 0.0
            b[i] = -0.8 * delayed + 0.05 * a[i - 23] + random.Random(i).uniform(-0.004, 0.004)
        write_wave(work / "top.wav", a)
        write_wave(work / "bottom.wav", b)
        project = work / "phase.kj"
        run(exe, "new", project, "Phase Workflow")
        receipt_a = json.loads(run(exe, "import-audio", project, work / "top.wav", "Top", "--report").stdout)
        receipt_b = json.loads(run(exe, "import-audio", project, work / "bottom.wav", "Bottom", "--report").stdout)
        batch = work / "setup.kje"
        batch.write_text('KJ-EDIT 1\ntracks.add "Top"\ntracks.add "Bottom"\n', encoding="utf-8")
        rows = run(exe, "preview", project, batch).stdout.splitlines()
        tracks = [line.split()[1] for line in rows if line.startswith("track ")]
        if len(tracks) != 2:
            raise SystemExit(f"unexpected track preview: {rows}")
        with_tracks = work / "tracks.kj"
        run(exe, "apply", project, batch, with_tracks)
        batch.write_text(
            "KJ-EDIT 1\n"
            f"audio-regions.add {tracks[0]} {receipt_a['assetId']} 0 0 {frames}\n"
            f"audio-regions.add {tracks[1]} {receipt_b['assetId']} 0 0 {frames}\n",
            encoding="utf-8",
        )
        run(exe, "apply", with_tracks, batch, work / "applied.kj")
        args = ["analyze-phase", work / "applied.kj", ",".join(tracks), "--reference", tracks[0],
                "--curve", f"{tracks[0]}:{tracks[1]}"]
        first = run(exe, *args).stdout
        second = run(exe, *args).stdout
        if first != second:
            raise SystemExit("phase result is not deterministic")
        result = json.loads(first)
        if result["algorithm"] != {"name": "track-phase", "version": 1} or result["levels"] != "recorded":
            raise SystemExit("missing algorithm or levels statement")
        if result["channels"] != "mono-sum" or result["revision"] != "0":
            raise SystemExit("missing channels or revision")
        pair = result["pairs"][0]
        measurement = pair["measurements"][0]
        if not measurement["clear"] or not measurement["heardInverted"]:
            raise SystemExit(f"expected a clear opposite-polarity pair: {measurement}")
        if abs(measurement["recordedDelayFrames"] - 48.0) > 1.0:
            raise SystemExit(f"delay outside one frame: {measurement}")
        if not measurement["curveRequested"] or len(measurement["curve"]["bands"]) != 31:
            raise SystemExit("curve missing")
        if not any(band["assessable"] for band in measurement["curve"]["bands"]):
            raise SystemExit("no assessable band")
        if pair["status"] != "needs-correction":
            raise SystemExit(f"unexpected status: {pair['status']}")
        print("phase workflow ok", measurement["recordedDelayFrames"], measurement["recordedDelayUs"])
    finally:
        shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    main()
