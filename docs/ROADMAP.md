# Roadmap

| Item | Status |
|---|---|
| Shared browser, tabs, per-context identity, idle trim | Done, prototype |
| Thin LTO + PGO build with Juggler patches compiled in | Built and measured (page load); not yet adopted by the daemon |
| Stock Firefox and upstream comparison under one method | Done (`bench/`) |
| Browser-free fast path for static pages (browser-like TLS) | Not started |
| Compile-time trimming (sync, extensions, UI) | Not started; small gain expected, unmeasured |
| Audio and video: captions, then local speech-to-text (`web_media`) | Done, prototype |
| Audio and video: key frames with a vision model | Not started |
| "Page is ready" detection and network responses as data | Not started |
| Better digests for lists and comment threads | Not started |
| Native semantic snapshot and stable element ids inside Gecko | Idea |

## Known gaps
- Shadow DOM and iframes are invisible to the reader.
- No HTTP transport or authentication; stdio only.
- No packaging or reproducible build script yet (see [Distribution](DISTRIBUTION.md)).
- The functional test (`daemon/tools/test_shared.py`) has hard-coded paths.
- No CI.
