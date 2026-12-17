# Engineering journal

Goal at the start: take an anti-detect Firefox, make it much cheaper to run on Linux, and make it usable
by AI agents without giving up what made it useful.

## 1. Build and baseline
Built the browser from source without LTO/PGO to fit a 16 GB machine (51 minutes). The rebuilt binary
matched the official one functionally but was slightly heavier. Lesson: recompiling alone buys nothing;
gains must come from changes.

## 2. Preferences and the driver
The bundled ad blocker cost 390–570 MB per browser; native tracking protection blocked nearly the same
requests on the site checked. Heap and GC preferences and disabling Fission had no measurable effect.
Replacing the Node driver with a C++ client removed about 100 MB per worker.

## 3. Software rendering
`about:memory` showed `swgl` as half of the parent process. Shrinking WebRender's atlases took large
allocations from 90 to 19 MB. A tiny window also saved memory but made a challenge far slower, so it was
rejected.

## 4. Per-site "optimisation" that did not work
A tier that blocked resources and animations saved no measurable RAM on heavy news sites. It is kept only
as a CPU and noise reduction.

## 5. Reading layer
Raw DOM → pruned DOM → Markdown blocks → query-aware digest → diffs after actions. Then MCP tools and
sessions.

## 6. Testing with real agents
Scripted tests passed; agents found what they missed:

- A noise filter for Wikipedia citations (class `reference`) also erased **every internal link in Sphinx
  documentation**, leaving sentences that looked fine and were wrong.
- Only the first link to a URL was clickable, so a comments link could not be found by text.
- One slow page load destroyed the whole session.

## 7. One browser for many identities
The fork already isolates fingerprints per context. Sharing a browser helped less than predicted, because
each context opened a window with its own buffers. Tabs and idle trim fixed most of that. The expected
risk, background tabs reporting themselves hidden, did not occur.

A runtime that shares a browser exposed two older bugs: a dead browser killed the daemon (`SIGPIPE`), and a
broken session kept its worker busy until expiry.

## 8. LTO and PGO
Thin LTO and PGO build, with the Juggler patches compiled in.

## 9. Preparing to open the source
Code, messages and tool descriptions were translated to English. A comment-and-string stripping comparison
against the previous sources confirmed that only text changed (one local variable was renamed), and the
shared-mode functional test passed again after rebuilding. The daemon is Apache-2.0; the browser
patches stay MPL-2.0.

## 10. "Page finished"
A probe with deliberately broken pages showed three failures: late content silently missed, one hanging
image failing the whole read, and a busy loop reported as a generic timeout. The fixes and their cost are
in [Architecture](ARCHITECTURE.md). The thin LTO + PGO build also completed; its evaluation is in progress.

## 11. Audio and video
Captions first, audio-only download and local speech recognition otherwise. Numbers are in
[Benchmarks](BENCHMARKS.md). The first end-to-end tests only hit captioned videos, so they hid that speech
recognition was broken: faster-whisper's decoder is incompatible with the installed audio library. A forced
transcription test found it, and the worker now decodes audio itself. Streaming transcription was built,
measured and left off.

## 12. Real store pages
Two stores failed with "execution context was destroyed": their pages reload themselves after loading. The
daemon now finds the new context and retries; a local reload page covers it.

## Mistakes worth remembering
- Declaring a pipeline tested when only its shortest path had run.
- A test script reused a URL from another test and repeatedly loaded a real production page instead of the
  intended one. Test targets are now defined per test.
- Estimates given before measuring (memory per page with four pages) were too optimistic.
