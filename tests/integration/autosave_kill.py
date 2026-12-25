"""A process killed while it writes recovery copies loses at most the copy in progress (PERSIST-002)."""
import os
import pathlib
import random
import subprocess
import sys
import tempfile
import time

headless, probe = sys.argv[1:]
rounds = 12
random.seed(196)


def kj(folder, *args):
    return subprocess.run([headless, *map(str, args)], env=dict(os.environ, KJ_AUTOSAVES=str(folder)), check=True,
                          capture_output=True, encoding="utf-8").stdout


with tempfile.TemporaryDirectory() as directory:
    work = pathlib.Path(directory)
    project = work / "saved.kj"
    kj(work, "new", project, "Saved")
    before = project.read_bytes()
    for number in range(rounds):
        folder = work / f"copies-{number}"
        process = subprocess.Popen([probe, folder, project], stdout=subprocess.PIPE, encoding="utf-8")
        process.stdout.readline()
        assert not kj(folder, "list-autosaves"), "A running process offered its copies"
        time.sleep(random.uniform(0, 0.12))
        process.kill()
        complete = 1 + len(process.communicate()[0].split())
        copies = kj(folder, "list-autosaves").splitlines()
        assert len(copies) == 1 and '"Probe"' in copies[0], copies
        identity = copies[0].split()[0]
        recovered = work / f"recovered-{number}.kj"
        kj(folder, "recover-autosave", identity, recovered)
        tracks = sum(line.startswith("track ") for line in kj(folder, "inspect", recovered).splitlines())
        # The output line follows the copy, so one more may be complete.
        assert complete <= tracks <= complete + 1, (complete, tracks)
        audio = list(pathlib.Path(f"{recovered}.kj-assets").iterdir())
        assert len(audio) == tracks, (len(audio), tracks)
        kj(folder, "discard-autosave", identity)
        assert not kj(folder, "list-autosaves") and not list(folder.iterdir())
    assert project.read_bytes() == before
print(f"{rounds} processes killed, every last complete copy recovered")
