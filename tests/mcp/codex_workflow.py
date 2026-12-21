"""Opt-in real Codex playtest. Uses the caller's existing CLI authentication."""

import argparse
import json
import os
import subprocess
import asyncio
import tempfile
import time
from pathlib import Path

from mcp.client import Client

from conformance import parameters
from live_workflow import invoke


async def endpoints():
    async with Client(parameters(), mode="legacy") as client:
        return [item["endpoint"] for item in (await invoke(client, "list_sessions"))["endpoints"]]


def run(args):
    args.reports.mkdir(parents=True, exist_ok=True)
    evidence = Path(tempfile.mkdtemp(prefix="codex-", dir=args.reports))
    with tempfile.TemporaryDirectory(prefix="kj-agent-") as working:
        desktop = subprocess.Popen(
            [args.desktop, "--verify-mcp-agent", evidence], cwd=args.desktop.parent,
            startupinfo=subprocess.STARTUPINFO(dwFlags=subprocess.STARTF_USESHOWWINDOW, wShowWindow=0),
        )
        try:
            deadline = time.monotonic() + 10
            while not (evidence / "ready").exists():
                if desktop.poll() is not None or time.monotonic() >= deadline:
                    raise RuntimeError("The isolated desktop did not start.")
                time.sleep(0.03)
            endpoint = f"kj-live-v1-{desktop.pid}"
            if asyncio.run(endpoints()) != [endpoint]:
                raise RuntimeError("The Codex test needs the isolated fixture to be the only enabled KJ endpoint.")
            prompt = (
                f"Work only with the KJ MCP desktop endpoint {endpoint} in this disposable playtest. "
                "Poll kj_session_status until authorized and refresh the tool list. Inspect the selected MIDI clip and create a rhythmically varied arpeggio as a separate editable "
                "variation using the source pitches. Preserve the original material. I authorize the edit to this "
                "disposable variation. Preview each planned batch before committing. Use only KJ MCP tools, then "
                "report what changed and the resulting revision."
            )
            params = parameters()
            launch = [
                args.codex, "exec", "--ephemeral", "--ignore-user-config", "--ignore-rules",
                "--skip-git-repo-check", "--sandbox", "read-only", "--cd", working, "--json",
                "-c", f"mcp_servers.kj.command={json.dumps(params.command)}",
                "-c", f"mcp_servers.kj.args={json.dumps(params.args)}",
                *(["-c", f"mcp_servers.kj.cwd={json.dumps(str(params.cwd))}"] if params.cwd else []),
                "-c", "mcp_servers.kj.required=true", "-c", 'mcp_servers.kj.default_tools_approval_mode="auto"',
                prompt,
            ]
            with (evidence / "codex-events.jsonl").open("wb") as out, (evidence / "codex-stderr.txt").open("wb") as err:
                status = subprocess.run(launch, cwd=working, stdin=subprocess.DEVNULL,
                                        stdout=out, stderr=err, timeout=160, check=False)
            (evidence / "agent.done").touch()
            app_status = desktop.wait(timeout=10)
            report = (evidence / "desktop-live.txt").read_text(encoding="utf-8-sig")
            print(report)
            if status.returncode or app_status:
                raise RuntimeError(f"Codex exit {status.returncode}, desktop exit {app_status}. Evidence: {evidence}")
            print(f"PASS: independent Codex CLI created an editable variation. Evidence: {evidence}")
        finally:
            if desktop.poll() is None:
                desktop.terminate()
                desktop.wait(timeout=5)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--desktop", type=lambda p: Path(p).resolve(), required=True)
    parser.add_argument("--reports", type=lambda p: Path(p).resolve(), required=True)
    parser.add_argument("--codex", default="codex.exe")
    if os.name != "nt":
        parser.error("The Codex playtest needs Windows.")
    run(parser.parse_args())
