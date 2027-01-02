"""#349: analysis of a named section reads the render description safely and measures the section frame range."""
import asyncio
import os
import subprocess
import tempfile
from contextlib import AsyncExitStack
from pathlib import Path

import anyio
from mcp.client import Client

from conformance import parameters


async def invoke(client, name, *, error=None, **args):
    reply = await client.call_tool("kj_" + name, args)
    body = reply.structured_content
    if error:
        assert reply.is_error and body["error"]["code"] == error, (name, body)
    else:
        assert not reply.is_error and isinstance(body, dict), (name, body)
    return body


async def wait_job(client, session, kind, job_id):
    with anyio.fail_after(30):
        while True:
            state = await invoke(client, "audio_job", session=session, kind=kind, action="status", job_id=job_id)
            if state["state"] not in ("queued", "running"):
                assert state["state"] == "completed", state
                return state
            await anyio.sleep(0.02)


async def run(desktop, worker, directory):
    env = dict(os.environ, KJ_MCP_SERVER=str(worker), KJ_PRESETS=str(directory / "presets"),
               KJ_SAMPLES=str(directory / "samples"), KJ_LIBRARY=str(directory / "library"))
    app = subprocess.Popen([str(desktop), "--verify-phase-live", str(directory)], cwd=str(directory),
                           env=env, startupinfo=subprocess.STARTUPINFO(
                               dwFlags=subprocess.STARTF_USESHOWWINDOW, wShowWindow=0))
    try:
        with anyio.fail_after(30):
            while not (directory / "ready").is_file():
                assert app.poll() is None, "desktop exited"
                await anyio.sleep(0.02)
        endpoint = f"kj-live-v1-{app.pid}"
        async with AsyncExitStack() as stack:
            os.environ["KJ_MCP_SERVER"] = str(worker)
            client = await stack.enter_async_context(Client(parameters(), mode="legacy", read_timeout_seconds=10))
            pairing = await invoke(client, "connect", endpoint=endpoint,
                                   scopes=["project.read", "audio.analyze", "audio.render"])
            session = pairing["session"]
            with anyio.fail_after(10):
                while (await invoke(client, "session_status"))["state"] != "authorized":
                    await anyio.sleep(0.02)
            base = (await invoke(client, "session_status"))["revision"]
            markers_reply = await invoke(client, "query", session=session, kind="markers", base=base)
            markers = markers_reply["items"]
            verse = next(marker for marker in markers if marker["name"] == "Verse")
            assert int(verse["start"]) == 960 and int(verse["length"]) == 1920, verse

            # Phase analysis by section uses the marker range.
            submitted = await invoke(client, "analyze_phase", session=session, base=base, tracks=[2, 3],
                                     reference="2", section="Verse")
            await wait_job(client, session, "analysis", submitted["jobId"])
            result = await invoke(client, "audio_job", session=session, kind="analysis", action="result",
                                  job_id=submitted["jobId"])
            phase = result["phase"]
            assert phase["range"]["startTick"] == 960 and phase["range"]["endTick"] == 2880, phase["range"]
            measurement = phase["pairs"][0]["measurements"][0]
            assert measurement["clear"] and abs(measurement["recordedDelayFrames"] - 48.0) <= 1.0, measurement

            # Render the project, then analyze the named section of the render (#349). The measured range must be
            # the section frames of that render, not a value read through a destroyed description.
            render = await invoke(client, "render_audio", session=session, base=base, sample_rate_hz=48000)
            await wait_job(client, session, "render", render["jobId"])
            analysis = await invoke(client, "analyze_audio", session=session, render_id=render["jobId"],
                                    section="Verse", waveform_bins=0)
            await wait_job(client, session, "analysis", analysis["jobId"])
            measured = await invoke(client, "audio_job", session=session, kind="analysis", action="result",
                                    job_id=analysis["jobId"])
            measured_range = measured["range"]
            start = int(measured_range["startFrame"])
            end = int(measured_range["endFrame"])
            absolute_start = int(measured_range["absoluteStartFrame"])
            absolute_end = int(measured_range["absoluteEndFrame"])
            assert start == 24000 and end == 72000, measured_range
            assert absolute_start == 24000 and absolute_end == 72000, measured_range
            assert end - start == 48000, measured_range
            print("PASS: phase section range and render section analysis measured the expected frames")
    finally:
        (directory / "stop").write_text("stop", encoding="utf-8")
        try:
            app.wait(timeout=10)
        except subprocess.TimeoutExpired:
            app.terminate()


def main():
    import argparse
    parser = argparse.ArgumentParser()
    parser.add_argument("--desktop", required=True)
    parser.add_argument("--worker", required=True)
    parser.add_argument("--reports")
    args = parser.parse_args()
    if args.reports:
        Path(args.reports).mkdir(parents=True, exist_ok=True)
    directory = Path(tempfile.mkdtemp(prefix="phase-section-", dir=args.reports))
    asyncio.run(run(Path(args.desktop).resolve(), Path(args.worker).resolve(), directory))


if __name__ == "__main__":
    main()
