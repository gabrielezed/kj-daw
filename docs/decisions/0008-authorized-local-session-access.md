# ADR-008 Authorized local session access

Status: implemented for the Windows desktop slice. See the [verification record](../verification/windows-live-session.md) for promotion gates.

The desktop message thread owns one `WorkspaceState` and its current `Session`. The workspace reconciles selection, history, dirty state, widgets and playback from every published snapshot. The gateway adapts this same host and introduces no alternate history. Opening or replacing a project increments its workspace generation. The gateway binds authority to an opaque ID for that generation and compares both before dispatch. Save and Save As preserve the generation and authority.

Use a Windows named pipe with overlapped operations, a protected process-user SID DACL, one instance and remote connections rejected. An independent I/O thread owns framing, parsing and response serialization. The UI timer consumes a single mailbox slot without holding its lock during execution. Cancellation removes work before dispatch. Once admitted, the normal atomic transaction runs to completion. The playback callback continues to consume prepared plans through ADR-007.

The musician enables the endpoint, reviews a client-supplied label and kernel-reported PID, and approves read-only or read-and-edit access. The Windows pipe account boundary and short-lived scoped bearer tickets address different risks. The same Windows account is not an isolation boundary against arbitrary software already running as that account. Client labels are user-facing hints. There is no filesystem, shell, device or network authority in a grant. Since [ADR-084](0084-scripts-in-the-open-project.md) a grant includes running scripts, which reach only this project.

Use framed UTF-8 records for requests to reuse the versioned registry and record grammar, and JSON for structured responses. Keep polling revision-aware and paginated. JSON-RPC, HTTP and event streams would add parsing, admission and lifecycle machinery without improving this first workflow. A file-based or GUI-input adapter would bypass live state or shared transaction semantics.

Move the transport-independent gateway contract into a shared adapter boundary when another OS, a scripting runtime or MCP needs to call it. MCP negotiates its own version and maps discovery, revision and errors through the existing contract. It owns neither a new Session nor the project file. Revisit parallel admission and streaming with measured workloads and isolated device tests.
