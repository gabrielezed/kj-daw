"""MCP negotiation against a separately spawned adapter process."""

import asyncio
import os
import subprocess
import sys
from pathlib import Path

from mcp.client import Client
from mcp.client.stdio import StdioServerParameters

SERVICE = Path(__file__).resolve().parents[1]
SERVER = os.environ.get("KJ_MCP_SERVER")
BOOTSTRAP = {"kj_list_sessions", "kj_connect", "kj_session_status", "kj_disconnect", "kj_resolve_write"}
BOUND = {"kj_discover_operations", "kj_history", "kj_query", "kj_preview_transaction",
         "kj_commit_transaction", "kj_undo", "kj_redo", "kj_runtime_discover", "kj_transport_status",
         "kj_transport_latency", "kj_device_status", "kj_transport_control", "kj_audio_discover",
         "kj_render_audio", "kj_analyze_audio", "kj_audio_job"}


async def check_authorized(client):
    if SERVER:
        status = await client.call_tool("kj_session_status", {"refresh": True})
        assert status.structured_content["state"] == "authorized"
    names = {tool.name for tool in (await client.list_tools()).tools}
    assert names == BOOTSTRAP | BOUND, names


def parameters():
    if SERVER:
        return StdioServerParameters(command=str(Path(SERVER).resolve(strict=True)), args=[])
    return StdioServerParameters(command=sys.executable, args=["-m", "kj_mcp"], cwd=SERVICE)


async def check():
    for mode in ("legacy", "2026-07-28"):
        async with Client(parameters(), mode=mode) as client:
            listing = await client.list_tools()
            assert client.protocol_version.startswith("202")
            assert {tool.name for tool in listing.tools} == (BOOTSTRAP if SERVER else BOOTSTRAP | BOUND)
            assert (await client.call_tool("kj_session_status")).structured_content == {"state": "disconnected"}
            invalid = await client.call_tool("kj_connect", {"endpoint": "remote", "ticket": "sensitive-marker"})
            assert invalid.is_error and invalid.structured_content["error"]["code"] == "arguments"
            assert "sensitive-marker" not in invalid.model_dump_json()
            print(f"PASS: independent SDK client, {mode}, MCP {client.protocol_version}, discovery and structured validation")

    params = parameters()
    raw = subprocess.run(
        [params.command, *params.args], cwd=params.cwd, input=b"x" * (128 * 1024 + 1) + b"\n",
        capture_output=True, timeout=10,
    )
    assert not raw.stdout
    if SERVER:
        assert raw.returncode == 1 and raw.stderr.strip() == b"KJ MCP stdio session ended with an error"
    else:
        assert raw.returncode == 0 and raw.stderr.strip() == b"KJ MCP: inbound frame limit exceeded."
    print("PASS: oversized MCP transport frame closed without echo or protocol contamination")


if __name__ == "__main__":
    asyncio.run(check())
