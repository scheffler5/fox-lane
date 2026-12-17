# SPDX-License-Identifier: Apache-2.0
"""Probe captcha detection (local markup only, no third-party scripts) and the model-written page brief."""
import json, subprocess, threading, time, http.server, socketserver
import os
WORK = os.environ.get("FOXLANE_WORK", "/root/work")  # build directory with daemon/, run_tabs/ and results/

R = WORK + "/results"
PAGE = ('<!doctype html><title>jornal</title><main><h1>City news</h1><p>The city council approved 40 new bus lanes on Tuesday.</p>'
        '<p>The mayor said construction starts in March and costs 12 million.</p></main>'
        '<form><div class="cf-turnstile" style="width:300px;height:65px"></div><input type="hidden" name="cf-turnstile-response" value="abc123">'
        '<altcha-widget style="display:block;width:200px;height:40px"></altcha-widget>'
        '<img id="captcha_img" src="/x.png" width="160" height="50"><input name="code"></form>')


class H(http.server.BaseHTTPRequestHandler):
    def do_GET(s):
        s.send_response(200); s.send_header("content-type", "text/html; charset=utf-8"); s.end_headers(); s.wfile.write(PAGE.encode())

    def log_message(*a):
        pass


class S(socketserver.ThreadingMixIn, http.server.HTTPServer):
    daemon_threads = True


srv = S(("127.0.0.1", 8769), H)
threading.Thread(target=srv.serve_forever, daemon=True).start()
p = subprocess.Popen([WORK + "/daemon/build-asan/foxlane", "--mcp", "--opts", R + "/shared_ids/base.json", "--exe", WORK + "/run_tabs/camoucat-bin",
                      "--lanes", "1", "--allow-private", "--allow-host", "127.0.0.1", "--media-python", WORK + "/venv_stt/bin/python",
                      "--media-worker", WORK + "/media/worker.py", "--media-preload"],
                     stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=open(R + "/cap.err", "w"), text=True, bufsize=1)
n = 0


def rpc(method, params):
    global n
    n += 1
    p.stdin.write(json.dumps({"jsonrpc": "2.0", "id": n, "method": method, "params": params}) + "\n")
    p.stdin.flush()
    return json.loads(p.stdout.readline())["result"]


def call(name, **args):
    t = time.time()
    r = rpc("tools/call", {"name": name, "arguments": args})
    return r, time.time() - t


rpc("initialize", {})
time.sleep(15)
r, t = call("web_read", url="http://127.0.0.1:8769/")
text = r["content"][0]["text"]
pid = r["structuredContent"]["page_id"]
print(f"--- web_read {t:.1f}s\n{text[-900:]}")
for q in ("", "when does construction start?", "what about the football match?"):
    r, t = call("web_page", page_id=pid, part="brief", query=q)
    print(f"--- brief {q!r} {t:.1f}s\n{r['content'][0]['text'].split('>>>', 1)[-1].split('<<<END')[0].strip()}")
r, t = call("web_read", url="https://en.wikipedia.org/wiki/Gecko_(software)")
r, t = call("web_page", page_id=r["structuredContent"]["page_id"], part="brief")
print(f"--- wikipedia brief {t:.1f}s\n{r['content'][0]['text'].split('>>>', 1)[-1].split('<<<END')[0].strip()}")
p.stdin.close()
p.wait(60)
err = open(R + "/cap.err").read()
print("ASAN clean:", "AddressSanitizer" not in err and "runtime error" not in err)
