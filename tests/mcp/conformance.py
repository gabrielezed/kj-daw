"""MCP negotiation against a separately spawned kj-mcp worker (KJ_MCP_SERVER)."""

import asyncio
import os
import subprocess
from pathlib import Path

from mcp.client import Client
from mcp.client.stdio import StdioServerParameters

BOOTSTRAP = {"kj_list_sessions", "kj_connect", "kj_session_status", "kj_disconnect", "kj_resolve_write"}
BOUND = {"kj_discover_operations", "kj_history", "kj_query", "kj_preview_transaction",
         "kj_commit_transaction", "kj_project_plan", "kj_project_apply", "kj_run_script", "kj_undo", "kj_redo", "kj_assets_import", "kj_assets_import_files",
         "kj_project_save", "kj_project_save_as", "kj_export_wav", "kj_export_tracks", "kj_export_versions", "kj_files_status", "kj_files_cancel",
         "kj_presets_save", "kj_presets_rename", "kj_presets_remove", "kj_presets_export", "kj_presets_import",
         "kj_library_list", "kj_library_rescan", "kj_library_set_tag", "kj_library_analyze", "kj_library_add_asset",
         "kj_runtime_discover", "kj_transport_status",
         "kj_transport_latency", "kj_device_status", "kj_midi_inputs", "kj_midi_outputs", "kj_transport_control", "kj_audio_discover",
         "kj_render_audio", "kj_analyze_audio", "kj_analyze_tracks", "kj_analyze_asset", "kj_analyze_fit", "kj_analyze_fit_candidates",
         "kj_analyze_phase", "kj_phase_latest", "kj_render_to_audio", "kj_audio_job"}


async def check_authorized(client):
    status = await client.call_tool("kj_session_status", {"refresh": True})
    assert status.structured_content["state"] == "authorized"
    names = {tool.name for tool in (await client.list_tools()).tools}
    assert names == BOOTSTRAP | BOUND, names


def parameters():
    server = os.environ.get("KJ_MCP_SERVER")
    if not server:
        raise RuntimeError("Set KJ_MCP_SERVER to the built kj-mcp executable.")
    return StdioServerParameters(command=str(Path(server).resolve(strict=True)), args=[])


async def check():
    for mode in ("legacy", "2026-07-28"):
        async with Client(parameters(), mode=mode) as client:
            listing = await client.list_tools()
            assert client.protocol_version.startswith("202")
            # A client that never lists again must still find every tool (ADR-071).
            assert {tool.name for tool in listing.tools} == BOOTSTRAP | BOUND
            early = await client.call_tool("kj_undo", {"session": "0" * 64, "base": "0"})
            assert early.is_error and early.structured_content["error"]["code"] == "session"
            assert "kj_connect" in early.structured_content["error"]["message"]
            assert (await client.call_tool("kj_session_status")).structured_content == {"state": "disconnected"}
            invalid = await client.call_tool("kj_connect", {"endpoint": "remote", "ticket": "sensitive-marker"})
            assert invalid.is_error and invalid.structured_content["error"]["code"] == "arguments"
            assert "sensitive-marker" not in invalid.model_dump_json()
            print(f"PASS: independent SDK client, {mode}, MCP {client.protocol_version}, discovery and structured validation")

    params = parameters()
    raw = subprocess.run(
        [params.command, *params.args], cwd=params.cwd, input=b"x" * (512 * 1024 + 1) + b"\n",
        capture_output=True, timeout=10,
    )
    assert not raw.stdout
    assert raw.returncode == 1 and raw.stderr.strip() == b"KJ MCP stdio session ended with an error"
    print("PASS: oversized MCP transport frame closed without echo or protocol contamination")


if __name__ == "__main__":
    asyncio.run(check())
