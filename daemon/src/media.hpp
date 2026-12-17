// SPDX-License-Identifier: Apache-2.0
#pragma once
// view=media: what the page's <video>/<audio> elements say, from their own caption tracks. No download of
// the media and no speech recognition: standard HTML text tracks only (embedded players are just listed).

namespace foxlane::media {

// (maxChars, query) => {mode, html, tracks_read}
inline const char* kMedia = R"JS(async (max, query) => {
  const fmt = s => { s = Math.floor(s); const h = Math.floor(s / 3600), m = Math.floor(s / 60) % 60;
    return (h ? h + ':' + String(m).padStart(2, '0') : m) + ':' + String(s % 60).padStart(2, '0'); };
  const norm = s => s.normalize('NFD').replace(/[̀-ͯ]/g, '').toLowerCase();
  const words = [...new Set(norm(query).split(/[^\p{L}\p{N}]+/u).filter(w => w.length > 2))];
  const out = [], paras = [];
  let read = 0;
  const els = [...document.querySelectorAll('video,audio')];
  for (const [i, el] of els.entries()) {
    const src = el.currentSrc || el.src || el.querySelector('source')?.src || '';
    out.push(`## ${el.tagName.toLowerCase()} ${i + 1}` + (isFinite(el.duration) ? ` (${fmt(el.duration)})` : '') + (src.startsWith('http') ? ` ${src}` : ''));
    const tracks = [...el.textTracks].filter(t => ['subtitles', 'captions', 'descriptions'].includes(t.kind));
    if (!tracks.length) { out.push('no caption track'); continue; }
    const lang = (document.documentElement.lang || '').slice(0, 2);
    const t = tracks.find(t => lang && t.language.startsWith(lang)) || tracks[0];
    out.push('tracks: ' + tracks.map(t => t.language || t.label || t.kind).join(', ') + `; showing ${t.language || t.label || t.kind}`);
    t.mode = 'hidden';  // makes the browser load the cues without drawing them
    for (let n = 0; n < 50 && !(t.cues && t.cues.length); n++) await new Promise(r => setTimeout(r, 100));
    if (!t.cues || !t.cues.length) { out.push('captions did not load (blocked, cross-origin or empty)'); continue; }
    read++;
    let p = null, last = '';
    for (const c of t.cues) {
      const text = c.text.replace(/<[^>]*>/g, '').replace(/\s+/g, ' ').trim();
      if (!text || text === last) continue;
      last = text;
      if (!p || c.startTime - p.start > 30) paras.push(p = { media: i + 1, start: c.startTime, text: '' });
      p.text += (p.text ? ' ' : '') + text;
    }
  }
  const frames = [...document.querySelectorAll('iframe')].map(f => f.src)
    .filter(s => /youtube(-nocookie)?\.com\/embed|player\.vimeo|dailymotion\.com\/embed|soundcloud\.com\/player/.test(s));
  if (frames.length) out.push('embedded players (not readable here; open the address itself): ' + frames.slice(0, 5).join(' '));
  if (!els.length && !frames.length) out.push('no video or audio element on this page');

  let chosen = paras;
  if (words.length) {
    const score = p => { const t = norm(p.text); return words.filter(w => t.includes(w)).length; };
    chosen = paras.map(p => [score(p), p]).filter(x => x[0] > 0).sort((a, b) => b[0] - a[0]).map(x => x[1]);
    if (paras.length && !chosen.length) out.push('(no caption passage matched the query; showing the start)');
    if (!chosen.length) chosen = paras;
  }
  let used = out.join('\n').length;
  const fit = [];
  for (const p of chosen) {
    const line = `[${p.media} @ ${fmt(p.start)}] ${p.text}`;
    if (used + line.length > max) break;
    used += line.length + 1; fit.push([p, line]);
  }
  fit.sort((a, b) => a[0].media - b[0].media || a[0].start - b[0].start);
  out.push(...fit.map(x => x[1]));
  if (fit.length < paras.length) out.push(`(${fit.length} of ${paras.length} caption passages shown; use query or a larger max_tokens)`);
  return { mode: 'media', html: out.join('\n'), tracks_read: read };
})JS";

}  // namespace foxlane::media
