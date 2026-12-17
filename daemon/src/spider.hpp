// SPDX-License-Identifier: Apache-2.0
#pragma once
// What an agent needs to automate a page: the JSON responses the page fetched, its repeated item lists
// with CSS selectors, forms, pagination and images. Captured once per read; opened on demand.
#include <algorithm>
#include <string>

#include <nlohmann/json.hpp>

#include "digest.hpp"
#include "granular.hpp"

namespace foxlane::spider {

using nlohmann::json;

inline const char* kSpider = R"JS(() => {
  const clean = s => (s || '').replace(/\s+/g, ' ').trim();
  const cls = e => [...e.classList].filter(c => /^[A-Za-z][\w-]{1,40}$/.test(c) && !/\d{4,}|^css-|^sc-/.test(c)).slice(0, 2);
  const sel = e => e.tagName.toLowerCase() + cls(e).map(c => '.' + c).join('');
  const attr = e => { const t = e.getAttribute('data-testid'); return t ? `[data-testid="${t.replace(/"/g, '')}"]` : ''; };

  // repeated blocks that carry a link and some text: product cards, posts, results
  const groups = new Map();
  for (const e of document.querySelectorAll('li, article, div, tr')) {
    if (!(e.classList.length || e.hasAttribute('data-testid') || /LI|ARTICLE|TR/.test(e.tagName))) continue;
    // browsers add <tbody> to tables; the raw HTML a crawler downloads usually has none
    const up = e.parentElement, key = attr(e) || (!up ? sel(e) : up.tagName === 'TBODY' ? sel(up.parentElement) + ' ' + sel(e) : sel(up) + ' > ' + sel(e));
    (groups.get(key) || groups.set(key, []).get(key)).push(e);
  }
  const lists = [...groups].map(([selector, els]) => {
    const good = els.filter(e => e.querySelector('a[href]') && clean(e.textContent).length > 25 && e.getClientRects().length);
    const size = good.length ? good.reduce((a, e) => a + Math.min(clean(e.textContent).length, 400), 0) / good.length : 0;
    return { selector, good, score: good.length >= 4 ? good.length * size : 0 };
  }).filter(g => g.score).sort((a, b) => b.score - a.score);
  const chosen = [];
  for (const g of lists) {
    if (chosen.some(c => c.good.some(x => g.good.some(y => x.contains(y) || y.contains(x))))) continue;
    chosen.push(g);
    if (chosen.length === 3) break;
  }
  const first = (e, q) => e.querySelector(q);
  // a selector for x inside item e: its own class, or the nearest classed ancestor, so it does not match an earlier sibling
  const within = (x, e) => {
    if (cls(x).length || attr(x)) return attr(x) || sel(x);
    for (let p = x.parentElement; p && p !== e; p = p.parentElement) if (cls(p).length) return sel(p) + ' > '.repeat(p === x.parentElement) + (p === x.parentElement ? '' : ' ') + sel(x);
    return sel(x);
  };
  const items = chosen.map(g => {
    const e = g.good[0];
    const a = first(e, 'h1 a[href], h2 a[href], h3 a[href]') || [...e.querySelectorAll('a[href]')].sort((x, y) => clean(y.textContent).length - clean(x.textContent).length)[0];
    const fields = { link: { css: within(a, e), attr: 'href', sample: a.getAttribute('href').slice(0, 120) } };
    const title = first(e, 'h1,h2,h3,h4') || a;
    fields.title = { css: within(title, e), sample: clean(title.textContent).slice(0, 90) };
    const price = [...e.querySelectorAll('*')].find(x => !x.children.length && /(R\$|US\$|\$|€|£)\s*\d/.test(x.textContent))
      || [...e.querySelectorAll('[class*=price i],[data-testid*=price i]')][0];
    if (price) fields.price = { css: attr(price) || sel(price), sample: clean(price.textContent).slice(0, 40) };
    const img = first(e, 'img');
    if (img) fields.image = { css: 'img', attr: 'src', sample: (img.currentSrc || img.src).slice(0, 160) };
    return { selector: g.selector, count: g.good.length, fields };
  });
  const forms = [...document.forms].slice(0, 5).map(f => ({ action: f.action, method: (f.method || 'get').toUpperCase(),
    fields: [...f.elements].filter(x => x.name && x.type !== 'hidden').slice(0, 12).map(x => x.name + ':' + (x.type || x.tagName.toLowerCase())) })).filter(f => f.fields.length);
  const next = [...document.querySelectorAll('a[rel=next], link[rel=next], a[aria-label*=next i], a[aria-label*=xima i], a[title*=next i], a[title*=eguinte i]')].map(a => a.href).find(Boolean)
    || [...document.querySelectorAll('a[href]')].find(a => /^(next|próxima|proxima|seguinte|›|»)\b/i.test(clean(a.textContent)))?.href || '';
  const seen = new Set();
  const images = [...document.images].filter(i => i.naturalWidth >= 120 && i.naturalHeight >= 120)
    .map(i => ({ src: (i.currentSrc || i.src).slice(0, 200), alt: clean(i.alt).slice(0, 80) }))
    .filter(i => i.src.startsWith('http') && !seen.has(i.src) && seen.add(i.src)).slice(0, 20);
  // captchas: which, where, and whether a token is already there
  const where = e => { const r = e.getBoundingClientRect(); return { x: Math.round(r.x), y: Math.round(r.y), w: Math.round(r.width), h: Math.round(r.height) }; };
  const css = e => e.id ? '#' + CSS.escape(e.id) : sel(e);
  const captchas = [];
  const add = (type, how, q, token) => {
    const e = document.querySelector(q);
    if (!e || captchas.some(c => c.type === type)) return;
    const t = token && document.querySelector(token);
    captchas.push({ type, how, selector: css(e), box: where(e), token: t ? t.value.length : 0 });
  };
  add('cloudflare-challenge', 'interstitial; the browser usually passes it by waiting', '#challenge-running, #challenge-form, #challenge-stage');
  add('turnstile', 'the browser gets the token itself; read it from the hidden input', '.cf-turnstile, iframe[src*="challenges.cloudflare.com"], input[name="cf-turnstile-response"]', 'input[name="cf-turnstile-response"]');
  add('recaptcha-v2', 'interactive; may ask for images', '.g-recaptcha, iframe[src*="recaptcha/api2/anchor"], iframe[src*="recaptcha/enterprise/anchor"]', 'textarea[name="g-recaptcha-response"]');
  add('recaptcha-v3', 'invisible score', 'script[src*="recaptcha/api.js?render="], script[src*="recaptcha/enterprise.js?render="]');
  add('hcaptcha', 'interactive', '.h-captcha, iframe[src*="hcaptcha.com"]', 'textarea[name="h-captcha-response"]');
  add('altcha', 'proof of work, computed by the page script', 'altcha-widget', 'input[name="altcha"]');
  add('friendly-captcha', 'proof of work, computed by the page script', '.frc-captcha', 'input[name="frc-captcha-solution"]');
  add('arkose', 'interactive puzzle', 'iframe[src*="arkoselabs"], iframe[src*="funcaptcha"]');
  add('datadome', 'block page from an anti-bot service', 'iframe[src*="captcha-delivery.com"]');
  add('akamai', 'challenge page from an anti-bot service', '#sec-if-cpt-container, #sec-cpt-if');
  add('geetest', 'interactive puzzle', '.geetest_holder, .geetest_captcha');
  add('image-text', 'characters drawn in an image, typed into a field', 'img[src*="captcha" i], img[id*="captcha" i], img[class*="captcha" i], img[alt*="captcha" i]');
  return { items, forms, next, images, captchas };
})JS";

inline std::string base64_decode(const std::string& in) {
  std::string out;
  int acc = 0, bits = 0;
  for (char c : in) {
    int v = c >= 'A' && c <= 'Z' ? c - 'A' : c >= 'a' && c <= 'z' ? c - 'a' + 26 : c >= '0' && c <= '9' ? c - '0' + 52 : c == '+' ? 62 : c == '/' ? 63 : -1;
    if (v < 0) continue;
    acc = (acc << 6 | v) & 0xFFFFFF;
    if ((bits += 6) >= 8) out.push_back(static_cast<char>(acc >> (bits -= 8) & 0xFF));
  }
  return out;
}

// Shape of a JSON value in a few characters: {items[20]{id,name,price},total}
inline std::string shape(const json& v, int depth = 0) {
  if (v.is_array()) return "[" + std::to_string(v.size()) + "]" + (v.empty() || depth > 2 ? "" : shape(v[0], depth + 1));
  if (!v.is_object()) return "";
  if (depth > 2) return "{…}";
  std::string out = "{";
  int n = 0;
  for (auto& [k, x] : v.items()) {
    if (n++ == 12) { out += ",…"; break; }
    out += (n > 1 ? "," : "") + k.substr(0, 30) + shape(x, depth + 1);
  }
  return out + "}";
}

inline std::string cut(const std::string& s, size_t max) {
  if (s.size() <= max) return s;
  while (max > 0 && (static_cast<unsigned char>(s[max]) & 0xC0) == 0x80) --max;
  return s.substr(0, max) + "…";
}

inline std::string short_url(const std::string& url, const std::string& origin) {
  return cut(!origin.empty() && url.rfind(origin, 0) == 0 ? url.substr(origin.size()) : url, 110);
}

// The index sent with every read: what can be opened and how big it is.
inline std::string index_line(const digest::Page& pg) {
  std::string out = "\nopen with web_page page_id=" + pg.id + " part=…\n  text: all blocks (query or section=sN)";
  if (!pg.shot.empty()) out += "\n  screenshot: " + std::to_string(pg.shot_w) + "x" + std::to_string(pg.shot_h) + " JPEG (~" + std::to_string(pg.shot_w * pg.shot_h / 750) + " tokens)";
  if (pg.net.is_array() && !pg.net.empty()) {
    out += "\n  network: " + std::to_string(pg.net.size()) + " JSON responses the page fetched";
    for (size_t i = 0; i < pg.net.size() && i < 3; ++i)
      out += "\n    n=" + std::to_string(i) + " " + short_url(pg.net[i].value("url", ""), pg.origin) + " (" + std::to_string(pg.net[i].value("body", "").size() / 1024) + " KB)";
  }
  for (const json& c : pg.spider.is_object() ? pg.spider.value("captchas", json::array()) : json::array())
    out += "\n  captcha: " + c.value("type", "") + " at " + c.value("selector", "") + (c.value("token", 0) ? " (token present)" : "") + " — " + c.value("how", "");
  if (pg.spider.is_object())
    out += "\n  spider: " + std::to_string(pg.spider.value("items", json::array()).size()) + " item lists, " + std::to_string(pg.spider.value("forms", json::array()).size()) +
           " forms, " + std::to_string(pg.spider.value("images", json::array()).size()) + " images" + (pg.spider.value("next", "").empty() ? "" : ", next page") + ", code";
  return out;
}

inline std::string network(const digest::Page& pg, int n, const granular::Pick& pk, size_t max_chars) {
  if (!pg.net.is_array() || pg.net.empty()) return "no JSON responses were captured on this page";
  if (n >= 0 && n < static_cast<int>(pg.net.size())) {
    const json& e = pg.net[static_cast<size_t>(n)];
    std::string out = e.value("method", "") + " " + e.value("url", "") + " -> " + std::to_string(e.value("status", 0));
    if (!e.value("post", "").empty()) out += "\nrequest body: " + cut(e.value("post", ""), 600);
    const json headers = e.value("headers", json::object());  // items() must not iterate a temporary
    for (auto& [k, v] : headers.items()) out += "\n" + k + ": " + v.get<std::string>();
    const json body = json::parse(e.value("body", ""), nullptr, false);
    if (body.is_discarded()) return out + "\nbody is not valid JSON; first part:\n" + granular::clip(e.value("body", ""), std::min<size_t>(max_chars, 2000));
    if (!pk.path.empty() || !pk.fields.empty() || !pk.query.empty()) return out + "\n" + granular::select(body, pk, max_chars);
    std::string tree;
    granular::outline(body, "", 0, tree, std::min<size_t>(max_chars, 3000));
    return out + "\noutline (first element of each list). Ask for data with path=, fields=[...], query=, limit=:" + granular::clip(tree, std::min<size_t>(max_chars, 3000));
  }
  std::string out = "JSON responses (open one with n=):";
  for (size_t i = 0; i < pg.net.size(); ++i) {
    const json body = json::parse(pg.net[i].value("body", ""), nullptr, false);
    out += "\nn=" + std::to_string(i) + " " + pg.net[i].value("method", "") + " " + short_url(pg.net[i].value("url", ""), pg.origin) + " " +
           std::to_string(pg.net[i].value("body", "").size() / 1024) + " KB " + (body.is_discarded() ? "" : cut(shape(body), 200));
  }
  return cut(out, max_chars);
}

// Everything needed to write a crawler for this page, ending with a starting script.
inline std::string pack(const digest::Page& pg, size_t max_chars) {
  const json s = pg.spider.is_object() ? pg.spider : json::object();
  auto lit = [](const std::string& v) { return json(v).dump(-1, ' ', false, json::error_handler_t::replace); };  // a valid Python string
  std::string out = "page: " + pg.url;
  const json items = s.value("items", json::array());
  for (const json& g : items) {
    out += "\nitem list: " + g.value("selector", "") + "  (" + std::to_string(g.value("count", 0)) + " on the page)";
    for (auto& [name, f] : g["fields"].items()) out += "\n  " + name + ": " + f.value("css", "") + (f.contains("attr") ? " @" + f.value("attr", "") : "") + "  e.g. " + f.value("sample", "");
  }
  for (const json& c : s.value("captchas", json::array()))
    out += "\ncaptcha: " + c.value("type", "") + " at " + c.value("selector", "") + " box " + c.value("box", json::object()).dump() + (c.value("token", 0) ? " token present" : " no token") + " — " + c.value("how", "");
  if (!s.value("next", "").empty()) out += "\nnext page: " + s.value("next", "");
  for (const json& f : s.value("forms", json::array())) out += "\nform: " + f.value("method", "") + " " + f.value("action", "") + " fields " + f.value("fields", json::array()).dump(-1, ' ', false, json::error_handler_t::replace);
  if (pg.net.is_array() && !pg.net.empty()) out += "\nJSON endpoints (usually the best source; part=network n= shows each):";
  for (size_t i = 0; pg.net.is_array() && i < pg.net.size() && i < 5; ++i) out += "\n  n=" + std::to_string(i) + " " + pg.net[i].value("method", "") + " " + cut(pg.net[i].value("url", ""), 160);
  if (!pg.jsonld.empty()) out += "\nJSON-LD blocks: " + std::to_string(pg.jsonld.size()) + " (structured data embedded in the page)";
  const json images = s.value("images", json::array());
  for (size_t i = 0; i < images.size() && i < 8; ++i) out += std::string(i ? "" : "\nimages:") + "\n  " + images[i].value("src", "") + "  " + images[i].value("alt", "");

  out += "\n\nstarting script (not executed or verified; a site that needs the browser will refuse a plain client):\n"
         "```python\nimport requests\nfrom bs4 import BeautifulSoup\nfrom urllib.parse import urljoin\n\n"
         "H = {\"User-Agent\": \"Mozilla/5.0 (X11; Linux x86_64; rv:140.0) Gecko/20100101 Firefox/140.0\"}\n";
  if (!items.empty()) {
    const json& g = items[0];
    out += "url = " + lit(pg.url) + "\nsoup = BeautifulSoup(requests.get(url, headers=H, timeout=30).content, \"html.parser\")\n"
           "for item in soup.select(" + lit(g.value("selector", "")) + "):\n    row = {}\n";
    for (auto& [name, f] : g["fields"].items()) {
      out += "    el = item.select_one(" + lit(f.value("css", "")) + ")\n    row[" + lit(name) + "] = el and ";
      out += f.contains("attr") ? "urljoin(url, el.get(" + lit(f.value("attr", "")) + ", \"\"))\n" : std::string("el.get_text(\" \", strip=True)\n");
    }
    out += "    if row.get(\"link\"):\n        print(row)\n";
  } else if (pg.net.is_array() && !pg.net.empty()) {
    out += "r = requests." + std::string(pg.net[0].value("method", "") == "POST" ? "post(" : "get(") + lit(pg.net[0].value("url", "")) + ", headers=H, timeout=30" +
           (pg.net[0].value("post", "").empty() ? "" : ", data=" + lit(cut(pg.net[0].value("post", ""), 600))) + ")\nprint(r.status_code, r.json())\n";
  } else {
    out += "print(requests.get(" + lit(pg.url) + ", headers=H, timeout=30).status_code)\n";
  }
  return cut(out + "```", max_chars);
}

}  // namespace foxlane::spider
