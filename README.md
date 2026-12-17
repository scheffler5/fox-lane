# foxlane

**A lightweight browser runtime for AI agents.** One anti-detect Firefox, many isolated identities, driven by a
C++ daemon that speaks MCP and returns text sized for a model instead of raw HTML.

foxlane runs [Camoufox/Camoucat](https://github.com/daijro/camoufox) on Linux. It is a prototype: it works, it has
been measured, and it has rough edges listed below.

## Why

A fingerprint-resistant browser started once per task costs about a gigabyte, plus a Node.js driver. foxlane
shares one browser between identities (each in its own context, as a tab of one window), talks to it directly over
its pipe protocol, and releases rendering memory from idle pages.

## Results

Memory with live pages: PSS of the whole process tree including drivers, in MB, median of 3 runs (`bench/memory.py`, same machine, same pages):

| Configuration | Wikipedia, 1 page | BBC, 1 page | Wikipedia, 8 pages | BBC, 8 pages |
|---|---|---|---|---|
| Upstream default, one browser per page | 1195 | 1180 | 7731 (966/page) | 7560 (945/page) |
| Upstream default, one browser, one context per page | 1218 | 1198 | 2243 (280/page) | 2370 (296/page) |
| **foxlane** (shared browser, tabs, idle trim) | 547 | 546 | 1256 (157/page) | 1352 (169/page) |

Against one browser per page the saving is large; against an upstream browser that already shares contexts it is smaller.
The comparison mixes the rebuild, preferences, tracking protection in place of the bundled blocker, and the
architecture: it is not attributable to any one of them.

Page load, one page per browser, 200 loads (sum over 8 pages; full table in [docs/BENCHMARKS.md](docs/BENCHMARKS.md)):

| | Stock Firefox | Upstream Camoucat | Rebuilt (LTO+PGO) + prefs |
|---|---|---|---|
| Memory, PSS (MB) | 5405 | 4575 | 3869 |
| CPU (s) | 85.3 | 43.3 | 37.0 |

**What it does not do:** it does not make agents cheaper in tokens. In agent runs with and without it, the agent
usually spent more tokens with this tool than with a built-in fetch tool, and on static public pages the built-in
tools were cheaper and faster. Use it when a page needs JavaScript, interaction, a session, many identities, or
refuses plain HTTP clients.

## Tested machine and operating system

Everything here was built, run and measured on **one laptop-class machine**:

| | |
|---|---|
| CPU | AMD Ryzen 7 8845HS (16 threads) |
| Memory | 32 GB host, 16 GB given to Linux |
| GPU | NVIDIA RTX 4070 Laptop, 8 GB (only for speech-to-text in `web_media`; the browser does not need it) |
| Host | Windows 11 Home |
| Linux | **Ubuntu 26.04.1 LTS on WSL2**, kernel 6.18 |
| Display | Xvfb |
| Daemon toolchain | g++ 15.2, CMake 4.2.3, Python 3.14 |
| Browser toolchain | clang 22.1.8 (from `mach bootstrap`), Rust 1.95 |

**Which system to use:** Ubuntu 26.04 on x86_64 is the only one tested. Native Linux should work and avoids the
WSLg problem noted below, but it has not been tried, nor have older Ubuntu releases or other distributions.
macOS and native Windows are not supported.

**Rebuilding the browser** (Firefox 159.0 beta.35) on this machine:

| Build | Wall time | Used for |
|---|---|---|
| Without LTO/PGO | 51 min | the daemon and the memory table above (plus the Juggler patches) |
| Thin LTO with a PGO profile | 33 min | the page-load table |

The times are one build each, under different cache conditions, so they do not compare the two configurations.

## Tools (MCP)

| Tool | What it does |
|---|---|
| `web_read` | Read one or several pages: relevant blocks, Markdown, pruned DOM or raw HTML; `find` returns matching passages |
| `web_page` | More of a page already read: sections, screenshot, network responses, scraper hints |
| `web_act` | Click, type, select, scroll, navigate in a session; returns what changed |
| `web_collect` | One record per item of a listing page |
| `web_media` | Video and audio to timestamped text (optional; needs a CUDA GPU when there are no captions) |

## Install

Linux x86_64 (also WSL2). You need:

- CMake 3.20+, a C++20 compiler, `nlohmann-json` 3.11+ and Xvfb
  (`sudo apt install cmake g++ nlohmann-json3-dev xvfb`)
- Python 3.10+ with the Camoucat package and browser, from the [upstream project](https://github.com/daijro/camoufox)

```sh
git clone <this repository> foxlane && cd foxlane
cmake -S daemon -B daemon/build -DCMAKE_BUILD_TYPE=Release
cmake --build daemon/build -j

# identities: one launch file and N per-context fingerprints
xvfb-run -a python3 daemon/tools/gen_context_ids.py ids 8 /path/to/camoucat-bin
```

Tabs in one window and idle memory release need the Juggler patches in [patches/](patches/) applied to the browser.
No browser build is published yet (see [docs/DISTRIBUTION.md](docs/DISTRIBUTION.md)); without the patches use
`--shared` in place of `--tabs`, or neither for one browser per worker.

## Use it from an agent

The daemon speaks MCP over stdio. Example client configuration:

```json
{
  "mcpServers": {
    "foxlane": {
      "command": "/path/to/foxlane/daemon/build/foxlane",
      "args": ["--mcp", "--exe", "/path/to/camoucat-bin",
               "--opts", "/path/to/ids/base.json", "--ctx-identities", "/path/to/ids/ctx",
               "--tabs", "--lanes", "4", "--trim-idle", "6"]
    }
  }
}
```

On WSL2, unset `WAYLAND_DISPLAY` (the browser can hang at startup under WSLg).

## Known limits

- Shadow DOM and iframes are invisible to the reader.
- stdio only: no HTTP transport, no authentication.
- No reproducible browser build script, packaged release or CI yet.
- The test scripts in `daemon/tools/` expect a build directory (`FOXLANE_WORK`).
- Measurements come from one machine, and most agent comparisons are single runs.

## Documentation

| Document | Contents |
|---|---|
| [Architecture](docs/ARCHITECTURE.md) | Components, concurrency, agent-facing output, security model |
| [Benchmarks](docs/BENCHMARKS.md) | Method, results, limits, and what was tried and removed |
| [Engineering journal](docs/JOURNAL.md) | Decisions, dead ends and bugs, in order |
| [Distribution](docs/DISTRIBUTION.md) | Licenses and how browser builds would be released |
| [Roadmap](docs/ROADMAP.md) | What is next |
| [Security](SECURITY.md) | How to run it safely |

## Responsible use

For reading and automating sites you are allowed to access. Respect terms of service, robots policies and rate
limits, and do not collect personal data without a lawful basis. It does not use third-party CAPTCHA solvers.

## How this was built

Built by the author working with Claude Code as an AI pair programmer. Decisions, measurements and mistakes are
recorded in the [journal](docs/JOURNAL.md).

## Credits and license

The browser is Camoufox/Camoucat by daijro and contributors, on top of Mozilla Firefox. foxlane's daemon, tools and
documentation are licensed under [Apache-2.0](LICENSE). The files in `patches/` modify MPL-2.0 sources and remain
under [MPL-2.0](patches/LICENSE.md). This project is not affiliated with Mozilla or the Camoufox project.
