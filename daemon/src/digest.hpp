// SPDX-License-Identifier: Apache-2.0
#pragma once
// Digest: selects and compresses a page's Markdown blocks to fit a token budget.
//  - no language model: BM25 over the blocks (+ section title) when there is a `query`,
//    "lead-first" (headings and first paragraphs of each section) when there is none;
//  - keeps the original order, inserts breadcrumbs (section title) and omission markers;
//  - caches the page (page_id) so sections can be read or searched later without reloading.
#include <algorithm>
#include <chrono>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <map>
#include <memory>
#include <mutex>
#include <random>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <nlohmann/json.hpp>

namespace digest {

using json = nlohmann::json;

struct Block {
  char kind = 'p';  // h p li quote code table kv
  int level = 0;
  std::string text;
  int sec = -1;
  bool boil = false, main = false;
  double ld = 0;
};
struct Link { std::string text, url; int blk = 0, elem = -1; };
struct Elem { std::string tag, type, name, path, href, placeholder, value; bool disabled = false, checked = false, boil = false; };
struct Section { int id = 0, level = 1, first = 0, nblocks = 0; std::string title; size_t chars = 0; };

struct Page {
  std::string id, url, origin, title, desc, lang;
  std::vector<std::string> jsonld;
  std::vector<Block> blocks;
  std::vector<Link> links;
  std::vector<Elem> elems;
  std::vector<Section> sections;
  bool captcha = false;
  long bytes_full = 0, hidden = 0;
  // parts opened on demand (web_page part=...)
  std::string shot;  // base64 JPEG of the viewport
  int shot_w = 0, shot_h = 0;
  nlohmann::json net, spider;
  std::chrono::steady_clock::time_point created = std::chrono::steady_clock::now();
};

inline std::string origin_of(const std::string& url) {
  const auto p = url.find("://");
  if (p == std::string::npos) return "";
  const auto e = url.find_first_of("/?#", p + 3);
  return url.substr(0, e == std::string::npos ? url.size() : e);
}

inline std::shared_ptr<Page> build(const json& d) {
  auto pg = std::make_shared<Page>();
  pg->url = d.value("url", ""); pg->origin = origin_of(pg->url);
  pg->title = d.value("title", ""); pg->desc = d.value("desc", ""); pg->lang = d.value("lang", "");
  pg->captcha = d.value("captcha", false); pg->bytes_full = d.value("bytes_full", 0L); pg->hidden = d.value("hidden", 0L);
  for (const json& j : d.value("jsonld", json::array())) if (j.is_string()) pg->jsonld.push_back(j.get<std::string>());
  for (const json& b : d.value("blocks", json::array())) {
    Block k;
    const std::string kind = b.value("k", "p");
    k.kind = kind == "h" ? 'h' : kind == "li" ? 'i' : kind == "quote" ? 'q' : kind == "code" ? 'c' : kind == "table" ? 't' : kind == "kv" ? 'k' : 'p';
    k.level = b.value("l", 0); k.text = b.value("s", ""); k.sec = b.value("sec", -1);
    k.boil = b.value("b", 0) != 0; k.main = b.value("m", 0) != 0; k.ld = b.value("ld", 0.0);
    pg->blocks.push_back(std::move(k));
  }
  for (const json& l : d.value("links", json::array())) pg->links.push_back({l.value("t", ""), l.value("h", ""), l.value("b", 0), l.value("e", -1)});
  for (const json& e : d.value("els", json::array())) {
    Elem x; x.tag = e.value("t", ""); x.type = e.value("ty", ""); x.name = e.value("n", ""); x.path = e.value("p", ""); x.href = e.value("h", "");
    x.placeholder = e.value("ph", ""); x.value = e.value("v", ""); x.disabled = e.value("d", false); x.checked = e.value("c", false); x.boil = e.value("b", 0) != 0;
    pg->elems.push_back(std::move(x));
  }
  std::map<int, Section> secs;
  for (size_t i = 0; i < pg->blocks.size(); ++i) {
    const Block& b = pg->blocks[i];
    if (b.kind == 'h') { Section s; s.id = b.sec; s.level = b.level; s.first = static_cast<int>(i); s.title = b.text; secs[b.sec] = s; }
  }
  for (const Block& b : pg->blocks) if (b.kind != 'h' && secs.count(b.sec)) { secs[b.sec].nblocks++; secs[b.sec].chars += b.text.size(); }
  for (auto& [id, s] : secs) pg->sections.push_back(s);
  return pg;
}

// ---------- tokenization and BM25 ----------
inline const std::unordered_set<std::string>& stop() {
  static const std::unordered_set<std::string> s = {"the","a","an","of","and","or","to","in","on","for","is","are","was","were","be","what","which","who","when","where","how","with","by","at","as","it","its","that","this",
    "de","do","da","dos","das","e","o","os","as","um","uma","em","no","na","nos","nas","para","por","com","que","qual","quais","quando","onde","como","se","ao","aos","ser","foi","sao"};
  return s;
}
inline std::vector<std::string> tokens(const std::string& s) {
  std::vector<std::string> out; std::string cur;
  auto push = [&] {
    if (cur.size() >= 2 && !stop().count(cur)) {
      auto ends = [&](const char* suf) { const std::string x = suf; return cur.size() > x.size() + 2 && cur.compare(cur.size() - x.size(), x.size(), x) == 0; };
      if (cur.size() > 3 && cur.back() == 's' && cur[cur.size() - 2] != 's') cur.pop_back();  // simple plural
      if (ends("ing")) cur.erase(cur.size() - 3); else if (ends("ed")) cur.erase(cur.size() - 2);  // light stemmer (ASCII only)
      if (cur.size() > 3 && cur.back() == 'e') cur.pop_back();
      out.push_back(cur);
    }
    cur.clear();
  };
  for (unsigned char c : s) {
    if (std::isalnum(c)) cur.push_back(static_cast<char>(std::tolower(c)));
    else if (c >= 0x80) cur.push_back(static_cast<char>(c));
    else if (!cur.empty()) push();
  }
  if (!cur.empty()) push();
  return out;
}

struct Index {
  std::vector<std::vector<std::string>> toks;
  std::unordered_map<std::string, int> df;
  double avgdl = 1;
  explicit Index(const Page& pg) {
    double tot = 0;
    for (const Block& b : pg.blocks) {
      toks.push_back(tokens(b.text)); tot += static_cast<double>(toks.back().size());
      std::set<std::string> u(toks.back().begin(), toks.back().end());
      for (auto& t : u) df[t]++;
    }
    avgdl = std::max(1.0, tot / std::max<size_t>(1, pg.blocks.size()));
  }
  double bm25(size_t i, const std::vector<std::string>& q) const { return bm25_toks(toks[i], q); }
  double bm25_toks(const std::vector<std::string>& dt, const std::vector<std::string>& q) const {
    const double N = static_cast<double>(toks.size()), k1 = 1.2, bb = 0.75;
    std::unordered_map<std::string, int> tf;
    for (auto& t : dt) tf[t]++;
    double sc = 0; const double dl = static_cast<double>(dt.size());
    for (auto& t : q) {
      auto it = tf.find(t); if (it == tf.end()) continue;
      const double n = df.count(t) ? df.at(t) : 0, idf = std::log(1.0 + (N - n + 0.5) / (n + 0.5));
      sc += idf * it->second * (k1 + 1) / (it->second + k1 * (1 - bb + bb * dl / avgdl));
    }
    return sc;
  }
};

inline std::string lower(std::string s) { for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c))); return s; }

// ---------- rendering ----------
inline std::string cut_text(const std::string& s, size_t max) {
  if (s.size() <= max) return s;
  size_t c = s.rfind(". ", max);
  if (c == std::string::npos || c < max / 2) c = max; else c += 1;
  while (c > 0 && (static_cast<unsigned char>(s[c]) & 0xC0) == 0x80) --c;
  return s.substr(0, c) + " …";
}
inline std::vector<std::string> split_lines(const std::string& s) {
  std::vector<std::string> v; size_t p = 0;
  while (p <= s.size()) { size_t e = s.find('\n', p); if (e == std::string::npos) e = s.size(); v.push_back(s.substr(p, e - p)); p = e + 1; }
  return v;
}
// Tables/infoboxes: with a query, show only matching rows; without one, the first rows that fit.
inline std::string table_text(const std::string& text, const std::vector<std::string>& q, size_t cap) {
  std::string out;
  auto lines = split_lines(text);
  std::vector<char> keep(lines.size(), 0); bool any = false;
  if (!q.empty()) for (size_t i = 0; i < lines.size(); ++i) {
    auto lt = tokens(lines[i]); for (auto& t : lt) if (std::find(q.begin(), q.end(), t) != q.end()) { keep[i] = 1; any = true; break; }
  }
  // a header/key line on its own: the value is on the next line
  for (size_t i = 0; i + 1 < lines.size(); ++i) if (keep[i] && !keep[i + 1] && (lines[i].rfind("**", 0) == 0 || lines[i].find(": ") == std::string::npos)) keep[i + 1] = 1;
  if (!any) std::fill(keep.begin(), keep.end(), 1);
  for (size_t i = 0; i < lines.size(); ++i) {
    if (!keep[i]) continue;
    std::string l = lines[i].size() > 300 ? cut_text(lines[i], 300) : lines[i];
    if (out.size() + l.size() + 1 > cap) break;
    out += l + "\n";
  }
  if (!out.empty()) out.pop_back();
  return out;
}
// Long paragraph + query: keep the window of sentences that matches best (not just the beginning).
inline std::string snippet(const std::string& s, const std::vector<std::string>* q, size_t cap) {
  if (s.size() <= cap) return s;
  if (!q || q->empty()) return cut_text(s, cap);
  std::vector<std::string> sent; size_t p = 0;
  while (p < s.size()) { size_t e = s.find(". ", p); if (e == std::string::npos) e = s.size(); else e += 1; sent.push_back(s.substr(p, e - p)); p = e + 1; }
  if (sent.size() < 2) return cut_text(s, cap);
  size_t best = 0; double bs = -1;
  for (size_t i = 0; i < sent.size(); ++i) {
    double sc = 0; auto lt = tokens(sent[i]);
    std::set<std::string> u(lt.begin(), lt.end());
    for (auto& t : *q) if (u.count(t)) sc += 1.0;
    if (sc > bs) { bs = sc; best = i; }
  }
  size_t lo = best, hi = best + 1, len = sent[best].size();
  for (bool grow = true; grow;) {
    grow = false;
    if (hi < sent.size() && len + sent[hi].size() + 1 <= cap) { len += sent[hi].size() + 1; ++hi; grow = true; }
    if (lo > 0 && len + sent[lo - 1].size() + 1 <= cap) { len += sent[lo - 1].size() + 1; --lo; grow = true; }
  }
  std::string out = lo > 0 ? "… " : "";
  for (size_t i = lo; i < hi; ++i) out += (i > lo ? " " : "") + sent[i];
  if (len > cap) out = cut_text(out, cap);
  if (hi < sent.size()) out += " …";
  return out;
}
inline std::string render_block(const Block& b, size_t cap = 1500, const std::vector<std::string>* q = nullptr) {
  switch (b.kind) {
    case 'h': return std::string(static_cast<size_t>(std::clamp(b.level, 1, 6)), '#') + " " + b.text;
    case 'i': return std::string(static_cast<size_t>(b.level) * 2, ' ') + "- " + snippet(b.text, q, cap);
    case 'q': return "> " + snippet(b.text, q, cap);
    case 'c': return "```\n" + cut_text(b.text, 1200) + "\n```";
    case 't': case 'k': return q ? table_text(b.text, *q, std::min<size_t>(cap, 4000)) : cut_text(b.text, std::min<size_t>(cap, 4000));
    default: return snippet(b.text, q, cap);
  }
}
inline std::string sid(int sec) { return "s" + std::to_string(sec + 1); }
inline std::string kchars(size_t n) { char b[24]; if (n >= 1000) std::snprintf(b, sizeof b, "%.1fk", static_cast<double>(n) / 1000.0); else std::snprintf(b, sizeof b, "%zu", n); return b; }

struct RenderReq {
  std::string view = "digest";  // digest | md
  std::string query, section;
  int max_chars = 8000;
  int max_links = 8;
  bool refs = false;  // session: show refs (eN) of links and the list of controls
  const std::vector<char>* only = nullptr;  // restrict to the marked blocks (diff)
  std::string note;
  bool no_map = false;
};
struct Rendered { std::string text; int blocks_total = 0, blocks_shown = 0; };

inline Rendered render(const Page& pg, const RenderReq& rq) {
  Rendered out; out.blocks_total = static_cast<int>(pg.blocks.size());
  const size_t n = pg.blocks.size();
  if (n == 0) { out.text = "# " + pg.title + "\n(page has no extractable text; try view=raw)\n"; return out; }
  // The budget covers the WHOLE response: reserve room for header, links and map.
  const size_t total_budget = static_cast<size_t>(std::max(400, rq.max_chars));
  const size_t reserve = rq.section.empty() ? std::min<size_t>(total_budget * 3 / 10, 2200) + 200 : 120;
  const size_t budget = total_budget > reserve + 300 ? total_budget - reserve : 300;
  // range of blocks considered (one section, or the whole page)
  size_t lo = 0, hi = n;
  std::string scope_title;
  if (!rq.section.empty()) {
    int want = -2;
    if (rq.section == "s0") want = -1;
    else if (rq.section.size() > 1 && rq.section[0] == 's') { try { want = std::stoi(rq.section.substr(1)) - 1; } catch (...) {} }
    bool found = false;
    if (want == -1) { lo = 0; hi = 0; while (hi < n && pg.blocks[hi].kind != 'h') ++hi; found = true; scope_title = "(start of page)"; }
    else for (const Section& s : pg.sections) if (s.id == want) {
      lo = static_cast<size_t>(s.first); hi = lo + 1;
      while (hi < n && !(pg.blocks[hi].kind == 'h' && pg.blocks[hi].level <= s.level)) ++hi;
      found = true; scope_title = s.title; break;
    }
    if (!found) { out.text = "no such section: " + rq.section; return out; }
  }
  // scoring
  Index idx(pg);
  std::vector<std::string> q = tokens(rq.query);
  std::sort(q.begin(), q.end()); q.erase(std::unique(q.begin(), q.end()), q.end());
  const std::string qlow = lower(rq.query);
  std::vector<double> score(n, 0.0);
  bool use_q = !q.empty(), weak = false;
  std::map<int, double> sec_score;
  auto lead_first = [&] {
    std::fill(score.begin(), score.end(), 0.0);
    std::map<int, int> pos;
    for (size_t i = lo; i < hi; ++i) {
      const Block& b = pg.blocks[i];
      double s;
      if (b.kind == 'h') s = 3.0 - 0.3 * b.level;
      else { int p = pos[b.sec]++; s = p == 0 ? 2.0 : p == 1 ? 1.2 : 0.5 / (1 + p); }
      if (b.ld > 0.6 && b.text.size() < 160) s *= 0.3;  // short link lists (menus), not link-rich prose
      if (b.kind != 'h' && b.text.size() < 20) s *= 0.5;
      s /= 1.0 + 0.15 * std::max(0, b.sec);  // the start of the page is worth more than the end
      score[i] = s;
    }
  };
  if (use_q) {
    for (size_t i = lo; i < hi; ++i) {
      double s = idx.bm25(i, q);
      if (pg.blocks[i].kind == 'k' || pg.blocks[i].kind == 't')  // table/infobox: the best row counts, not the average of the whole block
        for (const std::string& ln : split_lines(pg.blocks[i].text)) s = std::max(s, idx.bm25_toks(tokens(ln), q));
      if (pg.blocks[i].kind != 'h' && qlow.size() >= 4 && lower(pg.blocks[i].text).find(qlow) != std::string::npos) s += 2.0;
      if (pg.blocks[i].kind == 'h') sec_score[pg.blocks[i].sec] = s;
      score[i] = s;
    }
    for (size_t i = lo; i < hi; ++i) if (pg.blocks[i].kind != 'h') { auto it = sec_score.find(pg.blocks[i].sec); if (it != sec_score.end()) score[i] += 0.3 * it->second; }
    for (size_t i = lo; i < hi; ++i) {  // the infobox and the start of the page concentrate the canonical facts
      if (score[i] <= 0) continue;
      if (pg.blocks[i].kind == 'k') score[i] *= 1.5;
      score[i] *= 1.0 + 0.5 / (1.0 + std::max(0, pg.blocks[i].sec));
    }
  }
  if (use_q) {  // query without a strong match (only common words matched): show the start of the page
    double m = 0; for (size_t i = lo; i < hi; ++i) m = std::max(m, score[i]);
    if (m < 1.0) { use_q = false; weak = true; }
  }
  if (!use_q) lead_first();
  // Supporting sections (references, notes, external links...) weigh less: rarely the answer.
  {
    static const char* junk[] = {"references", "notes", "external links", "see also", "further reading", "bibliography", "citations", "sources", "footnotes", "referencias", "notas", "ligacoes externas", "links externos"};
    std::set<int> js;
    for (const Block& b : pg.blocks) if (b.kind == 'h') { const std::string t = lower(b.text); for (const char* j : junk) if (t == j) js.insert(b.sec); }
    for (size_t i = lo; i < hi; ++i) if (js.count(pg.blocks[i].sec)) score[i] *= 0.25;
  }
  double maxs = 0; for (size_t i = lo; i < hi; ++i) maxs = std::max(maxs, score[i]);
  // candidates: main content outside boilerplate only; boilerplate enters only on a strong query match
  std::vector<size_t> cand;
  bool any_main = false; for (size_t i = lo; i < hi; ++i) if (pg.blocks[i].main && !pg.blocks[i].boil) { any_main = true; break; }
  for (size_t i = lo; i < hi; ++i) {
    const Block& b = pg.blocks[i];
    const bool clean = any_main ? (b.main && !b.boil) : !b.boil;
    if (clean || (use_q && maxs > 0 && score[i] >= 0.6 * maxs && b.kind != 'h')) cand.push_back(i);
  }
  if (rq.only) { std::vector<size_t> c3; for (size_t i : cand) if (i < rq.only->size() && (*rq.only)[i]) c3.push_back(i); cand.swap(c3); }
  // dedup by text
  std::unordered_set<std::string> seen; std::vector<size_t> c2;
  for (size_t i : cand) { if (pg.blocks[i].kind == 'h' || seen.insert(lower(pg.blocks[i].text)).second) c2.push_back(i); }
  cand.swap(c2);

  std::set<size_t> chosen;
  size_t used = 0;
  std::map<size_t, std::string> shown_text;  // final text of each chosen block (it may have been truncated to fit)
  std::map<int, size_t> heading_of;  // sec -> index of the heading block
  for (size_t i = 0; i < n; ++i) if (pg.blocks[i].kind == 'h') heading_of[pg.blocks[i].sec] = i;
  const std::vector<std::string>* qp = use_q ? &q : nullptr;
  auto pick = [&](size_t i) {
    if (chosen.count(i)) return true;
    std::string r = render_block(pg.blocks[i], 1500, qp);
    if (r.empty()) return false;
    // breadcrumb: section title, if not chosen yet
    size_t hc = 0, hi_i = n;
    if (pg.blocks[i].kind != 'h' && heading_of.count(pg.blocks[i].sec)) { hi_i = heading_of[pg.blocks[i].sec]; if (!chosen.count(hi_i) && hi_i >= lo) hc = render_block(pg.blocks[hi_i]).size() + 24; }
    if (used + r.size() + 24 + hc > budget) {
      // relevant block that does not fit whole: truncate instead of dropping (if a useful minimum is left)
      const size_t left = budget > used + hc + 24 ? budget - used - hc - 24 : 0;
      if (left < 300 || pg.blocks[i].kind == 'h' || pg.blocks[i].kind == 'c') return false;
      r = render_block(pg.blocks[i], left, qp);
      if (r.empty() || r.size() > left + 8) return false;
    }
    chosen.insert(i); used += r.size() + 24; shown_text[i] = r;
    if (hc) { chosen.insert(hi_i); used += hc; shown_text[hi_i] = render_block(pg.blocks[hi_i]); }
    return true;
  };
  if (rq.view == "md") {
    for (size_t i : cand) if (!pick(i)) break;  // in order, until the budget runs out
  } else {
    std::vector<size_t> order = cand;
    std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) { return score[a] > score[b]; });
    size_t matched = 0;
    for (size_t i : order) {
      if (pg.blocks[i].kind == 'h') continue;  // headings come in as breadcrumbs of chosen content
      if (use_q && (score[i] <= 0 || score[i] < 0.25 * maxs)) break;  // only what really matches: less noise, fewer tokens
      if (pick(i)) ++matched;
    }
    if (use_q && matched > 0) {  // context: the block following the 3 best, if budget remains
      size_t k = 0;
      for (size_t i : order) {
        if (k++ >= 3 || score[i] <= 0) break;
        for (size_t j = i + 1; j < hi && j <= i + 1; ++j) if (pg.blocks[j].kind != 'h' && std::find(cand.begin(), cand.end(), j) != cand.end()) pick(j);
      }
    }
  }
  // output in original order
  std::string body; int shown = 0; size_t prev = static_cast<size_t>(-1);
  std::vector<size_t> ord(chosen.begin(), chosen.end());
  std::set<size_t> candset(cand.begin(), cand.end());
  for (size_t i : ord) {
    // candidate blocks between prev and i that were left out
    size_t gap = 0; int gsec = -2;
    for (size_t j = (prev == static_cast<size_t>(-1) ? lo : prev + 1); j < i; ++j)
      if (candset.count(j) && pg.blocks[j].kind != 'h') { if (!gap) gsec = pg.blocks[j].sec; ++gap; }
    if (gap) {
      std::string t;
      auto h = heading_of.find(gsec);
      (void)h; (void)gsec;
      body += "[… " + std::to_string(gap) + " omitted]\n";
    }
    body += (shown_text.count(i) ? shown_text[i] : render_block(pg.blocks[i], 1500, qp)) + "\n";
    if (pg.blocks[i].kind == 'h') {} else body += "\n";
    ++shown; prev = i;
  }
  size_t tail = 0; int tsec = -2;
  for (size_t j = (prev == static_cast<size_t>(-1) ? lo : prev + 1); j < hi; ++j) if (candset.count(j) && pg.blocks[j].kind != 'h') { if (!tail) tsec = pg.blocks[j].sec; ++tail; }
  (void)tsec;
  if (tail) body += "[… " + std::to_string(tail) + " omitted]\n";
  out.blocks_shown = shown;

  // header
  std::string head;
  if (rq.section.empty()) {
    head = "# " + pg.title + "\n";
    if (!pg.desc.empty() && pg.desc.size() < 300) head += "> " + pg.desc + "\n";
    if (!pg.origin.empty()) head += "origin: " + pg.origin + " (same-site links are shown as paths)\n";
    if (!rq.note.empty()) head += rq.note + "\n";
    head += "\n";
  } else head = "## [" + rq.section + "] " + scope_title + "\n\n";
  std::string tailtxt;
  if (shown < 3 && !pg.jsonld.empty() && rq.section.empty()) tailtxt += "structured data (JSON-LD): " + cut_text(pg.jsonld[0], 600) + "\n\n";
  if (weak) tailtxt += "(the query did not match the page well; showing the start. Try other words or read a section from the map)\n\n";
  if (use_q && shown == 0) tailtxt += "(no block matched the query; try other words or read a section from the map)\n\n";
  // relevant links
  if (rq.max_links > 0 && rq.section.empty()) {
    std::vector<std::pair<double, size_t>> ls; std::set<std::string> su;
    for (size_t k = 0; k < pg.links.size(); ++k) {
      const Link& l = pg.links[k];
      if (l.text.size() < 3 || l.url.empty()) continue;
      const size_t b = static_cast<size_t>(std::clamp(l.blk, 0, static_cast<int>(n) - 1));
      if (n && pg.blocks[b].boil && !use_q) continue;
      double s = 0.1;
      if (use_q) { auto lt = tokens(l.text); for (auto& t : lt) if (std::find(q.begin(), q.end(), t) != q.end()) s += 1.0; if (n) s += 0.2 * std::min(3.0, score[b]); }
      else s += 1.0 / (1.0 + static_cast<double>(k) / 10.0);
      if (n && !pg.blocks[b].boil && pg.blocks[b].main) s += 0.05;
      ls.push_back({s, k});
    }
    std::stable_sort(ls.begin(), ls.end(), [](auto& a, auto& b) { return a.first > b.first; });
    std::string lt; int cnt = 0;
    for (auto& [s, k] : ls) {
      if (cnt >= rq.max_links) break;
      if (use_q && s < 0.5) break;
      const Link& l = pg.links[k];
      if (l.url == pg.url || !su.insert(l.url).second) continue;
      const std::string u = (!pg.origin.empty() && l.url.rfind(pg.origin + "/", 0) == 0) ? l.url.substr(pg.origin.size()) : l.url;
      lt += std::string("- ") + (rq.refs && l.elem >= 0 ? "e" + std::to_string(l.elem) + " " : "") + "[" + cut_text(l.text, 60) + "](" + u + ")\n"; ++cnt;
    }
    if (!lt.empty()) tailtxt += "links" + std::string(use_q ? " (relevant)" : "") + ":\n" + lt + "\n";
  }
  // interactive controls (session): fields, buttons etc. with refs for web_act
  if (rq.refs && rq.section.empty() && !pg.elems.empty()) {
    std::vector<std::pair<double, size_t>> cs;
    for (size_t k = 0; k < pg.elems.size(); ++k) {
      const Elem& e = pg.elems[k];
      if (e.tag == "a" || e.disabled) continue;
      const bool boxy = e.type == "checkbox" || e.type == "radio" || e.type == "switch";  // checkboxes/radios (e.g. appearance preferences) weigh less
      double s = boxy ? 0.5 : (e.tag == "input" || e.tag == "textarea" || e.tag == "select") ? 3.0 : 2.0;
      if (use_q) { auto nt = tokens(e.name + " " + e.placeholder); for (auto& t : nt) if (std::find(q.begin(), q.end(), t) != q.end()) s += 2.0; }
      s -= static_cast<double>(k) * 0.001;
      cs.push_back({s, k});
    }
    std::stable_sort(cs.begin(), cs.end(), [](auto& a, auto& b) { return a.first > b.first; });
    std::string ct; int cnt = 0;
    for (auto& [s, k] : cs) {
      if (cnt++ >= 20) break;
      const Elem& e = pg.elems[k];
      ct += "- e" + std::to_string(k) + " " + e.tag + (e.type.empty() ? "" : "[" + e.type + "]") + (e.name.empty() ? "" : " \"" + cut_text(e.name, 50) + "\"");
      if (!e.placeholder.empty() && e.placeholder != e.name) ct += " ph=\"" + cut_text(e.placeholder, 30) + "\"";
      if (!e.value.empty()) ct += " value=\"" + cut_text(e.value, 30) + "\"";
      if (e.checked) ct += " checked";
      ct += "\n";
    }
    if (!ct.empty()) tailtxt += "controls (use web_act with ref=eN):\n" + ct + "\n";
  }
  // page map
  if (rq.section.empty() && !pg.sections.empty() && !rq.no_map) {
    std::set<int> hit; for (size_t i : chosen) hit.insert(pg.blocks[i].sec);
    std::string mp; int cnt = 0;
    for (const Section& s : pg.sections) {
      if (pg.blocks[static_cast<size_t>(s.first)].boil && !hit.count(s.id)) continue;
      if (cnt++ >= 25) { mp += "- … (+" + std::to_string(pg.sections.size() - 25) + " sections)\n"; break; }
      mp += "- " + sid(s.id) + (hit.count(s.id) ? " ★ " : " ") + cut_text(s.title, 60) + " (" + kchars(s.chars) + ")\n";
    }
    if (!mp.empty()) tailtxt += "map (★ = shown above; read more with web_page page_id+section):\n" + mp;
  }
  out.text = head + body + tailtxt;
  return out;
}

// ---------- page cache ----------
class Cache {
 public:
  std::string put(std::shared_ptr<Page> p) {
    std::lock_guard<std::mutex> lk(mu_);
    evict();
    static std::mt19937_64 rng{std::random_device{}()};
    char b[16]; std::snprintf(b, sizeof b, "p%07llx", static_cast<unsigned long long>(rng() & 0xfffffffULL));
    p->id = b; map_[p->id] = p; order_.push_back(p->id);
    return p->id;
  }
  std::shared_ptr<Page> get(const std::string& id) {
    std::lock_guard<std::mutex> lk(mu_);
    evict();
    auto it = map_.find(id);
    return it == map_.end() ? nullptr : it->second;
  }
 private:
  void evict() {
    const auto now = std::chrono::steady_clock::now();
    while (!order_.empty() && (order_.size() > 32 || now - map_[order_.front()]->created > std::chrono::minutes(15))) { map_.erase(order_.front()); order_.erase(order_.begin()); }
  }
  std::mutex mu_;
  std::unordered_map<std::string, std::shared_ptr<Page>> map_;
  std::vector<std::string> order_;
};

}  // namespace digest
