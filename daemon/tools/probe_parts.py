# SPDX-License-Identifier: Apache-2.0
"""Probe the on-demand parts of a read (screenshot, network, spider) against a local shop page, and run
the generated spider script. Paths default to the build server layout."""
import base64, json, re, subprocess, sys, threading, time, http.server, socketserver
import os
WORK = os.environ.get("FOXLANE_WORK", "/root/work")  # build directory with daemon/, run_tabs/ and results/

R = WORK + "/results"
LONG = "https://example.org/" + "very-long-slug-" * 20 + "end"
ITEMS = [{"id": i, "url": LONG, "name": f"Notebook model {i} with a long descriptive title", "price": 1999 + i} for i in range(12)]
CARDS = "".join(f'<li class="card"><a href="/p/{i["id"]}"><h2 class="title">{i["name"]}</h2></a><span class="price">R$ {i["price"]},00</span>'
                '<img src="/img.svg"></li>' for i in ITEMS)
PAGE = ('<!doctype html><title>shop</title><main><h1>Notebooks</h1><ul class="results">' + CARDS + '</ul><a rel="next" href="/?page=2">Next</a>'
        '<a href="/files/notice.pdf">Full notice</a>'
        '<form action="/search" method="get"><input name="q" type="search"><button>Go</button></form><p id=s></p></main>'
        '<script>document.cookie="sid=SECRET";fetch("/api/items?page=1",{headers:{"x-requested-with":"XMLHttpRequest","authorization":"Bearer SECRET"}})'
        '.then(r=>r.json()).then(j=>document.getElementById("s").textContent="loaded "+j.items.length)</script>')
SVG = '<svg xmlns="http://www.w3.org/2000/svg" width="200" height="200"><rect width="200" height="200" fill="teal"/></svg>'


def make_pdf(pages):
    objs = ["<< /Type /Catalog /Pages 2 0 R >>", "", "<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>"]
    kids = []
    for text in pages:
        stream = f"BT /F1 12 Tf 72 720 Td ({text}) Tj ET"
        objs.append(f"<< /Length {len(stream)} >>\nstream\n{stream}\nendstream")
        objs.append(f"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] /Resources << /Font << /F1 3 0 R >> >> /Contents {len(objs)} 0 R >>")
        kids.append(f"{len(objs)} 0 R")
    objs[1] = f"<< /Type /Pages /Kids [{' '.join(kids)}] /Count {len(kids)} >>"
    out, at = "%PDF-1.4\n", []
    for i, o in enumerate(objs, 1):
        at.append(len(out))
        out += f"{i} 0 obj\n{o}\nendobj\n"
    x = len(out)
    out += f"xref\n0 {len(objs) + 1}\n0000000000 65535 f \n" + "".join(f"{a:010} 00000 n \n" for a in at)
    return (out + f"trailer\n<< /Size {len(objs) + 1} /Root 1 0 R >>\nstartxref\n{x}\n%%EOF").encode()


PDF = make_pdf([f"Section {i}: revenue was USD {900 + i} million" for i in range(1, 7)])


class H(http.server.BaseHTTPRequestHandler):
    def do_GET(s):
        if s.path == "/report.pdf":
            s.send_response(200); s.send_header("content-type", "application/pdf"); s.end_headers(); s.wfile.write(PDF)
            return
        if s.path == "/refused":
            s.send_response(403); s.send_header("content-type", "text/html"); s.end_headers(); s.wfile.write(b"<title>403</title><p>The request is blocked")
            return
        if s.path == "/call":
            s.send_response(200); s.send_header("content-type", "text/html"); s.end_headers()
            s.wfile.write(b"<title>call</title><main><h1>Call 12</h1><p>Applications are open for the exchange programme.</p><a href='/report.pdf'>Call 12</a></main>")
            return
        pages = {"/list": "<title>calls</title><main><h1>Calls</h1><ul><li><a href='/c1'>Exchange call 1</a></li><li><a href='/c2'>Exchange call 2</a></li><li><a href='/x'>Other news</a></li><li><a href='/k1'>Grant round number 1 for research stays abroad</a></li><li><a href='/k2'>Grant round number 2 for research stays abroad</a></li><li><a href='/k3'>Grant round number 3 for research stays abroad</a></li></ul></main>",
                 "/c1": "<title>c1</title><main><h1>Exchange call 1</h1><p>Applications until 10 May 2026.</p><a href='/ext'>Extension notice</a></main>",
                 "/c2": "<title>c2</title><main><h1>Exchange call 2</h1><p>Partner: University of Example.</p><a href='/report.pdf'>Exchange call 2</a></main>",
                 "/sched": "<title>sched</title><main><h1>Call</h1><h3>5. Requirements for applications</h3><p>Applications need a grade of 0.65 or more.</p><table><tr><th>Step</th><th>When</th></tr><tr><td>Applications of candidates</td><td><a href='/form-page'>http://example.org/form</a></td><td>until 20 November 2026</td></tr></table><p>Schedule: results of round one 3 October 2026; <a href='/applications-form'>Form</a> other steps follow. Applications withdrawal until 25 November 2026.</p></main>",
                 **{f"/k{i}": f"<title>k{i}</title><main><h1>Grant round number {i} for research stays abroad</h1><p>Applications until {i} June 2026.</p></main>" for i in (1, 2, 3)},
                 "/ext": "<title>ext</title><main><h1>Extension</h1><p>Applications extended until 20 May 2026.</p></main>"}
        if s.path in pages:
            s.send_response(200); s.send_header("content-type", "text/html"); s.end_headers(); s.wfile.write(pages[s.path].encode())
            return
        body, kind = ((json.dumps({"items": ITEMS, "total": 120}), "application/json") if s.path.startswith("/api/")
                      else (SVG, "image/svg+xml") if s.path == "/img.svg" else (PAGE, "text/html; charset=utf-8"))
        s.send_response(200); s.send_header("content-type", kind); s.end_headers(); s.wfile.write(body.encode())

    def log_message(*a):
        pass


class S(socketserver.ThreadingMixIn, http.server.HTTPServer):
    daemon_threads = True


srv = S(("127.0.0.1", 8768), H)
threading.Thread(target=srv.serve_forever, daemon=True).start()
p = subprocess.Popen([sys.argv[1] if len(sys.argv) > 1 else WORK + "/daemon/build-asan/foxlane", "--mcp", "--opts", R + "/shared_ids/base.json", "--exe",
                      WORK + "/run_tabs/camoucat-bin", "--lanes", "2", "--tabs", "--ctx-identities", R + "/shared_ids/ctx", "--allow-private", "--allow-host", "127.0.0.1"],
                     stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=open(R + "/parts.err", "w"), text=True, bufsize=1)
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
    return r, (time.time() - t) * 1000


def check(name, ok, extra=""):
    print("OK  " if ok else "FAIL", name, extra, flush=True)


rpc("initialize", {})
print("tools:", [t["name"] for t in rpc("tools/list", {})["tools"]])
time.sleep(8)
for k in range(3):
    r, ms = call("web_read", url="http://127.0.0.1:8768/")
text = r["content"][0]["text"]
pid = r["structuredContent"]["page_id"]
print(f"--- web_read {ms:.0f} ms, ~{len(text) // 4} tokens\n{text[-700:]}")
check("index offers the parts", all(x in text for x in ("screenshot:", "network: 1 JSON", "spider: 1 item")))
r, ms = call("web_page", page_id=pid, part="screenshot")
img = next((c for c in r["content"] if c["type"] == "image"), None)
data = base64.b64decode(img["data"]) if img else b""
open(R + "/shot.jpg", "wb").write(data)
check("screenshot", data[:2] == b"\xff\xd8", f"{len(data) // 1024} KB, {ms:.0f} ms")
r, ms = call("web_page", page_id=pid, part="network", n=0)
net = r["content"][0]["text"]
check("network gives an outline, not the body", "items [12]" in net and "Notebook model 11" not in net, f"~{len(net) // 4} tokens, {ms:.0f} ms")
r, ms = call("web_page", page_id=pid, part="network", n=0, path="items", fields=["name", "price"], query="model 1", limit=2, offset=1)
rows_ = r["content"][0]["text"]
check("network selects fields, filters and pages", "2 of 3 rows from offset 1" in rows_ and "Notebook model 10" in rows_ and '"id"' not in rows_, rows_[-260:])
r, ms = call("web_page", page_id=pid, part="network", n=0, path="items", fields=["url"], limit=1)
check("network never cuts a URL", "very-long-slug-end" in r["content"][0]["text"])
r, ms = call("web_page", page_id=pid, find="NOTEBOOK model 7|next")
found = r["content"][0]["text"]
check("find returns passages and links", "Notebook model 7" in found and "page=2" in found, f"~{len(found) // 4} tokens")
check("find lists attached documents", "/files/notice.pdf" in found)
r, ms = call("web_read", urls=["http://127.0.0.1:8768/", "http://127.0.0.1:8768/?page=2", "file:///etc/passwd"], find="notebooks")
batch = r["content"][0]["text"]
check("batch reads several pages and reports the blocked one", "3 pages in" in batch and batch.count("matches in the text") == 2 and "FAILED" in batch, f"{ms:.0f} ms, ~{len(batch) // 4} tokens")
check("no cookie or authorization", "SECRET" not in net)
r, ms = call("web_page", page_id=pid, part="spider", max_tokens=3000)
pack = r["content"][0]["text"]
print(f"--- spider {ms:.0f} ms, ~{len(pack) // 4} tokens\n{pack[:2600]}")
check("spider pack has no secrets", "SECRET" not in pack)
script = re.search(r"```python\n(.*?)```", pack, re.S)
out = subprocess.run([sys.executable, "-c", script[1]], capture_output=True, text=True, timeout=60) if script else None
rows = out.stdout.strip().splitlines() if out else []
check("generated script extracts the 12 products", len(rows) == 12 and "R$ 1999" in rows[0], (rows[:1] or [out.stderr[-300:] if out else "no script"])[0])
r, ms = call("web_read", url="http://127.0.0.1:8768/report.pdf", find="revenue")
got = r["content"][0]["text"]
check("PDF: every page is readable", "USD 901" in got and "USD 906" in got, f"{ms:.0f} ms " + got[-300:].replace("\n", " "))
r, ms = call("web_read", url="http://127.0.0.1:8768/", keep_session=True)
sid = r["structuredContent"].get("session_id")
r, _ = call("web_act", session_id=sid, actions=[{"do": "close"}])
check("web_act closes the session", not r["isError"] and "session closed" in r["content"][0]["text"])
r, ms = call("web_read", url="http://127.0.0.1:8768/call", find="revenue", follow=1)
got = r["content"][0]["text"]
check("follow searches the attached document", "attached document" in got and "USD 906" in got, f"{ms:.0f} ms, ~{len(got) // 4} tokens")
r, ms = call("web_read", url="http://127.0.0.1:8768/list", open="exchange call", fields={"deadline": "applications", "partner": "partner", "revenue": "revenue"})
got = r["content"][0]["text"]
print(got)
check("one call: listing to records", "2 pages in" in got and "Other news" not in got, f"{ms:.0f} ms, ~{len(got) // 4} tokens")
check("the extension wins over the original date", "20 May 2026" in got and "10 May 2026" not in got)
check("fields come from the attached document", "USD 90" in got and "University of Example" in got)
r, ms = call("web_read", url="http://127.0.0.1:8768/sched", fields={"deadline": "applications"})
got = r["content"][0]["text"]
check("a schedule row beats headings and other numbers", "20 November 2026" in got and "25 November 2026" in got and "applications-form" not in got and "0.65" not in got and "Requirements" not in got, got[-200:].replace("\n", " "))
r, ms = call("web_collect", url="http://127.0.0.1:8768/list", open="exchange call", fields={"deadline": "applications"})
got = r["content"][0]["text"]
check("web_collect returns one record per item", "20 May 2026" in got and "Other news" not in got, f"{ms:.0f} ms, ~{len(got) // 4} tokens")
r, ms = call("web_collect", url="http://127.0.0.1:8768/list")
check("web_collect explains what is missing", r["isError"] and "fields" in r["content"][0]["text"])
r, ms = call("web_read", url="http://127.0.0.1:8768/refused")
check("a block page is reported as blocked", r["isError"] and "[blocked]" in r["content"][0]["text"], r["content"][0]["text"][:120])
r, ms = call("web_read", url="http://127.0.0.1:8768/call")
check("a host that refused is not requested again", r["isError"] and "Do not retry" in r["content"][0]["text"], f"{ms:.0f} ms")
p.stdin.close()
p.wait(30)
err = open(R + "/parts.err").read()
check("no ASAN error", "AddressSanitizer" not in err and "runtime error" not in err, err[-300:])
