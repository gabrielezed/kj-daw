"""Independent SDK acceptance against the thread-affine test desktop only."""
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
    directory = Path(tempfile.mkdtemp(prefix="retained-mcp-", dir=args.reports))
    print(directory, flush=True)
    with desktop(args.desktop, directory, "--serve-retained") as (app, endpoint):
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

            async def finished(kind, job):
                with anyio.fail_after(10):
                    while True:
                        result = await tool("audio_job", kind=kind, action="result", job_id=job)
                        if result["state"] not in ("queued", "running"):
                            assert result["state"] == "completed", result
                            return result
                        await anyio.sleep(0.01)

            schema = await tool("discover_operations", devices=True, detail="full")
            instrument = next(i for i in schema["instrumentTypes"] if i["id"] == "test.affine")
            assert instrument["parameters"][0]["id"] == "level"
            before = await tool("query", kind="devices", base="0")
            track = before["items"][0]["id"]
            edit = [op("devices.assign-instrument", track=track, type=instrument["id"]),
                    op("devices.set-parameter", track=track, parameter="level", value="f:0.2")]
            commit = await tool("commit_transaction", base="0", operations=edit)
            base = commit["revision"]
            pending = await tool("transport_control", action="play")
            assert pending["accepted"] and pending["transport"]["pendingPlay"], pending
            status = await tool("transport_status")
            assert status["preparation"] == "preparing" and not status["planAvailable"], status
            assert not (await tool("transport_control", action="play"))["changed"]
            stopped = await tool("transport_control", action="stop")
            assert not stopped["transport"]["pendingPlay"]
            assert (await tool("transport_control", action="play"))["transport"]["pendingPlay"]
            (directory / "revoke-pending").touch()
            await marker(directory, "revoked-pending", app)
            await tool("transport_status", error="revoked")
            session = (await invoke(client, "connect", endpoint=endpoint, scopes=scopes))["session"]
            with anyio.fail_after(5):
                while (await invoke(client, "session_status"))["state"] != "authorized":
                    await anyio.sleep(0.01)
            assert not (await tool("transport_status"))["pendingPlay"]
            assert (await tool("transport_control", action="play"))["transport"]["pendingPlay"]
            (directory / "release").touch()
            with anyio.fail_after(6):
                while True:
                    active = await tool("transport_status")
                    if active["positionTicks"] > 0 and active["state"] == "playing":
                        break
                    await anyio.sleep(0.02)
            assert active["activeRevision"] == base and active["planAvailable"], active
            operations = [op("devices.set-parameter", track=track, parameter="level", value="f:0.4")]
            await tool("preview_transaction", base=base, operations=operations)
            rendered = await tool("render_audio", base=base, profile="production-stereo", operations=operations)
            result = await finished("render", rendered["jobId"])
            assert result["render"]["source"]["kind"] == "transaction-candidate"
            analysis = await tool("analyze_audio", render_id=rendered["jobId"], waveform_bins=8)
            measured = (await finished("analysis", analysis["jobId"]))["channelMeasurements"]
            assert abs(measured[0]["measurements"]["peakLinear"] - 0.4) < 0.001, measured
            assert abs(measured[1]["measurements"]["peakLinear"] - 0.2) < 0.001
            current = await tool("query", kind="devices", base=base)
            assert current["items"][0]["instrument"]["parameters"]["level"] == 0.2
            changed = await tool("commit_transaction", base=base, operations=operations)
            undone = await tool("undo", base=changed["revision"])
            revision = undone["revision"]
            assert (await tool("query", kind="devices", base=revision))["items"] == current["items"]
            (directory / "block").touch()
            await marker(directory, "blocked", app)
            job = await tool("render_audio", base=revision, profile="production-stereo")
            await marker(directory, "held", app)
            cancelled = await tool("audio_job", kind="render", action="cancel", job_id=job["jobId"])
            assert cancelled["state"] == "cancelled", cancelled
            (directory / "revoke").touch()
            await marker(directory, "revoked", app)
            await tool("transport_status", error="revoked")
            (directory / "results.json").write_text(json.dumps(
                dict(pending=pending, active=active, result=result, measured=measured, cancelled=cancelled), indent=2))
        async with Client(parameters(), mode="legacy", read_timeout_seconds=8) as closer:
            connected = await invoke(closer, "connect", endpoint=endpoint, scopes=scopes)
            with anyio.fail_after(5):
                while (await invoke(closer, "session_status"))["state"] != "authorized":
                    await anyio.sleep(0.01)
            (directory / "held").unlink(missing_ok=True)
            await invoke(closer, "render_audio", session=connected["session"], base=revision, profile="production-stereo")
            await marker(directory, "held", app)
            (directory / "done").touch()
            assert app.wait(timeout=8) == 0
        print((directory / "trace.txt").read_text())


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--desktop", type=lambda p: Path(p).resolve(), required=True)
    parser.add_argument("--reports", type=lambda p: Path(p).resolve(), required=True)
    asyncio.run(run(parser.parse_args()))
