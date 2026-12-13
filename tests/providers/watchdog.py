"""Run disposable JUCE lifecycle scenarios under an external watchdog."""
import argparse
import ctypes
import subprocess
import tempfile
import time
from pathlib import Path


def run(exe, root, mode):
    path = Path(tempfile.mkdtemp(prefix=mode + "-", dir=root))
    info = subprocess.STARTUPINFO(dwFlags=subprocess.STARTF_USESHOWWINDOW, wShowWindow=0)
    child = subprocess.Popen([exe, "--" + mode, path], startupinfo=info)
    deadline = time.monotonic() + (100 if mode == "dense" else 30)
    try:
        if mode == "hang":
            while not (path / "hung").exists():
                assert child.poll() is None and time.monotonic() < deadline, path
                time.sleep(0.01)
            try:
                child.wait(timeout=1)
            except subprocess.TimeoutExpired:
                print("PASS isolated non-returning provider reached shutdown watchdog", path)
                return
            raise AssertionError("Non-returning processor disappeared before watchdog")
        rc = child.wait(timeout=deadline - time.monotonic())
        counters = (ctypes.c_size_t * 10)()
        size = ctypes.sizeof(counters)
        counters[0] = size
        if ctypes.windll.psapi.GetProcessMemoryInfo(ctypes.c_void_p(int(child._handle)), counters, size):
            (path / "memory.txt").write_text(f"Peak working set bytes={counters[1]}")
        evidence = (path / "trace.txt").read_text()
        print(path, evidence)
        assert not rc and evidence.rstrip().endswith("PASS"), path
    finally:
        if child.poll() is None:
            child.kill()
            child.wait(timeout=5)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("desktop", type=Path)
    parser.add_argument("reports", type=Path)
    parser.add_argument("modes", nargs="*", default=["workspace-close", "owner-close", "hang"])
    args = parser.parse_args()
    args.reports.mkdir(exist_ok=True, parents=True)
    for scenario in args.modes:
        run(args.desktop.resolve(), args.reports.resolve(), scenario)
