"""Exercise measured musical refinement through real Windows IPC and MCP stdio."""

import argparse
import asyncio
import json
import math
import subprocess
import tempfile
import time
from contextlib import AsyncExitStack
from pathlib import Path

import anyio
from mcp.client import Client
from win32api import OpenProcess
from win32con import PROCESS_QUERY_INFORMATION, PROCESS_VM_READ
from win32process import GetProcessMemoryInfo

from conformance import parameters
from live_workflow import desktop, invoke, marker, op, step
from ipc_faults import Faults, partial_frame

SCOPES = ["project.read", "project.write", "transport.read", "transport.control", "device.read",
          "audio.render", "audio.analyze"]


def peak_working_set(pid):
    process = OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, False, pid)
    try:
        return GetProcessMemoryInfo(process)["PeakWorkingSetSize"]
    finally:
        process.Close()


async def run_path(args):
    directory = Path(tempfile.mkdtemp(prefix="mcp-", dir=args.reports))
    results = {}
    with desktop(args.desktop, directory, "--verify-render-analysis") as (app, endpoint):
        async with AsyncExitStack() as stack:
            await marker(directory, "ready", app)
            clients = [await stack.enter_async_context(Client(parameters(), mode="legacy", read_timeout_seconds=6))
                       for _ in range(3)]
            other_stack = await stack.enter_async_context(AsyncExitStack())
            clients.append(await other_stack.enter_async_context(
                Client(parameters(), mode="legacy", read_timeout_seconds=6)))
            call = invoke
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
            faults = Faults(app.pid, session, "project.read,audio.render,audio.analyze")
            await desktop_step("faults")
            base = (await call(operator, "session_status"))["revision"]
            fields = f"revision {base} 48000 full"
            faults.send(2, "render.submit", fields, error="unauthorized", anonymous=True)
            faults.send(3, "render.submit", f"revision {base} 7999 full", error="invalid")
            # Discard the first receipt and recover it with the identical request.
            faults.send(4, "render.submit", fields)
            identifier = faults.send(4, "render.submit", fields)["jobId"]
            assert [j["jobId"] for j in faults.send(5, "render.list")["jobs"]] == [identifier]
            faults.send(4, "render.submit", f"revision {base} 8000 full", error="duplicate_request")
            with anyio.fail_after(10):
                while faults.send(6, "render.status", identifier)["state"] in ("queued", "running"):
                    await anyio.sleep(0.01)
            assert faults.send(7, "render.describe", identifier)["state"] == "completed"
            faults.send(8, "analysis.submit", f"{identifier} 257 full", error="limit")
            faults.send(9, "render.release", identifier)
            faults.send(10, "session.disconnect")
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
            await submit(base, tick_range={"start": 0, "end": 100_000}, error="invalid")  # Past the project, within 120 s.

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
            # SCRIPT-001: a script previews the same edit, and its run is what the render hears.
            scripted = await call(operator, "run_script", session=session, base=base, args=selected[0]["fields"],
                                  source="kj.midi.edit_note(kj.args)")
            assert scripted["state"] == "finished", scripted
            run_render = await call(operator, "render_audio", session=session, base=base, run_id=scripted["runId"], **inputs)
            heard_run = (await ready("render", run_render["jobId"]))["render"]["source"]
            assert heard_run["baseRevision"] == base and heard_run["kind"] == "transaction-candidate", heard_run
            measured_run = await analyze(run_render["jobId"], waveform_bins=16)
            assert measured_run["measurements"] == refined["measurements"]
            assert measured_run["waveform"] == refined["waveform"]
            await job("analysis", "release", measured_run["jobId"])
            held.remove(("analysis", measured_run["jobId"]))
            await job("render", "release", run_render["jobId"])
            await call(operator, "run_script", session=session, run_id=scripted["runId"], action="release")
            await call(operator, "render_audio", session=session, base=base, run_id=scripted["runId"], error="missing")
            # SCRIPT-001 S6: a script hears its own change, with the numbers of the audio tools. A grant without audio cannot.
            listening = "kj.midi.edit_note(kj.args)\nreturn kj.analyze{ analyzers = { 'loudness' } }"
            own = await call(operator, "run_script", session=session, base=base, args=selected[0]["fields"], source=listening)
            assert own["state"] == "finished" and own["renders"] == 1 and own["result"]["frames"] > 0, own
            assert own["result"]["analyzers"][0]["id"] == "loudness", own
            await call(operator, "run_script", session=session, run_id=own["runId"], action="release")
            # ANALYSIS-001: listening analyzers per bar, and the candidate measured against the baseline.
            heard = await analyze(baseline_id, analyzers=["loudness", "bands"], bars=True)
            assert heard["listening"]["analyzers"][0] == {"id": "loudness", "version": 1}
            assert heard["listening"]["segments"] and heard["listening"]["segments"][0]["bar"] >= 1
            assert heard["measurements"] == reference
            compared = await analyze(baseline_id, analyzers=["loudness"], compare_render_id=candidate_id)
            assert compared["compareRenderId"] == candidate_id
            assert compared["comparison"]["delta"]["whole"]["loudness.samplePeakDbfs"] < 0
            # #79: attack positions as frames and ticks, only when asked for.
            assert "events" not in heard["listening"]
            attacks = await analyze(baseline_id, analyzers=["onsets"], events=True)
            onsets = attacks["listening"]["events"]["onsets"]
            assert onsets["total"] >= 1 and not onsets["truncated"] and len(onsets["items"]) == onsets["total"]
            assert set(onsets["items"][0]) == {"frame", "tick"}
            split = await analyze(baseline_id, analyzers=["loudness", "bands"], stems=[int(tracks[0]["id"])])
            assert split["stems"]["stems"][0]["track"] == int(tracks[0]["id"])
            assert "contributionDb" in split["stems"]["stems"][0] and split["stems"]["pairs"] == []
            await call(operator, "analyze_audio", session=session, render_id=baseline_id, analyzers=["loudness"],
                       stems=[999999], error="missing")
            await call(operator, "analyze_audio", session=session, render_id=baseline_id, analyzers=["stereo"],
                       error="invalid")
            await call(operator, "analyze_audio", session=session, render_id=baseline_id, analyzers=["unknown"],
                       error="invalid")
            # #79: every track by section in one job, without a render first.
            receipt = await call(operator, "analyze_tracks", session=session, base=base, bars_per_section=1)
            held.append(("analysis", receipt["jobId"]))
            measured = await ready("analysis", receipt["jobId"])
            assert measured["state"] == "completed", measured
            table = measured["table"]
            names = [column["name"] for column in table["columns"]]
            assert names[:3] == ["peak", "level", "contribution"] and "loudness.integratedLufs" in names, names
            assert table["rows"][0]["kind"] == "mix"
            assert tracks[0]["id"] in [row.get("id") for row in table["rows"]]
            assert all(len(row["sections"]) == len(table["sections"]) >= 1 for row in table["rows"])
            # #243: the mix alone, of the project and of a candidate that nobody committed.
            loudness = {}
            for name, operations in (("project", None), ("candidate", [op("tracks.set-gain", track=tracks[0]["id"], gain=-6000)])):
                more = {"operations": operations} if operations else {}
                receipt = await call(operator, "analyze_tracks", session=session, base=base, mix_only=True, **more)
                held.append(("analysis", receipt["jobId"]))
                alone = await ready("analysis", receipt["jobId"])
                assert alone["state"] == "completed" and [row["kind"] for row in alone["table"]["rows"]] == ["mix"], alone
                column = [entry["name"] for entry in alone["table"]["columns"]].index("loudness.samplePeakDbfs")
                loudness[name] = alone["table"]["rows"][0]["whole"][column]
                await job("analysis", "release", receipt["jobId"])
                held.remove(("analysis", receipt["jobId"]))
            assert loudness["candidate"] is None or loudness["candidate"] < loudness["project"] - 1, loudness
            await call(operator, "analyze_tracks", session=session, base=base, tracks=[999999], error="missing")
            await call(operator, "analyze_tracks", session=session, base=str(int(base) - 1), error="conflict")
            await call(rendering, "analyze_tracks", session=session, base=base, error="permission")
            for checked in (heard, compared, attacks, split, measured):
                await job("analysis", "release", checked["jobId"])
                held.remove(("analysis", checked["jobId"]))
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
            independent = await submit(latest, sample_rate_hz=8000, operations=long_ops,
                                       tick_range={"start": 0, "end": 192000})
            # A partially written request holds the endpoint until its I/O deadline.
            with partial_frame(app.pid):
                started = time.perf_counter()
                independent_result = await ready("render", independent)
                assert time.perf_counter() - started > 1
                assert independent_result["state"] == "completed"
                assert int(independent_result["runMicros"]) < 1_000_000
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
            await other_stack.aclose()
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
    print(f"PASS: MCP stdio render and analysis verification in {directory}")


async def run(args):
    args.reports.mkdir(parents=True, exist_ok=True)
    await run_path(args)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--desktop", type=lambda p: Path(p).resolve(), required=True)
    parser.add_argument("--headless", type=lambda p: Path(p).resolve(), required=True)
    parser.add_argument("--reports", type=lambda p: Path(p).resolve(), required=True)
    asyncio.run(run(parser.parse_args()))
