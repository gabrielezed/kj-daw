"""Verify Save, Save As, WAV export and named sections through MCP with musician confirmation (ADR-051, ADR-052)."""

import argparse
import asyncio
import subprocess
import sys
import tempfile
import wave
from contextlib import AsyncExitStack
from pathlib import Path

import anyio
from mcp.client import Client

from conformance import parameters
from live_workflow import desktop, invoke, marker, op, step


async def run(args):
    args.reports.mkdir(parents=True, exist_ok=True)
    directory = Path(tempfile.mkdtemp(prefix="mcp-files-", dir=args.reports))
    outputs = directory / "outputs"
    with desktop(args.desktop, directory, "--verify-files-live") as (app, endpoint):
        await marker(directory, "ready", app)
        async with AsyncExitStack() as stack:
            reader, client = [
                await stack.enter_async_context(Client(parameters(), mode="legacy", read_timeout_seconds=30))
                for _ in range(2)
            ]
            await invoke(client, "connect", error="invalid", endpoint=endpoint, scopes=["audio.export"])
            session = (await invoke(reader, "connect", endpoint=endpoint, scopes=["project.read", "project.write"]))["session"]
            await step(directory, "pair-reader", app)
            await invoke(client, "connect", endpoint=endpoint, scopes=[
                "project.read", "project.write", "project.save", "audio.export", "audio.render", "audio.analyze"])
            await step(directory, "pair-files", app)

            async def tool(name, /, **kwargs):
                return await invoke(client, name, session=session, **kwargs)

            async def confirmed(checkpoint, name, /, **kwargs):
                """Send a request that waits for the musician, then let the desktop answer it."""
                request = asyncio.create_task(tool(name, **kwargs))
                await step(directory, checkpoint, app)
                return await request

            async def finished(kind, job_id):
                with anyio.fail_after(15):
                    while True:
                        result = await tool("audio_job", kind=kind, action="result", job_id=job_id)
                        if result["state"] not in ("queued", "running"):
                            assert result["state"] == "completed", result
                            return result
                        await anyio.sleep(0.02)

            async def exported(receipt, *, error=None):
                """Follow a running export to its end. A failure is reported as the error of the status call."""
                assert receipt["state"] in ("running", "completed"), receipt
                with anyio.fail_after(20):
                    while True:
                        reply = await client.call_tool("kj_files_status", {
                            "session": session, "request_id": receipt["requestId"]})
                        body = reply.structured_content
                        if error and reply.is_error:
                            assert body["error"]["code"] == error, body
                            return body
                        assert not reply.is_error, body
                        if body["state"] == "completed":
                            assert not error, body
                            return body
                        await anyio.sleep(0.02)

            status = await tool_status(client)
            base = status["revision"]
            assert status["fileName"] is None and status["saveAsRequired"] and status["dirty"], status
            # ADR-094: the destination is known before anything is written, and only to a client that may write.
            assert Path(status["destination"]["folder"]).samefile(outputs), status
            assert not status["destination"]["belongsToProject"] and status["destination"]["confirmationRequired"], status
            assert (await tool_status(reader))["destination"] is None

            # Each permission is separate from editing.
            for name, more, scope in (("project_save", {}, "project.save"), ("project_save_as", {"name": "Glass"}, "project.save"),
                                      ("export_wav", {"name": "Mix"}, "audio.export")):
                refused = await invoke(reader, name, error="permission", session=session, base=base, **more)
                assert refused["error"]["details"]["required"] == scope, refused

            # Requests that KJ refuses never reach the musician.
            await tool("project_save", base=base, error="destination_required")
            for name in ("../Glass", "C:\\Glass", "a/b", "CON", "trailing.", "what?"):
                await tool("project_save_as", base=base, name=name, error="invalid")
            await tool("project_save_as", base="999", name="Glass", error="conflict")

            # TIME-003: a named section is one undoable entity.
            named = await tool("commit_transaction", base=base, operations=[
                op("markers.add", name="Drop A", start=1920, length=1920)])
            section = {"id": named["created"][0], "name": "Drop A", "start": 1920, "length": 1920}
            assert (await tool("query", kind="markers", base=named["revision"]))["items"] == [section]
            undone = await tool("undo", base=named["revision"])
            assert (await tool("query", kind="markers", base=undone["revision"]))["total"] == 0
            base = (await tool("redo", base=undone["revision"]))["revision"]
            assert (await tool("query", kind="markers", base=base))["items"] == [section]

            # ADR-073: Solo is for listening. It moves no revision or undo step, so pages and later edits keep their base.
            first = await tool("query", kind="production", base=base, limit=1)
            listened = first["items"][0]["id"]
            solo = await tool("commit_transaction", base=base, operations=[op("tracks.set-solo", track=listened, solo=1)])
            assert solo["revision"] == base and not solo["changed"] and solo["soloChanged"], solo
            assert (await tool("query", kind="production", base=base, limit=1))["items"][0]["mixer"]["solo"] is True
            assert (await tool_status(client))["soloTracks"] == [listened]
            unsolo = await tool("commit_transaction", base=base, operations=[op("tracks.set-solo", track=listened, solo=0)])
            assert unsolo["revision"] == base and (await tool_status(client))["soloTracks"] == [], unsolo

            # A refused base says what changed after it, and the same list can be read on its own.
            muted = await tool("commit_transaction", base=base, operations=[op("tracks.set-mute", track=listened, mute=1)])
            moved = {"entity": f"track:{listened}", "kind": "track", "change": "changed",
                     "fields": {"mute": {"before": False, "after": True}}}
            stale = await tool("query", kind="tracks", base=base, error="conflict")
            changes = stale["error"]["details"]["changes"]
            assert changes["since"] == base and changes["revision"] == muted["revision"] and changes["changes"] == [moved], changes
            assert await tool("query", kind="changes", since=base) == changes
            unknown = await tool("query", kind="changes", since="999")
            assert unknown["available"] is False and "changes" not in unknown, unknown
            base = (await tool("undo", base=muted["revision"]))["revision"]

            # The output is deliberately absent. Rendering cannot include hardware audio.
            base = (await tool("commit_transaction", base=base, operations=[
                op("tracks.set-midi-output", track=listened, midiOutput="x", midiOutputName="y",
                   midiOutputChannel=1, bankMsb=128, bankLsb=128, program=3)]))["revision"]
            omitted = [{"trackId": listened, "reason": "externalPartMissing"}]
            # Render and analysis by name match the explicit ticks.
            whole = await tool("render_audio", base=base, profile="production-stereo")
            by_name = await tool("render_audio", base=base, profile="production-stereo", section="Drop A")
            by_ticks = await tool("render_audio", base=base, profile="production-stereo", tick_range={"start": 1920, "end": 3840})
            assert whole["externalMidiWarnings"] == omitted, whole
            await finished("render", whole["jobId"])
            rendered = [(await finished("render", job["jobId"]))["render"]["range"] for job in (by_name, by_ticks)]
            assert rendered[0] == rendered[1] and rendered[0]["startTick"] == 1920 and rendered[0]["endTick"] == 3840, rendered

            # #227: without room for another job, the refusal says which limit was reached and what to do.
            for _ in range(13):
                reply = await client.call_tool("kj_render_audio", {"session": session, "base": base, "tick_range": {"start": 0, "end": 480}})
                if reply.is_error:
                    break
            full = reply.structured_content["error"]
            assert full["code"] == "busy" and full["details"]["limit"] in ("activeJobs", "entries"), full
            assert int(full["details"]["actual"]) >= int(full["details"]["maximum"]) and full["details"]["maximum"] in full["message"], full
            assert full["details"]["retryAfterSeconds"] >= 1 and "submit again" in full["message"], full
            for job in (await tool("audio_job", kind="render", action="list"))["jobs"]:
                if job["jobId"] not in (whole["jobId"], by_name["jobId"], by_ticks["jobId"]):
                    await finished("render", job["jobId"])
                    await tool("audio_job", kind="render", action="release", job_id=job["jobId"])
            measured = [await finished("analysis", (await tool("analyze_audio", render_id=job["jobId"], **more))["jobId"])
                        for job, more in ((by_name, {}), (by_ticks, {}), (whole, {"section": "Drop A"}))]
            assert measured[0]["channelMeasurements"] == measured[1]["channelMeasurements"]
            assert measured[2]["range"]["startFrame"] == str(int(rendered[0]["absoluteStartFrame"])), measured[2]["range"]
            assert measured[2]["range"]["frameCount"] == rendered[0]["frameCount"], measured[2]["range"]
            await tool("render_audio", base=base, section="Drop B", error="missing")
            await tool("analyze_audio", render_id=by_name["jobId"], section="Drop B", error="missing")

            # Denial, timeout and a changed revision write nothing.
            await confirmed("deny-save", "project_save_as", base=base, name="Glass", error="save_denied")
            await confirmed("timeout-save", "project_save_as", base=base, name="Glass", error="timeout")
            await confirmed("conflict-save", "project_save_as", base=base, name="Glass", error="conflict")
            assert not list(outputs.iterdir())
            status = await tool_status(client)
            assert status["fileName"] is None and status["dirty"], status
            base = status["revision"]

            saved = await confirmed("allow-save", "project_save_as", base=base, name="Glass")
            assert saved["state"] == "completed" and saved["fileName"] == "Glass.kj" and saved["revision"] == base, saved
            assert Path(saved["path"]).samefile(outputs / "Glass" / "Glass.kj")
            status = await tool_status(client)
            assert status["fileName"] == "Glass.kj" and not status["dirty"] and not status["saveAsRequired"], status

            assert status["destination"]["belongsToProject"], status
            assert Path(status["destination"]["folder"]).samefile(outputs / "Glass"), status

            # The project now has its own file, so Save needs no new confirmation.
            before = (outputs / "Glass" / "Glass.kj").read_bytes()
            base = (await tool("commit_transaction", base=base, operations=[op("master.set-gain", gain=-100)]))["revision"]
            assert (await tool("project_save", base=base))["fileName"] == "Glass.kj"
            assert (outputs / "Glass" / "Glass.kj").read_bytes() != before and not (await tool_status(client))["dirty"]

            # A taken name gets the next free one, and the musician may choose another place.
            kept = (outputs / "Glass" / "Glass.kj").read_bytes()
            chosen = await confirmed("choose-save", "project_save_as", base=base, name="Glass.kj")
            assert chosen["fileName"] == "Chosen.kj" and (outputs / "Glass" / "Glass.kj").read_bytes() == kept, chosen

            await confirmed("deny-export", "export_wav", base=base, name="Drop A", section="Drop A", error="export_denied")
            assert not list(outputs.glob("*.wav"))
            receipt = await confirmed("allow-export", "export_wav", base=base, name="Drop A", section="Drop A")
            result = await exported(receipt)
            assert receipt["externalMidiWarnings"] == result["externalMidiWarnings"] == omitted
            assert result["fileName"] == "Drop A.wav" and result["frameCount"] == rendered[0]["frameCount"], result
            with wave.open(str(outputs / "Drop A.wav"), "rb") as audio:
                assert (audio.getnchannels(), audio.getsampwidth(), audio.getframerate()) == (2, 2, 48000)
                assert audio.getnframes() == int(result["frameCount"]) and any(audio.readframes(4800))
            assert result["format"] == {"fileFormat": "wav", "sampleRateHz": 48000, "channels": 2, "samples": "pcm16", "dither": False}, result
            # ADR-061: the options of the Render window. KJ refuses an unusable combination before it asks the musician.
            await tool("export_wav", base=base, name="Mix", sample_format="float32", dither=True, error="invalid")
            await tool("export_wav", base=base, name="Mix", tail="full", silence_db=-70, error="invalid")
            second = await exported(await confirmed("allow-second", "export_wav", base=base, name="Drop A",
                                                    sample_format="pcm24", dither=True, tail="trim", silence_db=-70))
            # #245: a plug-in window had changes. The musician exported without them, and the result says so.
            window, = second["pendingEditors"]
            assert window["slotId"] == "0" and window["name"] and window["channelName"], second
            assert second["fileName"] == "Drop A 2.wav" and second["clippedSamples"] == second["wholeRenderPreClampOverRangeSamples"], second
            assert second["format"] == {"fileFormat": "wav", "sampleRateHz": 48000, "channels": 2, "samples": "pcm24", "dither": True}, second
            assert second["peakDbfs"] <= second["truePeakDbtp"] + 0.01 and second["integratedLufs"] < 0, second
            with wave.open(str(outputs / "Drop A 2.wav"), "rb") as audio:
                assert (audio.getnchannels(), audio.getsampwidth()) == (2, 3) and audio.getnframes() == int(second["frameCount"])
            # ADR-074: separate tracks in a new folder, with one answer for the whole set.
            await tool("export_tracks", base=base, name="../Stems", error="invalid")
            await tool("export_tracks", base=base, name="Stems", channels=[999999], error="missing")
            stems = await exported(await confirmed("allow-tracks", "export_tracks", base=base, name="Stems", effects="both", tail="cut"))
            assert stems["externalMidiWarnings"] == omitted
            assert stems["fileName"] == "Stems" and isinstance(stems["addsUpToMix"], bool), stems
            assert sorted(item["fileName"] for item in stems["files"]) == sorted(
                path.name for path in (outputs / "Stems").iterdir()), stems
            assert {item["effects"] for item in stems["files"]} == {"before", "after"}, stems
            for item in stems["files"]:
                with wave.open(str(outputs / "Stems" / item["fileName"]), "rb") as audio:
                    assert audio.getnframes() == int(stems["frameCount"]), item
            # ADR-130: whole mixes of the variants, with one answer for the whole set.
            await tool("export_versions", base=base, name="Mixes", error="missing")
            louder = await tool("commit_transaction", base=base, operations=[
                op("variants.try-sound", channels="all", name="Louder"), op("master.set-gain", gain=-50)])
            await tool("export_versions", base=louder["revision"], name="Mixes", variants=[0, 0], error="invalid")
            mixes = await exported(await confirmed("allow-versions", "export_versions", base=louder["revision"], name="Mixes", tail="cut"))
            assert mixes["fileName"] == "Mixes" and [item["name"] for item in mixes["files"]] == ["Original", "Louder"], mixes
            assert mixes["files"][0]["variantId"] == "0" and mixes["files"][1]["variantId"] != "0", mixes
            assert mixes["files"][0]["integratedLufs"] < mixes["files"][1]["integratedLufs"], mixes
            assert sorted(item["fileName"] for item in mixes["files"]) == sorted(
                path.name for path in (outputs / "Mixes").iterdir()), mixes
            base = (await tool("undo", base=louder["revision"]))["revision"]
            # ADR-069: Allow All from one confirmation. Later requests of this client complete without another answer.
            assert (await tool_status(client))["confirmationRequired"] is True
            await exported(await confirmed("allow-all-export", "export_wav", base=base, name="Drop A", section="Drop A"))
            assert (await tool_status(client))["confirmationRequired"] is False
            fourth = await exported(await tool("export_wav", base=base, name="Drop A", section="Drop A"))
            assert fourth["fileName"] == "Drop A 4.wav", fourth
            # #227: a second export names the first one and its progress, unless that one has already ended.
            twice = {"session": session, "base": base, "name": "Twice", "sample_rate_hz": 192000}
            running = await tool("export_wav", **{key: value for key, value in twice.items() if key != "session"})
            reply = await client.call_tool("kj_export_wav", twice)
            if reply.is_error:
                refused = reply.structured_content["error"]
                assert refused["code"] == "busy" and refused["details"]["requestId"] == running["requestId"], refused
                assert int(refused["details"]["totalFrames"]) >= int(refused["details"]["completedFrames"]), refused
            else:
                await exported(reply.structured_content)
            await exported(running)
            for path in outputs.glob("Twice*.wav"):
                path.unlink()
            for name in ("Glass.kj", "Glass 2.kj"):
                unasked = await tool("project_save_as", base=base, name="Glass")
                assert unasked["state"] == "completed" and Path(unasked["path"]).samefile(outputs / name), unasked
            assert (outputs / "Glass" / "Glass.kj").read_bytes() == kept, "An unasked save replaced a file"
            await tool("project_save_as", base="999", name="Glass", error="conflict")
            await tool("project_save_as", base=base, name="../Glass", error="invalid")
            # The permissions stay those granted at connection.
            assert "transport.control" not in (await tool_status(client))["permissions"]
            await step(directory, "outlive-grant", app)
            assert (await tool_status(client))["state"] == "authorized"
            exited_request(endpoint)
            await step(directory, "exited-client", app)
            # Revoke All Access ends it, and a new connection asks again.
            await step(directory, "ask-again", app)
            assert (await tool_status(client))["state"] == "revoked"
            await invoke(client, "connect", endpoint=endpoint, scopes=["project.read", "project.save", "audio.export"])
            await step(directory, "pair-again", app)
            assert (await tool_status(client))["confirmationRequired"] is True
            # A cancellation in KJ reaches the agent through the request itself or through its status.
            cancelled = asyncio.create_task(client.call_tool("kj_export_wav", {
                "session": session, "base": base, "name": "Cancelled", "sample_rate_hz": 96000}))
            await step(directory, "cancel-export", app)
            reply = await cancelled
            if reply.is_error:
                assert reply.structured_content["error"]["code"] == "cancelled", reply
            else:
                await exported(reply.structured_content, error="cancelled")
            assert sorted(path.name for path in outputs.glob("*.wav")) == [
                "Drop A 2.wav", "Drop A 3.wav", "Drop A 4.wav", "Drop A.wav"]

            await step(directory, "reopen", app)
            # ADR-094: the first file of a project without a folder is asked about even with Allow All, later ones are not.
            await step(directory, "new-project", app)
            existing = set(outputs.iterdir())
            assert (await tool_status(client))["state"] == "session"  # The other project ended the connection.
            session = (await invoke(client, "connect", endpoint=endpoint, scopes=["project.read"]))["session"]
            await step(directory, "pair-new", app)
            status = await tool_status(client)
            base = status["revision"]
            assert not status["confirmationRequired"] and status["destination"]["confirmationRequired"], status
            first = await exported(await confirmed("first-export", "export_wav", base=base, name="First"))
            status = await tool_status(client)
            # #245: here the musician applied the open plug-in window first, which made one revision.
            assert "pendingEditors" not in first and int(status["revision"]) == int(base) + 1, (first, status)
            base = status["revision"]
            assert status["destination"]["belongsToProject"] and not status["destination"]["confirmationRequired"], status
            saved = await tool("project_save_as", base=base, name="Second")
            assert saved["state"] == "completed", saved
            own, = set(outputs.iterdir()) - existing
            assert Path(saved["path"]).parent.samefile(own) and (own / "First.wav").is_file(), saved
            await step(directory, "done", app)
        assert app.wait(timeout=5) == 0
    print(f"PASS: confirmed save, export and named sections through MCP ({directory})")


def exited_request(endpoint):
    """Ask for access from a process that exits before the musician answers."""
    script = '''
import json, struct, sys, time
def connect():
    for attempt in range(200):
        try:
            return open("\\\\\\\\.\\\\pipe\\\\" + sys.argv[1], "r+b", buffering=0)
        except OSError:  # The single pipe instance is busy between two requests.
            time.sleep(0.05)
    raise SystemExit("The KJ endpoint stayed busy")
def ask(*words):
    with connect() as pipe:
        frame = " ".join(("KJ-LIVE", "1", "1") + words).encode()
        pipe.write(struct.pack("<I", len(frame)) + frame)
        size, body = struct.unpack("<I", pipe.read(4))[0], b""
        while len(body) < size:
            body += pipe.read(size - len(body))
        pipe.write(b"\\0")
    return json.loads(body)["result"]
ask("session.request", ask("session.hello", "-", "-")["session"], "-", '"Exited client"')
'''
    subprocess.run([sys.executable, "-I", "-c", script, endpoint], check=True, timeout=20)


async def tool_status(client):
    return await invoke(client, "session_status")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    for option in ("desktop", "reports"):
        parser.add_argument(f"--{option}", type=lambda path: Path(path).resolve(), required=True)
    asyncio.run(run(parser.parse_args()))
