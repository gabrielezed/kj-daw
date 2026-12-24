# ADR-005 Scripting and MCP

**Status.** Replaced for scripting by [ADR-081](0081-lua-script-process.md). [ADR-045](0045-native-mcp-worker.md) records the implemented MCP worker decision.

**Context and constraints.** A musician can work with an authorized external agent. Scripts may be untrusted, may run for arbitrary time and must leave the project recoverable.

**Alternatives and decision proposed.** Prototype an isolated Lua worker with typed API bindings and a local MCP adapter based on an official SDK. Compare Python and TypeScript SDK packaging, and Lua vs isolated JS/Python for runtime embeddedness and control. Keep the C++ operation schema authoritative and SDK ownership at the edge.

**Consequences, risks and verification.** A process boundary adds IPC and packaging work while allowing resource caps, revocation and worker recovery. Hooks alone do not provide isolation. Validate with no-network/no-filesystem fixtures, bounded cancellation, failure atomicity and real-client discovery. Reconsider the selected runtime if realistic musical scripts and binding generation need unsupported features.
