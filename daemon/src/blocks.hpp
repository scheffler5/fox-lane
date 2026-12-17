// SPDX-License-Identifier: Apache-2.0
#pragma once
// Markdown block extractor. Runs in the page WITHOUT modifying it: walks the DOM and returns a list
// of blocks (headings, paragraphs, items, tables, code) already in Markdown, flagged as
// "boilerplate" (nav/footer/cookies/ads) or main content, plus links and metadata.
// Relevance selection and compression happen in C++ (digest.hpp), over these blocks.
namespace dom {

inline const char* kBlocks = R"JS(() => {
  const d = document, B = d.body || d.documentElement, loc = location;
  const SKIP = new Set(['SCRIPT','STYLE','NOSCRIPT','TEMPLATE','SVG','IFRAME','CANVAS','OBJECT','EMBED','LINK','META','HEAD','AUDIO','VIDEO','MAP','SELECT','OPTION','DATALIST','INPUT','BUTTON','TEXTAREA']);
  const BLOCK = new Set(['P','DIV','SECTION','ARTICLE','MAIN','ASIDE','HEADER','FOOTER','NAV','UL','OL','LI','DL','DT','DD','TABLE','THEAD','TBODY','TFOOT','TR','TD','TH','BLOCKQUOTE','PRE','FIGURE','FIGCAPTION','FORM','FIELDSET','DETAILS','SUMMARY','H1','H2','H3','H4','H5','H6','HR','BODY','HTML','ADDRESS','CENTER']);
  const BOILTAG = new Set(['NAV','FOOTER','ASIDE']);
  const BOILROLE = new Set(['navigation','banner','contentinfo','complementary','search']);
  const BOILRE = /(^|[\s_-])(cookie|cookies|consent|gdpr|ccpa|advert|advertisement|sponsor|sponsored|newsletter|subscribe|popup|modal|breadcrumb|breadcrumbs|sidebar|social|related|recommended|promo|toolbar|navbox|catlinks|toc|skip-link|skiplink|footer|masthead)([\s_-]|$)/i;
  const NOISE = /(^|\s)(mw-editsection|noprint|sr-only|visually-hidden|screen-reader-text|mw-jump-link)(\s|$)/;
  const TRACK = /^(utm_|at_|fbclid$|gclid$|mc_|ref$|ref_$|igshid$|yclid$|msclkid$)/i;
  const hasMain = !!d.querySelector('main,article,[role=main]');
  const captchaSel = ['.cf-turnstile','input[name="cf-turnstile-response"]','.g-recaptcha','textarea#g-recaptcha-response','.h-captcha',
    'iframe[src*="challenges.cloudflare.com"]','iframe[src*="recaptcha"]','iframe[src*="hcaptcha"]','#challenge-form','#cf-challenge-running','#challenge-stage'];
  const captcha = captchaSel.some(s => { try { return !!d.querySelector(s); } catch (e) { return false; } }) ||
                  /just a moment|attention required|verifying you are human|security check/i.test(d.title || '');
  const blocks = [], links = [], seenLink = new Set();
  let hidden = 0, sec = -1, secCount = 0, tc = 0, lc = 0, total = 0;
  const MAXB = 6000, MAXC = 3000000;
  const vis = (el) => { try { return !el.hidden && el.getAttribute('aria-hidden') !== 'true' && (el.checkVisibility ? el.checkVisibility() : true); } catch (e) { return true; } };
  const cls = (el) => (typeof el.className === 'string' ? el.className : '');
  const isNoise = (el) => NOISE.test(cls(el)) || (el.tagName === 'SUP' && /(^|\s)reference(\s|$)/.test(cls(el)));
  // Interactive elements: referenced by CSS PATH (the page is never marked or changed).
  const els = [], elMap = new Map(); let nLinkEls = 0;
  const pathOf = (el) => { const p = []; while (el && el.nodeType === 1 && el !== d.documentElement) {
    if (el.id && d.querySelectorAll('#' + CSS.escape(el.id)).length === 1) { p.unshift('#' + CSS.escape(el.id)); break; }
    let i = 1, s = el; while ((s = s.previousElementSibling)) if (s.tagName === el.tagName) i++;
    p.unshift(el.tagName.toLowerCase() + ':nth-of-type(' + i + ')'); el = el.parentElement; } return p.join(' > '); };
  const nameOf = (el) => {
    let n = el.getAttribute('aria-label') || '';
    if (!n && el.labels && el.labels.length) n = el.labels[0].textContent || '';
    if (!n) n = el.getAttribute('placeholder') || '';
    if (!n && /^(button|submit|reset)$/i.test(el.type || '')) n = el.value || '';
    if (!n) n = el.getAttribute('title') || '';
    if (!n) n = el.textContent || '';
    if (!n) { const im = el.querySelector && el.querySelector('img[alt]'); if (im) n = im.alt; }
    if (!n) n = el.getAttribute('name') || el.id || '';
    return n.replace(/\s+/g, ' ').trim().slice(0, 80);
  };
  const reg = (el) => {
    if (elMap.has(el)) return elMap.get(el);
    const tag = el.tagName.toLowerCase();
    if (tag === 'a' ? nLinkEls >= 800 : els.length - nLinkEls >= 250) return -1;
    if (tag === 'a') nLinkEls++;
    const ty = (el.getAttribute('type') || el.getAttribute('role') || '').toLowerCase();
    els.push({ t: tag, ty, n: nameOf(el), p: pathOf(el), h: tag === 'a' ? (el.href || '') : '', ph: el.getAttribute('placeholder') || '',
               v: (ty === 'password' ? '' : (el.value !== undefined && tag !== 'button' ? String(el.value).slice(0, 80) : '')), d: !!el.disabled, c: !!el.checked,
               b: el.closest('nav,footer,aside,[role=navigation],[role=banner],[role=contentinfo],[role=complementary]') ? 1 : 0 });
    elMap.set(el, els.length - 1); return els.length - 1;
  };

  const inl = (node, plain) => {
    if (node.nodeType === 3) { const t = node.nodeValue; tc += t.length; return t; }
    if (node.nodeType !== 1) return '';
    const tag = node.tagName.toUpperCase();
    if (SKIP.has(tag)) return '';
    if (isNoise(node)) return '';
    if (!vis(node)) { hidden += (node.textContent || '').length; return ''; }
    if (tag === 'BR') return ' ';
    if (tag === 'IMG') return '';
    let s = ''; for (const c of node.childNodes) s += inl(c, plain);
    if (plain) return s;
    if (tag === 'LI') return ' · ' + s + ' ';
    if (tag === 'DIV' || tag === 'P' || tag === 'DD' || tag === 'DT' || tag === 'TR') return ' ' + s + ' ';
    switch (tag) {
      case 'A': {
        const t = s.replace(/\s+/g, ' ').trim(); if (!t || /^\[?(±|edit|v|t|e|\+)\]?$/i.test(t)) return '';
        lc += t.length;
        const h = node.getAttribute('href');
        if (!h || h[0] === '#' || /^javascript:/i.test(h)) return t;
        let u; try { u = new URL(h, d.baseURI); } catch (e) { return t; }
        if (u.protocol !== 'http:' && u.protocol !== 'https:' && u.protocol !== 'mailto:' && u.protocol !== 'tel:') return t;
        u.hash = '';
        const ks = []; u.searchParams.forEach((v, k) => ks.push(k)); for (const k of ks) if (TRACK.test(k)) u.searchParams.delete(k);
        const abs = u.href, short = u.origin === loc.origin ? (u.pathname + u.search) : abs;
        const ei = reg(node);
        if (links.length < 1500 && !seenLink.has(abs)) { seenLink.add(abs); links.push({ t: t.slice(0, 120), h: abs, b: blocks.length, e: ei }); }
        return '[' + t + '](' + short + ')';
      }
      case 'STRONG': case 'B': { const t = s.trim(); return t ? ' **' + t + '** ' : s; }
      case 'EM': case 'I': { const t = s.trim(); return t ? ' *' + t + '* ' : s; }
      case 'CODE': case 'KBD': case 'SAMP': { const t = s.trim(); return t ? '`' + t + '`' : s; }
    }
    return s;
  };
  const clean = (s) => s.replace(/[ \t ​]+/g, ' ').replace(/ ?\n ?/g, '\n').replace(/\*\* \*\*/g, ' ').trim().replace(/^[·\s]+/, '');
  const emit = (ctx, k, s, level) => {
    s = clean(s);
    const ld = tc > 0 ? lc / tc : 0; tc = 0; lc = 0;
    if (!s) return;
    if (blocks.length >= MAXB || total > MAXC) return;
    total += s.length;
    blocks.push({ k, l: level || 0, s, sec, b: ctx.boil ? 1 : 0, m: (ctx.main || !hasMain) ? 1 : 0, ld: Math.round(ld * 100) / 100 });
  };
  const hasBlockChild = (el) => { for (const c of el.children) if (BLOCK.has(c.tagName.toUpperCase())) return true; return false; };
  const cell = (c) => clean(inl(c)).replace(/\s*\n\s*/g, ' ').slice(0, 160);

  const table = (el, ctx) => {
    const rows = [...el.rows].filter(r => vis(r)); if (!rows.length) return;
    const cells = r => [...r.cells].filter(vis);
    const kvRows = rows.filter(r => { const c = cells(r); return c.length === 2 && c[0].tagName === 'TH'; }).length;
    const lines = [];
    if (kvRows >= rows.length / 2) {
      for (const r of rows.slice(0, 90)) { const c = cells(r); tc = 0; lc = 0;
        if (c.length === 2) { const k = cell(c[0]), v = cell(c[1]); if (k || v) lines.push(k + ': ' + v); }
        else if (c.length === 1) { const t = cell(c[0]); if (t) lines.push('**' + t + '**'); }
        else if (c.length > 2) lines.push(c.map(cell).filter(Boolean).join(' | ')); }
      emit(ctx, 'kv', lines.join('\n')); return;
    }
    rows.slice(0, 80).forEach((r, i) => { const c = cells(r).map(cell); lines.push('| ' + c.join(' | ') + ' |'); if (i === 0) lines.push('|' + c.map(() => '---').join('|') + '|'); });
    if (rows.length > 80) lines.push('(… ' + (rows.length - 80) + ' linhas omitidas)');
    emit(ctx, 'table', lines.join('\n'));
  };
  const isData = (el) => el.rows && el.rows.length >= 2 && (/(^|\s)(infobox|wikitable|data|vevent)(\s|$)/i.test(cls(el)) || (!el.querySelector('table') && (el.querySelector('th') || el.caption)));
  const listDepth = (el) => { let n = 0; for (let p = el.parentElement; p; p = p.parentElement) { const t = p.tagName; if (t === 'UL' || t === 'OL') n++; } return Math.min(n, 4); };

  const walk = (el, pctx, depth) => {
    const tag = el.tagName.toUpperCase();
    if (SKIP.has(tag) || isNoise(el)) return;
    if (!vis(el)) { hidden += (el.textContent || '').length; return; }
    const role = el.getAttribute('role');
    const idc = (el.id || '') + ' ' + cls(el);
    const ctx = { boil: pctx.boil || BOILTAG.has(tag) || (tag === 'HEADER' && !pctx.main) || (role && BOILROLE.has(role)) || BOILRE.test(idc),
                  main: pctx.main || tag === 'MAIN' || tag === 'ARTICLE' || role === 'main' };
    if (/^H[1-6]$/.test(tag)) {
      const t = clean(inl(el, true)); tc = 0; lc = 0;
      if (t) { sec = secCount++; if (blocks.length < MAXB) blocks.push({ k: 'h', l: +tag[1], s: t, sec, b: ctx.boil ? 1 : 0, m: (ctx.main || !hasMain) ? 1 : 0, ld: 0 }); }
      return;
    }
    if (tag === 'TABLE' && isData(el)) { table(el, ctx); return; }
    if (tag === 'PRE') { const t = (el.textContent || '').replace(/\s+$/, ''); tc = 0; lc = 0; if (t.trim()) emit(ctx, 'code', t.slice(0, 2000)); return; }
    if (tag === 'TR') {
      const cs = [...el.children].filter(c => (c.textContent || '').trim());
      if (cs.length && cs.every(c => !hasBlockChild(c) || !(c.querySelector('p,ul,ol,table,h1,h2,h3,h4,h5,h6')))) {
        emit(ctx, 'p', cs.filter(vis).map(c => inl(c)).join(' ')); return;
      }
    }
    const kind = tag === 'LI' ? 'li' : (tag === 'BLOCKQUOTE' ? 'quote' : 'p');
    const lvl = tag === 'LI' ? listDepth(el) : 0;
    if (depth > 200 || !hasBlockChild(el)) { emit(ctx, kind, inl(el), lvl); return; }
    let buf = '';
    const flush = () => { if (buf.trim()) emit(ctx, kind, buf, lvl); else { tc = 0; lc = 0; } buf = ''; };
    for (const c of el.childNodes) {
      if (c.nodeType === 3) { buf += c.nodeValue; tc += c.nodeValue.length; }
      else if (c.nodeType === 1) { if (BLOCK.has(c.tagName.toUpperCase())) { flush(); walk(c, ctx, depth + 1); } else buf += inl(c); }
    }
    flush();
  };
  walk(B, { boil: false, main: false }, 0);
  for (const el of d.querySelectorAll('input:not([type=hidden]),select,textarea,button,[role=button],[role=checkbox],[role=radio],[role=tab],[role=menuitem],[role=switch],[role=combobox],[role=searchbox],[contenteditable=""],[contenteditable="true"],summary'))
    if (vis(el)) reg(el);
  const meta = (n) => { const e = d.querySelector('meta[name="' + n + '"],meta[property="' + n + '"]'); return e ? (e.content || '') : ''; };
  const jsonld = [...d.querySelectorAll('script[type="application/ld+json"]')].slice(0, 3).map(s => { try { return JSON.stringify(JSON.parse(s.textContent)); } catch (e) { return ''; } }).filter(x => x && x.length < 4000);
  const can = d.querySelector('link[rel=canonical]');
  return { title: d.title || '', url: loc.href, lang: d.documentElement.lang || '', desc: meta('description') || meta('og:description'),
           canon: can ? can.href : '', jsonld, blocks, links, els, hidden, captcha, bytes_full: d.documentElement.outerHTML.length };
})JS";

}  // namespace dom
