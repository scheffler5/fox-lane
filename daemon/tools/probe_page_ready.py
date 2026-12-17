# SPDX-License-Identifier: Apache-2.0
"""Probe: how reads behave on late, never-loading and busy-looping pages. Paths default to the build server layout."""
import json, subprocess, time, threading, http.server, socketserver, psutil
import os
WORK = os.environ.get("FOXLANE_WORK", "/root/work")  # build directory with daemon/, run_tabs/ and results/
R = WORK + "/results"
BODY = "<!doctype html><title>{n}</title><main><h1>{n}</h1><p>server rendered text of page {n}</p></main>"
PAGES = {
 "/ok": BODY.format(n="ok"),
 "/noload": BODY.format(n="noload") + "<img src=/never>",                       # load never fires
 "/spa": BODY.format(n="spa") + "<script>setTimeout(()=>document.querySelector('main').insertAdjacentHTML('beforeend','<p>LATE CONTENT</p>'),1500)</script>",
 "/loopload": BODY.format(n="loopload") + "<script>for(;;){}</script>",          # blocks parsing
 "/reload": BODY.format(n="reload") + "<script>if(!sessionStorage.r){sessionStorage.r=1;onload=()=>setTimeout(()=>location.reload(),200)}</script>",
 "/looplater": BODY.format(n="looplater") + "<script>onload=()=>setTimeout(()=>{for(;;){}},50)</script>",
}
class H(http.server.BaseHTTPRequestHandler):
    def do_GET(s):
        if s.path == "/never": time.sleep(60); return
        s.send_response(200); s.send_header("content-type", "text/html"); s.end_headers(); s.wfile.write(PAGES.get(s.path, "").encode())
    def log_message(*a): pass
class S(socketserver.ThreadingMixIn, http.server.HTTPServer):
    daemon_threads = True
    def handle_error(*a): pass
srv = S(("127.0.0.1", 8766), H); threading.Thread(target=srv.serve_forever, daemon=True).start()
p = subprocess.Popen([WORK + "/daemon/build-rel/foxlane", "--mcp", "--opts", R+"/shared_ids/base.json", "--exe", WORK + "/run_tabs/camoucat-bin", "--lanes", "2",
    "--tabs", "--ctx-identities", R+"/shared_ids/ctx", "--allow-private", "--allow-host", "127.0.0.1"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=open(R+"/hang.err","w"), text=True, bufsize=1)
n = 0
def rpc(method, params):
    global n; n += 1
    p.stdin.write(json.dumps({"jsonrpc":"2.0","id":n,"method":method,"params":params})+"\n"); p.stdin.flush()
    return json.loads(p.stdout.readline())["result"]
def busy():
    procs = [c for c in psutil.Process(p.pid).children(recursive=True) if "Xvfb" not in c.name()]
    def t():
        out = {}
        for c in procs:
            try: x = c.cpu_times(); out[c.pid] = x.user + x.system
            except psutil.Error: pass
        return out
    a = t(); time.sleep(3); b = t()
    return round(sum(b[k]-a[k] for k in b if k in a) / 3, 2)
rpc("initialize", {}); time.sleep(8)
for path, extra in [("/ok",{}), ("/spa",{}), ("/spa",{"settle_ms":2000}), ("/ok",{"settle_ms":0}), ("/reload",{}), ("/noload",{}), ("/loopload",{}), ("/ok",{}), ("/looplater",{}), ("/ok",{}), ("/ok",{})]:
    t0 = time.time(); r = rpc("tools/call", {"name":"web_read","arguments":{"url":"http://127.0.0.1:8766"+path,"view":"md","timeout_s":10, **extra}})
    txt = r["content"][0]["text"]
    print(f"{path:11} {str(extra):19} {time.time()-t0:5.1f}s err={r['isError']!s:5} late={'LATE CONTENT' in txt!s:5} body={'server rendered' in txt!s:5} cores_after={busy()}  {txt[:110] if r['isError'] else txt.split(chr(10))[0][-60:]}", flush=True)
p.stdin.close()
try: p.wait(30)
except Exception: p.kill(); print("daemon did not exit")
