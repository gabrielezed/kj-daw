"""Independent SDK client for the isolated production desktop and controlled VST3 binary."""
import argparse
import asyncio
import json
import tempfile
from pathlib import Path

import anyio
from mcp.client import Client

from conformance import parameters
from live_workflow import desktop, invoke, marker, op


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

            async def step(name):
                (directory / f"{name}.request").touch()
                try:
                    with anyio.fail_after(20):
                        while not (directory / f"{name}.done").is_file():
                            assert app.poll() is None, f"Desktop exited during {name}"
                            await anyio.sleep(0.01)
                except (AssertionError, TimeoutError):
                    report = directory / "desktop-live.txt"
                    if report.is_file():
                        print(report.read_text(), flush=True)
                    raise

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
            size = len(json.dumps(schema, separators=(",", ":"), ensure_ascii=False).encode())
            print(f"Discovery compact JSON {size} bytes", flush=True)
            assert size < 2 * 1024 * 1024
            instrument = next(i for i in schema["instrumentTypes"] if i["name"] == "KJ ABI Instrument")
            assert len(instrument["parameters"]) == 2048
            assert any(p["label"] == "Macro 2044" for p in instrument["parameters"])
            level = next(p["id"] for p in instrument["parameters"] if p["label"] == "Level")
            created = await tool("commit_transaction", base="0", operations=[op("tracks.add", name="VST3 track")])
            track = created["created"][0]
            assigned = await tool("commit_transaction", base=created["revision"], operations=[
                op("devices.assign-instrument", track=track, type=instrument["id"]),
                op("devices.set-parameter", track=track, parameter=level, value="f:0.2"),
            ])
            macros = [p["id"] for p in instrument["parameters"] if p["label"].startswith("Macro ")]
            for offset in range(0, 511, 64):
                assigned = await tool("commit_transaction", base=assigned["revision"], operations=[
                    op("devices.set-parameter", track=track, parameter=key, value="f:0.1")
                    for key in macros[offset:min(offset + 64, 511)]])
            await tool("commit_transaction", base=assigned["revision"], error="limit", operations=[
                op("devices.set-parameter", track=track, parameter=macros[511], value="f:0.1")])
            full = await tool("query", kind="devices", base=assigned["revision"])
            assert len(full["items"][0]["instrument"]["parameters"]) == 512
            await step("editor")
            native = await tool("commit_transaction", base=assigned["revision"], operations=[
                op("tracks.add", name="Native track"),
                op("patterns.add", name="Shared phrase", length=15360),
            ])
            native_track, pattern = native["created"]
            lanes = await tool("commit_transaction", base=native["revision"], operations=[
                op("pattern-lanes.add", pattern=pattern, track=track, name="VST3 lane", source="0"),
                op("pattern-lanes.add", pattern=pattern, track=native_track, name="Native lane", source="0"),
                op("pattern-placements.add", pattern=pattern, start=0),
                op("tracks.set-mute", track=native_track, mute=1),
            ])
            lane_items = (await tool("query", kind="pattern_lanes", base=lanes["revision"], parent=pattern))["items"]
            edited = await tool("commit_transaction", base=lanes["revision"], operations=[
                op("sources.add-note", source=row["sourceId"], start=start, duration=duration, pitch=60, velocity=100)
                for row in lane_items for start, duration in ((0, 120), (240, 15120))
            ])
            base = edited["revision"]
            await step("rack")
            active = None
            if (directory / "audio-device-blocked").is_file():
                print("BLOCKED: hosted audio-device audition and playback; continuing editor and MCP rendering.",
                      flush=True)
            else:
                preview = await tool("transport_control", action="loop-pattern", pattern_id=pattern)
                assert preview["accepted"], preview
                await tool("transport_control", action="stop")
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
            await step("check-editor")
            after = await tool("query", kind="devices", base=base)
            assert after["items"][0]["instrument"]["parameters"][level] == 0.2
            await step("gesture")
            automatic = (await invoke(client, "session_status"))["revision"]
            assert int(automatic) == int(base) + 1
            gesture = await measure(await tool("render_audio", base=automatic, profile="production-stereo"))
            assert abs(gesture[0]["measurements"]["peakLinear"] - 0.9) < 0.001
            rollback = await tool("undo", base=automatic)
            replay = await tool("redo", base=rollback["revision"])
            base = (await tool("undo", base=replay["revision"]))["revision"]
            changed = await tool("commit_transaction", base=base, operations=operations)
            undone = await tool("undo", base=changed["revision"])
            assert (await tool("query", kind="devices", base=undone["revision"]))["items"] == after["items"]
            await step("pending-editor")
            await tool("render_audio", base=undone["revision"], profile="production-stereo", error="conflict")
            await tool("commit_transaction", base=undone["revision"], operations=operations, error="conflict")
            unrelated = await tool("commit_transaction", base=undone["revision"], operations=[
                op("tracks.set-pan", track=native_track, pan=250)])
            pending = await tool("transport_status")
            assert pending["editorPending"]
            if active:
                assert pending["parameterPreview"] and pending["activeRevision"] == "0", pending
            await step("save")
            saved_revision = (await invoke(client, "session_status"))["revision"]
            assert int(saved_revision) == int(unrelated["revision"]) + 1
            saved_device = (await tool("query", kind="devices", base=saved_revision))["items"][0]["instrument"]
            assert not saved_device["parameters"], saved_device
            saved = await measure(await tool("render_audio", base=saved_revision, profile="production-stereo"))
            assert abs(saved[0]["measurements"]["peakLinear"] - 0.75) < 0.001, saved
            (directory / "results.json").write_text(json.dumps(
                dict(gesture=gesture, saved=saved, candidate=measured, committed=original, transport=active, undo=undone), indent=2))
            await step("stress")
            await step("lifecycle")
            await step("finish")
        assert app.wait(timeout=10) == 0
    print((directory / "desktop-live.txt").read_text())


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--desktop", type=lambda p: Path(p).resolve(), required=True)
    parser.add_argument("--fixture", type=lambda p: Path(p).resolve(), required=True)
    parser.add_argument("--reports", type=lambda p: Path(p).resolve(), required=True)
    asyncio.run(run(parser.parse_args()))
