// SPDX-License-Identifier: Apache-2.0
#pragma once
// PDF text. Firefox shows a PDF in its built-in viewer, which renders only the pages on screen, so the DOM
// holds little of the text. This reads the loaded document itself and returns the same shape as
// dom::kBlocks: one section per page, paragraphs split on vertical gaps, plus the link annotations.
namespace foxlane::pdf {

inline const char* kPdf = R"JS(async () => {
  const sleep = (ms) => new Promise(r => setTimeout(r, ms));
  const w = (o) => (o && o.wrappedJSObject) || o;  // the viewer's objects arrive wrapped
  let doc = null;
  for (let i = 0; i < 100 && !doc; i++) {
    const app = window.PDFViewerApplication || (window.wrappedJSObject && window.wrappedJSObject.PDFViewerApplication);
    doc = app && w(app.pdfDocument);
    if (!doc) await sleep(100);
  }
  if (!doc) return null;
  const blocks = [], links = [], seen = new Set();
  let total = 0, n = 1;
  const t0 = Date.now();
  for (; n <= Math.min(doc.numPages, 80) && total < 600000 && Date.now() - t0 < 12000; n++) {
    const page = w(await doc.getPage(n));
    blocks.push({ k: 'h', l: 2, s: 'Page ' + n + ' of ' + doc.numPages, sec: n - 1, b: 0, m: 1, ld: 0 });
    let buf = '', y = null;
    const flush = () => { const s = buf.replace(/\s+/g, ' ').trim(); if (s) { blocks.push({ k: 'p', l: 0, s, sec: n - 1, b: 0, m: 1, ld: 0 }); total += s.length; } buf = ''; };
    for (const it of w(await page.getTextContent()).items) {
      if (typeof it.str !== 'string') continue;
      const ty = it.transform[5], h = it.height || 10;
      if (y !== null && Math.abs(y - ty) > h * 1.8 && buf.length > 80) flush();
      if (buf.length > 1200 && it.hasEOL) flush();
      buf += it.str + (it.hasEOL ? ' ' : '');
      if (it.str.trim()) y = ty;
    }
    flush();
    for (const a of w(await page.getAnnotations())) {
      const u = a.url || a.unsafeUrl;
      if (u && /^https?:/.test(u) && !seen.has(u) && links.length < 300) { seen.add(u); links.push({ t: u.slice(0, 120), h: u, b: blocks.length - 1, e: -1 }); }
    }
  }
  if (n <= doc.numPages) blocks.push({ k: 'p', l: 0, s: '(text stops at page ' + (n - 1) + ' of ' + doc.numPages + ')', sec: n - 2, b: 0, m: 1, ld: 0 });
  return { title: document.title || '', url: location.href, lang: '', desc: '', canon: '', jsonld: [], blocks, links, els: [], hidden: 0, captcha: false, bytes_full: total, mode: 'pdf' };
})JS";

}  // namespace foxlane::pdf
