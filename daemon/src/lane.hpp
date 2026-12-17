// SPDX-License-Identifier: Apache-2.0
#pragma once
// Lane: a browser (process tree) with its own Juggler client, or a channel of a shared one.
// Each read runs in an isolated context (fresh cookies/storage) that is destroyed afterwards.
// A lane is used by ONE thread at a time (its creator): the browser's PDEATHSIG is tied to the
// thread that forked, so the same thread creates, uses and destroys the lane.
#include <algorithm>
#include <climits>
#include <functional>
#include <future>
#include <map>
#include <thread>
#include <memory>
#include <tuple>
#include <unordered_set>

#include "blocks.hpp"
#include "digest.hpp"
#include "dom.hpp"
#include "juggler.hpp"
#include "launch.hpp"
#include "media.hpp"
#include "net.hpp"
#include "pdf.hpp"
#include "spider.hpp"
#include "proc.hpp"
#include "watchdog.hpp"

namespace foxlane {

struct LaneCfg {
  json opts;  // launcher output (executable_path, env, firefox_user_prefs)
  std::string exe, display, tier = "protected", viewport, locale;
  bool allow_private = false;
  std::vector<std::string> allow_hosts;
  int proxy_port = 0;
  std::function<int()> proxy_blocked;
  int mem_limit_mb = 0;
  digest::Cache* cache = nullptr;  // page cache (page_id), shared between lanes
  bool allow_sensitive = false;    // allows typing in password fields and clicking pay/buy/delete
  std::string fulfill_url, fulfill_b64;  // TEST: answer this URL with a local HTML file (synthetic captcha)
  json identity;                   // per-context identity (init_script + context_options); null = the browser's own
};

struct ReadReq {
  std::string url, mode = "auto", query;  // mode: auto|full|pruned|text|md|digest
  int timeout_s = 45;
  int max_chars = 0;  // 0 = no limit
  bool keep = false;  // keep context+page open as a session (view md|digest)
  int challenge_wait_s = 20;  // wait for a Cloudflare challenge to resolve by itself (0 = do not wait)
  int settle_ms = 500;        // DOM quiet window before reading (0 = read right after load)
  bool light = false;         // skip screenshot and page analysis (batch and find reads)
};

class SharedBrowser;

class Lane {
 public:
  // Lane with its own browser.
  explicit Lane(LaneCfg cfg)
      : cfg_(std::move(cfg)), own_(std::make_unique<Browser>(Browser::launch(prepare(cfg_)))), jg_(std::make_unique<Juggler>(own_->read_fd(), own_->write_fd())),
        wd_(std::make_unique<Watchdog>(own_->pid(), 0, cfg_.mem_limit_mb, false)) {
    attach();
    jg_->call("Browser.enable", {{"attachToDefaultContext", false}, {"userPrefs", json::array()}});
    version_ = jg_->call("Browser.getInfo").value("version", "?");
  }
  // Lane as a channel of a shared browser (its own contexts).
  Lane(LaneCfg cfg, std::shared_ptr<SharedBrowser> shared);
  // In a shared browser the session context does not die with the lane: close it here.
  ~Lane() { if (shared_ && alive()) close_session(); }
  friend class SharedBrowser;

  const std::string& version() const { return version_; }
  int pages() const { return pages_; }
  bool broken() { return broken_ || !alive(); }
  bool stale() const;  // the shared browser was retired or died
  SharedBrowser* shared() { return shared_.get(); }
  // Asks the browser to drop caches and surfaces (affects the whole process).
  void trim() {
    try { jg_->call("Browser.trimMemory", json::object(), "", 10000); }
    catch (const std::exception& e) { std::fprintf(stderr, "[lane] trim failed: %s\n", e.what()); }
  }

  // Total PSS of the tree (MB). Cheap enough to run between reads.
  double mem_mb() const {
    double t = 0;
    if (own_) for (pid_t p : descendants(own_->pid())) t += smaps_rollup(p).pss_mb;  // shared: measured by the pool
    return t;
  }

  // Never throws: errors come back as {"error":{"code","message"}}. A browser failure marks the lane
  // as broken (the server recycles it).
  json read(const ReadReq& rq) {
    const auto t0 = Clock::now();
    auto ms = [](Clock::time_point a, Clock::time_point b) { return (long long)std::chrono::duration_cast<std::chrono::milliseconds>(b - a).count(); };
    auto err = [&](const char* code, const std::string& msg) { return json{{"error", {{"code", code}, {"message", msg}}}, {"requested_url", rq.url}}; };
    if (rq.keep && rq.mode != "md" && rq.mode != "digest") return err("bad_request", "a session requires view=md|digest");
    if (sess_.active) return err("lane_busy", "lane has an open session");
    if (rq.mode != "auto" && rq.mode != "full" && rq.mode != "pruned" && rq.mode != "text" && rq.mode != "md" && rq.mode != "digest" && rq.mode != "media") return err("bad_request", "view: use raw|dom|text|md|digest|media");
    if (auto v = policy_.check(rq.url); !v.allow) return err("blocked_by_policy", v.reason);
    const auto deadline = t0 + std::chrono::seconds(rq.timeout_s);
    auto left = [&](int cap = INT_MAX) {
      const auto l = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now()).count();
      if (l <= 0) throw JugglerTimeout("read deadline exceeded");
      return static_cast<int>(std::min<long long>(l, cap));
    };

    ++pages_;
    jg_->clear_events();
    blocked_ = 0;
    req_nav_.clear();
    nav_meta_.clear();
    xhr_.clear();
    xhr_order_.clear();
    last_meta_ = json::object();
    live_.clear();
    current_.clear();
    const int proxy_blocked0 = cfg_.proxy_blocked ? cfg_.proxy_blocked() : 0;
    std::string ctx;
    json out;
    try {
      ctx = jg_->call("Browser.createBrowserContext", {{"removeOnDetach", true}}, "", left(10000)).at("browserContextId");
      jg_->own_context(ctx);
      if (cfg_.identity.is_object()) apply_identity(ctx, left(10000));
      else if (!cfg_.viewport.empty()) {
        const auto x = cfg_.viewport.find('x');
        jg_->call("Browser.setDefaultViewport", {{"browserContextId", ctx}, {"viewport", {{"viewportSize", {{"width", std::stoi(cfg_.viewport.substr(0, x))}, {"height", std::stoi(cfg_.viewport.substr(x + 1))}}}, {"deviceScaleFactor", 1}}}}, "", left(10000));
      }
      if (!cfg_.identity.is_object() && !cfg_.locale.empty()) jg_->call("Browser.setLocaleOverride", {{"browserContextId", ctx}, {"locale", cfg_.locale}}, "", left(10000));
      jg_->call("Browser.setRequestInterception", {{"browserContextId", ctx}, {"enabled", true}}, "", left(10000));
      jg_->call("Browser.newPage", {{"browserContextId", ctx}}, "", left(15000));
      json att = jg_->wait_event([](const json& e) { return e["method"] == "Browser.attachedToTarget" && e["params"]["targetInfo"]["type"] == "page"; },
                                left(15000), "Browser.attachedToTarget");
      const std::string sid = att["params"]["sessionId"];
      json fa = jg_->wait_event([&](const json& e) { return e.value("sessionId", "") == sid && e["method"] == "Page.frameAttached"; }, left(10000), "Page.frameAttached");
      const std::string frame = fa["params"]["frameId"];
      // Events of the initial about:blank must not be confused with those of the navigation.
      jg_->take_all([&](const json& e) { return e["method"] == "Page.eventFired" || e["method"] == "Page.navigationCommitted"; });

      const auto t_nav = Clock::now();
      json nav = jg_->call("Page.navigate", {{"frameId", frame}, {"url", rq.url}}, sid, left());
      const std::string nav_id = nav.value("navigationId", "");
      for (;;) {  // wait for commit in slices: if the network blocks it, fail early instead of waiting the whole deadline
        try {
          jg_->wait_event([&](const json& e) { return e.value("sessionId", "") == sid && e["method"] == "Page.navigationCommitted" &&
                                                     e["params"].value("navigationId", "") == nav_id; }, left(500), "Page.navigationCommitted");
          break;
        } catch (const JugglerTimeout&) {
          if (blocked_ || (cfg_.proxy_blocked && cfg_.proxy_blocked() > proxy_blocked0)) {
            cleanup(ctx);
            return err("blocked_by_policy", "navigation blocked by the network policy");
          }
          left();  // throws if the deadline is over
        }
      }
      // Whatever arrived before commit belongs to the previous document.
      jg_->take_all([&](const json& e) { return e.value("sessionId", "") == sid && e["method"] == "Page.eventFired"; });
      // "Page finished": the load event, or DOMContentLoaded plus a grace period. A resource that never
      // arrives must not lose a page whose text is already there.
      std::string ready = "load";
      bool dom_ready = false;
      Clock::time_point dom_at;
      long long dom_ms = -1;
      for (;;) {
        try {
          json ev = jg_->wait_event([&](const json& e) {
                      return e.value("sessionId", "") == sid && e["method"] == "Page.eventFired" &&
                             (e["params"]["name"] == "load" || e["params"]["name"] == "DOMContentLoaded"); }, left(250), "Page.eventFired");
          if (ev["params"]["name"] == "load") break;
          dom_ready = true; dom_at = Clock::now(); dom_ms = ms(t_nav, dom_at);
        } catch (const JugglerTimeout&) {
          const bool out = Clock::now() > deadline - std::chrono::milliseconds(2500);  // keep time to read what is there
          // Images, ads and trackers can hold `load` for many seconds. With the DOM parsed and no XHR/fetch
          // in flight, 1.5 s is enough; the settle wait below still catches content rendered by scripts.
          const auto since = Clock::now() - dom_at;
          const bool quiet = since > std::chrono::milliseconds(1500) &&
                             std::none_of(xhr_.begin(), xhr_.end(), [](const auto& x) { return !x.second.value("done", false); });
          if (dom_ready && (out || quiet || since > std::chrono::seconds(5))) { ready = "dom_only"; break; }
          if (out) { ready = "deadline"; break; }
        }
      }
      const auto t_load = Clock::now();

      std::string exec_ctx = pick_ctx(sid, frame, left(5000));
      auto eval = [&](const std::string& expr, int cap) {
        json r;
        // A page may reload or redirect itself after load; the old execution context is then gone.
        for (int attempt = 0;; ++attempt) {
          try {
            r = jg_->call("Runtime.evaluate", {{"executionContextId", exec_ctx}, {"expression", expr}, {"returnByValue", true}}, sid, left(cap));
            break;
          } catch (const JugglerTimeout&) { throw; }
          catch (const JugglerError& e) {
            const std::string why = e.what();
            if (attempt >= 3 || (why.find("context was destroyed") == std::string::npos && why.find("Failed to find execution context") == std::string::npos)) throw;
            jg_->pump(700);
            exec_ctx = pick_ctx(sid, frame, left(5000));
          }
        }
        if (r.contains("exceptionDetails")) throw JugglerError("JS exception in the page: " + r["exceptionDetails"].dump().substr(0, 500));
        return r.value("result", json::object()).value("value", json());
      };
      // A script that never yields blocks every evaluation: report it as such, not as a generic timeout.
      auto responds = [&]() { try { eval("1", 1500); return true; } catch (const JugglerTimeout&) { return false; } };
      auto hung = [&]() {
        broken_ = true;
        cleanup(ctx);
        return err("page_unresponsive", "the page's script never yields (busy loop); nothing could be read");
      };
      if (!responds()) return hung();
      // Late content: wait until the DOM has been quiet for settle_ms (bounded). A timer that fires after
      // the quiet window cannot be predicted; the caller raises settle_ms for such pages.
      if (rq.settle_ms > 0) {
        const std::string q = std::to_string(rq.settle_ms), cap = std::to_string(std::max(rq.settle_ms, 3000));
        try {
          eval("new Promise(r=>{const d=()=>{o.disconnect();clearTimeout(t);clearTimeout(c);r(1)};let t=setTimeout(d," + q + ");const c=setTimeout(d," + cap +
               ");const o=new MutationObserver(()=>{clearTimeout(t);t=setTimeout(d," + q + ")});o.observe(document,{subtree:true,childList:true,characterData:true})})",
               std::max(rq.settle_ms, 3000) + 1000);
        } catch (const JugglerTimeout&) {
          if (!responds()) return hung();  // the script started looping after load
          ready = "unsettled";
        }
      }
      json meta = eval("({title: document.title, url: location.href})", 5000);
      // Cloudflare ladder, step 3: an interstitial ("Just a moment...") resolves by itself in a legitimate
      // browser; wait without touching the page and read again when the title changes.
      json challenge = {{"detected", false}};
      auto is_chal_title = [](std::string t) {
        std::transform(t.begin(), t.end(), t.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        for (const char* k : {"just a moment", "attention required", "verifying you are human", "checking your browser", "um momento", "security check", "access denied", "verificacao de seguranca", "verificação de segurança"})
          if (t.find(k) != std::string::npos) return true;
        return false;
      };
      auto cur_nm = [&]() { auto it = nav_meta_.find(nav_id); return it != nav_meta_.end() ? it->second : json::object(); };
      if (rq.challenge_wait_s > 0 && ((meta.is_object() && is_chal_title(meta.value("title", ""))) || cur_nm().value("cf_mitigated", "") == "challenge")) {
        const auto tc = Clock::now();
        const auto until = std::min(deadline, tc + std::chrono::seconds(rq.challenge_wait_s));
        bool resolved = false;
        while (Clock::now() < until) {
          jg_->pump(500);
          try {
            exec_ctx = pick_ctx(sid, frame, 1500);
            json st = eval("({t: document.title, rs: document.readyState})", 3000);
            // Resolved only if the title left the list AND the latest response is no longer a challenge
            // (a challenge page with an unknown title must not count as resolved).
            if (st.is_object() && !is_chal_title(st.value("t", "")) && st.value("rs", "") == "complete" &&
                last_meta_.value("cf_mitigated", "") != "challenge") { resolved = true; break; }
          } catch (const JugglerTimeout&) { throw; }
          catch (const JugglerError&) { /* contexto trocou no meio da navegacao do desafio: tenta de novo */ }
        }
        challenge = {{"detected", true}, {"resolved", resolved}, {"waited_ms", ms(tc, Clock::now())}};
        if (resolved) {
          exec_ctx = pick_ctx(sid, frame, left(5000));
          meta = eval("({title: document.title, url: location.href})", 5000);
        }
      }
      const bool blocks_view = rq.mode == "md" || rq.mode == "digest";
      json d = rq.mode == "media" ? eval(std::string("(") + media::kMedia + ")(" + std::to_string(rq.max_chars > 0 ? rq.max_chars : 8000) + "," + json(rq.query).dump() + ")", 15000)
               : blocks_view && eval("document.contentType", 2000) == "application/pdf" ? eval(std::string("(") + pdf::kPdf + ")()", 30000)
               : blocks_view ? eval(std::string("(") + dom::kBlocks + ")()", 30000)
                           : eval(std::string("(") + dom::kScript + ")(" + json(rq.mode).dump() + ")", 20000);
      if (!d.is_object()) throw JugglerError("DOM snapshot failed");
      const auto t_snap = Clock::now();

      std::string content = d.value("html", "");
      bool truncated = false;
      std::string page_id;
      int blocks_total = 0, blocks_shown = 0, sections = 0;
      if (blocks_view) {
        auto pg = digest::build(d);
        capture_parts(*pg, sid, eval, left, rq.light);
        digest::RenderReq rr; rr.view = rq.mode; rr.query = rq.query; rr.max_chars = rq.max_chars > 0 ? rq.max_chars : 3200;  // a preview; the rest is opened on demand
        rr.refs = rq.keep;
        if (rq.keep) { sess_ = Session{}; sess_.active = true; sess_.ctx = ctx; sess_.sid = sid; sess_.frame = frame; sess_.exec_ctx = exec_ctx; sess_.page = pg; sess_.last = Clock::now(); }
        digest::Rendered r = digest::render(*pg, rr);
        content = r.text; blocks_total = r.blocks_total; blocks_shown = r.blocks_shown; sections = static_cast<int>(pg->sections.size());
        truncated = blocks_shown < blocks_total;
        if (cfg_.cache) { page_id = cfg_.cache->put(pg); content += spider::index_line(*pg); }
      } else if (rq.max_chars > 0 && (int)content.size() > rq.max_chars) {
        size_t cut = content.rfind('\n', (size_t)rq.max_chars);
        if (cut == std::string::npos || cut < (size_t)rq.max_chars / 2) cut = (size_t)rq.max_chars;
        while (cut > 0 && (static_cast<unsigned char>(content[cut]) & 0xC0) == 0x80) --cut;  // do not cut a UTF-8 character in half
        content.resize(cut);
        truncated = true;
      }
      json nm = last_meta_.empty() ? cur_nm() : last_meta_;  // latest navigation (after a challenge, the real page's)
      out = {{"url", meta.is_object() ? meta.value("url", rq.url) : rq.url},
             {"requested_url", rq.url},
             {"status", nm.value("status", 0)},
             {"title", meta.is_object() ? meta.value("title", "") : ""},
             {"mode", d.value("mode", rq.mode)},
             {"captcha", d.value("captcha", false)},
             {"cf_mitigated", nm.value("cf_mitigated", "")},
             {"server", nm.value("server", "")},
             {"challenge", challenge},
             {"ready", ready},
             {"content", content},
             {"truncated", truncated},
             {"page_id", page_id}, {"blocks_total", blocks_total}, {"blocks_shown", blocks_shown}, {"sections", sections},
             {"elements", d.contains("paths") && d["paths"].is_array() ? (int)d["paths"].size() : 0},
             {"bytes_full", d.value("bytes_full", 0)},
             {"bytes_out", blocks_view ? (long)content.size() : d.value("bytes_out", 0L)},
             {"hidden_text_removed", d.value("hidden_text_removed", 0)},
             {"timings_ms", {{"dom", dom_ms}, {"nav_to_load", ms(t_nav, t_load)}, {"snapshot", ms(t_load, t_snap)}, {"total", ms(t0, Clock::now())}}}};
    } catch (const JugglerTimeout& e) {
      broken_ = true;  // page hung: no guarantee about the lane's state
      sess_ = Session{};
      cleanup(ctx);
      return err("timeout", e.what());
    } catch (const std::exception& e) {
      broken_ = true;
      sess_ = Session{};
      cleanup(ctx);
      return err("browser_error", e.what());
    }
    if (!sess_.active) cleanup(ctx);  // with a session, the context stays open until close_session()
    return out;
  }

  // ---------------- sessions (context + page pinned to this lane) ----------------
  bool has_session() const { return sess_.active; }
  Clock::time_point session_last() const { return sess_.last; }
  void close_session() {
    if (!sess_.active) return;
    const std::string c = sess_.ctx;
    sess_ = Session{};
    cleanup(c);
  }

  // Runs up to 10 actions in the session and returns the resulting state (diff of what changed, or the
  // new page if it navigated). ACTION errors (unknown ref, policy) do not break the lane: they come back
  // in the log and execution stops there. Never throws.
  json act(const json& req) {
    const auto t0 = Clock::now();
    auto ms = [](Clock::time_point a, Clock::time_point b) { return (long long)std::chrono::duration_cast<std::chrono::milliseconds>(b - a).count(); };
    auto err = [&](const char* code, const std::string& msg) { return json{{"error", {{"code", code}, {"message", msg}}}}; };
    if (!sess_.active) return err("no_session", "session does not exist or has expired");
    const json acts = req.value("actions", json::array());
    if (!acts.is_array() || acts.empty() || acts.size() > 10) return err("bad_request", "actions: a list of 1 to 10 actions");
    if (sess_.steps + static_cast<int>(acts.size()) > 80) return err("step_budget", "limit of 80 steps per session; open another session");
    const std::string view = req.value("view", "digest");
    if (view != "digest" && view != "md") return err("bad_request", "view: use digest|md");
    const int timeout_s = std::clamp(req.value("timeout_s", 30), 1, 120);
    const auto deadline = t0 + std::chrono::seconds(timeout_s);
    auto left = [&](int cap = INT_MAX) {
      const auto l = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now()).count();
      if (l <= 0) throw JugglerTimeout("action deadline exceeded");
      return static_cast<int>(std::min<long long>(l, cap));
    };
    sess_.last = Clock::now();
    blocked_ = 0;
    const int pb0 = cfg_.proxy_blocked ? cfg_.proxy_blocked() : 0;
    jg_->take_all([&](const json& e) { const std::string m = e["method"]; return m == "Page.eventFired" || m == "Page.navigationCommitted" || m == "Page.navigationStarted"; });
    auto strip_hash = [](std::string u) { const auto p = u.find('#'); return p == std::string::npos ? u : u.substr(0, p); };
    const std::string url_before = sess_.page ? strip_hash(sess_.page->url) : "";
    json log = json::array();
    bool timed_out = false;
    try {
      for (const json& a : acts) {
        json entry = {{"do", a.value("do", "")}};
        if (a.contains("ref")) entry["ref"] = a["ref"];
        if (a.contains("text")) entry["text"] = a["text"];
        try { do_action(a, entry, left, pb0); entry["ok"] = true; }
        catch (const ActErr& e) { entry["ok"] = false; entry["error"] = e.what(); log.push_back(entry); break; }
        catch (const JugglerTimeout& e) {
          entry["ok"] = false; entry["error"] = std::string("timed out (") + e.what() + "); the session stays open";
          log.push_back(entry); timed_out = true; break;
        }
        log.push_back(entry);
      }
      sess_.steps += static_cast<int>(log.size());
      if (timed_out) sess_.exec_ctx = pick_ctx(sess_.sid, sess_.frame, 5000);
      json d = ev_sess(std::string("(") + dom::kBlocks + ")()", 15000);  // own deadline: the actions' one may be over
      if (!d.is_object()) throw JugglerError("DOM snapshot failed");
      auto pg = digest::build(d);
      const bool navigated = strip_hash(pg->url) != url_before;
      digest::RenderReq rr;
      rr.view = view; rr.query = req.value("query", ""); rr.refs = true; rr.max_links = 8;
      rr.max_chars = std::clamp(req.value("max_chars", 6000), 400, 400000);
      std::vector<char> mask;
      if (!navigated && req.value("diff", true) && sess_.page) {
        std::unordered_set<std::string> before;
        for (const digest::Block& b : sess_.page->blocks) before.insert(b.text);
        bool any_main = false; for (const digest::Block& b : pg->blocks) if (b.main && !b.boil) { any_main = true; break; }
        mask.assign(pg->blocks.size(), 0);
        int changed = 0;
        for (size_t i = 0; i < pg->blocks.size(); ++i) {
          const digest::Block& b = pg->blocks[i];
          if (b.boil || (any_main && !b.main) || b.kind == 'h') continue;
          if (!before.count(b.text)) { mask[i] = 1; ++changed; }
        }
        rr.only = &mask; rr.no_map = true; rr.view = "md";
        rr.note = changed ? "changes: " + std::to_string(changed) + " new/changed block(s) since the last read (diff mode)"
                          : "(no visible content changes since the last read)";
      } else if (navigated) {
        rr.note = "navigated to another page";
      }
      digest::Rendered r = digest::render(*pg, rr);
      std::string acts_txt = "actions:\n";
      int k = 0;
      for (const json& e : log) {
        acts_txt += "  " + std::to_string(++k) + ". " + e.value("do", "?") + (e.contains("ref") ? " " + e["ref"].dump() : "") + (e.contains("text") ? " " + e["text"].dump() : "") +
                    (e.value("ok", false) ? " ok" : " ERROR: " + e.value("error", "?")) + (e.contains("note") ? " (" + e.value("note", "") + ")" : "") + "\n";
      }
      const std::string content = acts_txt + "\n" + r.text;
      sess_.page = pg;
      sess_.last = Clock::now();
      const std::string page_id = cfg_.cache ? cfg_.cache->put(pg) : "";
      json nm = last_meta_;
      json out = {{"url", pg->url}, {"status", nm.value("status", 0)}, {"title", pg->title}, {"mode", rr.view}, {"captcha", pg->captcha},
                  {"cf_mitigated", nm.value("cf_mitigated", "")}, {"content", content}, {"truncated", r.blocks_shown < r.blocks_total && mask.empty()},
                  {"page_id", page_id}, {"blocks_total", r.blocks_total}, {"blocks_shown", r.blocks_shown}, {"sections", static_cast<int>(pg->sections.size())},
                  {"actions", log}, {"navigated", navigated}, {"session_steps", sess_.steps},
                  {"timings_ms", {{"total", ms(t0, Clock::now())}}}};
      bool failed = false; for (const json& e : log) if (!e.value("ok", false)) failed = true;
      out["actions_ok"] = !failed;
      return out;
    } catch (const JugglerTimeout& e) {
      broken_ = true;
      return err("timeout", std::string(e.what()) + " (the session was closed; open another with web_read keep_session=true)");
    } catch (const std::exception& e) {
      broken_ = true;
      return err("browser_error", std::string(e.what()) + " (the session was closed; open another with web_read keep_session=true)");
    }
  }

 private:
  struct ActErr : std::runtime_error { using std::runtime_error::runtime_error; };
  struct Session {
    bool active = false;
    std::string ctx, sid, frame, exec_ctx;
    std::shared_ptr<digest::Page> page;
    int steps = 0;
    Clock::time_point last = Clock::now();
  };

  json ev_sess(const std::string& expr, int timeout_ms) {
    json r = jg_->call("Runtime.evaluate", {{"executionContextId", sess_.exec_ctx}, {"expression", expr}, {"returnByValue", true}}, sess_.sid, timeout_ms);
    if (r.contains("exceptionDetails")) throw JugglerError("JS exception in the page: " + r["exceptionDetails"].dump().substr(0, 500));
    return r.value("result", json::object()).value("value", json());
  }

  static std::string lower_s(std::string s) { std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); }); return s; }

  int resolve_elem(const json& a) {
    const auto& els = sess_.page->elems;
    if (a.contains("ref")) {
      std::string r = a["ref"].is_string() ? a["ref"].get<std::string>() : "e" + a["ref"].dump();
      int i = -1;
      try { if (r.size() >= 2 && r[0] == 'e') i = std::stoi(r.substr(1)); } catch (...) { i = -1; }
      if (i < 0) throw ActErr("invalid ref (use eN, such as 'e12')");
      if (i >= static_cast<int>(els.size())) throw ActErr("unknown ref: " + r + " (refs change with every response: use the latest)");
      return i;
    }
    if (a.contains("text") && a["text"].is_string()) {
      const std::string t = lower_s(a["text"].get<std::string>());
      int best = -1, bs = 0, hits = 0;
      for (size_t i = 0; i < els.size(); ++i) {
        if (els[i].disabled) continue;
        const std::string n = lower_s(els[i].name + " " + els[i].placeholder);
        int sc = lower_s(els[i].name) == t ? 3 : (lower_s(els[i].name).rfind(t, 0) == 0 ? 2 : (n.find(t) != std::string::npos ? 1 : 0));
        if (!sc) continue;
        ++hits;
        if (els[i].boil) sc = sc * 10 - 5; else sc = sc * 10;
        if (sc > bs) { bs = sc; best = static_cast<int>(i); }
      }
      if (best < 0) throw ActErr("no control/link with the text '" + a["text"].get<std::string>() + "'");
      return best;
    }
    throw ActErr("provide 'ref' or 'text'");
  }

  struct Pos { double x, y; bool covered; };
  Pos locate(const digest::Elem& e) {
    json r = ev_sess("((p,tag)=>{const e=document.querySelector(p); if(!e) return {ok:false,why:'the element is gone from the page'};"
                     "if(e.tagName.toLowerCase()!==tag) return {ok:false,why:'the page changed: the ref no longer points to the same element'};"
                     "e.scrollIntoView({block:'center',inline:'center'}); const b=e.getBoundingClientRect();"
                     "if(b.width===0&&b.height===0) return {ok:false,why:'element has no visible area'};"
                     "const x=b.x+b.width/2,y=b.y+b.height/2,t=document.elementFromPoint(x,y);"
                     "return {ok:true,x:x,y:y,covered:!(t&&(t===e||e.contains(t)||t.contains(e)))};})(" + json(e.path).dump() + "," + json(e.tag).dump() + ")", 8000);
    if (!r.is_object() || !r.value("ok", false)) throw ActErr(r.is_object() ? r.value("why", "failed to locate") : "failed to locate");
    return {r.value("x", 0.0), r.value("y", 0.0), r.value("covered", false)};
  }

  void mouse_click(const Pos& p) {
    for (auto [type, cc, btns] : {std::tuple<const char*, int, int>{"mousemove", 0, 0}, {"mousedown", 1, 1}, {"mouseup", 1, 0}})
      jg_->call("Page.dispatchMouseEvent", {{"type", type}, {"button", 0}, {"x", p.x}, {"y", p.y}, {"buttons", btns}, {"modifiers", 0}, {"clickCount", cc}}, sess_.sid, 8000);
  }

  void press_key(const std::string& key) {
    struct K { const char* name; int code; const char* codeName; const char* text; };
    static const K keys[] = {{"Enter", 13, "Enter", ""}  /* Firefox handles Enter itself: with text="\r" the event becomes text insertion */, {"Tab", 9, "Tab", ""}, {"Escape", 27, "Escape", ""}, {"Backspace", 8, "Backspace", ""}, {"Delete", 46, "Delete", ""},
                             {"ArrowDown", 40, "ArrowDown", ""}, {"ArrowUp", 38, "ArrowUp", ""}, {"ArrowLeft", 37, "ArrowLeft", ""}, {"ArrowRight", 39, "ArrowRight", ""},
                             {"PageDown", 34, "PageDown", ""}, {"PageUp", 33, "PageUp", ""}, {"Home", 36, "Home", ""}, {"End", 35, "End", ""}, {"Space", 32, "Space", " "}};
    for (const K& k : keys) if (key == k.name) {
      json base = {{"key", key == "Space" ? " " : key}, {"keyCode", k.code}, {"code", k.codeName}, {"location", 0}, {"repeat", false}};
      json down = base; down["type"] = "keydown"; if (k.text[0]) down["text"] = k.text;
      json up = base; up["type"] = "keyup";
      jg_->call("Page.dispatchKeyEvent", down, sess_.sid, 8000);
      jg_->call("Page.dispatchKeyEvent", up, sess_.sid, 8000);
      return;
    }
    throw ActErr("unsupported key: " + key + " (Enter, Tab, Escape, Backspace, Delete, Arrow*, PageUp/Down, Home, End, Space)");
  }

  // Waits for an action's effect: if it started a navigation, wait for commit and load; otherwise just
  // give the page's JS a moment. Fails early if the network blocked the navigation.
  template <class L>
  void settle(bool expect_nav, L&& left, int pb0) {
    const auto win = Clock::now() + std::chrono::milliseconds(expect_nav ? 900 : 200);
    bool nav = false;
    while (Clock::now() < win && !nav) {
      jg_->pump(100);
      if (!jg_->take_all([&](const json& e) { const std::string m = e["method"]; return e.value("sessionId", "") == sess_.sid && (m == "Page.navigationStarted" || m == "Page.navigationCommitted"); }).empty()) nav = true;
    }
    if (nav) {
      const auto load_until = Clock::now() + std::chrono::seconds(12);  // a load that never arrives must not eat the whole deadline
      for (;;) {  // wait for load in slices (commit may already have arrived)
        try {
          jg_->wait_event([&](const json& e) { return e.value("sessionId", "") == sess_.sid && e["method"] == "Page.eventFired" && e["params"]["name"] == "load"; }, left(500), "load");
          break;
        } catch (const JugglerTimeout&) {
          if (blocked_ || (cfg_.proxy_blocked && cfg_.proxy_blocked() > pb0)) throw ActErr("navigation blocked by the network policy");
          left();
          if (Clock::now() > load_until) break;
        }
      }
    }
    sess_.exec_ctx = pick_ctx(sess_.sid, sess_.frame, left(5000));
  }

  template <class L>
  void do_action(const json& a, json& entry, L&& left, int pb0) {
    const std::string verb = a.value("do", "");
    if (verb == "click" || verb == "type" || verb == "select") {
      const int i = resolve_elem(a);
      const digest::Elem e = sess_.page->elems[static_cast<size_t>(i)];
      entry["ref"] = "e" + std::to_string(i); entry["target"] = e.tag + (e.name.empty() ? "" : " \"" + e.name.substr(0, 40) + "\"");
      if (!cfg_.allow_sensitive) {
        if (verb == "type" && e.type == "password") throw ActErr("blocked by policy: password field (use --allow-sensitive to allow)");
        if (verb == "click") {
          const std::string n = lower_s(e.name);
          for (const char* w : {"pay now", "buy now", "purchase", "place order", "checkout", "confirm payment", "delete account", "delete", "comprar", "pagar", "finalizar compra", "excluir", "apagar conta"})
            if (n.find(w) != std::string::npos) throw ActErr(std::string("blocked by policy: sensitive action ('") + w + "')");
        }
      }
      if (e.disabled) throw ActErr("element is disabled");
      if (verb == "select") {
        const std::string val = a.value("value", "");
        json r = ev_sess("((p,v)=>{const e=document.querySelector(p); if(!e||e.tagName!=='SELECT') return 'not a select element'; const o=[...e.options].find(o=>o.value===v||o.text.trim().toLowerCase()===v.toLowerCase());"
                         "if(!o) return 'option not found'; e.value=o.value; e.dispatchEvent(new Event('input',{bubbles:true})); e.dispatchEvent(new Event('change',{bubbles:true})); return 'ok';})(" +
                         json(e.path).dump() + "," + json(val).dump() + ")", left(8000));
        if (r != "ok") throw ActErr(r.is_string() ? r.get<std::string>() : "select failed");
        settle(false, left, pb0);
        return;
      }
      const Pos pos = locate(e);
      if (pos.covered) entry["note"] = "the element seems covered by another (modal/overlay?)";
      mouse_click(pos);
      if (verb == "type") {
        if (a.value("clear", true)) ev_sess("((p)=>{const e=document.querySelector(p); if(e&&e.select) e.select(); else document.execCommand('selectAll');})(" + json(e.path).dump() + ")", left(5000));
        std::string text = a.value("value", "");
        if (text.size() > 4000) text.resize(4000);
        if (!text.empty()) jg_->call("Page.insertText", {{"text", text}}, sess_.sid, 8000);
        if (a.value("submit", false)) { press_key("Enter"); settle(true, left, pb0); return; }
        settle(false, left, pb0);
        return;
      }
      settle(true, left, pb0);
    } else if (verb == "press") {
      press_key(a.value("key", ""));
      settle(true, left, pb0);
    } else if (verb == "scroll") {
      const std::string dir = a.value("direction", "down");
      json r = ev_sess("((dir,amt)=>{const h=window.innerHeight; const by=amt>0?amt:Math.round(h*0.8);"
                       "if(dir==='top') window.scrollTo(0,0); else if(dir==='bottom') window.scrollTo(0,document.documentElement.scrollHeight); else window.scrollBy(0, dir==='up'?-by:by);"
                       "return {y:Math.round(window.scrollY), max:document.documentElement.scrollHeight};})(" + json(dir).dump() + "," + std::to_string(a.value("amount", 0)) + ")", left(5000));
      if (r.is_object()) entry["note"] = "scrollY=" + std::to_string(r.value("y", 0)) + " de " + std::to_string(r.value("max", 0));
      jg_->pump(250);  // lazy-loaded content
      settle(false, left, pb0);
    } else if (verb == "wait") {
      const int cap = std::clamp(a.value("ms", 0), 0, 10000);
      if (a.contains("text") && a["text"].is_string()) {
        const std::string t = a["text"];
        const auto until = Clock::now() + std::chrono::milliseconds(std::clamp(a.value("timeout_ms", 8000), 100, 20000));
        bool found = false;
        while (Clock::now() < until) {
          json r = ev_sess("((t)=>(document.body&&document.body.innerText||'').toLowerCase().includes(t.toLowerCase()))(" + json(t).dump() + ")", left(5000));
          if (r == true) { found = true; break; }
          jg_->pump(250);
        }
        if (!found) throw ActErr("text did not appear in time: " + t);
      } else jg_->pump(cap);
      settle(false, left, pb0);
    } else if (verb == "goto") {
      const std::string url = a.value("url", "");
      if (auto v = policy_.check(url); !v.allow) throw ActErr("blocked by the network policy: " + v.reason);
      jg_->call("Page.navigate", {{"frameId", sess_.frame}, {"url", url}}, sess_.sid, left());
      settle(true, left, pb0);
    } else if (verb == "back") {
      json r = jg_->call("Page.goBack", {{"frameId", sess_.frame}}, sess_.sid, 8000);
      if (!r.value("success", true)) throw ActErr("no previous page");
      settle(true, left, pb0);
    } else {
      throw ActErr("unknown action: '" + verb + "' (click, type, select, press, scroll, wait, goto, back)");
    }
  }

  static LaunchSpec prepare(LaneCfg& c) {
    json& pr = c.opts["firefox_user_prefs"];
    if (!pr.is_object()) pr = json::object();
    if (c.proxy_port > 0) {
      pr["network.proxy.type"] = 1;
      for (const char* k : {"http", "ssl"}) { pr[std::string("network.proxy.") + k] = "127.0.0.1"; pr[std::string("network.proxy.") + k + "_port"] = c.proxy_port; }
      pr["network.proxy.no_proxies_on"] = ""; pr["network.proxy.allow_hijacking_localhost"] = true;
      pr["network.proxy.failover_direct"] = false; pr["network.proxy.socks"] = ""; pr["network.proxy.ftp"] = "";
    }
    if (c.tier == "lean") {
      const json lp = lean_prefs();
      for (auto& [k, v] : lp.items()) pr[k] = v;
    } else if (c.tier != "protected") {
      throw std::runtime_error("tier: use lean|protected");
    }
    return spec_from(c.opts, c.exe, "", c.display);
  }

  bool alive() const;

  void attach() {
    policy_.allow_private = cfg_.allow_private;
    policy_.allow_hosts = cfg_.allow_hosts;
    jg_->on_event = [this](const json& e) { on_event(e); };
  }

  // Per-context identity, as AsyncNewContext does: UA, viewport, locale and the script calling window.setXxx.
  void apply_identity(const std::string& ctx, int timeout_ms) {
    const json o = cfg_.identity.value("context_options", json::object());
    if (o.contains("user_agent")) jg_->call("Browser.setUserAgentOverride", {{"browserContextId", ctx}, {"userAgent", o["user_agent"]}}, "", timeout_ms);
    if (o.contains("viewport") && o["viewport"].is_object())
      jg_->call("Browser.setDefaultViewport", {{"browserContextId", ctx}, {"viewport", {{"viewportSize", o["viewport"]}, {"deviceScaleFactor", o.value("device_scale_factor", 1.0)}}}}, "", timeout_ms);
    if (const std::string loc = o.value("locale", cfg_.locale); !loc.empty()) jg_->call("Browser.setLocaleOverride", {{"browserContextId", ctx}, {"locale", loc}}, "", timeout_ms);
    if (o.contains("timezone_id")) jg_->call("Browser.setTimezoneOverride", {{"browserContextId", ctx}, {"timezoneId", o["timezone_id"]}}, "", timeout_ms);
    jg_->call("Browser.setInitScripts", {{"browserContextId", ctx}, {"scripts", json::array({{{"script", cfg_.identity.value("init_script", "")}}})}}, "", timeout_ms);
  }

  void cleanup(const std::string& ctx) {
    if (ctx.empty()) return;
    try { jg_->call("Browser.removeBrowserContext", {{"browserContextId", ctx}}, "", 5000); }
    catch (const std::exception&) { broken_ = true; }
  }

  void on_event(const json& e) {
    const std::string m = e["method"].get<std::string>();
    if (m.rfind("Network.", 0) == 0) note_xhr(m, e.value("params", json::object()));
    if (m == "Network.responseReceived") {
      auto it = req_nav_.find(e["params"].value("requestId", ""));
      if (it == req_nav_.end()) return;
      json& nm = nav_meta_[it->second];
      nm["status"] = e["params"].value("status", 0);
      nm["cf_mitigated"] = "";
      nm["server"] = "";
      for (const json& h : e["params"].value("headers", json::array()))
        if (h.is_object() && net_lower(h.value("name", "")) == "cf-mitigated") nm["cf_mitigated"] = h.value("value", "");
        else if (h.is_object() && net_lower(h.value("name", "")) == "server") nm["server"] = h.value("value", "");
      last_meta_ = nm;
      return;
    }
    if (m != "Network.requestWillBeSent") return;
    const json& p = e["params"];
    const std::string rid = p.value("requestId", "");
    if (!p.value("navigationId", "").empty()) req_nav_[rid] = p.value("navigationId", "");
    if (!p.value("isIntercepted", false)) return;
    const std::string url = p.value("url", ""), sess = e.value("sessionId", "");
    if (!cfg_.fulfill_url.empty() && url == cfg_.fulfill_url) {
      jg_->fire("Network.fulfillInterceptedRequest", {{"requestId", rid}, {"status", 200}, {"statusText", "OK"},
                {"headers", json::array({{{"name", "Content-Type"}, {"value", "text/html; charset=utf-8"}}})}, {"base64body", cfg_.fulfill_b64}}, sess);
      return;
    }
    net::Verdict v = policy_.check(url);
    if (v.allow) jg_->fire("Network.resumeInterceptedRequest", {{"requestId", rid}}, sess);
    else {
      ++blocked_;
      std::fprintf(stderr, "[net] BLOCKED %s (%s)\n", url.substr(0, 120).c_str(), v.reason.c_str());
      jg_->fire("Network.abortInterceptedRequest", {{"requestId", rid}, {"errorCode", "blockedbyclient"}}, sess);
    }
  }

  // XHR/fetch requests of the current read. Cookies and authorization headers are never kept.
  void note_xhr(const std::string& m, const json& p) {
    const std::string rid = p.value("requestId", "");
    if (m == "Network.requestWillBeSent") {
      const std::string cause = p.value("cause", "") + " " + p.value("internalCause", "");
      if (xhr_order_.size() >= 60 || (cause.find("XMLHTTPREQUEST") == std::string::npos && cause.find("FETCH") == std::string::npos)) return;
      json keep = json::object();
      for (const json& h : p.value("headers", json::array())) {
        const std::string k = net_lower(h.value("name", ""));
        if (k == "accept" || k == "content-type" || k == "x-requested-with" || k == "referer") keep[k] = h.value("value", "");
      }
      if (!xhr_.count(rid)) xhr_order_.push_back(rid);
      xhr_[rid] = {{"url", p.value("url", "")}, {"method", p.value("method", "")}, {"headers", keep}, {"post", p.value("postData", "")}};
      return;
    }
    auto it = xhr_.find(rid);
    if (it == xhr_.end()) return;
    if (m == "Network.responseReceived") {
      it->second["status"] = p.value("status", 0);
      for (const json& h : p.value("headers", json::array()))
        if (h.is_object() && net_lower(h.value("name", "")) == "content-type") it->second["type"] = net_lower(h.value("value", ""));
    } else if (m == "Network.requestFailed") {
      it->second["done"] = true;
    } else if (m == "Network.requestFinished") {
      it->second["done"] = true;
      it->second["size"] = p.value("encodedBodySize", 0);
    }
  }

  // Screenshot, JSON responses and page analysis. Best effort: a failure never fails the read.
  template <class E, class L>
  void capture_parts(digest::Page& pg, const std::string& sid, E&& eval, L&& left, bool light) {
    if (!light) try {
      const json v = eval("({w: innerWidth, h: innerHeight})", 2000);
      pg.shot_w = std::min(v.value("w", 1280), 1280);
      pg.shot_h = std::min(v.value("h", 800), 900);
      pg.shot = jg_->call("Page.screenshot", {{"mimeType", "image/jpeg"}, {"quality", 55},
                          {"clip", {{"x", 0}, {"y", 0}, {"width", pg.shot_w}, {"height", pg.shot_h}}}}, sid, left(8000)).value("data", "");
    } catch (const std::exception& e) { std::fprintf(stderr, "[lane] screenshot: %.200s\n", e.what()); }
    if (!light) try { pg.spider = eval(std::string("(") + spider::kSpider + ")()", 5000); }
    catch (const std::exception& e) { std::fprintf(stderr, "[lane] spider: %.200s\n", e.what()); }
    pg.net = json::array();
    size_t total = 0;
    for (const std::string& rid : xhr_order_) {
      const json& x = xhr_[rid];
      if (pg.net.size() >= 20 || total > (1u << 20)) break;
      if (!x.value("done", false) || x.value("type", "").find("json") == std::string::npos || x.value("size", 0) > 400000) continue;
      try {
        const json r = jg_->call("Network.getResponseBody", {{"requestId", rid}}, sid, left(2000));
        std::string body = spider::base64_decode(r.value("base64body", ""));
        if (body.size() < 3 || body.size() > 400000) continue;
        total += body.size();
        json e = x;
        e.erase("done"); e.erase("type"); e.erase("size");
        e["body"] = std::move(body);
        pg.net.push_back(std::move(e));
      } catch (const std::exception&) {}
    }
  }

  static std::string net_lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
  }

  // Live default execution context of the frame. Each navigation creates new contexts and destroys
  // old ones; replay the events in order. They are already queued when load arrives, so this only
  // really waits if one is missing.
  std::string pick_ctx(const std::string& sid, const std::string& frame, int budget_ms) {
    auto& live = live_;
    auto& current = current_;
    const auto until = Clock::now() + std::chrono::milliseconds(budget_ms);
    for (;;) {
      for (const json& e : jg_->take_all([&](const json& e) {
             return e.value("sessionId", "") == sid && e["method"].get<std::string>().rfind("Runtime.executionContext", 0) == 0; })) {
        const std::string m = e["method"];
        if (m == "Runtime.executionContextsCleared") { live.clear(); current.clear(); }
        else if (m == "Runtime.executionContextDestroyed") live.erase(e["params"].value("executionContextId", ""));
        else if (m == "Runtime.executionContextCreated" && e["params"]["auxData"].value("frameId", "") == frame) {
          const std::string id = e["params"]["executionContextId"];
          live[id] = e["params"]["auxData"].value("name", "");
          if (live[id].empty()) current = id;
        }
      }
      if (!current.empty() && live.count(current)) return current;
      if (Clock::now() >= until) throw JugglerError("no live default execution context after navigation");
      jg_->pump(50);
    }
  }

  LaneCfg cfg_;
  net::Policy policy_;
  std::shared_ptr<SharedBrowser> shared_;
  std::unique_ptr<Browser> own_;
  std::unique_ptr<Juggler> jg_;
  std::unique_ptr<Watchdog> wd_;
  std::string version_;
  int pages_ = 0, blocked_ = 0;
  bool broken_ = false;
  std::map<std::string, std::string> req_nav_;  // requestId -> navigationId
  std::map<std::string, std::string> live_;
  std::string current_;
  json last_meta_ = json::object();
  std::map<std::string, json> xhr_;
  std::vector<std::string> xhr_order_;
  Session sess_;
  std::map<std::string, json> nav_meta_;        // navigationId -> {status, cf_mitigated}
};

// A browser serving several lanes. The internal thread forks (PDEATHSIG tied to it), reads the pipe
// and destroys the browser; it lives as long as a lane or the pool holds the reference.
class SharedBrowser {
 public:
  SharedBrowser(LaneCfg cfg, bool anchor) {
    std::promise<void> ready;
    auto ok = ready.get_future();
    th_ = std::thread([this, cfg = std::move(cfg), &ready]() mutable {
      try {
        Browser br = Browser::launch(Lane::prepare(cfg));
        Hub hub(br.read_fd(), br.write_fd());
        Watchdog wd(br.pid(), 0, cfg.mem_limit_mb, false);
        hub_ = &hub;
        pid_ = br.pid();
        ready.set_value();
        hub.run(stop_);
        // the Hub must outlive the lanes: leave only when the owner says stop
        while (!stop_) std::this_thread::sleep_for(std::chrono::milliseconds(100));
      } catch (...) {
        try { ready.set_exception(std::current_exception()); } catch (const std::future_error&) {}
      }
    });
    try {
      ok.get();
      control_ = std::make_unique<Juggler>(*hub_);
      control_->call("Browser.enable", {{"attachToDefaultContext", false}, {"userPrefs", json::array()}});
      if (anchor) {  // one permanent tab keeps the shared window alive
        const std::string ctx = control_->call("Browser.createBrowserContext", {{"removeOnDetach", true}}).at("browserContextId");
        control_->own_context(ctx);
        control_->call("Browser.newPage", {{"browserContextId", ctx}}, "", 30000);
      }
    } catch (...) {
      shutdown();
      throw;
    }
  }
  ~SharedBrowser() { shutdown(); }
  Hub& hub() { return *hub_; }
  bool dead() const { return hub_->dead(); }
  double mem_mb() const {
    double t = 0;
    for (pid_t p : descendants(pid_)) t += smaps_rollup(p).pss_mb;
    return t;
  }
  std::atomic<int> pages{0};
  std::atomic<bool> retired{false};

 private:
  void shutdown() {
    control_.reset();
    stop_ = true;
    if (th_.joinable()) th_.join();
  }
  std::thread th_;
  std::atomic<bool> stop_{false};
  Hub* hub_ = nullptr;
  pid_t pid_ = 0;
  std::unique_ptr<Juggler> control_;
};

inline Lane::Lane(LaneCfg cfg, std::shared_ptr<SharedBrowser> shared)
    : cfg_(std::move(cfg)), shared_(std::move(shared)), jg_(std::make_unique<Juggler>(shared_->hub())) {
  attach();
}
inline bool Lane::alive() const { return shared_ ? !shared_->dead() : own_->alive(); }
inline bool Lane::stale() const { return shared_ && (shared_->retired || shared_->dead()); }

}  // namespace foxlane
