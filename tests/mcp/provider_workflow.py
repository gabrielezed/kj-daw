"""Verify a separately composed third provider through a real MCP client and desktop gateway."""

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
    directory = Path(tempfile.mkdtemp(prefix="third-provider-", dir=args.reports))
    with desktop(args.desktop, directory, "--serve") as (app, endpoint):
        await marker(directory, "ready", app)
        async with Client(parameters(), mode="legacy", read_timeout_seconds=6) as client:
            scopes = ["project.read", "project.write", "audio.render", "audio.analyze"]
            session = (await invoke(client, "connect", endpoint=endpoint, scopes=scopes))["session"]
            with anyio.fail_after(5):
                while (await invoke(client, "session_status"))["state"] != "authorized":
                    await anyio.sleep(0.02)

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
                rendered = await tool("render_audio", base=base, profile="production-stereo", operations=operations)
                await finished("render", rendered["jobId"])
                analyzed = await tool("analyze_audio", render_id=rendered["jobId"], waveform_bins=8)
                return (await finished("analysis", analyzed["jobId"]))["channelMeasurements"]

            legacy = await tool("discover_operations", production=True, detail="full")
            schema = await tool("discover_operations", devices=True, detail="full")
            assert len(legacy["operations"]) == 44
            assert len(schema["operations"]) == 46
            assert len(schema["instrumentTypes"]) == 7 and len(legacy["instrumentTypes"]) == 2
            size = len(json.dumps(schema, separators=(",", ":"), ensure_ascii=False).encode())
            print(f"Multiple registrations compact JSON {size} bytes", flush=True)
            assert 1024 * 1024 < size < 2 * 1024 * 1024
            for key in ("test.first", "test.second", "test.third"):
                fields = next(i["parameters"] for i in schema["instrumentTypes"] if i["id"] == key)
                assert len(fields) == 460 and fields[-1]["label"] == '"' * 160
            descriptor = next(device for device in schema["instrumentTypes"] if device["name"] == "Test Pulse")
            fields = {field["id"]: field for field in descriptor["parameters"]}
            assert {parameter["type"] for parameter in fields.values()} == {"boolean", "continuous", "choice"}
            assert [choice["value"] for choice in fields["width"]["choices"]] == [7, 32, -4]
            single = await tool("discover_operations", operation="devices.set-parameter")
            assert single["operations"][0]["name"] == "devices.set-parameter"
            # #95: one operation's schema omits the device catalog, so its size does not grow with providers.
            assert "instrumentTypes" not in single and "effectTypes" not in single
            assert single["sections"] == ["operations", "limits"]
            assert len(json.dumps(single, separators=(",", ":"), ensure_ascii=False).encode()) < 16 * 1024

            # #157: one device is read alone, in pages, next to three with 460 parameters each.
            pulse = await tool("discover_operations", device=descriptor["id"])
            assert {p["id"] for p in pulse["device"]["parameters"]} == set(fields) and pulse["nextOffset"] is None
            assert len(json.dumps(pulse, separators=(",", ":"), ensure_ascii=False).encode()) < 4 * 1024
            seen, offset = [], 0
            while offset is not None:
                page = await tool("discover_operations", device="test.first", offset=offset, detail="full")
                seen += page["device"]["parameters"]
                offset = page["nextOffset"]
            assert seen == next(i["parameters"] for i in schema["instrumentTypes"] if i["id"] == "test.first")
            await tool("discover_operations", device="test.none", error="missing")

            before = await tool("query", kind="devices", base="0")
            track = before["items"][0]["id"]
            # #157: 128 notes with large ticks are one operation for the client, and later errors keep its index.
            notes = [[900000000 + 240 * i, 100000, 60, 100] for i in range(128)]
            riff = [dict(op("tracks.add", name="Riff"), **{"as": "$lead"}),
                    dict(op("clips.add", track="$lead", name="Riff", start=0, length=1000000000), **{"as": "$riff"}),
                    op("midi.add-notes", clip="$riff", notes=notes)]
            written = await tool("preview_transaction", base="0", operations=riff)
            assert len(written["created"]) == 130, written
            late = await tool("preview_transaction", base="0", error="missing",
                              operations=riff + [op("tracks.rename", track="999999", name="Nobody")])
            assert late["error"]["details"]["command"] == 3 and "command 3 " in late["error"]["message"], late
            typed = await tool("preview_transaction", base="0", operations=[op("tracks.remove", track=1)], error="arguments")
            assert typed["error"]["details"]["hint"] == 'send the string "1"', typed
            edits = [
                op("devices.assign-instrument", track=track, type=descriptor["id"]),
                op("devices.set-parameter", track=track, parameter="amplitude", value="f:0.375"),
                op("devices.set-parameter", track=track, parameter="width", value="i:32"),
                op("tracks.set-pan", track=track, pan=-1000),
            ]
            invalid = edits + [op("devices.set-parameter", track=track, parameter="bypass", value="i:1")]
            await tool("preview_transaction", base="0", operations=invalid, error="invalid")
            preview = await tool("preview_transaction", base="0", operations=edits)
            expected = await measure("0", edits)
            assert (await tool("query", kind="devices", base="0")) == before
            commit = await tool("commit_transaction", base="0", operations=edits)
            revision = commit["revision"]
            assert preview["candidateRevision"] == revision
            configured = (await tool("query", kind="devices", base=revision))["items"][0]["instrument"]
            assert configured["type"] == descriptor["id"] and configured["available"]
            assert configured["parameters"] == {"bypass": False, "amplitude": 0.375, "width": 32}
            actual = await measure(revision)
            assert actual == expected and actual[0]["measurements"]["peakLinear"] > 0.37
            assert actual[1]["measurements"]["silence"]
            undone = await tool("undo", base=revision)
            restored = await tool("query", kind="devices", base=undone["revision"])
            assert restored["items"] == before["items"]
            redone = await tool("redo", base=undone["revision"])
            assert (await tool("query", kind="devices", base=redone["revision"]))["items"][0]["instrument"] == configured

            (directory / "done").touch()
            assert app.wait(timeout=5) == 0
    print(f"PASS: separately composed provider over the ordinary MCP and audio services ({directory})")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--desktop", type=lambda p: Path(p).resolve(), required=True)
    parser.add_argument("--reports", type=lambda p: Path(p).resolve(), required=True)
    asyncio.run(run(parser.parse_args()))
