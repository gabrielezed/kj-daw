"""MCP negotiation against a separately spawned adapter process."""

import asyncio
import subprocess
import sys
from pathlib import Path

from mcp.client import Client
from mcp.client.stdio import StdioServerParameters

SERVICE = Path(__file__).resolve().parents[1]


def parameters():
    return StdioServerParameters(command=sys.executable, args=["-m", "kj_mcp"], cwd=SERVICE)


async def check():
    for mode in ("legacy", "2026-07-28"):
        async with Client(parameters(), mode=mode) as client:
            listing = await client.list_tools()
            assert client.protocol_version.startswith("202")
            assert len(listing.tools) == 21 and "kj_history" in {tool.name for tool in listing.tools}
            assert (await client.call_tool("kj_session_status")).structured_content == {"state": "disconnected"}
            invalid = await client.call_tool("kj_connect", {"endpoint": "remote", "ticket": "sensitive-marker"})
            assert invalid.is_error and invalid.structured_content["error"]["code"] == "arguments"
            assert "sensitive-marker" not in invalid.model_dump_json()
            print(f"PASS: independent SDK client, {mode}, MCP {client.protocol_version}, discovery and structured validation")

    raw = subprocess.run(
        [sys.executable, "-m", "kj_mcp"], cwd=SERVICE, input=b"x" * (128 * 1024 + 1) + b"\n",
        capture_output=True, timeout=10,
    )
    assert raw.returncode == 0 and not raw.stdout
    assert raw.stderr.strip() == b"KJ MCP: inbound frame limit exceeded."
    print("PASS: oversized MCP transport frame closed without echo or protocol contamination")


if __name__ == "__main__":
    asyncio.run(check())
