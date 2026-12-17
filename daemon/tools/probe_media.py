# SPDX-License-Identifier: Apache-2.0
"""Probe view=media against a local page with a caption track. Paths default to the build server layout."""
import json, subprocess, threading, time, http.server, socketserver
import os
WORK = os.environ.get("FOXLANE_WORK", "/root/work")  # build directory with daemon/, run_tabs/ and results/

R = WORK + "/results"
PAGE = ('<!doctype html><title>talk</title><html lang=en><video controls><track kind=captions srclang=en src=/c.vtt></video>'
        '<iframe src="https://www.youtube.com/embed/x"></iframe>')
VTT = """WEBVTT

00:00:01.000 --> 00:00:04.000
Welcome to the show.

00:00:45.000 --> 00:00:48.000
Now the memory results.

01:01:40.000 --> 01:01:42.000
Goodbye.
"""


class H(http.server.BaseHTTPRequestHandler):
    def do_GET(s):
        vtt = s.path == "/c.vtt"
        s.send_response(200)
        s.send_header("content-type", "text/vtt" if vtt else "text/html")
        s.end_headers()
        s.wfile.write((VTT if vtt else PAGE).encode())

    def log_message(*a):
        pass


class S(socketserver.ThreadingMixIn, http.server.HTTPServer):
    daemon_threads = True


srv = S(("127.0.0.1", 8767), H)
threading.Thread(target=srv.serve_forever, daemon=True).start()
p = subprocess.Popen([WORK + "/daemon/build-rel/foxlane", "--mcp", "--opts", R + "/shared_ids/base.json", "--exe",
                      WORK + "/run_tabs/camoucat-bin", "--lanes", "1", "--allow-private", "--allow-host", "127.0.0.1"],
                     stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True, bufsize=1)


def rpc(i, method, params):
    p.stdin.write(json.dumps({"jsonrpc": "2.0", "id": i, "method": method, "params": params}) + "\n")
    p.stdin.flush()
    return json.loads(p.stdout.readline())["result"]


rpc(1, "initialize", {})
time.sleep(8)
for i, extra in enumerate([{}, {"query": "memory"}], start=2):
    t = time.time()
    r = rpc(i, "tools/call", {"name": "web_read", "arguments": {"url": "http://127.0.0.1:8767/p", "view": "media", **extra}})
    print(f"--- {extra} {time.time() - t:.1f}s\n{r['content'][0]['text']}")
p.stdin.close()
p.wait(30)
