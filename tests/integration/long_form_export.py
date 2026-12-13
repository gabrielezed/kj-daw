"""Verify local publication and long production audio with independent WAV readers."""

import ctypes
import hashlib
import json
import os
from pathlib import Path
import shutil
import signal
import statistics
import subprocess
import sys
import tempfile
import time
import wave
from fractions import Fraction


RATE = 48_000
TICKS = 3840


def digest(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def run(*args, expected=0, **kwargs):
    result = subprocess.run(args, text=True, capture_output=True, timeout=100, **kwargs)
    if result.returncode != expected:
        raise AssertionError((args, result.returncode, result.stdout, result.stderr))
    return result.stdout


def arrange(yard, target, repeats, sparse=False):
    template = yard.read_text(encoding="utf-8").splitlines()
    segment = 12 * TICKS
    pattern_ids = [int(line.split()[2]) for line in template if line.startswith("pattern-placement ")]
    if sparse:
        # A late Answer after approximately 30 minutes at the initial tempo.
        positions = [(i * TICKS, pattern) for i, pattern in enumerate(pattern_ids)]
        positions += [(3_221_760, pattern_ids[-1])]
        tempos = [(0, 112_000), (8 * TICKS, 116_000), (segment, 112_000)]
    else:
        positions = [(group * segment + i * TICKS, pattern)
                     for group in range(repeats) for i, pattern in enumerate(pattern_ids)]
        tempos = [(group * segment + offset, bpm)
                  for group in range(repeats) for offset, bpm in ((0, 112_000), (8 * TICKS, 116_000))]

    next_id = 100 + len(positions)
    timing = [f"tempo {index} {tick} {bpm}" for index, (tick, bpm) in enumerate(tempos[1:], 3)]
    meter_id = len(timing) + 3
    records = [template[0], f'project "{target.stem}" {next_id} 13 {meter_id + 1} -370']
    records += [line for line in template[2:] if not line.startswith(("tempo ", "meter ", "pattern-placement ", "end"))]
    insert = next(i for i, line in enumerate(records) if line.startswith("source "))
    records[insert:insert] = ["tempo 1 0 112000", *timing, "meter 2 0 4 4", f"meter {meter_id} 46080 6 8"]
    records += [f"pattern-placement {index} {pattern} {tick}"
                for index, (tick, pattern) in enumerate(positions, 100)] + ["end"]
    target.write_text("\n".join(records) + "\n", encoding="utf-8")
    shutil.copytree(Path(str(yard) + ".kj-assets"), Path(str(target) + ".kj-assets"))
    return tempos, positions[-1][0]


def frame(tick, tempos):
    total = Fraction()
    for (start, bpm), (end, _) in zip(tempos, tempos[1:] + [(tick, 0)]):
        if start >= tick:
            break
        total += Fraction((min(tick, end) - start) * RATE * 60_000, 960 * bpm)
    return int(total)


def working_set(pid):
    if os.name == "nt":
        from ctypes import wintypes

        class Counters(ctypes.Structure):
            _fields_ = [("cb", wintypes.DWORD), ("faults", wintypes.DWORD),
                        ("peak", ctypes.c_size_t), ("working", ctypes.c_size_t),
                        ("unused", ctypes.c_size_t * 6)]

        kernel = ctypes.WinDLL("kernel32")
        kernel.OpenProcess.argtypes = [wintypes.DWORD, wintypes.BOOL, wintypes.DWORD]
        kernel.OpenProcess.restype = wintypes.HANDLE
        kernel.CloseHandle.argtypes = [wintypes.HANDLE]
        memory = ctypes.WinDLL("psapi").GetProcessMemoryInfo
        memory.argtypes = [wintypes.HANDLE, ctypes.POINTER(Counters), wintypes.DWORD]
        handle = kernel.OpenProcess(0x0400 | 0x0010, False, pid)
        if not handle:
            return 0, 0
        try:
            counters = Counters(ctypes.sizeof(Counters))
            if memory(handle, ctypes.byref(counters), ctypes.sizeof(counters)):
                return counters.working, counters.peak
            return 0, 0
        finally:
            kernel.CloseHandle(handle)
    try:
        status = Path(f"/proc/{pid}/status").read_text()
        fields = {line.split(":")[0]: line.split()[1] for line in status.splitlines()
                  if line.startswith(("VmRSS:", "VmHWM:"))}
        return 1024 * int(fields["VmRSS"]), 1024 * int(fields["VmHWM"])
    except (OSError, KeyError):
        return 0, 0


def observed_render(headless, project, output):
    start = time.perf_counter()
    working, peak, stage_size = [], 0, 0
    with subprocess.Popen([headless, "render", project, output, "--stereo", "--report"],
                          text=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE) as process:
        while process.poll() is None:
            current, high = working_set(process.pid)
            peak = max(peak, high)
            for stage in output.parent.glob(".kj-write-*/payload"):
                try:
                    size = stage.stat().st_size
                except FileNotFoundError:
                    continue
                stage_size = max(stage_size, size)
                if current:
                    working.append(current)
            time.sleep(0.01)
        stdout, stderr = process.communicate(timeout=10)
        assert process.returncode == 0, (stdout, stderr)
    report = json.loads(stdout)
    wall = time.perf_counter() - start
    report.update(wallSeconds=wall, audioSecondsPerWallSecond=report["durationSeconds"] / wall,
                  observedPeakWorkingBytes=peak, medianStagingWorkingBytes=statistics.median(working) if working else 0,
                  observedStagingBytes=stage_size, fileBytes=output.stat().st_size)
    return report


def check_wave(path, expected_frames, channels=2, rate=RATE):
    assert path.stat().st_size == 44 + expected_frames * channels * 2
    with wave.open(str(path), "rb") as reader:
        assert (reader.getnchannels(), reader.getsampwidth(), reader.getframerate(), reader.getnframes()) == (
            channels, 2, rate, expected_frames)
        if expected_frames:
            reader.setpos(expected_frames - 1)
            assert len(reader.readframes(1)) == channels * 2 and reader.readframes(1) == b""
    if shutil.which("ffprobe"):
        probe = json.loads(run("ffprobe", "-v", "error", "-show_streams", "-of", "json", path))["streams"][0]
        assert (probe["codec_name"], probe["sample_rate"], probe["channels"], probe["duration_ts"]) == (
            "pcm_s16le", str(rate), channels, expected_frames)


def workflow(headless, probe, fixtures, work):
    yard = fixtures / "yard-signal" / "yard-signal.kj"
    for index, fixture in enumerate((yard, fixtures / "after-hours" / "after-hours.kj",
                                     fixtures / "lantern-crossing.kj", fixtures / "copper-coast.kj")):
        retained, streamed, odd = (work / f"{index}-{mode}.wav" for mode in ("retain", "stream", "odd"))
        run(probe, "retained", fixture, retained)
        info = json.loads(run(headless, "render", fixture, streamed, "--stereo", "--report"))
        run(probe, "odd-blocks", fixture, odd)
        assert digest(retained) == digest(streamed) == digest(odd), fixture
        check_wave(streamed, info["frames"])

    for name, repeats, sparse in (("production", 35, False), ("extended", 1, True)):
        project, output = work / f"{name}.kj", work / f"{name}.wav"
        tempos, final_start = arrange(yard, project, repeats, sparse)
        run(headless, "validate", project)
        report = observed_render(headless, project, output)
        assert report["outputBufferBytes"] == 65536
        assert report["frames"] == max(frame(final_start + TICKS, tempos),
                                       frame(final_start + 3700, tempos) + int(RATE * 0.160))
        check_wave(output, report["frames"])
        if not sparse:
            assert report["durationSeconds"] > 600
            assert report["soundingOccurrences"] > 8192
            assert report["occurrenceFrames"] > 60_000_000
            run(probe, "playback", project, output)
        else:
            assert 1790 < report["durationSeconds"] < 1810
            with wave.open(str(output), "rb") as reader:
                reader.setpos(RATE * 1200)
                assert reader.readframes(256) == bytes(1024)
        for index, (start, end) in enumerate(((30_690, 31_000), (final_start + 3590, final_start + TICKS))):
            excerpt = work / f"{name}-excerpt-{index}.wav"
            excerpt_info = json.loads(run(headless, "render", project, excerpt, "--stereo", "--report",
                                          "--range", str(start), str(end)))
            first = frame(start, tempos)
            count = frame(end, tempos) - first
            assert excerpt_info["startFrame"] == first and excerpt_info["frames"] == count
            with wave.open(str(output), "rb") as full, wave.open(str(excerpt), "rb") as part:
                full.setpos(first)
                assert full.readframes(count) == part.readframes(count)
        print(json.dumps({"fixture": name, **report}), flush=True)

    output = work / "existing.wav"
    shutil.copyfile(work / "0-stream.wav", output)
    before = digest(output)
    test_rate = work / "different-rate.wav"
    info = json.loads(run(headless, "render", yard, test_rate, "--stereo", "--rate", "44100", "--range", "0", "960", "--report"))
    assert info["frames"] == int(Fraction(44_100 * 60, 112))
    check_wave(test_rate, info["frames"], rate=44_100)
    late_destination = work / "late.wav"
    run(probe, "destination-appeared", yard, late_destination)
    assert late_destination.read_bytes() == b"new destination"
    run(headless, "render", yard, output, "--stereo", expected=1)
    project_alias = work / "project-with-wav-extension.wav"
    shutil.copyfile(yard, project_alias)
    run(headless, "render", yard, project_alias, "--stereo", "--overwrite", expected=1)
    run(headless, "render", yard, work / "production.kj.kj-assets" / "file.wav", "--stereo", expected=1)
    alias = work / "sample-alias.wav"
    object_path = next((work / "production.kj.kj-assets").iterdir())
    os.link(object_path, alias)
    run(headless, "render", yard, alias, "--stereo", "--overwrite", expected=1)
    alias.unlink()
    for mode in ("atomic-faults", "cancel-prepare", "cancel-render", "cancel-finalize"):
        start = time.perf_counter()
        run(probe, mode, yard, output)
        assert digest(output) == before and not list(work.glob(".kj-write-*"))
        print(json.dumps({"fixture": mode, "wallSecondsIncludingProcessStartup": time.perf_counter() - start}))
    large = work / "riff-limit.kj"
    text = 'KJ-PROJECT 7\nproject "RIFF limit" 3 2 3 0\nassets 1 1 0\ntempo 1 0 120000\nmeter 2 0 4 4\n'
    text += 'source 1 "Silent" 11520000\ntrack 1 "Silent" 0 0 0 0 "" 0 0 0\nclip 2 "Silent" 0 11520000 1\nend\n'
    large.write_text(text, encoding="utf-8")
    failed = subprocess.run([headless, "render", large, output, "--stereo", "--overwrite", "--rate", "192000"],
                            capture_output=True, text=True, timeout=10)
    assert failed.returncode == 1 and "RIFF size limit" in failed.stderr, failed.stderr
    assert digest(output) == before

    wide = work / "wide-schedule.kj"
    text = 'KJ-PROJECT 7\nproject "Wide schedule" 650 2 3 0\nassets 1 1 0\n'
    text += 'tempo 1 0 999000\nmeter 2 0 4 4\nsource 1 "Phrase" 512\n'
    text += "".join(f"note {index + 2} {index * 4} 4 69 96\n" for index in range(128))
    text += 'track 1 "Wide" 0 0 0 0 "" 0 0 0\n'
    text += "".join(f'clip {index + 130} "Linked" {index * 512} 512 1\n' for index in range(520))
    wide.write_text(text + "end\n", encoding="utf-8")
    run(probe, "playback", wide, output)
    stats = json.loads(run(headless, "render", wide, work / "wide.wav", "--stereo", "--report"))
    assert stats["soundingOccurrences"] == 66_560

    if os.name == "nt":
        from ctypes import wintypes

        kernel = ctypes.WinDLL("kernel32", use_last_error=True)
        kernel.CreateFileW.argtypes = [wintypes.LPCWSTR, wintypes.DWORD, wintypes.DWORD, ctypes.c_void_p,
                                       wintypes.DWORD, wintypes.DWORD, wintypes.HANDLE]
        kernel.CreateFileW.restype = wintypes.HANDLE
        kernel.CloseHandle.argtypes = [wintypes.HANDLE]
        read_handle = kernel.CreateFileW(str(output), 0x80000000, 3, None, 3, 0x80, None)
        assert read_handle and read_handle != ctypes.c_void_p(-1).value
        try:
            run(headless, "render", yard, output, "--stereo", "--overwrite", expected=1)
            assert digest(output) == before and not list(work.glob(".kj-write-*"))
        finally:
            kernel.CloseHandle(read_handle)

    if os.name != "nt":
        import resource

        def limit_writes():
            signal.signal(signal.SIGXFSZ, signal.SIG_IGN)
            resource.setrlimit(resource.RLIMIT_FSIZE, (131072, 131072))

        run(headless, "render", yard, output, "--stereo", "--overwrite", expected=1, preexec_fn=limit_writes)
        assert digest(output) == before and not list(work.glob(".kj-write-*"))
    with subprocess.Popen([probe, "park", yard, output], stdout=subprocess.PIPE, text=True) as writer:
        try:
            assert writer.stdout.readline().strip() == "staging"
            run(headless, "render", yard, output, "--stereo", "--overwrite", expected=1)
        finally:
            writer.kill()
            writer.wait(timeout=10)
    assert digest(output) == before and len(list(work.glob(".kj-write-*/payload"))) == 1
    run(headless, "render", yard, output, "--stereo", "--overwrite")
    assert digest(output) == before and len(list(work.glob(".kj-write-*/payload"))) == 1


if __name__ == "__main__":
    executable, probe, fixtures = (Path(arg).resolve() for arg in sys.argv[1:4])
    if len(sys.argv) == 5:
        folder = Path(sys.argv[4]).resolve()
        folder.mkdir(parents=True, exist_ok=False)
        workflow(executable, probe, fixtures, folder)
    else:
        with tempfile.TemporaryDirectory(prefix="kj-export-", dir=Path.cwd()) as temp:
            workflow(executable, probe, fixtures, Path(temp))
