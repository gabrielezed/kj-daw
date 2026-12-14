"""Independent SDK client for the isolated production desktop and controlled VST3 binary."""
import argparse
import asyncio
import json
import tempfile
from pathlib import Path

import anyio
from mcp.client import Client

from conformance import parameters
from live_workflow import desktop, invoke, marker, op, step


async def run(args):
    args.reports.mkdir(parents=True, exist_ok=True)
    directory = Path(tempfile.mkdtemp(prefix="vst3-mcp-", dir=args.reports))
    (directory / "bundle-path.txt").write_text(str(args.fixture), encoding="utf-8")
    print(directory, flush=True)
    with desktop(args.desktop, directory, "--verify-vst3-live") as (app, endpoint):
        await marker(directory, "ready", app)
        async with Client(parameters(), mode="legacy", read_timeout_seconds=8) as client:
            scopes = ["project.read", "project.write", "transport.read", "transport.control",
                      "audio.render", "audio.analyze"]
            session = (await invoke(client, "connect", endpoint=endpoint, scopes=scopes))["session"]
            with anyio.fail_after(5):
                while (await invoke(client, "session_status"))["state"] != "authorized":
                    await anyio.sleep(0.01)

            async def tool(name, **kwargs):
                return await invoke(client, name, session=session, **kwargs)

            async def completed(kind, job):
                with anyio.fail_after(10):
                    while True:
                        result = await tool("audio_job", kind=kind, action="result", job_id=job)
                        if result["state"] not in ("queued", "running"):
                            assert result["state"] == "completed", result
                            return result
                        await anyio.sleep(0.01)

            async def measure(render):
                await completed("render", render["jobId"])
                analysis = await tool("analyze_audio", render_id=render["jobId"], waveform_bins=8)
                return (await completed("analysis", analysis["jobId"]))["channelMeasurements"]

            schema = await tool("discover_operations", devices=True, patterns=True)
            instrument = next(i for i in schema["instrumentTypes"] if i["name"] == "KJ ABI Instrument")
            level = next(p["id"] for p in instrument["parameters"] if p["label"] == "Level")
            created = await tool("commit_transaction", base="0", operations=[op("tracks.add", name="VST3 track")])
            track = created["created"][0]
            assigned = await tool("commit_transaction", base=created["revision"], operations=[
                op("devices.assign-instrument", track=track, type=instrument["id"]),
                op("devices.set-parameter", track=track, parameter=level, value="f:0.2"),
            ])
            await step(directory, "editor", app)
            clip = await tool("commit_transaction", base=assigned["revision"], operations=[
                op("clips.add", track=track, name="Phrase", start=0, length=15360),
            ])
            clip_id = clip["created"][0]
            edited = await tool("commit_transaction", base=clip["revision"], operations=[
                op("midi.add-note", clip=clip_id, start=0, duration=15360, pitch=60, velocity=100),
            ])
            base = edited["revision"]
            await tool("transport_control", action="play")
            with anyio.fail_after(8):
                while True:
                    active = await tool("transport_status")
                    if active["positionTicks"] > 0 and active["state"] == "playing":
                        break
                    await anyio.sleep(0.01)
            assert active["activeRevision"] == base
            operations = [op("devices.set-parameter", track=track, parameter=level, value="f:0.4")]
            await tool("preview_transaction", base=base, operations=operations)
            candidate = await tool("render_audio", base=base, profile="production-stereo", operations=operations)
            measured = await measure(candidate)
            committed = await tool("render_audio", base=base, profile="production-stereo")
            original = await measure(committed)
            for channels, target in ((measured, 0.4), (original, 0.2)):
                assert abs(channels[0]["measurements"]["peakLinear"] - target) < 0.001, channels
                assert abs(channels[1]["measurements"]["peakLinear"] - target / 2) < 0.001, channels
            await step(directory, "check-editor", app)
            after = await tool("query", kind="devices", base=base)
            assert after["items"][0]["instrument"]["parameters"][level] == 0.2
            changed = await tool("commit_transaction", base=base, operations=operations)
            undone = await tool("undo", base=changed["revision"])
            assert (await tool("query", kind="devices", base=undone["revision"]))["items"] == after["items"]
            await step(directory, "save", app)
            (directory / "results.json").write_text(json.dumps(
                dict(candidate=measured, committed=original, transport=active, undo=undone), indent=2))
            await step(directory, "finish", app)
        assert app.wait(timeout=10) == 0
    print((directory / "desktop-live.txt").read_text())


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--desktop", type=lambda p: Path(p).resolve(), required=True)
    parser.add_argument("--fixture", type=lambda p: Path(p).resolve(), required=True)
    parser.add_argument("--reports", type=lambda p: Path(p).resolve(), required=True)
    asyncio.run(run(parser.parse_args()))
