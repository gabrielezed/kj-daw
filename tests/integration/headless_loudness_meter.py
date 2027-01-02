"""Compare KJ's loudness and true-peak report with FFmpeg's independent EBU R128 meter."""
import json
import re
import subprocess
import sys
import wave
from pathlib import Path


def render(headless, fixture, target, *options):
    command = [str(headless), "render", str(fixture), str(target), *options, "--overwrite", "--report"]
    result = subprocess.run(command, capture_output=True, text=True, check=True)
    return json.loads(result.stdout)


def ffmpeg_meter(ffmpeg, path):
    result = subprocess.run(
        [str(ffmpeg), "-hide_banner", "-nostats", "-i", str(path),
         "-filter_complex", "ebur128=peak=true", "-f", "null", "-"],
        capture_output=True, text=True)
    text = result.stderr
    integrated = re.search(r"Integrated loudness:\s*\n\s*I:\s+(-?[0-9.]+)\s+LUFS", text)
    true_peak = re.search(r"True peak:\s*\n\s*Peak:\s+(-?[0-9.]+)\s+dBFS", text)
    if not integrated or not true_peak:
        raise AssertionError("FFmpeg ebur128 summary missing:\n" + text)
    return float(integrated.group(1)), float(true_peak.group(1))


def main():
    if len(sys.argv) != 5:
        raise SystemExit("usage: headless_loudness_meter.py HEADLESS FIXTURE WORK FFMPEG")
    headless, fixture, work, ffmpeg = (Path(value) for value in sys.argv[1:])
    work.mkdir(parents=True, exist_ok=True)
    cases = [
        ("stereo-lufs", "lufs.wav", ["--stereo", "--range", "0", "3840", "--format", "float32", "--lufs", "-18"], 2),
        ("mono-lufs", "mono-lufs.wav", ["--mono", "--range", "0", "3840", "--format", "float32", "--lufs", "-18"], 1),
        ("capped", "capped.wav", ["--stereo", "--range", "0", "3840", "--format", "float32",
                                 "--lufs", "0", "--true-peak", "-1"], 2),
    ]
    for name, file_name, options, channels in cases:
        path = work / file_name
        report = render(headless, fixture, path, *options)
        with wave.open(str(path), "rb") as audio:
            assert audio.getnchannels() == channels, (name, audio.getnchannels())
        measured_lufs, measured_peak = ffmpeg_meter(ffmpeg, path)
        kj_lufs, kj_peak = report["integratedLufs"], report["truePeakDbtp"]
        lufs_error, peak_error = abs(kj_lufs - measured_lufs), abs(kj_peak - measured_peak)
        print(f"{name}: KJ {kj_lufs:.2f} LUFS / {kj_peak:.2f} dBTP, FFmpeg {measured_lufs:.2f} LUFS / "
              f"{measured_peak:.2f} dBTP, differences {lufs_error:.2f} LU / {peak_error:.2f} dB")
        assert lufs_error <= 0.25, (name, kj_lufs, measured_lufs)
        assert peak_error <= 0.25, (name, kj_peak, measured_peak)
        if name == "capped":
            assert report["targetCapped"] is True, report


if __name__ == "__main__":
    main()
