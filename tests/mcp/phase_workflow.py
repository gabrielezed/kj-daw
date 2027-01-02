"""MIX-013: phase job through the real desktop live protocol and MCP stdio, compared with the API result."""
import asyncio
import json
import os
import subprocess
import tempfile
import time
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
                                   scopes=["project.read", "project.write", "audio.analyze"])
            session = pairing["session"]
            with anyio.fail_after(10):
                while (await invoke(client, "session_status"))["state"] != "authorized":
                    await anyio.sleep(0.02)
            status = await invoke(client, "session_status")
            base = status["revision"]
            submitted = await invoke(client, "analyze_phase", session=session, base=base, tracks=[2, 3], reference="2",
                                     tick_range={"start": 0, "end": 7680}, curves=["2:3"])
            job_id = submitted["jobId"]
            with anyio.fail_after(30):
                while True:
                    state = await invoke(client, "audio_job", session=session, kind="analysis", action="status", job_id=job_id)
                    if state["state"] not in ("queued", "running"):
                        break
                    await anyio.sleep(0.02)
            assert state["state"] == "completed", state
            assert state["progressPermille"] == 1000, state
            result = await invoke(client, "audio_job", session=session, kind="analysis", action="result", job_id=job_id)
            expected = json.loads((directory / "expected.json").read_text(encoding="utf-8"))
            assert result["phase"] == expected, (result["phase"]["pairs"][0], expected["pairs"][0])
            latest = await invoke(client, "phase_latest", session=session)
            assert latest["phase"] == expected and latest["startedBy"] == "KJ MCP adapter" and latest["agent"] is True, latest
            # Cancel a larger job; the shared latest result stays the first one.
            submitted = await invoke(client, "analyze_phase", session=session, base=base, tracks=[2, 3, 4, 5, 6, 7],
                                     reference="2", tick_range={"start": 0, "end": 7680})
            second = submitted["jobId"]
            await invoke(client, "audio_job", session=session, kind="analysis", action="cancel", job_id=second)
            with anyio.fail_after(10):
                while True:
                    state = await invoke(client, "audio_job", session=session, kind="analysis", action="status", job_id=second)
                    if state["state"] not in ("queued", "running"):
                        break
                    await anyio.sleep(0.02)
            assert state["state"] == "cancelled", state
            latest = await invoke(client, "phase_latest", session=session)
            assert latest["phase"] == expected, "Cancel replaced the shared latest result"
            # The project did not change.
            assert (await invoke(client, "session_status"))["revision"] == base
            print("PASS: live and MCP phase job match the API, latest is shared, cancel keeps project and latest")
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
    directory = Path(tempfile.mkdtemp(prefix="phase-mcp-", dir=args.reports))
    asyncio.run(run(Path(args.desktop).resolve(), Path(args.worker).resolve(), directory))


if __name__ == "__main__":
    main()
