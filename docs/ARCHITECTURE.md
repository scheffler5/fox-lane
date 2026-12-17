# Architecture

```
agent ──MCP (JSON-RPC, stdio)──> foxlane ──Juggler over pipes──> Camoucat (Firefox)
                                    │                                  │
                                    └── egress proxy (network policy) <┘
```

## Goals and constraints

1. Cut memory and CPU per page without breaking what page scripts depend on (style, layout, animation
   frames, WebGL).
2. Return content an agent can afford to read.
3. Keep the browser's identity coherent: a saving that a site can observe is not a saving.
4. Treat every page as hostile input.

Constraint 3 rules out removing WebRTC, codecs or WebGL: their absence is observable.

## Components (`daemon/src`)

| File | Role |
|---|---|
| `proc.hpp`, `launch.hpp` | fork/exec with the protocol pipes, process group, parent-death signal, Xvfb |
| `juggler.hpp` | Protocol client with deadlines; `Hub` routes a shared browser's messages |
| `lane.hpp` | A worker's view of the browser: read, session, actions |
| `server.hpp` | Job queue, workers, session pinning, recycling, MCP |
| `blocks.hpp` | In-page extraction into Markdown blocks, links and controls; does not modify the page |
| `digest.hpp` | BM25-based selection under a token budget |
| `net.hpp`, `proxy.hpp` | URL policy and egress proxy |
| `watchdog.hpp` | Deadline and memory limits from `/proc` |

## Concurrency

Each worker ("lane") is one thread. In the default mode it owns a whole browser. In shared mode a single
thread forks the browser, reads its pipe and routes replies by message id and events by session and context
id into per-lane mailboxes; lane code is identical in both modes.

Consequences:

- A lane that times out discards its context, not the browser.
- A dead browser is replaced on the next job; sessions on it are reported as closed.
- Recycling retires a browser generation; lanes migrate when they are free.
- The fork happens on the reader thread because the parent-death signal is tied to the forking thread.

## Memory: where it went

With eight windows, 69% of the parent process's allocations were software-rendering buffers, one set per
window. Three measures followed:

1. **Smaller WebRender atlases** for the main window (`patches/lean-swgl-memory.patch`).
2. **Tabs instead of windows** (`patches/juggler-tabs-one-window.patch`). Each context keeps its own
   screen and viewport, and pages stay `visible` and animating.
3. **Idle trim** (`patches/juggler-trim-memory.patch`): when all lanes are quiet, send Gecko's own
   memory-pressure notification.

## Identities

The launch file fixes what is global to the browser. Each context then receives a user agent, viewport,
locale and an init script that calls the fork's per-context setters before page scripts run.

## Agent-facing output

- `web_read(url, view, query, keep_session)`: `digest` returns the blocks most relevant to `query`, a
  section map and a `page_id`.
- `web_page(page_id, section | query)`: more of a cached page, with no new request.
- `web_act(session_id, actions[])`: click, type, select, press, scroll, wait, goto, back; returns what
  changed. Input events are trusted.
- `web_read(urls=[...])` reads several pages in one call. `find="a|b"` returns only matching passages, links and
  attached documents; `follow=n` also searches up to two attached documents. PDFs are read through the built-in
  viewer.
- `web_collect(url=listing, open="terms", fields={name: "terms"})` returns one short record per matching link.
  Amendments are consulted first, then the attached document, then the page. A field answer is a passage,
  ranked by whether it carries a date; it is not verified and can be wrong.
- `web_page(part="network")` returns an outline of JSON responses, then the paths, fields and rows asked for.
- A block page is reported as `blocked` and the host is not requested again for 10 minutes; loads are limited to
  30 per minute per host. Nothing is done to get around a refusal.
- Elements are addressed by `ref` or by visible text. Refs are CSS paths held by the daemon; nothing is
  written into the page.

## When is a page finished?

A read proceeds on the `load` event, or 5 s after `DOMContentLoaded` if `load` does not arrive (marked
`ready=dom_only`), or with what is there shortly before the deadline (`ready=deadline`). It then waits
until the DOM has been quiet for `settle_ms` (default 500, bounded; `ready=unsettled` if it never is).
A page whose script never yields is detected with a trivial evaluation and reported as
`page_unresponsive`; the next read works and CPU returns to idle.

| Test page | Before | After |
|---|---|---|
| Normal | 0.3 s | 0.8 s |
| Content inserted 1.5 s after load, default | missed | still missed (0.8 s) |
| Same, `settle_ms=2000` | n/a | read (3.3 s) |
| An image that never arrives | failed at the 10 s timeout | read in 5.8 s |
| Infinite loop during parsing | generic timeout | `page_unresponsive` (9.0 s) |
| Infinite loop started after load | read succeeded before the loop began | `page_unresponsive` (5.8 s) |

The price is 0.5 s on every read. A timer that fires after the quiet window cannot be predicted.
`web_act` still uses its own, simpler wait.

## Security model

- Page content is wrapped in explicit untrusted markers, and forged end markers are rewritten.
- Hidden text is dropped.
- Requests to private networks are refused.
- Password typing and purchase or deletion clicks are refused unless enabled.

These reduce risk; they do not make prompt injection impossible.
