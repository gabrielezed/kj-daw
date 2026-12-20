"""Exercise measured musical refinement through real Windows IPC and MCP stdio."""

import argparse
import asyncio
import json
import math
import struct
import subprocess
import tempfile
import time
from contextlib import AsyncExitStack
from pathlib import Path

import anyio
from mcp.client import Client
import win32file
from win32api import OpenProcess
from win32con import GENERIC_READ, GENERIC_WRITE, OPEN_EXISTING, PROCESS_QUERY_INFORMATION, PROCESS_VM_READ
from win32process import GetProcessMemoryInfo

from conformance import parameters
from live_workflow import desktop, invoke, marker, op, step
from transport_workflow import direct, raises_ipc
from kj_mcp.client import LiveClient
from kj_mcp.wire import PIPE_ROOT, LiveError, decode_result, request_frame

SCOPES = ["project.read", "project.write", "transport.read", "transport.control", "device.read",
          "audio.render", "audio.analyze"]


def peak_working_set(pid):
    process = OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, False, pid)
    try:
        return GetProcessMemoryInfo(process)["PeakWorkingSetSize"]
    finally:
        process.Close()


async def ipc(client, name, *, error=None, **args):
    if name == "query" and args.get("kind") == "selection":
        return await client.query(args["session"], "selection", None, None, 0, 128)
    actions = {"audio_discover": client.audio_discover, "render_audio": client.render_audio,
               "analyze_audio": client.analyze_audio, "audio_job": client.audio_job,
               "disconnect": client.disconnect}
    if name not in actions:
        return await direct(client, name, error=error, **args)
    if name == "render_audio":
        args = {"sample_rate_hz": 48000, "tick_range": None, "operations": None, **args}
    if name == "analyze_audio":
        args = {"frame_range": None, "waveform_bins": 0, **args}
    if name == "audio_job":
        args = {"job_id": None, **args}
    try:
        result = await actions[name](**args)
    except LiveError as exc:
        assert exc.code == error, (name, exc.code, error)
        return
    assert error is None, (name, result)
    return result


async def run_path(args, mcp):
    directory = Path(tempfile.mkdtemp(prefix="mcp-" if mcp else "ipc-", dir=args.reports))
    results = {}
    with desktop(args.desktop, directory, "--verify-render-analysis") as (app, endpoint):
        async with AsyncExitStack() as stack:
            await marker(directory, "ready", app)
            if mcp:
                clients = [await stack.enter_async_context(Client(parameters(), mode="legacy", read_timeout_seconds=6))
                           for _ in range(3)]
                other_stack = await stack.enter_async_context(AsyncExitStack())
                clients.append(await other_stack.enter_async_context(
                    Client(parameters(), mode="legacy", read_timeout_seconds=6)))
                call = invoke
            else:
                clients = [LiveClient() for _ in range(4)]
                call = ipc
            editing, rendering, operator, unrelated = clients

            async def desktop_step(name):
                await step(directory, "audio-" + name, app)

            async def pair(client, checkpoint, scopes=None):
                pairing = await call(client, "connect", endpoint=endpoint, **({"scopes": scopes} if scopes else {}))
                assert (await call(client, "session_status"))["state"] == "pending"
                await desktop_step(checkpoint)
                assert (await call(client, "session_status"))["state"] == "authorized"
                return pairing["session"]

            session = await pair(editing, "edit-only")
            assert await pair(rendering, "render-only", ["project.read", "audio.render"]) == session
            assert await pair(operator, "operator", SCOPES) == session
            assert await pair(unrelated, "other", ["project.read", "audio.render", "audio.analyze"]) == session

            async def status():
                return await call(operator, "session_status")

            async def job(kind, action, job_id=None, client=operator, error=None):
                return await call(client, "audio_job", session=session, kind=kind, action=action,
                                  job_id=job_id, error=error)

            async def ready(kind, identifier):
                with anyio.fail_after(10):
                    while True:
                        state = await job(kind, "result", identifier)
                        if state["state"] not in ("queued", "running"):
                            return state
                        await anyio.sleep(0.01)

            held = []

            async def submit(base, *, client=operator, error=None, **values):
                receipt = await call(client, "render_audio", session=session, base=base, error=error, **values)
                if error is None:
                    assert receipt["state"] == "queued"
                    if client is operator:
                        held.append(("render", receipt["jobId"]))
                    return receipt["jobId"]

            async def analyze(render, **values):
                receipt = await call(operator, "analyze_audio", session=session, render_id=render, **values)
                held.append(("analysis", receipt["jobId"]))
                result = await ready("analysis", receipt["jobId"])
                assert result["state"] == "completed", result
                return result

            discovery = await call(operator, "audio_discover", session=session)
            assert all(method["granted"] for method in discovery["methods"])
            analyzer_ids = [analyzer["id"] for analyzer in discovery["listening"]["analyzers"]]
            assert analyzer_ids[:3] == ["loudness", "bands", "stereo"], discovery["listening"]
            initial = await status()
            base = initial["revision"]
            assert initial["dirty"] and initial["canUndo"] and initial["canRedo"]
            await submit(base, client=editing, error="permission")
            await submit(str(int(base) - 1), error="conflict")
            await submit(base, tick_range={"start": 0, "end": 1_000_000}, error="limit")
            if not mcp:
                await raises_ipc(operator, session, "render.submit", "unauthorized", f"revision {base} 48000 full")
                await raises_ipc(operator, session, "render.submit", "invalid", f"revision {base} 7999 full",
                                 operator.binding.ticket)

            tracks = (await call(operator, "query", session=session, kind="tracks", base=base))["items"]
            clips = (await call(operator, "query", session=session, kind="clips", base=base,
                                parent=tracks[0]["id"]))["items"]
            clip = next(clip for clip in clips if clip["start"] == 0)
            notes = (await call(operator, "query", session=session, kind="notes", base=base, parent=clip["id"]))["items"]
            selection = await call(operator, "query", session=session, kind="selection")
            note = notes[0]
            tick_range = {"start": clip["start"], "end": clip["start"] + clip["length"]}
            inputs = {"tick_range": tick_range}
            baseline_id = await submit(base, **inputs)
            baseline_render = await ready("render", baseline_id)
            assert baseline_render["render"]["source"]["revision"] == base
            await job("render", "result", baseline_id, unrelated, "missing")
            await call(unrelated, "analyze_audio", session=session, render_id=baseline_id, error="missing")
            await call(rendering, "analyze_audio", session=session, render_id=baseline_id, error="permission")
            await call(operator, "analyze_audio", session=session, render_id=baseline_id,
                       frame_range={"start": 1, "end": 1}, error="invalid")
            if not mcp:
                await raises_ipc(operator, session, "analysis.submit", "limit", f"{baseline_id} 257 full",
                                 operator.binding.ticket)

            baseline = await analyze(baseline_id, waveform_bins=16)
            assert baseline["waveform"]["effectiveBins"] == 16
            reference = baseline["measurements"]
            assert reference["peakLinear"] > 0 and reference["rmsLinear"] > 0
            offline = json.loads(subprocess.check_output(
                [args.headless, "analyze", directory / "fixture.kj", str(tick_range["start"]), str(tick_range["end"])]))
            for key in ("peakLinear", "rmsLinear", "peakDbfs", "rmsDbfs"):
                assert math.isclose(offline[key], reference[key], abs_tol=1e-12)
            one = await analyze(baseline_id, frame_range={"start": 0, "end": 1})
            assert one["measurements"]["silence"] and one["measurements"]["peakDbfs"] is None
            assert one["range"]["sampleCount"] == "1" and "waveform" not in one
            await job("analysis", "release", one["jobId"])
            held.remove(("analysis", one["jobId"]))

            def edit_velocity(velocity, **overrides):
                fields = dict(note=note["id"], start=note["start"], duration=note["duration"],
                              pitch=note["pitch"], velocity=velocity)
                return op("midi.edit-note", **(fields | overrides))

            await submit(base, operations=[edit_velocity(80)], client=rendering, error="permission")
            await submit(base, operations=[edit_velocity(80, note="999")], error="missing")

            objective = 0.6 * reference["peakLinear"]
            velocity = round(note["velocity"] * 0.8)
            first_id = await submit(base, operations=[edit_velocity(velocity)], **inputs)
            assert (await ready("render", first_id))["state"] == "completed"
            first = await analyze(first_id, waveform_bins=16)
            assert first["measurements"]["peakLinear"] > objective
            relative = objective / first["measurements"]["peakLinear"]
            velocity = max(1, math.floor(velocity * relative))
            selected = [edit_velocity(velocity)]
            candidate_id = await submit(base, operations=selected, **inputs)
            candidate = await ready("render", candidate_id)
            provenance = candidate["render"]["source"]
            assert provenance["baseRevision"] == base and provenance["kind"] == "transaction-candidate"
            assert provenance["candidateId"] not in (candidate_id, baseline_id) and "revision" not in provenance
            refined = await analyze(candidate_id, waveform_bins=16)
            assert refined["measurements"]["peakLinear"] <= objective + 1 / 32767
            assert refined["measurements"]["rmsLinear"] < first["measurements"]["rmsLinear"] < reference["rmsLinear"]
            # ANALYSIS-001: listening analyzers per bar, and the candidate measured against the baseline.
            heard = await analyze(baseline_id, analyzers=["loudness", "bands"], bars=True)
            assert heard["listening"]["analyzers"][0] == {"id": "loudness", "version": 1}
            assert heard["listening"]["segments"] and heard["listening"]["segments"][0]["bar"] >= 1
            assert heard["measurements"] == reference
            compared = await analyze(baseline_id, analyzers=["loudness"], compare_render_id=candidate_id)
            assert compared["compareRenderId"] == candidate_id
            assert compared["comparison"]["delta"]["whole"]["loudness.samplePeakDbfs"] < 0
            split = await analyze(baseline_id, analyzers=["loudness", "bands"], stems=[int(tracks[0]["id"])])
            assert split["stems"]["stems"][0]["track"] == int(tracks[0]["id"])
            assert "contributionDb" in split["stems"]["stems"][0] and split["stems"]["pairs"] == []
            await call(operator, "analyze_audio", session=session, render_id=baseline_id, analyzers=["loudness"],
                       stems=[999999], error="missing")
            await call(operator, "analyze_audio", session=session, render_id=baseline_id, analyzers=["stereo"],
                       error="invalid")
            await call(operator, "analyze_audio", session=session, render_id=baseline_id, analyzers=["unknown"],
                       error="invalid")
            assert await status() == initial
            assert await call(operator, "query", session=session, kind="selection") == selection
            await desktop_step("invariants")

            saved = await call(operator, "commit_transaction", session=session, base=base, operations=selected)
            await desktop_step("observe-commit")
            await call(operator, "commit_transaction", session=session, base=base, operations=selected, error="conflict")
            committed_id = await submit(saved["revision"], **inputs)
            assert (await ready("render", committed_id))["state"] == "completed"
            measured = await analyze(committed_id, waveform_bins=16)
            assert measured["measurements"] == refined["measurements"] and measured["waveform"] == refined["waveform"]
            await desktop_step("undo")
            restored = (await status())["revision"]
            again = await submit(restored, **inputs)
            assert (await ready("render", again))["state"] == "completed"
            restored_stats = await analyze(again, waveform_bins=16)
            assert restored_stats["measurements"] == reference and restored_stats["waveform"] == baseline["waveform"]

            for kind, identifier in reversed(held):
                await job(kind, "release", identifier)
            held.clear()
            await job("render", "result", baseline_id, error="missing")
            await desktop_step("play")
            playback_before = await call(operator, "transport_status", session=session)
            long_ops = [op("clips.resize", clip=clip["id"], length=192000),
                        edit_velocity(note["velocity"], duration=192000),
                        op("tempo.add-point", start=96000, milliBpm=100000)]
            process_before = peak_working_set(app.pid)
            submit_at = time.perf_counter()
            long_id = await submit(restored, sample_rate_hz=192000, operations=long_ops,
                                   tick_range={"start": 0, "end": 192000})
            submit_ms = (time.perf_counter() - submit_at) * 1000
            assert (await job("render", "status", long_id))["state"] in ("queued", "running")
            # Changing live tempo does not rebind the admitted candidate's timing map.
            await desktop_step("gui-edit")
            background = await ready("render", long_id)
            assert background["state"] == "completed" and background["render"]["source"]["baseRevision"] == restored
            assert background["render"]["range"]["frameCount"] == "21120000"
            assert background["render"]["range"]["initialMilliBpm"] == 120000
            assert background["render"]["range"]["variableTempo"]
            assert (await status())["revision"] != restored
            background_stats = await analyze(long_id)
            process_during = peak_working_set(app.pid)
            playback_after = await call(operator, "transport_status", session=session)
            if playback_before["state"] == "playing":
                assert playback_after["state"] == "playing"
                assert playback_after["positionTicks"] > playback_before["positionTicks"]
            await desktop_step("during-play")

            latest = (await status())["revision"]
            if not mcp:
                # Read and intentionally discard the original receipt, then recover with the exact request.
                sequence = operator._next_id()
                payload = request_frame(sequence, "render.submit", session, operator.binding.ticket,
                                        f"revision {latest} 48000 full")
                await operator.pipe.exchange(endpoint, payload)
                retry = decode_result(await operator.pipe.exchange(endpoint, payload), sequence)
                assert sum(item["jobId"] == retry["jobId"] for item in (await job("render", "list"))["jobs"]) == 1
                await raises_ipc(operator, session, "render.submit", "duplicate_request",
                                 f"revision {latest} 8000 full", operator.binding.ticket, sequence)
                assert (await ready("render", retry["jobId"]))["state"] == "completed"
                await job("render", "release", retry["jobId"])

                independent = await submit(latest, sample_rate_hz=192000, operations=long_ops,
                                           tick_range={"start": 0, "end": 192000})
                # A partially written request holds the endpoint until its I/O deadline.
                pipe = None
                with anyio.fail_after(2):
                    while pipe is None:
                        try:
                            pipe = win32file.CreateFile(PIPE_ROOT + endpoint, GENERIC_READ | GENERIC_WRITE,
                                                        0, None, OPEN_EXISTING, 0, None)
                        except OSError:
                            await anyio.sleep(0.01)
                try:
                    win32file.WriteFile(pipe, struct.pack("<I", 64) + b"KJ")
                    started = time.perf_counter()
                    independent_result = await ready("render", independent)
                    assert time.perf_counter() - started > 1
                    assert independent_result["state"] == "completed"
                    assert int(independent_result["runMicros"]) < 1_000_000
                finally:
                    pipe.Close()
                await job("render", "release", independent)

            pending = await submit(latest, sample_rate_hz=192000, operations=long_ops,
                                   tick_range={"start": 0, "end": 192000})
            cancel_at = time.perf_counter()
            cancelled = await job("render", "cancel", pending)
            cancel_ms = (time.perf_counter() - cancel_at) * 1000
            assert cancelled["state"] == "cancelled", cancelled
            assert (await job("render", "result", pending))["state"] == "cancelled"
            await job("render", "release", pending)
            await call(unrelated, "render_audio", session=session, base=latest)
            if mcp:
                await other_stack.aclose()
            else:
                await call(unrelated, "disconnect")
            await desktop_step("disconnected")
            await desktop_step("revoke")
            await job("render", "result", long_id, error="revoked")
            session = await pair(operator, "reconnect", SCOPES)
            await job("render", "result", long_id, error="missing")
            replace_base = (await status())["revision"]
            replacing = await submit(replace_base, sample_rate_hz=192000, operations=long_ops,
                                     tick_range={"start": 0, "end": 192000})
            await desktop_step("replace")
            await job("render", "result", replacing, error="session")
            session = await pair(operator, "expiring", SCOPES)
            expired = await submit((await status())["revision"])
            await desktop_step("expire")
            await job("render", "result", expired, error="expired")
            session = await pair(operator, "closing", SCOPES)
            await submit((await status())["revision"], sample_rate_hz=192000, operations=long_ops,
                         tick_range={"start": 0, "end": 192000})
            await desktop_step("done")
            assert await anyio.to_thread.run_sync(app.wait, 5) == 0
            results = {"baseline": baseline, "first": first, "refined": refined, "committed": measured,
                       "restored": restored_stats, "backgroundRender": background, "backgroundAnalysis": background_stats,
                       "before": playback_before, "after": playback_after, "cancelled": cancelled,
                       "submitRoundTripMs": submit_ms, "cancelRoundTripMs": cancel_ms,
                       "peakWorkingSetBeforeBytes": process_before,
                       "peakWorkingSetAfterBytes": process_during}
    (directory / "measurements.json").write_text(json.dumps(results, indent=2) + "\n", encoding="utf-8")
    print((directory / "desktop-live.txt").read_text(encoding="utf-8-sig"))
    print(f"PASS: {'MCP stdio' if mcp else 'direct Windows IPC'} render and analysis verification in {directory}")


async def run(args):
    args.reports.mkdir(parents=True, exist_ok=True)
    await run_path(args, mcp=False)
    await run_path(args, mcp=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--desktop", type=lambda p: Path(p).resolve(), required=True)
    parser.add_argument("--headless", type=lambda p: Path(p).resolve(), required=True)
    parser.add_argument("--reports", type=lambda p: Path(p).resolve(), required=True)
    asyncio.run(run(parser.parse_args()))
