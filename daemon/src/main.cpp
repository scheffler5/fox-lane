// SPDX-License-Identifier: Apache-2.0
// foxlane: opens the browser without the Node driver, speaks Juggler directly,
// navigates, reads the title and measures the memory of the process tree.
//
//   foxlane --opts launch_opts.json --url https://example.com [--hold 5]
//
// launch_opts.json comes from the Python launcher (executable_path, env, firefox_user_prefs):
// the browser identity (CAMOU_CONFIG_*) is still generated there.
#include <csignal>
#include "dom.hpp"
#include "net.hpp"
#include "proxy.hpp"
#include "watchdog.hpp"
#include <sys/stat.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <cstdio>
#include <fstream>
#include <iostream>
#include <map>
#include <optional>
#include <thread>
#include <vector>

#include "juggler.hpp"
#include "launch.hpp"
#include "proc.hpp"
#include "server.hpp"

using namespace foxlane;

namespace {

void report_memory(pid_t root) {
  std::map<std::string, std::pair<int, Mem>> by;
  Mem total;
  for (pid_t p : descendants(root)) {
    Mem m = smaps_rollup(p);
    auto& e = by[proc_role(p)];
    e.first++;
    e.second.pss_mb += m.pss_mb;
    e.second.anon_mb += m.anon_mb;
    total.pss_mb += m.pss_mb;
    total.anon_mb += m.anon_mb;
  }
  std::printf("browser tree memory (no Node driver):\n");
  for (auto& [role, e] : by)
    std::printf("  %-18s n=%d  pss=%6.0f MB  anon=%6.0f MB\n", role.c_str(), e.first, e.second.pss_mb, e.second.anon_mb);
  std::printf("  %-18s       pss=%6.0f MB  anon=%6.0f MB\n", "TOTAL", total.pss_mb, total.anon_mb);
}

}  // namespace

int main(int argc, char** argv) {
  std::signal(SIGPIPE, SIG_IGN);  // a dead browser becomes a write error (EPIPE) instead of killing the daemon
  std::setvbuf(stdout, nullptr, _IOLBF, 0);  // line by line also when stdout is a pipe
  std::vector<std::string> acts;
  std::string tier = "auto", protected_list;
  int deadline_s = 0, mem_limit_mb = 0;
  bool allow_private = false, no_proxy = false;
  std::string fulfill_html, token_out, viewport, locale;
  int wait_token = 0;
  std::vector<std::string> allow_hosts;
  std::string dom_mode, dom_out, opts_path, url = "about:blank", exe, profile, display_arg, expr = "document.title + ' | ' + navigator.userAgent";
  int hold = 0;
  bool debug = false, use_xvfb = false, serve = false, mcp = false;
  int lanes = 2, max_pages = 50, recycle_mb = 700, lane_mem_limit = 0, max_sessions = -1, session_ttl = 120;
  bool allow_sensitive = false, media_preload = false;
  std::string opts_dir, ctx_dir, test_url, test_file, media_python, media_script;
  bool shared = false, tabs = false;
  int trim_idle = 0;
  for (int i = 1; i < argc; ++i) {
    std::string a = argv[i];
    auto next = [&]() -> std::string {
      if (i + 1 >= argc) { std::cerr << "missing value for " << a << "\n"; std::exit(2); }
      return argv[++i];
    };
    if (a == "--opts") opts_path = next();
    else if (a == "--url") url = next();
    else if (a == "--exe") exe = next();
    else if (a == "--hold") hold = std::stoi(next());
    else if (a == "--debug") debug = true;
    else if (a == "--profile") profile = next();
    else if (a == "--xvfb") use_xvfb = true;
    else if (a == "--display") display_arg = next();  // use an existing X server (shared Xvfb)
    else if (a == "--eval") expr = next();
    else if (a == "--dom") dom_mode = next();  // auto|full|pruned
    else if (a == "--tier") tier = next();  // auto|lean|protected
    else if (a == "--protected") protected_list = next();  // always-protected domains (comma separated)
    else if (a == "--deadline") deadline_s = std::stoi(next());
    else if (a == "--mem-limit") mem_limit_mb = std::stoi(next());
    else if (a == "--fulfill-html") fulfill_html = next();  // serve this HTML instead of --url (synthetic route for captcha tests)
    else if (a == "--wait-token") wait_token = std::stoi(next());  // wait for cf-turnstile-response (s)
    else if (a == "--token-out") token_out = next();
    else if (a == "--viewport") viewport = next();  // 1280x800
    else if (a == "--locale") locale = next();      // pt-BR
    else if (a == "--no-proxy") no_proxy = true;
    else if (a == "--allow-host") allow_hosts.push_back(next());
    else if (a == "--allow-private") allow_private = true;  // disable the internal-network block (tests only)
    else if (a == "--serve") serve = true;  // server mode: lane pool, JSON requests on stdin
    else if (a == "--mcp") { serve = true; mcp = true; }  // MCP (JSON-RPC) server on stdio
    else if (a == "--lanes") lanes = std::stoi(next());
    else if (a == "--max-sessions") max_sessions = std::stoi(next());
    else if (a == "--session-ttl") session_ttl = std::stoi(next());
    else if (a == "--allow-sensitive") allow_sensitive = true;  // allow password/pay/delete in web_act
    else if (a == "--media-python") media_python = next();    // interpreter of the media venv
    else if (a == "--media-worker") media_script = next();    // media/worker.py: enables web_media
    else if (a == "--media-preload") media_preload = true;   // load the media models at startup
    else if (a == "--opts-dir") opts_dir = next();  // one identity (launcher *.json) per lane
    else if (a == "--shared") shared = true;                  // one browser for all lanes
    else if (a == "--tabs") shared = tabs = true;              // and pages as tabs of one window (needs the patched Juggler)
    else if (a == "--ctx-identities") ctx_dir = next();        // per-context identity (*.json: init_script, context_options)
    else if (a == "--trim-idle") trim_idle = std::stoi(next());  // drop memory after S seconds idle (needs Browser.trimMemory)
    else if (a == "--test-fulfill") { test_url = next(); test_file = next(); }  // test only: URL answered with a local HTML file
    else if (a == "--max-pages") max_pages = std::stoi(next());
    else if (a == "--recycle-mb") recycle_mb = std::stoi(next());
    else if (a == "--lane-mem-limit") lane_mem_limit = std::stoi(next());
    else if (a == "--act") acts.push_back(next());  // click:N | type:N=text (N = number from --dom text)
    else if (a == "--dom-out") dom_out = next();
    else { std::cerr << "unknown argument: " << a << "\n"; return 2; }
  }
  if (opts_path.empty() && opts_dir.empty()) { std::cerr << "usage: foxlane --opts launch_opts.json [--url U] [--exe E] [--hold S]\n"; return 2; }

  if (serve) {
    try {
      ServerCfg sc;
      if (!opts_path.empty()) { json o; std::ifstream(opts_path) >> o; sc.identities.push_back(o); }
      if (!opts_dir.empty()) {
        std::vector<std::string> files;
        for (auto& f : std::filesystem::directory_iterator(opts_dir)) if (f.path().extension() == ".json") files.push_back(f.path().string());
        std::sort(files.begin(), files.end());
        for (auto& f : files) { json o; std::ifstream(f) >> o; sc.identities.push_back(o); }
      }
      if (sc.identities.empty()) throw std::runtime_error("no identity (--opts / --opts-dir)");
      if (!ctx_dir.empty()) {
        std::vector<std::string> files;
        for (auto& f : std::filesystem::directory_iterator(ctx_dir)) if (f.path().extension() == ".json") files.push_back(f.path().string());
        std::sort(files.begin(), files.end());
        for (auto& f : files) { json o; std::ifstream(f) >> o; sc.ctx_identities.push_back(o); }
        if (sc.ctx_identities.empty()) throw std::runtime_error("no context identity in " + ctx_dir);
      }
      if (!test_url.empty()) {
        std::ifstream f(test_file, std::ios::binary);
        std::string raw((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>()), b64;
        if (raw.empty()) throw std::runtime_error("--test-fulfill: empty or missing file");
        static const char* T = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        for (size_t i = 0; i < raw.size(); i += 3) {
          unsigned v = (unsigned char)raw[i] << 16 | (i + 1 < raw.size() ? (unsigned char)raw[i + 1] << 8 : 0) | (i + 2 < raw.size() ? (unsigned char)raw[i + 2] : 0);
          b64 += T[v >> 18 & 63]; b64 += T[v >> 12 & 63];
          b64 += i + 1 < raw.size() ? T[v >> 6 & 63] : '='; b64 += i + 2 < raw.size() ? T[v & 63] : '=';
        }
        sc.fulfill_url = test_url; sc.fulfill_b64 = b64;
      }
      sc.shared = shared; sc.tabs = tabs; sc.trim_idle_s = trim_idle;
      sc.exe = exe; sc.tier = tier == "auto" ? "protected" : tier; sc.viewport = viewport; sc.locale = locale;
      sc.lanes = lanes; sc.max_pages = max_pages; sc.recycle_mb = recycle_mb; sc.lane_mem_limit_mb = lane_mem_limit;
      sc.mcp = mcp; sc.max_sessions = max_sessions; sc.session_ttl_s = session_ttl; sc.allow_sensitive = allow_sensitive; sc.allow_private = allow_private; sc.allow_hosts = allow_hosts;
      sc.media_python = media_python; sc.media_script = media_script; sc.media_preload = media_preload;
      std::optional<Xvfb> xv;
      sc.display = display_arg;
      if (sc.display.empty()) { xv.emplace(Xvfb::start()); sc.display = xv->display(); }
      std::optional<net::EgressProxy> eg;
      if (!no_proxy) eg.emplace(allow_private, allow_hosts);
      std::fprintf(stderr, "[server] %d lanes, tier %s, display %s, proxy %s\n", sc.lanes, sc.tier.c_str(), sc.display.c_str(),
                   eg ? std::to_string(eg->port()).c_str() : "off");
      Server srv(std::move(sc), eg ? &*eg : nullptr);
      return srv.run();
    } catch (const std::exception& e) {
      std::cerr << "ERROR: " << e.what() << "\n";
      return 1;
    }
  }

  try {
    json opts;
    std::ifstream(opts_path) >> opts;
    std::optional<net::EgressProxy> egress;
    if (!no_proxy) {
      egress.emplace(allow_private, allow_hosts);
      json& pr = opts["firefox_user_prefs"];
      if (!pr.is_object()) pr = json::object();
      pr["network.proxy.type"] = 1;
      for (const char* k : {"http", "ssl"}) { pr[std::string("network.proxy.") + k] = "127.0.0.1"; pr[std::string("network.proxy.") + k + "_port"] = egress->port(); }
      pr["network.proxy.no_proxies_on"] = ""; pr["network.proxy.allow_hijacking_localhost"] = true;
      pr["network.proxy.failover_direct"] = false; pr["network.proxy.socks"] = ""; pr["network.proxy.ftp"] = "";
      std::printf("egress proxy (anti-SSRF) on 127.0.0.1:%d\n", egress->port());
    }
    if (tier == "auto") tier = host_matches(host_of(url), protected_list) ? "protected" : "lean";
    if (tier != "lean" && tier != "protected") throw std::runtime_error("--tier: use auto|lean|protected");
    if (tier == "lean") {
      json& pr = opts["firefox_user_prefs"];
      if (!pr.is_object()) pr = json::object();
      const json lp = lean_prefs();
      for (auto& [k, v] : lp.items()) pr[k] = v;
    }
    std::printf("tier: %s\n", tier.c_str());
    auto t0 = Clock::now();
    std::optional<Xvfb> xvfb;
    if (use_xvfb) {
      xvfb.emplace(Xvfb::start());
      std::printf("xvfb: display %s ready in %lld ms\n", xvfb->display().c_str(),
                  (long long)std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t0).count());
    }
    Browser br = Browser::launch(spec_from(opts, exe, profile, xvfb ? xvfb->display() : display_arg));
    if (tier == "lean") {}  // userContent.css is written before launch (below)
    Juggler jg(br.read_fd(), br.write_fd());
    Watchdog wd(br.pid(), deadline_s, mem_limit_mb);
    const std::string page_url = url;
    std::string fulfill_b64;
    if (!fulfill_html.empty()) {
      std::ifstream f(fulfill_html, std::ios::binary);
      std::string raw((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
      static const char* T = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
      for (size_t i = 0; i < raw.size(); i += 3) {
        unsigned v = (unsigned char)raw[i] << 16 | (i + 1 < raw.size() ? (unsigned char)raw[i + 1] << 8 : 0) | (i + 2 < raw.size() ? (unsigned char)raw[i + 2] : 0);
        fulfill_b64 += T[v >> 18 & 63]; fulfill_b64 += T[v >> 12 & 63];
        fulfill_b64 += i + 1 < raw.size() ? T[v >> 6 & 63] : '='; fulfill_b64 += i + 2 < raw.size() ? T[v & 63] : '=';
      }
    }
    net::Policy policy; policy.allow_private = allow_private; policy.allow_hosts = allow_hosts;
    int blocked_count = 0;
    std::string net_sid;
    jg.on_event = [&](const json& e) {
      if (debug && e["method"].get<std::string>().rfind("Network.", 0) == 0) std::cerr << "[net] " << e.dump().substr(0, 300) << "\n";
      if (e["method"] != "Network.requestWillBeSent" || !e["params"].value("isIntercepted", false)) return;
      const std::string url = e["params"].value("url", "");
      const std::string rid = e["params"].value("requestId", "");
      const std::string sess = e.value("sessionId", "");
      if (!fulfill_b64.empty() && url == page_url) {
        jg.fire("Network.fulfillInterceptedRequest", {{"requestId", rid}, {"status", 200}, {"statusText", "OK"},
                {"headers", json::array({{{"name", "Content-Type"}, {"value", "text/html; charset=utf-8"}}})}, {"base64body", fulfill_b64}}, sess);
        return;
      }
      net::Verdict v = policy.check(url);
      if (v.allow) jg.fire("Network.resumeInterceptedRequest", {{"requestId", rid}}, sess);
      else {
        ++blocked_count;
        std::fprintf(stderr, "[net] BLOCKED %s (%s)\n", url.substr(0, 120).c_str(), v.reason.c_str());
        jg.fire("Network.abortInterceptedRequest", {{"requestId", rid}, {"errorCode", "blockedbyclient"}}, sess);
      }
    };

    jg.call("Browser.enable", {{"attachToDefaultContext", false}, {"userPrefs", json::array()}});
    auto t_enable = Clock::now();
    std::printf("startup: Browser.enable answered in %lld ms (wall), tree CPU %.1f s\n",
                (long long)std::chrono::duration_cast<std::chrono::milliseconds>(t_enable - t0).count(), tree_cpu_seconds(br.pid()));
    auto info = jg.call("Browser.getInfo");
    std::printf("browser: %s\n", info.value("version", "?").c_str());

    std::string ctx = jg.call("Browser.createBrowserContext", {{"removeOnDetach", true}}).at("browserContextId");
    if (!viewport.empty()) {
      const auto x = viewport.find('x');
      jg.call("Browser.setDefaultViewport", {{"browserContextId", ctx}, {"viewport", {{"viewportSize", {{"width", std::stoi(viewport.substr(0, x))}, {"height", std::stoi(viewport.substr(x + 1))}}}, {"deviceScaleFactor", 1}}}});
    }
    if (!locale.empty()) jg.call("Browser.setLocaleOverride", {{"browserContextId", ctx}, {"locale", locale}});
    jg.call("Browser.setRequestInterception", {{"browserContextId", ctx}, {"enabled", true}});
    jg.call("Browser.newPage", {{"browserContextId", ctx}});
    json att = jg.wait_event([](const json& e) { return e["method"] == "Browser.attachedToTarget" &&
                                                        e["params"]["targetInfo"]["type"] == "page"; },
                             15000, "Browser.attachedToTarget");
    const std::string sid = att["params"]["sessionId"];

    // This Juggler has no Runtime.enable or Page.enable: frames and contexts arrive as events as soon
    // as the page is attached (they stay in the client queue until awaited).
    json fa = jg.wait_event([&](const json& e) { return e.value("sessionId", "") == sid && e["method"] == "Page.frameAttached"; },
                            10000, "Page.frameAttached");
    const std::string frame = fa["params"]["frameId"];

    // Discard what came from the initial about:blank (including its `load`), otherwise the wait
    // below matches the wrong event.
    jg.pump(300);
    jg.take_all([&](const json& e) { return e["method"] == "Page.eventFired" || e["method"] == "Page.navigationCommitted"; });
    auto t1 = Clock::now();
    if (auto v = policy.check(url); !v.allow) throw std::runtime_error("navigation blocked by the network policy: " + v.reason);
    json nav = jg.call("Page.navigate", {{"frameId", frame}, {"url", url}}, sid, 60000);
    const std::string nav_id = nav.value("navigationId", "");
    try {
    jg.wait_event([&](const json& e) { return e.value("sessionId", "") == sid && e["method"] == "Page.navigationCommitted" &&
                                              e["params"].value("navigationId", "") == nav_id; }, (blocked_count || (egress && egress->blocked())) ? 3000 : 60000, "Page.navigationCommitted");
    } catch (const JugglerTimeout&) {
      if (blocked_count || (egress && egress->blocked())) throw std::runtime_error("navigation blocked by the network policy (" + std::to_string(blocked_count + (egress ? egress->blocked() : 0)) + " request(s) blocked)");
      throw;
    }
    jg.wait_event([&](const json& e) { return e.value("sessionId", "") == sid && e["method"] == "Page.eventFired" &&
                                              e["params"]["name"] == "load"; }, 60000, "Page.eventFired(load)");
    auto t2 = Clock::now();

    // Each navigation creates new contexts and destroys the old ones. Replay the events in order to
    // keep only the live ones, and use the newest of the default world (empty name).
    std::map<std::string, std::string> live;
    std::string ultimo_padrao;
    auto refresh_ctx = [&]() -> std::string {
    jg.pump(500);
    for (const json& e : jg.take_all([&](const json& e) {
           return e.value("sessionId", "") == sid && e["method"].get<std::string>().rfind("Runtime.executionContext", 0) == 0; })) {
      const std::string m = e["method"];
      if (debug) std::cerr << "[ctx] " << e.dump().substr(0, 260) << "\n";
      if (m == "Runtime.executionContextsCleared") { live.clear(); ultimo_padrao.clear(); }
      else if (m == "Runtime.executionContextDestroyed") live.erase(e["params"].value("executionContextId", ""));
      else if (m == "Runtime.executionContextCreated" && e["params"]["auxData"].value("frameId", "") == frame) {
        const std::string id = e["params"]["executionContextId"];
        live[id] = e["params"]["auxData"].value("name", "");
        if (live[id].empty()) ultimo_padrao = id;
      }
    }
    if (ultimo_padrao.empty() || !live.count(ultimo_padrao))
      throw JugglerError("no live default execution context after navigation (" + std::to_string(live.size()) + " live)");
    return ultimo_padrao;
    };
    refresh_ctx();
    json r = jg.call("Runtime.evaluate",
                     {{"executionContextId", ultimo_padrao},
                      {"expression", expr}, {"returnByValue", true}},
                     sid);
    auto ms = [](auto a, auto b) { return std::chrono::duration_cast<std::chrono::milliseconds>(b - a).count(); };
    const json val = r.value("result", json::object()).value("value", json("?"));
    std::printf("eval: %s\n", (val.is_string() ? val.get<std::string>() : val.dump()).c_str());
    if (!dom_mode.empty()) {
      if (dom_mode != "auto" && dom_mode != "full" && dom_mode != "pruned" && dom_mode != "text") throw std::runtime_error("--dom: use auto|full|pruned|text");
      json d = jg.call("Runtime.evaluate",
                       {{"executionContextId", ultimo_padrao},
                        {"expression", std::string("(") + dom::kScript + ")(" + json(dom_mode).dump() + ")"},
                        {"returnByValue", true}}, sid).value("result", json::object()).value("value", json::object());
      if (!d.is_object()) throw std::runtime_error("DOM snapshot failed");
      std::printf("dom: requested=%s used=%s captcha=%s bytes_full=%lld bytes_out=%lld hidden_removed=%lld chars\n", dom_mode.c_str(),
                  d.value("mode", "?").c_str(), d.value("captcha", false) ? "yes" : "no", (long long)d.value("bytes_full", 0),
                  (long long)d.value("bytes_out", 0), (long long)d.value("hidden_text_removed", 0));
      if (!dom_out.empty()) std::ofstream(dom_out) << d.value("html", "");
    }
    if (wait_token > 0) {
      const auto tw0 = Clock::now();
      std::string tok;
      for (int i = 0; i < wait_token * 2 && tok.empty(); ++i) {
        json v = jg.call("Runtime.evaluate", {{"executionContextId", ultimo_padrao}, {"returnByValue", true},
            {"expression", "(()=>{const i=document.querySelector('input[name=\"cf-turnstile-response\"]');return i&&i.value||''})()"}}, sid)
            .value("result", json::object()).value("value", json(""));
        if (v.is_string()) tok = v.get<std::string>();
        if (tok.empty()) jg.pump(500);
      }
      std::printf("token: len=%zu %lld ms after load (load took %lld ms after navigate)\n", tok.size(),
                  (long long)std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - tw0).count(),
                  (long long)std::chrono::duration_cast<std::chrono::milliseconds>(t2 - t1).count());
      if (!token_out.empty()) std::ofstream(token_out) << tok;
    }
    if (!acts.empty()) {
      auto ev = [&](const std::string& expr) {
        return jg.call("Runtime.evaluate", {{"executionContextId", ultimo_padrao}, {"expression", expr}, {"returnByValue", true}}, sid)
            .value("result", json::object()).value("value", json());
      };
      auto snap = [&]() { return ev(std::string("(") + dom::kScript + ")(\"text\")"); };
      json s = snap();
      for (const std::string& act : acts) {
        const auto colon = act.find(':');
        const std::string verb = act.substr(0, colon), rest = act.substr(colon + 1);
        const auto eq = rest.find('=');
        const int n = std::stoi(rest.substr(0, eq));
        if (!s.is_object() || n < 1 || n > (int)s["paths"].size()) throw std::runtime_error("no such element: " + std::to_string(n));
        const std::string path = s["paths"][n - 1];
        json pos = ev("((p)=>{const e=document.querySelector(p); if(!e) return null; e.scrollIntoView({block:'center',inline:'center'});"
                      "const r=e.getBoundingClientRect(); return {x:r.x+r.width/2, y:r.y+r.height/2};})(" + json(path).dump() + ")");
        if (!pos.is_object()) throw std::runtime_error("element " + std::to_string(n) + " is gone from the page");
        auto mouse = [&](const char* type, int cc, int btns) {
          jg.call("Page.dispatchMouseEvent", {{"type", type}, {"button", 0}, {"x", pos["x"]}, {"y", pos["y"]}, {"buttons", btns}, {"modifiers", 0}, {"clickCount", cc}}, sid);
        };
        mouse("mousemove", 0, 0); mouse("mousedown", 1, 1); mouse("mouseup", 1, 0);
        if (verb == "type") jg.call("Page.insertText", {{"text", rest.substr(eq + 1)}}, sid);
        else if (verb != "click") throw std::runtime_error("unknown action: " + verb);
        std::printf("action: %s element %d (%s)\n", verb.c_str(), n, path.c_str());
        jg.pump(800);
        refresh_ctx();  // the action may have navigated
        s = snap();
      }
      if (s.is_object()) std::printf("--- page after actions ---\n%s\n", s.value("html", "").c_str());
    }
    std::printf("times: launch+enable=%lld ms, navigation=%lld ms\n", (long long)ms(t0, t1), (long long)ms(t1, t2));

    if (tier == "lean") {
      json c = jg.call("Runtime.evaluate", {{"executionContextId", ultimo_padrao},
          {"expression", std::string("(") + dom::kScript + ")('text').captcha"}, {"returnByValue", true}}, sid)
          .value("result", json::object()).value("value", json());
      if (c.is_boolean() && c.get<bool>()) std::printf("WARNING: captcha/challenge detected in lean tier -> reopen with --tier protected\n");
    }
    const double cpu0 = tree_cpu_seconds(br.pid());
    std::this_thread::sleep_for(std::chrono::seconds(hold > 0 ? hold : 6));
    std::printf("cpu_ocioso: %.1f%% (de 1 core, %d s)\n", (tree_cpu_seconds(br.pid()) - cpu0) / (hold > 0 ? hold : 6) * 100.0, hold > 0 ? hold : 6);
    report_memory(br.pid());
    jg.call("Browser.removeBrowserContext", {{"browserContextId", ctx}}, "", 10000);
    std::printf("net: %d blocked (interception) + %d (proxy) | watchdog: %d content processes killed\n", blocked_count, egress ? egress->blocked() : 0, wd.killed_content());
    std::printf("done\n");
  } catch (const std::exception& e) {
    std::cerr << "ERROR: " << e.what() << "\n";
    return 1;
  }
  return 0;
}
