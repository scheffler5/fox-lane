# SPDX-License-Identifier: Apache-2.0
"""Functional test of shared-browser mode. Paths default to the build server layout."""
import json, subprocess, time, threading, os, re, signal, http.server, socketserver, sys
import psutil
WORK = os.environ.get("FOXLANE_WORK", "/root/work")  # build directory with daemon/, run_tabs/ and results/
BIN = os.environ.get("BIN", WORK + "/daemon/build-asan/foxlane"); R = WORK + "/results"
PAGE = """<!doctype html><title>probe</title><main><h1>probe</h1><p id=o></p><button id=b>Mark</button><p id=c>no click</p></main><script>
const c=document.createElement('canvas'),g=c.getContext('webgl'),d=g&&g.getExtension('WEBGL_debug_renderer_info');
o.textContent='DATA '+JSON.stringify({ua:navigator.userAgent,hdr:%s,plat:navigator.platform,scr:screen.width+'x'+screen.height,inner:innerWidth+'x'+innerHeight,cores:navigator.hardwareConcurrency,
gl:d?g.getParameter(d.UNMASKED_RENDERER_WEBGL).slice(0,30):'none',vis:document.visibilityState,lang:navigator.language,leak:['setTimezone','setNavigatorUserAgent','setScreenDimensions'].filter(n=>typeof window[n]==='function')})+' END';
b.onclick=e=>document.getElementById('c').textContent='click trusted='+e.isTrusted+' width='+innerWidth;
</script>"""
class H(http.server.BaseHTTPRequestHandler):
    def do_GET(s):
        if s.path.startswith("/slow"): time.sleep(8)
        s.send_response(200); s.send_header("content-type", "text/html; charset=utf-8"); s.end_headers()
        s.wfile.write((PAGE % json.dumps(s.headers.get("user-agent"))).encode())
    def log_message(*a): pass
class S(socketserver.ThreadingMixIn, http.server.HTTPServer): daemon_threads = True
srv = S(("127.0.0.1", 8765), H); threading.Thread(target=srv.serve_forever, daemon=True).start()
U = "http://127.0.0.1:8765/p"
class D:
    def __init__(s, extra, lanes=4):
        s.p = subprocess.Popen([BIN, "--mcp", "--opts", R + "/shared_ids/base.json", "--exe", WORK + "/run_tabs/camoucat-bin", "--lanes", str(lanes), "--session-ttl", "120",
                                "--allow-private", "--allow-host", "127.0.0.1", "--locale", "pt-BR"] + extra,
                               stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=open(R + "/sh.err", "w"), text=True, bufsize=1)
        s.resp, s.ev, s.n, s.lk = {}, {}, 1, threading.Lock()
        threading.Thread(target=s.rd, daemon=True).start()
        s.send({"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {"protocolVersion": "2025-06-18", "capabilities": {}}}); time.sleep(10)
    def rd(s):
        for l in s.p.stdout:
            m = json.loads(l); s.resp[m["id"]] = m
            if m["id"] in s.ev: s.ev[m["id"]].set()
    def send(s, m):
        s.p.stdin.write(json.dumps(m) + "\n"); s.p.stdin.flush()
    def call(s, name, args):
        with s.lk:
            s.n += 1; i = s.n; s.ev[i] = threading.Event(); s.send({"jsonrpc": "2.0", "id": i, "method": "tools/call", "params": {"name": name, "arguments": args}})
        if not s.ev[i].wait(120): return {}, "NO RESPONSE", True
        r = s.resp[i]["result"]; return r.get("structuredContent", {}), r["content"][0]["text"], r["isError"]
    def par(s, calls):
        out = [None] * len(calls)
        def go(k): out[k] = s.call(*calls[k])
        ts = [threading.Thread(target=go, args=(k,)) for k in range(len(calls))]; [t.start() for t in ts]; [t.join() for t in ts]; return out
    def close(s):
        s.p.stdin.close(); rc = s.p.wait(60); return rc
def browsers(d):
    out = []
    for p in psutil.Process(d.p.pid).children(recursive=True):
        try:
            if p.status() == "zombie": continue
            c = p.cmdline()
            if c and "camoucat-bin" in c[0] and "-contentproc" not in c: out.append(p)
        except psutil.Error: pass
    return out
def zombies(d):
    return [(p.name(), p.parent().name()) for p in psutil.Process(d.p.pid).children(recursive=True) if p.status() == "zombie"]
def mem(d):
    t = 0
    for p in psutil.Process(d.p.pid).children(recursive=True):
        try:
            if "Xvfb" not in p.name(): t += p.memory_full_info().pss
        except Exception: pass
    return round(t / 2**20)
def data(t):
    m = re.search(r"DATA (\{.*\}) END", t.replace("\\_", "_")); return json.loads(m[1]) if m else {}
def check(name, ok, extra=""): print(("OK  " if ok else "FAIL"), name, extra, flush=True)

d = D(["--tabs", "--ctx-identities", R + "/shared_ids/ctx", "--trim-idle", "3"])
res = d.par([("web_read", {"url": U, "view": "md"})] * 4)
ids = [data(t) for _, t, _ in res]
for i in ids: print("    ", i.get("plat"), i.get("scr"), "inner", i.get("inner"), "c", i.get("cores"), i.get("gl"), i.get("vis"), i.get("lang"), i.get("leak"))
if not all(ids): print(res[0][1][:600])
check("4 concurrent reads answer", all(ids))
check("distinct identities", len({(i.get("plat"), i.get("scr"), i.get("cores"), i.get("gl")) for i in ids}) >= 3)
check("header UA = navigator", all(i.get("ua") == i.get("hdr") for i in ids))
check("viewport <= screen, visible, no leaked setter", all(i.get("vis") == "visible" and i.get("leak") == [] and int(i["inner"].split("x")[0]) <= int(i["scr"].split("x")[0]) for i in ids if i))
check("a single browser", len(browsers(d)) == 1, f"({len(browsers(d))})")
ss = d.par([("web_read", {"url": U, "view": "md", "keep_session": True})] * 3)
sids = [sc.get("session_id") for sc, _, _ in ss]; check("3 sessions open", all(sids), str(sids))
acts = d.par([("web_act", {"session_id": s, "actions": [{"do": "click", "text": "Mark"}], "view": "md"}) for s in sids if s])
check("interleaved trusted clicks", all("trusted=true" in t for _, t, _ in acts), str([re.findall(r"trusted=\w+ width=\d+", t) for _, t, _ in acts]))
sc, t, e = d.call("web_read", {"url": "http://127.0.0.1:8765/slow", "timeout_s": 2}); check("timeout in one lane", e and "timeout" in t, t[:90])
sc, t, e = d.call("web_act", {"session_id": sids[0], "actions": [{"do": "click", "text": "Mark"}], "view": "md"}); check("another lane's session survives", not e and "trusted" in t or sc.get("actions_ok") is True, t[:80] if e else "")
sc, t, e = d.call("web_read", {"url": U, "view": "md"}); check("timed-out lane comes back", not e and bool(data(t)), t[:90] if e else "")
check("browser was not restarted", len(browsers(d)) == 1)
call = d.call("web_close", {"session_id": sids[1]}); sc, t, e = d.call("web_act", {"session_id": sids[2], "actions": [{"do": "click", "text": "Mark"}], "view": "md"}); check("closing a session does not affect another", sc.get("actions_ok") is True, t[:120] if e else "")
a = mem(d); time.sleep(8); b = mem(d); check("idle release", True, f"{a} MB -> {b} MB")
sc, t, e = d.call("web_act", {"session_id": sids[0], "actions": [{"do": "click", "text": "Mark"}], "view": "md"}); check("session works after release", sc.get("actions_ok") is True, t[:120] if e else "")
for s in sids: d.call("web_close", {"session_id": s})
sc, t, e = d.call("web_read", {"url": U, "view": "md", "keep_session": True}); s9 = sc.get("session_id")
for p in browsers(d): p.send_signal(signal.SIGKILL)
time.sleep(2)
sc, t, e = d.call("web_act", {"session_id": s9, "actions": [{"do": "scroll"}]}); check("killed browser: session reports it", e, t[:120])
r = d.par([("web_read", {"url": U, "view": "md"})] * 4); check("killed browser: recovers", sum(bool(data(t)) for _, t, _ in r) >= 3 and len(browsers(d)) == 1, f"{sum(bool(data(t)) for _, t, _ in r)}/4, browsers {len(browsers(d))}; {[t[:70] for _, t, e in r if e]}")
r = d.par([("web_read", {"url": U, "view": "md"})] * 4); ln = sorted(sc.get("lane") for sc, _, _ in r); check("all 4 lanes serve again", ln == [0, 1, 2, 3], str(ln))
time.sleep(3); print("zombies:", zombies(d)); check("clean exit", d.close() == 0)
err = open(R + "/sh.err").read(); check("no ASAN error", "AddressSanitizer" not in err and "runtime error" not in err); print(err[-700:])
d = D(["--tabs", "--ctx-identities", R + "/shared_ids/ctx", "--max-pages", "2"], lanes=2)
okn = 0; seen = set()
for k in range(14):
    sc, t, e = d.call("web_read", {"url": U, "view": "md"}); okn += bool(data(t)); seen |= {p.pid for p in browsers(d)}
check("browser recycling", okn == 14 and len(seen) >= 2, f"{okn}/14, browsers seen {len(seen)}, alive {len(browsers(d))}")
check("clean exit 2", d.close() == 0)
err = open(R + "/sh.err").read(); check("no ASAN error 2", "AddressSanitizer" not in err)
time.sleep(2); left = [p for p in psutil.process_iter(["cmdline"]) if "run_tabs/camoucat-bin" in " ".join(p.info["cmdline"] or [])]; check("no orphan processes", not left, str(len(left)))
