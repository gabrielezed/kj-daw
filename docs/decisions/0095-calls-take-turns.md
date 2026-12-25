# ADR-095 Calls to the MCP worker take turns

Status: implemented for [#188](https://github.com/gabrielezed/kj-daw/issues/188). Replaces the rule of [ADR-045](0045-native-mcp-worker.md) that an overlapping call is refused with `busy`.

**Context.** Agents send independent reads together to save time. The worker refused every call that arrived while another ran, so agents retried them one by one. The connection to the desktop carries one request at a time, and each call must see the outcome of the one before it, such as a write that became uncertain.

**Decision.**

- One call runs and up to 32 wait, in the order in which they reach the queue. The desktop still receives one request at a time.
- A call waits at most 30 seconds. It then gets `busy`, as does a call that finds the queue full. Nothing was sent, and the error says why and when to try again.
- A cancelled call leaves the queue without reaching KJ.
- `kj_disconnect` goes before the calls that wait and always has room. It also ends the wait of the running call when that call only asks KJ again and again: a confirmation is withdrawn, and a script goes on in KJ. A request already sent keeps its answer.
- A write that follows an uncertain write is refused as before, because it runs after the outcome is known. Two commits on one base give one success and one `conflict`.

**Alternatives.** Parallel requests would need several pipe instances and an order for writes in the desktop. An unlimited queue hides an agent that repeats itself.
