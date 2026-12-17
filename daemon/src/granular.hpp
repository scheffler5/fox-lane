// SPDX-License-Identifier: Apache-2.0
#pragma once
// Fine-grained access to what a read captured, so the agent pays only for what it asks for:
//  - JSON responses: an outline first, then chosen paths, fields and rows (never the raw body);
//  - page text: only the passages and links that match some terms.
#include <algorithm>
#include <regex>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "digest.hpp"

namespace foxlane::granular {

using json = nlohmann::json;

inline size_t utf8_floor(const std::string& s, size_t i) {
  if (i >= s.size()) return s.size();
  while (i > 0 && (static_cast<unsigned char>(s[i]) & 0xC0) == 0x80) --i;
  return i;
}

inline std::string clip(const std::string& s, size_t max) { return s.size() <= max ? s : s.substr(0, utf8_floor(s, max)) + "…"; }

// Lowercase without Latin accents; at[i] is the offset in the original of byte i of the result.
inline std::string fold(const std::string& s, std::vector<size_t>* at = nullptr) {
  static const char* latin = "aaaaaaaceeeeiiiidnooooo ouuuuyts";  // U+00C0..U+00FF
  std::string out;
  for (size_t i = 0; i < s.size(); ++i) {
    const unsigned char c = static_cast<unsigned char>(s[i]);
    char r = static_cast<char>(c >= 'A' && c <= 'Z' ? c + 32 : c);
    const size_t from = i;
    if (c == 0xC3 && i + 1 < s.size()) r = latin[static_cast<unsigned char>(s[++i]) & 0x1F];
    out.push_back(r);
    if (at) at->push_back(from);
  }
  return out;
}

// "a|b|c" -> folded terms
inline std::vector<std::string> terms(const std::string& q) {
  std::vector<std::string> out;
  for (size_t i = 0; i <= q.size();) {
    size_t j = q.find('|', i);
    if (j == std::string::npos) j = q.size();
    if (j > i) out.push_back(fold(q.substr(i, j - i)));
    i = j + 1;
  }
  return out;
}

inline bool matches(const std::string& folded, const std::vector<std::string>& t) {
  for (const auto& w : t) if (folded.find(w) != std::string::npos) return true;
  return false;
}

// Links that lead to a document (PDF, office file, document viewer), in page order.
inline std::vector<digest::Link> documents(const digest::Page& pg, size_t max) {
  std::vector<digest::Link> out;
  for (const auto& l : pg.links) {
    if (out.size() >= max) break;
    const std::string u = fold(l.url);
    if (u.find(".pdf") == std::string::npos && u.find(".doc") == std::string::npos && u.find("documento") == std::string::npos && u.find("/download") == std::string::npos) continue;
    if (std::none_of(out.begin(), out.end(), [&](const digest::Link& x) { return x.url == l.url; })) out.push_back(l);
  }
  return out;
}

// ---- page text: passages and links that match ----
inline std::string find(const digest::Page& pg, const std::string& q, size_t max_chars) {
  const auto t = terms(q);
  if (t.empty()) return "find: give one or more terms separated by |";
  std::string all;
  for (const auto& b : pg.blocks) if (!b.boil) all += b.text + "\n";
  if (const std::string body = fold(all); !matches(body, t)) { all.clear(); for (const auto& b : pg.blocks) all += b.text + "\n"; }
  std::vector<size_t> at;
  const std::string f = fold(all, &at);
  std::vector<std::pair<size_t, size_t>> spans;  // in folded offsets, merged
  std::vector<size_t> hits;
  for (const auto& w : t)
    for (size_t p = f.find(w); p != std::string::npos; p = f.find(w, p + w.size())) hits.push_back(p);
  std::sort(hits.begin(), hits.end());
  for (size_t p : hits) {
    const size_t a = p > 100 ? p - 100 : 0, b = std::min(f.size(), p + 180);
    if (!spans.empty() && a <= spans.back().second) spans.back().second = std::max(spans.back().second, b);
    else spans.push_back({a, b});
  }
  std::string out = std::to_string(hits.size()) + " matches in the text";
  const size_t text_budget = max_chars * 7 / 10;
  size_t shown = 0;
  for (const auto& [a, b] : spans) {
    const size_t x = utf8_floor(all, at[a]), y = b < f.size() ? utf8_floor(all, at[b]) : all.size();
    std::string piece = all.substr(x, y - x);
    std::replace(piece.begin(), piece.end(), '\n', ' ');
    if (out.size() + piece.size() > text_budget) break;
    out += "\n- " + piece;
    ++shown;
  }
  if (shown < spans.size()) out += "\n(" + std::to_string(spans.size() - shown) + " more passages; raise max_tokens or narrow the terms)";
  std::string links;
  std::vector<std::string> seen;
  for (const auto& l : pg.links) {
    if (!matches(fold(l.text + " " + l.url), t) || std::find(seen.begin(), seen.end(), l.url) != seen.end()) continue;
    // A link whose text is its own address is written once.
    const std::string line = l.text.rfind("http", 0) == 0 ? "\n- " + l.url : "\n- " + clip(l.text, 80) + " -> " + l.url;
    if (seen.size() >= 10 || out.size() + links.size() + line.size() > max_chars) break;
    seen.push_back(l.url);
    links += line;
  }
  if (!links.empty()) out += "\nmatching links:" + links;
  // Attached documents often hold the fact that was asked for while naming none of the terms: always list a few.
  std::string docs;
  for (const auto& l : documents(pg, 3))
    if (std::find(seen.begin(), seen.end(), l.url) == seen.end()) docs += "\n- " + clip(l.text, 80) + " -> " + l.url;
  return docs.empty() || out.size() + docs.size() > max_chars + 1200 ? out : out + "\nattached documents (open if the answer is not above):" + docs;
}

// ---- records: one short line per asked field ----
// Passages that answer a field: lines naming one of its terms, ranked by what they carry:
// 4 = a date on a line that begins with the term (a schedule row), 3 = a date, 2 = another number, 1 = plain text, 0 = a heading (says where the answer is, not what it is).
struct Answer { int score; std::string text; };

inline const std::regex& date_pattern() {
  static const std::regex re(
      "\\b[0-3]?\\d/[01]?\\d(/\\d{2,4})?\\b|\\b20\\d\\d-[01]\\d-[0-3]\\d\\b|"
      "\\b[0-3]?\\d(o| de| of)? (de )?(janeiro|fevereiro|marco|abril|maio|junho|julho|agosto|setembro|outubro|novembro|dezembro|"
      "january|february|march|april|may|june|july|august|september|october|november|december)\\b");
  return re;
}

// "[text](address)" -> "text", bare addresses dropped: an address is neither an answer nor a mention.
inline std::string unlink(const std::string& s) {
  std::string out;
  for (size_t i = 0; i < s.size();) {
    if (s.compare(i, 2, "](") == 0) {
      const size_t j = s.find(')', i + 2);
      if (j != std::string::npos) { i = j + 1; continue; }
    }
    if (s.compare(i, 7, "http://") == 0 || s.compare(i, 8, "https://") == 0) {
      while (i < s.size() && s[i] != ' ' && s[i] != ')' && s[i] != ']') ++i;
      continue;
    }
    if (s[i] != '[') out += s[i];
    ++i;
  }
  return out;
}

inline std::vector<Answer> answers(const digest::Page& pg, const std::string& q, size_t max) {
  const auto t = terms(q);
  std::vector<std::string> lines;  // table and list blocks hold one fact per line
  for (const auto& b : pg.blocks) {
    if (b.boil) continue;
    for (size_t i = 0; i < b.text.size();) {
      size_t j = b.text.find('\n', i);
      if (j == std::string::npos) j = b.text.size();
      if (std::string l = unlink(b.text.substr(i, j - i)); l.find_first_not_of(" |\t") != std::string::npos) lines.push_back(std::move(l));
      i = j + 1;
    }
  }
  std::vector<Answer> found;
  for (size_t n = 0; n < lines.size() && found.size() < 200; ++n) {
    std::string s = lines[n];
    std::vector<size_t> map;
    std::string f = fold(s, &map);
    std::vector<size_t> hits;
    for (const auto& w : t)
      for (size_t p = f.find(w); p != std::string::npos && hits.size() < 40; p = f.find(w, p + w.size())) hits.push_back(p);
    if (hits.empty()) continue;
    std::sort(hits.begin(), hits.end());
    std::smatch d;
    // The value follows its label; bounded window, a far date belongs to something else.
    auto dated = [&](size_t from) {
      const std::string w = f.substr(from, 200);
      if (!std::regex_search(w, d, date_pattern())) return std::string::npos;
      size_t end = static_cast<size_t>(d.position(0) + d.length(0));
      // Ranges ("12 March to 12 April"): keep a second date that follows closely.
      std::smatch next;
      if (std::regex_search(w.cbegin() + static_cast<std::ptrdiff_t>(end), w.cend(), next, date_pattern()) && next.position(0) < 30) end += static_cast<size_t>(next.position(0) + next.length(0));
      return from + end;
    };
    // A label whose value sits on one of the next two lines (schedule tables, definition lists).
    std::string joined = s;
    for (size_t k = 1; k <= 2 && s.back() != '.' && s[0] != '#' && dated(hits.front()) == std::string::npos && s.size() < 160 && n + k < lines.size() && lines[n + k].size() < 160; ++k) {
      std::vector<size_t> m2;
      joined += " " + lines[n + k];
      const std::string f2 = fold(joined, &m2);
      if (std::regex_search(f2, d, date_pattern())) { s = joined; f = f2; map = m2; }
    }
    const bool heading = s.size() < 120 && (s.rfind("#", 0) == 0 || s.rfind("**", 0) == 0);
    size_t covered = 0;  // a flattened table is one long line: every mention counts, once
    for (const size_t at : hits) {
      if (at < covered) continue;
      const size_t end = dated(at);
      const size_t a = at > 60 ? at - 60 : 0;
      const size_t b = std::min(f.size(), end != std::string::npos ? end + 9 : at + 130);
      covered = b;
      const size_t x = utf8_floor(s, map[a]), y = b < f.size() ? utf8_floor(s, map[b]) : s.size();
      const std::string piece = s.substr(x, y - x);
      const int score = end != std::string::npos ? (at < 4 ? 4 : 3) : heading ? 0 : piece.find_first_of("0123456789") != std::string::npos ? 2 : 1;
      if (std::none_of(found.begin(), found.end(), [&](const Answer& x) { return x.text == piece; })) found.push_back({score, piece});
    }
  }
  std::stable_sort(found.begin(), found.end(), [](const Answer& a, const Answer& b) { return a.score > b.score; });
  // Dated answers get one more slot: schedules list several steps and the first is not always the one asked.
  if (!found.empty() && found.front().score >= 3) ++max;
  if (found.size() > max) found.resize(max);
  while (found.size() > 1 && found.back().score < std::min(found.front().score, 3)) found.pop_back();
  return found;
}

// Links of a page whose text or address matches, in page order.
inline std::vector<digest::Link> links_matching(const digest::Page& pg, const std::string& q, size_t max) {
  const auto t = terms(q);
  std::vector<digest::Link> out;
  for (const auto& l : pg.links) {
    if (out.size() >= max) break;
    if (l.url.rfind("http", 0) != 0 || l.url == pg.url || !matches(fold(l.text + " " + l.url), t)) continue;
    if (std::none_of(out.begin(), out.end(), [&](const digest::Link& x) { return x.url == l.url; })) out.push_back(l);
  }
  return out;
}

// ---- JSON: outline ----
inline void outline(const json& v, const std::string& path, int depth, std::string& out, size_t max) {
  if (out.size() > max) return;
  if (v.is_object()) {
    for (auto& [k, x] : v.items()) {
      const std::string p = path.empty() ? k : path + "." + k;
      if (x.is_structured() && depth < 3) {
        out += "\n" + p + (x.is_array() ? " [" + std::to_string(x.size()) + "]" : "");
        outline(x.is_array() ? (x.empty() ? json() : x[0]) : x, x.is_array() ? p + ".0" : p, depth + 1, out, max);
      } else {
        out += "\n" + p + " = " + clip(x.dump(-1, ' ', false, json::error_handler_t::replace), 60);
      }
      if (out.size() > max) return;
    }
  } else if (v.is_array()) {
    out += "\n" + (path.empty() ? std::string("(root)") : path) + " [" + std::to_string(v.size()) + "]";
    if (!v.empty() && depth < 3) outline(v[0], path.empty() ? "0" : path + ".0", depth + 1, out, max);
  } else if (!v.is_null()) {
    out += "\n" + path + " = " + clip(v.dump(-1, ' ', false, json::error_handler_t::replace), 60);
  }
}

// Dot path: object keys and array indexes. Returns nullptr when absent.
inline const json* walk(const json& v, const std::string& path) {
  const json* cur = &v;
  for (size_t i = 0; i < path.size();) {
    size_t j = path.find('.', i);
    if (j == std::string::npos) j = path.size();
    const std::string k = path.substr(i, j - i);
    if (cur->is_object() && cur->contains(k)) cur = &(*cur)[k];
    else if (cur->is_array() && !k.empty() && k.size() < 7 && k.find_first_not_of("0123456789") == std::string::npos && std::stoul(k) < cur->size()) cur = &(*cur)[std::stoul(k)];
    else return nullptr;
    i = j + 1;
  }
  return cur;
}

inline json shorten(const json& v, size_t max) {
  if (v.is_string()) {
    const std::string& s = v.get_ref<const std::string&>();
    // An address cut short is useless: the agent would request it and get a 404.
    const bool url = (s.rfind("http", 0) == 0 || s.rfind("/", 0) == 0) && s.find(' ') == std::string::npos && s.size() < 2000;
    return url ? s : clip(s, max);
  }
  if (v.is_array()) { json a = json::array(); for (const auto& x : v) { if (a.size() == 10) { a.push_back("… " + std::to_string(v.size()) + " in total"); break; } a.push_back(shorten(x, max)); } return a; }
  if (v.is_object()) { json o = json::object(); for (auto& [k, x] : v.items()) o[k] = shorten(x, max); return o; }
  return v;
}

struct Pick { std::string path, query; std::vector<std::string> fields; size_t limit = 20, offset = 0; };

// Rows of the value at `path`, one per line, only the asked fields, optionally filtered.
inline std::string select(const json& body, const Pick& pk, size_t max_chars) {
  const json* v = walk(body, pk.path);
  if (!v) return "no such path: " + pk.path + " (call without path/fields to see the outline)";
  const auto t = terms(pk.query);
  const json one = json::array({*v});
  const json& rows = v->is_array() ? *v : one;
  std::string out;
  size_t matched = 0, shown = 0;
  bool full = false;
  for (const auto& row : rows) {
    if (!t.empty() && !matches(fold(row.dump(-1, ' ', false, json::error_handler_t::replace)), t)) continue;
    if (matched++ < pk.offset || shown >= pk.limit || full) continue;
    json r = row;
    if (!pk.fields.empty()) {
      r = json::object();
      for (const auto& f : pk.fields) if (const json* x = walk(row, f)) r[f] = *x;
    }
    const std::string line = "\n" + clip(shorten(r, 200).dump(-1, ' ', false, json::error_handler_t::replace), max_chars);
    if (out.size() + line.size() > max_chars && shown) { full = true; continue; }
    out += line;
    ++shown;
  }
  std::string head = std::to_string(shown) + " of " + std::to_string(matched) + " rows" + (pk.offset ? " from offset " + std::to_string(pk.offset) : "");
  if (pk.offset + shown < matched) head += "; next offset=" + std::to_string(pk.offset + shown);
  return head + out;
}

}  // namespace foxlane::granular
