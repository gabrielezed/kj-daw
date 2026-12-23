"""Verify a stereo production candidate through an independent MCP SDK client."""

import argparse
import asyncio
import json
import subprocess
import tempfile
from pathlib import Path

import anyio
from mcp.client import Client

from conformance import parameters
from live_workflow import desktop, invoke, marker, op, step


async def run(args):
    args.reports.mkdir(parents=True, exist_ok=True)
    folder = Path(tempfile.mkdtemp(prefix="production-", dir=args.reports))
    with desktop(args.desktop, folder, "--verify-production-live") as (app, endpoint):
        await marker(folder, "ready", app)
        async with (
            Client(parameters(), mode="legacy", read_timeout_seconds=6) as reader,
            Client(parameters(), mode="legacy", read_timeout_seconds=6) as writer,
        ):
            pairing = await invoke(reader, "connect", endpoint=endpoint, scopes=["project.read"])
            session = pairing["session"]
            await step(folder, "production-read", app)
            assert (await invoke(reader, "session_status"))["state"] == "authorized"
            scopes = ["project.read", "project.write", "audio.render", "audio.analyze", "transport.read", "transport.control"]
            await invoke(writer, "connect", endpoint=endpoint, scopes=scopes)
            await step(folder, "production-write", app)
            assert set((await invoke(writer, "session_status"))["permissions"]) == set(scopes)

            async def tool(name, **kwargs):
                return await invoke(writer, name, session=session, **kwargs)

            async def status():
                return await invoke(writer, "session_status")

            async def finished(kind, job_id):
                with anyio.fail_after(10):
                    while True:
                        result = await tool("audio_job", kind=kind, action="result", job_id=job_id)
                        if result["state"] not in ("queued", "running"):
                            assert result["state"] == "completed", result
                            return result
                        await anyio.sleep(0.01)

            async def measure(base, operations=None):
                job = await tool("render_audio", base=base, profile="production-stereo",
                                 tick_range={"start": 0, "end": 7680}, operations=operations)
                render = (await finished("render", job["jobId"]))["render"]
                analysis = await tool("analyze_audio", render_id=job["jobId"], waveform_bins=32)
                result = await finished("analysis", analysis["jobId"])
                for kind, job_id in (("analysis", analysis["jobId"]), ("render", job["jobId"])):
                    await tool("audio_job", kind=kind, action="release", job_id=job_id)
                assert render["format"]["layout"] == "left-right-interleaved"
                assert int(render["sampleCount"]) == 2 * int(render["range"]["frameCount"])
                assert [item["label"] for item in result["channelMeasurements"]] == ["left", "right"]
                return render, result["channelMeasurements"]

            catalog = await tool("discover_operations", production=True, detail="full")
            headless = json.loads(subprocess.check_output([args.headless, "discover-production"]))
            assert catalog["operations"] == [command["name"] for command in headless["commands"]]
            assert catalog["instrumentTypes"] == headless["instrumentTypes"]
            assert len(catalog["operations"]) == 44
            # #75: without options every current operation and device type is listed by name.
            default = await tool("discover_operations")
            routing = json.loads(subprocess.check_output([args.headless, "discover-routing"]))
            assert default["operations"] == [command["name"] for command in routing["commands"]]
            assert {"kj.sampler", "kj.compressor"} <= {device["id"] for device in default["deviceTypes"]}
            assert "routing" in default["omittedSections"]["effectTypes"]
            assert "instrumentTypes" not in default and "effectTypes" not in default
            assert "inserts.add" in catalog["omittedOperations"]

            starting = (await status())["revision"]
            arrangement = await tool("query", kind="production", base=starting)
            track = arrangement["items"][0]["id"]
            assert arrangement["total"] == 3 and arrangement["master"]["gain"] == -90
            instrument = [
                op("tracks.set-instrument", track=track, instrument=0),
                op("tracks.set-instrument", track=track, instrument=1),
                op("instruments.set-parameter", track=track, parameter=0, value=3),
            ]
            await invoke(reader, "commit_transaction", session=session, base=starting, operations=instrument, error="permission")
            await invoke(reader, "query", session=session, base=starting, kind="meters_live", error="permission")
            base = (await tool("commit_transaction", base=starting, operations=instrument))["revision"]
            settings = await tool("query", kind="production", base=base)
            assert settings["items"][0]["instrument"]["parameters"]["waveform"] == 3
            initial = await status()
            _, baseline = await measure(base)
            operations = [op("tracks.set-gain", track=track, gain=-600), op("tracks.set-pan", track=track, pan=-1000)]
            preview = await tool("preview_transaction", base=base, operations=operations)
            candidate, expected = await measure(base, operations)
            assert candidate["source"]["kind"] == "transaction-candidate" and candidate["source"]["baseRevision"] == base
            assert baseline[0]["measurements"] != expected[0]["measurements"]
            assert baseline[1]["measurements"] != expected[1]["measurements"]
            assert await status() == initial and await tool("query", kind="production", base=base) == settings

            playing = True
            outcome = await writer.call_tool("kj_transport_control", {"session": session, "action": "play"})
            if outcome.is_error:
                assert outcome.structured_content["error"]["code"] == "device"
                playing = False
            committed = await tool("commit_transaction", base=base, operations=operations)
            new_base = committed["revision"]
            assert preview["candidateRevision"] == new_base
            if playing:
                with anyio.fail_after(5):
                    while True:
                        meters = await tool("query", kind="meters_live", base=new_base)
                        first = meters["items"][0]
                        if first["leftPeakLinear"] > 0 and first["rightPeakLinear"] == 0:
                            break
                        await anyio.sleep(0.02)
            await step(folder, "production-observe", app)
            actual_render, actual = await measure(new_base)
            assert actual_render["range"] == candidate["range"] and actual == expected

            await step(folder, "production-undo", app)
            restored = await tool("query", kind="production", base=(await status())["revision"])
            assert restored["items"] == settings["items"] and restored["master"] == settings["master"]
            (folder / "measurements.json").write_text(json.dumps({
                "baseline": baseline, "candidate": expected, "committed": actual, "deviceMeterObserved": playing,
            }, indent=2), encoding="utf-8")
            await step(folder, "production-done", app)
            assert app.wait(timeout=5) == 0
    print(f"PASS: independent MCP production candidate, GUI controls and shared undo ({folder})")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--desktop", type=lambda p: Path(p).resolve(), required=True)
    parser.add_argument("--headless", type=lambda p: Path(p).resolve(), required=True)
    parser.add_argument("--reports", type=lambda p: Path(p).resolve(), required=True)
    asyncio.run(run(parser.parse_args()))
