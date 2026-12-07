"""Verify resource discovery and sample production through a real desktop and MCP SDK client."""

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
    directory = Path(tempfile.mkdtemp(prefix="assets-mcp-", dir=args.reports))
    with desktop(args.desktop, directory, "--verify-assets-live") as (app, endpoint):
        await marker(directory, "ready", app)
        async with Client(parameters(), mode="legacy", read_timeout_seconds=6) as client:
            scopes = ["project.read", "project.write", "audio.render", "audio.analyze"]
            session = (await invoke(client, "connect", endpoint=endpoint, scopes=scopes))["session"]
            await step(directory, "assets-approve", app)
            status = await invoke(client, "session_status")
            assert status["state"] == "authorized", status

            async def tool(name, **kwargs):
                return await invoke(client, name, session=session, **kwargs)

            async def finished(kind, job_id):
                with anyio.fail_after(10):
                    while True:
                        result = await tool("audio_job", kind=kind, action="result", job_id=job_id)
                        if result["state"] not in ("queued", "running"):
                            assert result["state"] == "completed", result
                            return result
                        await anyio.sleep(0.01)

            async def measure(base, operations=None):
                rendered = await tool("render_audio", base=base, profile="production-stereo",
                                      tick_range={"start": 0, "end": 3840}, operations=operations)
                await finished("render", rendered["jobId"])
                analyzed = await tool("analyze_audio", render_id=rendered["jobId"], waveform_bins=16)
                result = await finished("analysis", analyzed["jobId"])
                await tool("audio_job", kind="analysis", action="release", job_id=analyzed["jobId"])
                await tool("audio_job", kind="render", action="release", job_id=rendered["jobId"])
                return result["channelMeasurements"]

            schema = await tool("discover_operations", assets=True)
            assert len(schema["operations"]) == 48
            assert len((await tool("discover_operations", devices=True))["operations"]) == 45
            provider = next(row for row in schema["instrumentTypes"] if row["audioBindings"])
            binding = provider["audioBindings"][0]
            assert binding["category"] == "audio-asset" and binding["required"]
            assert provider["parameters"]
            base = status["revision"]
            page = await tool("query", kind="assets", base=base, limit=2)
            tail = await tool("query", kind="assets", base=base, offset=page["nextOffset"], limit=2)
            assets = page["items"] + tail["items"]
            assert len(assets) == 4 and len({row["digest"] for row in assets}) == 4
            assert all(row["availability"] == "available" for row in assets)
            original = await tool("query", kind="resources", base=base)
            track = original["items"][0]
            assert track["instrument"]["audioBindings"][binding["id"]] == assets[0]["id"]
            await tool("preview_transaction", base=base,
                       operations=[op("assets.remove", asset=assets[0]["id"])], error="invalid")

            add = await tool("commit_transaction", base=base, operations=[op("tracks.add", name="External percussion")])
            added_track = add["created"][0]
            revision = add["revision"]
            await tool("query", kind="assets", base=base, error="conflict")
            source = await tool("preview_transaction", base=revision,
                                operations=[op("sources.add", name="External pattern", length=3840)])
            source_id = source["createdSources"][0]
            edits = [
                op("devices.assign-instrument", track=added_track, type=provider["id"]),
                op("devices.bind-audio", track=added_track, binding=binding["id"], asset=assets[1]["id"]),
                op("devices.set-parameter", track=added_track, parameter="level", value="f:-9"),
                op("devices.bind-audio", track=track["id"], binding=binding["id"], asset=assets[2]["id"]),
                op("tracks.set-pan", track=track["id"], pan=-350),
                op("sources.add", name="External pattern", length=3840),
                op("sources.add-note", source=source_id, start=0, duration=120, pitch=60, velocity=100),
                op("sources.add-note", source=source_id, start=480, duration=120, pitch=67, velocity=80),
                op("clips.place-source", source=source_id, track=added_track, name="External pattern", start=0),
            ]
            preview = await tool("preview_transaction", base=revision, operations=edits)
            baseline = await measure(revision)
            expected = await measure(revision, edits)
            assert expected != baseline
            committed = await tool("commit_transaction", base=revision, operations=edits)
            current = committed["revision"]
            assert preview["candidateRevision"] == current
            resource_state = await tool("query", kind="resources", base=current)
            assert resource_state["items"][0]["instrument"]["audioBindings"][binding["id"]] == assets[2]["id"]
            assert await measure(current) == expected
            await step(directory, "assets-observe", app)
            undone = await tool("undo", base=current)
            original_again = await tool("undo", base=undone["revision"])
            assert await measure(original_again["revision"]) == baseline
            await step(directory, "assets-undone", app)
            assert app.wait(timeout=5) == 0
            (directory / "sample-measurements.json").write_text(json.dumps({
                "baseline": baseline, "candidateAndCommitted": expected, "assets": assets,
            }, indent=2), encoding="utf-8")
    print(f"PASS: sample production and candidate parity over an independently authorized MCP client ({directory})")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--desktop", type=lambda p: Path(p).resolve(), required=True)
    parser.add_argument("--reports", type=lambda p: Path(p).resolve(), required=True)
    asyncio.run(run(parser.parse_args()))
