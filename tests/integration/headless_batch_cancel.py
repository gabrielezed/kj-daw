"""Checks that cancelling a batch leaves a truthful manifest and no partial files."""
import json
import os
import shutil
import signal
import subprocess
import sys
import time
from pathlib import Path


def main() -> int:
    exe = Path(sys.argv[1])
    root = Path(sys.argv[2]) / f"headless-batch-cancel-{os.getpid()}"
    shutil.rmtree(root, ignore_errors=True)
    (root / "work").mkdir(parents=True)
    tone = root / "work" / "tone.lua"
    tone.write_text(
        'local track = kj.tracks.add{ name = "Tone" }\n'
        'kj.devices.assign_instrument{ track = track, type = "kj.wave-synth" }\n'
        'kj.devices.set_parameter{ track = track, parameter = "osc1-free", value = false }\n'
        'kj.devices.set_parameter{ track = track, parameter = "mod1-amount", value = 0 }\n'
        'local clip = kj.clips.add{ track = track, name = "Tone", start = 0, length = 960 }\n'
        'kj.midi.add_notes{ clip = clip, notes = { { 0, 960, 60, 100 } } }\n',
        encoding="utf-8",
    )
    slow = root / "work" / "slow.lua"
    slow.write_text("while true do end\n", encoding="utf-8")
    output = root / "out"
    description = root / "work" / "batch.json"
    description.write_text(
        json.dumps(
            {
                "version": 1,
                "output": str(output).replace("\\", "/"),
                "assets": [
                    {
                        "name": "first",
                        "script": str(tone).replace("\\", "/"),
                        "seed": 1,
                        "fileName": "first.wav",
                        "tail": "trim",
                    },
                    {
                        "name": "slow",
                        "script": str(slow).replace("\\", "/"),
                        "seed": 2,
                        "fileName": "slow.wav",
                        "tail": "trim",
                    },
                ],
            }
        ),
        encoding="utf-8",
    )
    flags = getattr(subprocess, "CREATE_NEW_PROCESS_GROUP", 0)
    process = subprocess.Popen(
        [str(exe), "batch", str(description), "--jobs", "1"],
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        creationflags=flags,
        start_new_session=os.name != "nt",
    )
    deadline = time.monotonic() + 30
    while not (output / "first.wav").exists():
        if process.poll() is not None:
            out, err = process.communicate(timeout=5)
            raise AssertionError(
                f"batch ended before the first asset completed ({process.returncode}): "
                f"{out.decode('utf-8', 'replace')} {err.decode('utf-8', 'replace')}"
            )
        if time.monotonic() > deadline:
            process.kill()
            raise AssertionError("first asset did not finish")
        time.sleep(0.05)
    time.sleep(0.35)
    if os.name == "nt":
        os.kill(process.pid, signal.CTRL_BREAK_EVENT)
    else:
        process.send_signal(signal.SIGINT)
    out, err = process.communicate(timeout=30)
    assert process.returncode == 130, (process.returncode, out, err)
    manifest = json.loads(out.decode("utf-8"))
    stored = json.loads((output / "manifest.json").read_text(encoding="utf-8"))
    assert manifest == stored, "stdout manifest differs from the file"
    assert manifest["status"] == "cancelled", manifest["status"]
    assert manifest["counts"] == {"total": 2, "ok": 1, "failed": 0, "cancelled": 1}, manifest["counts"]
    assert manifest["assets"][0]["status"] == "ok", manifest["assets"][0]
    assert manifest["assets"][1]["status"] == "cancelled", manifest["assets"][1]
    assert manifest["assets"][1]["error"]["code"] in {"script_cancelled", "cancelled"}, manifest["assets"][1]
    assert (output / "first.wav").exists() and not (output / "slow.wav").exists()
    leftovers = [item.name for item in output.iterdir() if item.name.startswith(".kj-write-")]
    assert not leftovers, leftovers
    # A long render is cancelled while its staging directory exists: no output file or staging remains.
    root2 = Path(sys.argv[2]) / f"headless-batch-cancel-render-{os.getpid()}"
    shutil.rmtree(root2, ignore_errors=True)
    root2.mkdir(parents=True)
    long_script = root2 / "long.lua"
    long_script.write_text(
        'local track = kj.tracks.add{ name = "Long" }\n'
        'kj.devices.assign_instrument{ track = track, type = "kj.wave-synth" }\n'
        'kj.devices.set_parameter{ track = track, parameter = "osc1-free", value = false }\n'
        'local bars = 200\n'
        'local length = bars * 3840\n'
        'local clip = kj.clips.add{ track = track, name = "Long", start = 0, length = length }\n'
        'local notes = {}\n'
        'for i = 0, bars * 16 - 1 do notes[#notes + 1] = { i * 240, 200, 60 + (i % 12), 90 } end\n'
        'kj.midi.add_notes{ clip = clip, notes = notes }\n',
        encoding="utf-8",
    )
    output2 = root2 / "out"
    description2 = root2 / "batch.json"
    description2.write_text(
        json.dumps(
            {
                "version": 1,
                "output": str(output2).replace("\\", "/"),
                "assets": [
                    {
                        "name": "long",
                        "script": str(long_script).replace("\\", "/"),
                        "seed": 1,
                        "fileName": "long.wav",
                        "tail": "cut",
                    }
                ],
            }
        ),
        encoding="utf-8",
    )
    process = subprocess.Popen(
        [str(exe), "batch", str(description2)],
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        creationflags=flags,
        start_new_session=os.name != "nt",
    )
    deadline = time.monotonic() + 30
    saw_staging = False
    while time.monotonic() < deadline:
        if process.poll() is not None:
            break
        if output2.exists() and any(item.name.startswith(".kj-write-") for item in output2.iterdir()):
            saw_staging = True
            break
        time.sleep(0.005)
    assert saw_staging, "render did not reach its staging phase"
    if os.name == "nt":
        os.kill(process.pid, signal.CTRL_BREAK_EVENT)
    else:
        process.send_signal(signal.SIGINT)
    out, err = process.communicate(timeout=30)
    assert process.returncode == 130, (process.returncode, out, err)
    manifest = json.loads((output2 / "manifest.json").read_text(encoding="utf-8"))
    assert manifest["status"] == "cancelled" and manifest["counts"]["cancelled"] == 1, manifest
    assert manifest["assets"][0]["status"] == "cancelled", manifest["assets"][0]
    assert not (output2 / "long.wav").exists()
    leftovers = [item.name for item in output2.iterdir() if item.name.startswith(".kj-write-")]
    assert not leftovers, leftovers
    print("PASS headless-batch-cancel")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
