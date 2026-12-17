# SPDX-License-Identifier: Apache-2.0
"""Memory per live page, side by side on one machine (PSS of the whole process tree, Xvfb excluded).

  per-browser : upstream Camoucat, default launch, one browser per page
  contexts    : upstream Camoucat, default launch, one browser with one context per page
  daemon      : foxlane, one shared browser, pages as tabs, idle trim

Run under Xvfb (python memory.py ROWS.jsonl). Build-server paths come from DAEMON, BROWSER and IDS."""
import asyncio, json, os, subprocess, sys, threading, time, warnings

import psutil

warnings.filterwarnings("ignore")
from camoucat import AsyncCamoufox

DAEMON = os.environ.get("DAEMON", "/root/work/daemon/build-rel/foxlane")
BROWSER = os.environ.get("BROWSER", "/root/work/run_tabs/camoucat-bin")
IDS = os.environ.get("IDS", "/root/work/results/shared_ids")
SITES = ["https://en.wikipedia.org/wiki/Firefox", "https://www.bbc.com/news"]
SETTLE_S = 20


def tree(root, include_root=False):
    """(browser MB, everything else MB) below `root`."""
    browser = other = 0.0
    for p in ([root] if include_root else []) + root.children(recursive=True):
        try:
            if "Xvfb" in p.name():
                continue
            exe = " ".join(p.cmdline()[:1])
            mb = p.memory_full_info().pss / 2**20
        except (psutil.Error, IndexError):
            continue
        if "camoucat-bin" in exe or "-contentproc" in " ".join(p.cmdline()):
            browser += mb
        else:
            other += mb
    return browser, other


async def upstream(url, n, shared):
    kw = dict(headless=False, i_know_what_im_doing=True)
    managers, pages, browser = [], [], None
    for i in range(n):
        if not shared or browser is None:
            managers.append(AsyncCamoufox(**kw))
            browser = await managers[-1].__aenter__()
        page = await (await browser.new_context()).new_page() if shared else await browser.new_page()
        try:
            await page.goto(url, wait_until="load", timeout=60000)
            pages.append(page)
        except Exception as e:
            print("load failed:", type(e).__name__, file=sys.stderr)
    await asyncio.sleep(SETTLE_S)
    result = tree(psutil.Process()), len(pages)
    for m in managers:
        try:
            await m.__aexit__(None, None, None)
        except Exception:
            pass
    return result


def daemon(url, n):
    p = subprocess.Popen([DAEMON, "--mcp", "--opts", IDS + "/base.json", "--exe", BROWSER, "--lanes", str(n + 1), "--tabs",
                          "--ctx-identities", IDS + "/ctx", "--session-ttl", "300"],
                         stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True, bufsize=1)
    def rpc(i, method, params):
        p.stdin.write(json.dumps({"jsonrpc": "2.0", "id": i, "method": method, "params": params}) + "\n")
        p.stdin.flush()
        return json.loads(p.stdout.readline())["result"]
    rpc(1, "initialize", {})
    loaded = 0
    for i in range(n):
        r = rpc(2 + i, "tools/call", {"name": "web_read", "arguments": {"url": url, "keep_session": True, "timeout_s": 60}})
        loaded += not r.get("isError")
    time.sleep(SETTLE_S)
    result = tree(psutil.Process(p.pid), include_root=True), loaded
    p.stdin.close()
    p.wait(60)
    return result


def main():
    # Under WSLg, Firefox tries Wayland first and hangs at startup: force X11 (Xvfb).
    os.environ.pop("WAYLAND_DISPLAY", None)
    os.environ.update(MOZ_ENABLE_WAYLAND="0", GDK_BACKEND="x11")
    out = sys.argv[1]
    for rep in range(3):
        for url in SITES:
            for n in (1, 8):
                for arm in ("per-browser", "contexts", "daemon"):
                    try:
                        (browser, other), loaded = daemon(url, n) if arm == "daemon" else asyncio.run(upstream(url, n, arm == "contexts"))
                        row = dict(rep=rep, site=url, pages=n, arm=arm, loaded=loaded, browser_mb=round(browser), other_mb=round(other))
                    except Exception as e:
                        row = dict(rep=rep, site=url, pages=n, arm=arm, error=f"{type(e).__name__}: {e}"[:200])
                    print(json.dumps(row), flush=True)
                    with open(out, "a") as f:
                        f.write(json.dumps(row) + "\n")
                    time.sleep(5)


if __name__ == "__main__":
    main()
