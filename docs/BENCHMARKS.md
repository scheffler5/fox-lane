# Benchmarks

Machine: AMD Ryzen 7 8845HS (16 threads), 32 GB host with 16 GB for Linux, Ubuntu 26.04.1 LTS on WSL2
(Windows 11 Home), Xvfb. Memory is PSS summed over the browser process
tree. Most results are **single runs**: treat differences under about 15% as noise. Identities are random
and screen sizes differ between runs, which moves memory noticeably.

## Memory side by side (the headline figures)

Memory with live pages: PSS of the whole process tree including drivers, in MB, median of 3 runs (`bench/memory.py`, same machine, same pages):

| Configuration | Wikipedia, 1 page | BBC, 1 page | Wikipedia, 8 pages | BBC, 8 pages |
|---|---|---|---|---|
| Upstream default, one browser per page | 1195 | 1180 | 7731 (966/page) | 7560 (945/page) |
| Upstream default, one browser, one context per page | 1218 | 1198 | 2243 (280/page) | 2370 (296/page) |
| **foxlane** (shared browser, tabs, idle trim) | 547 | 546 | 1256 (157/page) | 1352 (169/page) |

Raw rows come from `python bench/memory.py rows.jsonl` under Xvfb; 36 runs, all pages loaded. The sections below are
earlier, narrower measurements.

## Shared browser (8 live sessions, MB per page: before → after idle trim)

| Mode | Wikipedia | BBC | Median read |
|---|---|---|---|
| Browser per worker (9 browsers, 1 idle) | 527 → 491 | 492 → 436 | 2.05 s / 1.65 s |
| Shared, windows | 231 → 197 | 233 → 182 | 1.55 s / 1.09 s |
| Shared, tabs | 163 → 125 | 176 → 119 | 1.15 s / 0.94 s |

## One page per browser, against upstream (3 browsers, MB PSS each)

| Configuration | Turnstile demo page | BBC |
|---|---|---|
| Upstream default (bundled blocker, Node driver) | 944 | 1092 |
| Upstream with our preferences | 477 | 600 |
| Rebuilt browser with our preferences | 444 | 595 |
| `foxlane` | 323 | 443 |

Most of the gain is configuration and removing the driver. The rebuild alone saved little, and without
link-time or profile-guided optimisation it is heavier in places than the official binary.

## Chrome, Firefox and Safari

`bench/pageload.py`, one run of 96 loads (8 pages, 4 builds interleaved, 3 repetitions), all valid, same machine as
above. Google Chrome 159.0.8154.107 and Mozilla Firefox 162.0.1. Sum over pages of the per-page median; "busy until"
is the mean over pages. This measures loading a page in a browser with a fresh profile, without the daemon.

| | Firefox | Chrome | Upstream release | LTO+PGO + prefs |
|---|---|---|---|---|
| PSS (MB) | 5281 | 4427 | 4644 | **3866** |
| CPU (s, 20 s window) | 71.4 | **32.6** | 49.9 | 36.5 |
| Busy until (s) | 8.5 | 15.5 | 5.0 | **2.4** |

- Our build with prefs used 13% less memory than Chrome and **12% more CPU**. Against Firefox: 27% and 49% less.
- The comparison with Chrome is not like for like: our prefs turn on tracking protection, so on ad-heavy pages (BBC)
  there is less to load. On `about:blank` and the lighter pages, Chrome's CPU was equal or lower than ours.
- Chrome runs with `--no-sandbox` (the benchmark runs as root), which may lower its memory and CPU slightly.
- Chrome's long "busy until" is also seen on `about:blank`, so it is likely background work rather than page loading.

**Safari: not measured.** It runs only on Apple systems, and these figures come from Linux.

## Against an agent's built-in tools

Two agents of the same model, same questions, one with `foxlane` and one with built-in web search and fetch.

| Run | | foxlane | Built-in tools |
|---|---|---|---|
| 5 facts, 2 articles | time / agent tokens | 11.9 s / ~42k | 12.4 s / ~32k |
| 3 tasks with site search | correct | 3/3 | 3/3 |
| | time / agent tokens | 48 s / ~48k | 35 s / ~34k |
| | tool calls | 12 | 7 |

The built-in tools cost less here. They answered through a summarising model, may serve cached content,
truncated a long page, and did not use any site's own search.

Digest against full text, 5 questions on Wikipedia: about 6,000 tokens against 44,800, with 12 of 13
expected facts present.

## Sites that reject plain HTTP clients

Three sites returned 403 challenges to `curl` and to the built-in fetch tool and served real content to
`foxlane` (one of them in 7 of 9 attempts). A fourth refused all three. This is a tiny sample and not a
claim about any protection vendor.

## Turnstile token issuance through the daemon (one production site, 20 per mode)

| Mode | Tokens | Median time in page |
|---|---|---|
| Browser per worker | 20/20 | 30.8 s |
| Shared, windows | 20/20 | 3.1 s |
| Shared, tabs | 18/20 | 3.1 s |
| Shared, tabs, idle trim | 20/20 | 2.9 s |

An earlier run of the same test got 19/20, 16/20 and 18/20. **Only token issuance was measured**, never
whether the site's backend accepts it. Why the browser-per-worker mode takes ten times longer is unknown.

## Robustness

60 reads, 2 workers, forced recycling: 54/54 valid requests succeeded, 6/6 forbidden ones refused,
1.78 req/s. The shared mode passes functional tests under AddressSanitizer (isolation, timeouts, killed
browser, recycling, no orphan processes). Sustained load in shared mode has not been tested.

## Audio and video (`web_media`)

```
URL -> cache (24 h) -> yt-dlp finds the media -> site captions? ----------------> text + timestamps
                                                  no: audio only -> faster-whisper (GPU, batched) -> text
text -> query: ranked passages | no query: full transcript if it fits, else key sentences (extractive)
```

The daemon keeps one Python worker alive (model loaded once), queues media jobs apart from page reads and
sends every download through its anti-SSRF proxy. Measured through the daemon: captioned video 2.0 to 3.0 s;
3:23 of audio without captions 7.0 s cold (model load included); 0:10 of audio with the model warm 2.0 s; a
repeated question about the same URL is answered from cache. An internal address was refused.

Speech to text on public data (RTX 4070 Laptop, `large-v3-turbo`, 150 utterances per language joined into one
recording, one run, WER with `jiwer`):

| System | English speed / WER | Portuguese speed / WER | GPU memory |
|---|---|---|---|
| openai-whisper (reference) | 38x / 2.92% | 34x / 23.79% | 5.8 GB |
| faster-whisper, sequential | 49x / 3.00% | 33x / 18.20% | 1.8 GB |
| faster-whisper, batched, beam 1 | 128x / 3.73% | 138x / 23.34% | 4.0 GB |
| faster-whisper, batched, beam 5 (**used**) | 123x / 3.47% | 133x / 21.09% | 4.0 GB |

Data: LibriSpeech dev-clean and FLEURS pt_br. The Portuguese error rates are higher than we expected and we
have not found out why; use them to compare systems, not as the model's accuracy.

Transcribing while downloading (`media/stream.py`) was tried and is **not** the default. Downloading audio takes
0.3 to 1.6 s, so there is little to overlap:

| Audio | Download then transcribe | Streamed (120 s blocks) | First text when streamed |
|---|---|---|---|
| 12 min video | 6.3 s | 5.4 s | 1.3 s + 1.6 s lookup |
| 14 min talk | 10.1 s | 12.0 s | 1.8 s + 2.5 s lookup |
| 3 min file | 2.3 s | 3.3 s | 2.3 s + 0.1 s lookup |

YouTube refuses some downloads with HTTP 403. No player-client option did better than the default (5/8;
`web_safari` 3/8, `android_vr` and `tv` 0/8). With up to four attempts, each looking the media up again and
alternating the download mode, 8/8 succeeded. yt-dlp also needs a JavaScript runtime (`deno`) for YouTube.

`--media-preload` loads the models at daemon start (about 3 GB of GPU memory while idle): the first
transcription of 3:23 of audio took 4.9 s instead of 7.0 s.

`summary=true` asks a local Qwen2.5-1.5B-Instruct (Apache-2.0, run by CTranslate2) for a written summary or
answer, in 1 to 2 s. In testing it invented an answer and a quotation about a topic the talk never mentions.
The worker therefore does not call the model when no subject word of the question occurs in the recording,
and discards text whose quotes or numbers are not in it. These checks cannot catch every wrong statement.

## `web_media` against an agent's built-in web tools

Three questions whose answers are in the audio. The built-in tools cannot listen to audio or video.

| Question about | `web_media` (cold, median of 3) | Fetch the URL | Web search |
|---|---|---|---|
| 14 min talk with captions | 3.9 s, ~650 tokens, 2/3 | not on the page (5.0 s) | half the answer; official transcript page had no text (4.7 s) |
| 12 min film with captions | failed 3/3 (bot check) | not on the page (5.2 s) | answered, from third-party pages |
| 3 min lecture, no captions | 2.9 s, ~590 tokens, 3/3 | cannot read audio (10.3 s) | answered, from a news article about this famous lecture |

With `summary=true` the response was 120 to 180 tokens and took 0.3 to 1.6 s on a cached transcript; 9/9
correct. Of all 27 `web_media` calls 22 were correct; the other 5 were YouTube refusing our IP address with
"confirm you're not a bot", after a day of repeated test downloads. Retries do not handle that and we do not
try to get around it. Web search timing was not measured. Three questions are a demonstration, not a benchmark
of accuracy.

## Retail and social pages (one public URL each, no login, one day)

| Page | `foxlane` | Plain fetch tool |
|---|---|---|
| Magazine Luiza search | products and prices (after the reload fix) | 403 |
| Mercado Livre search | menus only, captcha on the next visit | 403 |
| Amazon.com.br search | 503 error page | 503 |
| Shopee search | page shell, no products | empty |
| Instagram, TikTok profile | name, bio and counts, no posts | Instagram: profile and captions; TikTok: nothing |
| X, Facebook, LinkedIn profile | little more than the name and tagline | LinkedIn: profile and posts; others nothing |
| Reddit community | header and sidebar, captcha flagged | refused by the tool |

`foxlane` cannot show images to the agent: there is no screenshot tool and image links are not listed.

## Live audio (feasibility only, not implemented)

On a public radio stream, a 10 s window was transcribed in 1.2 s and a 30 s window in 1.1 s with the model
loaded. `web_media` refuses streams flagged as live, and has no time limit for an endless plain HTTP stream
other than the daemon's request timeout.

## Agent writing a scraper, with and without the tool

Two subagents of the same model, one task: write and run a script that collects every quote from
quotes.toscrape.com/scroll (content loaded by JavaScript). One inspected the site with built-in web tools, the
other only with `foxlane`. One run each.

| | Without | With `foxlane` |
|---|---|---|
| Correct figures (of 4) | 4 | 4 |
| Wall time | 9.1 s | 13.0 s |
| Agent tokens | 30.7k | 35.0k |
| Tool calls by the agent | 2 | 3 |

The tool did not help here: the site is a well-known practice target with a guessable JSON endpoint. Its two
calls took 2.6 s and returned about 1,400 tokens. A harder target is needed to say anything more.

### Second target: a retail search page behind bot protection

Same setup, one run each: collect name and price of the first 10 products of a search on a large retail
site and write a script for it. Both agents were limited to 3 requests and told not to work around a refusal.

| | Without | With `foxlane` |
|---|---|---|
| Items collected (of 10) | 0 | 0 |
| What the site returned | HTTP 403 | HTTP 200, empty, then an Akamai challenge page |
| Site requests | 1 | 2 |
| Wall time | 14.1 s | 40.8 s |
| Agent tokens | 31.1k | 38.4k |
| Tool calls by the agent | 3 | 5 |

Neither succeeded, neither invented data, and neither script's selectors were checked against a real page.
The same page had returned products and prices through `foxlane` in an earlier test, so one successful
visit does not show that the browser gets through reliably. The cause of the change was not
established (repeated visits from one address is a candidate). The two agents also used different network
addresses.

### Third target: finding calls for applications on a university portal

Both agents looked for the 10 most recent double-degree calls, with a budget of 15 page requests each. One
run each.

| | Without | With `foxlane` |
|---|---|---|
| Calls listed | 10 | 10 |
| Application deadlines read | 9 | 3 |
| Wall time | 133 s | 146 s |
| Agent tokens | 86.2k | 104.5k |
| Tool calls by the agent | 13 | 10 |

The agent without the tool did better. It queried the portal's JSON API directly and had budget left to open
the documents holding the deadlines. With `foxlane`, two requests to open captured JSON bodies returned
about 28k tokens each, more than half of all tool output. Three deadlines reported by the agent without the
tool were checked against the source documents and matched; the rest were not checked. Each list had items
the other lacked; the tool run found one call published outside the calls section.

### After adding granular access (outline and field selection for JSON, `find`, batch reads)

The university task was repeated with the changed tool, and a new task (describe a company from its own
website) was run with and without it. One run each.

| University task, with `foxlane` | Before | After |
|---|---|---|
| Application deadlines read | 3 | 0 |
| Wall time | 146 s | 118 s |
| Agent tokens | 104.5k | 84.1k |

The oversized JSON dumps disappeared, but the agent never opened the documents holding the deadlines: its
search terms did not match their links. `find` now always lists a few attached documents. That change was
made after this run and has not been re-measured on the same task.

| Company task | Without | With `foxlane` |
|---|---|---|
| Wall time | 66 s | 54 s |
| Agent tokens | 71.3k | 60.7k |
| Tool calls by the agent | 14 | 7 |
| Page requests | 11 | 12 |

The run with the tool was faster and cheaper but less complete: it missed headcount, revenue guidance and
contracted power, which the other run found. It also added some financial figures the other did not have.
Tool time was about 17 s of 54 s in this run; the rest is the agent's own model. A PDF opened in the
built-in viewer returned almost no text in the default view.

### Repeated runs (three per arm, same day)

Averages; individual values in brackets. The tool included PDF text extraction and no longer shortens URLs.

| Task | Arm | Wall time (s) | Agent tokens (k) | Result |
|---|---|---|---|---|
| University calls (10) | without | 138 [133, 141, 140] | 86.5 [86.2, 86.3, 87.1] | 8.3 deadlines [9, 7, 9] |
| | with | 90 [68, 63, 139] | 82.5 [80.5, 71.7, 95.2] | 3.7 deadlines [3, 4, 4] |
| Company summary | without | 75 [66, 90, 68] | 60.2 [71.3, 57.5, 51.9] | no refusals seen |
| | with | 51 [55, 57, 42] | 62.9 [68.0, 69.2, 51.5] | refused by the site in 2 of 3 runs |

Excluded: one university run with the tool in which it cut long URLs and the agent spent 6 of 15 requests on
404s (78.7k tokens, 89 s, 2 deadlines). That was a defect in the tool.

The company site began answering 403 to the tool's address during these runs, on 2 pages in one and 3 in
another; the other arm used a different address. No further requests were sent with the tool.

One run each, writing a scraper for a public job board (324 openings, confirmed against the page counter):

| | Without | With |
|---|---|---|
| Vacancies collected | 324 | 324 |
| Wall time | 51 s | 53 s |
| Agent tokens | 41.8k | 47.6k |

An earlier full run of `bench/pageload.py` was invalid: with a Wayland compositor present (WSLg) Firefox often
hung at startup, so most rows measured nothing. The harness now forces X11 and marks such rows invalid.

### After `follow`, refusal handling and lighter reads

University task, same prompt and budget, against the three earlier runs without the tool.

| University calls | Without | With, before | With, after |
|---|---|---|---|
| Wall time (s) | 138 | 90 | 84 [105, 71, 75] |
| Agent tokens (k) | 86.5 | 82.5 | 83.3 [94.5, 86.4, 69.1] |
| Deadlines listed (of 10) | 8.3 | 3.7 | 7.0 [9, 6, 6] |

One deadline was out of date in two of the three new runs (an extension notice not opened) and in one earlier
run without the tool.

A second site not used while building the changes (a research funding agency, calls for study abroad):

| | Without | With |
|---|---|---|
| Calls with a deadline, of 8 asked | 7, 6 | 8, 8 |
| Wall time (s), uninterrupted run only | 111 | 79 |
| Agent tokens (k), uninterrupted run only | 84.7 | 104.2 |

The other run of each arm was interrupted by an account usage limit, so its time and tokens are not
comparable.

### What the agent's token count is made of

An agent that only answers "OK" already costs 25.3k tokens with the same harness. Of the ~83k of the university
task, that part cannot be reduced by the tool.

With the one-call record extraction available (`fields` + `open`) and described in the tool schema, agents that
were not told to use it made no call with those arguments (34 calls in the last two runs). Totals stayed where
they were: 111 s, 83.8k tokens (university); 72 s, 79.2k (funding agency), one run each.

### Record extraction, direct call (no agent)

One `web_read` on the university listing with `open` and three fields, 10 records:

| | |
|---|---|
| Wall time | about 17 s |
| Output | about 3.7k tokens |
| Enrolment deadlines matching the manually checked value | 8 of 9 (the grant call uses other wording) |

The ranking was tuned against this site, so the 8 of 9 is not a measure of how well it generalises. The other two
fields (partner, campus) return noisy sentences and are better read from the titles.

### Agent told to use the record extraction (ceiling, one run)

Same university task, with one added sentence telling the agent to start with the one-call recipe, and the listing
URL given. Both additions favour the tool, so this is not comparable with the unprompted runs above.

| Wall time | Agent tokens | Tool calls | Calls listed with a deadline |
|---|---|---|---|
| 71 s | 66.2k (25.3k fixed) | 7 shell calls, 13 client runs | 9 of 10; the tenth has no single deadline |

The nine deadlines agree with the manually checked values.

## Page load: stock Firefox, upstream release and rebuilds (complete run)

`bench/pageload.py`, 200 loads (8 pages including `about:blank`, 5 builds, 5 repetitions), all valid. Sum over
pages of the per-page median; "busy until" is the mean over pages.

| | Firefox | Upstream release | Rebuild | Rebuild LTO+PGO | LTO+PGO + prefs |
|---|---|---|---|---|---|
| PSS (MB) | 5405 | 4575 | 4357 | 4129 | **3869** |
| CPU (s, 20 s window) | 85.3 | 43.3 | 56.7 | 44.1 | **37.0** |
| Busy until (s) | 7.8 | 4.7 | 7.4 | 4.5 | **2.9** |

- LTO+PGO with prefs against the upstream release: 15% less memory, 15% less CPU. Against stock Firefox: 28% and 57% less.
- LTO+PGO alone ties the upstream release on CPU; the CPU gain over upstream comes from the prefs.
- Some loads ran while the machine was compiling. Without rows 52-72 (0-based) the figures hold, except that
  upstream CPU rises to 51.5 s, so treat the CPU gain over upstream as between 15% and 28%.

### `web_collect` with unprompted agents (one run each)

| Run | Wall time | Agent tokens | Deadlines | `web_collect` calls |
|---|---|---|---|---|
| University, separate tool | 86 s | 81.6k | 5 of 10, plus the rolling one | 0 |
| Funding agency, separate tool | 75 s | 91.6k | 8 of 8 | 0 |
| University, plus a tip in the `find` answer | 152 s | 91.3k | 7 of 10 | 0 |

Neither the separate tool nor the tip changed what the agents did. A confound: the task prompt gives example
commands for `web_read` and `web_page` only. The savings measured with record extraction apply only to an agent
that is told to use it.

### Response size

The token estimate was 4 characters per token; context growth in an agent run suggests about 2, so budgets now use
2.5. Same calls before and after the size cuts (characters): tool list 9638 to 7975, listing with `find` 10897 to
7697, `view=md` unchanged. The effect on an agent's total tokens has not been measured.

## With and without the tool on two new tasks (one run each)

Both arms could use web search to find pages; they differed only in how pages were read (built-in fetch, or this
browser). Same prompts and page-load limits.

| Task | Arm | Wall time | Agent tokens | Page loads | Result |
|---|---|---|---|---|---|
| Rentals in a small town | built-in fetch | 114 s | 58.8k | 20 of 30 | 9 listings; several sources answered 401/403 |
| Rentals in a small town | this browser | 166 s | 113.9k | 30 of 30 | 15 listings (one likely stale), including two sources that refused the fetch tool |
| Teaching-assistant call, one campus | built-in fetch | 104 s | 47.7k | 10 of 20 | enrolment dates not found |
| Teaching-assistant call, one campus | this browser | 65 s | 79.8k | 4 of 20 | full schedule, including enrolment dates |

The model passage filter did not run in either tool-arm run, so these runs do not measure it. The agents did send
`query`, but with `view=md`, which the filter skipped (fixed afterwards). One check after the fix on the assistant
call: 31.3k characters to 1.1k in 2.1 s; the dates and the value were kept, the application form link was lost.

### Repeat of the tool arm after the filter changes (one run each)

The model filter ran **zero** times in both runs: none of the 29 calls sent `query`, which is what triggers it.

| Task | Wall time | Agent tokens | Page loads | Result |
|---|---|---|---|---|
| Rentals | 153 s | 120.1k | 30 of 30 | 14 listings, 4 of them doubtful |
| Teaching-assistant call | 54 s | 63.0k | 4 of 20 | full schedule |

Differences from the first tool-arm run are run-to-run variation, not the filter.

## Tried and removed

| Experiment | What happened | Decision |
|---|---|---|
| Collect listing items automatically on `find` | Did not show up in what unprompted agents read; a small model used as a veto approved an encyclopedia article | removed |
| Small model keeping only the passages that answer `query` (Qwen2.5-1.5B, yes/no per passage) | Worked when called (0.3 to 5 s, 31k to 1-10k characters) but rejected a schedule table, and ran zero times in the last agent runs because agents did not send `query` | removed |
| Tip in the `find` answer suggesting `web_collect` | No agent followed it | removed |

`web_collect` itself stays: agents do not pick it unprompted, but a caller can use it directly.

Lesson: a feature an agent has to choose is not a saving until a real agent run shows it chosen.

## Not covered

Latency under concurrency, long-running fleets, detection by commercial anti-bot services, sites beyond
those named.
