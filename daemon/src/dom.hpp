// SPDX-License-Identifier: Apache-2.0
#pragma once
// DOM snapshot for the agent. Pruning happens ONLY on a copy (cloneNode) built by the script
// below: the live page is never changed, so captcha/anti-bot see an untouched DOM.
//
// Policy (--dom auto|full|pruned):
//   full   -> complete outerHTML
//   pruned -> pruned copy (no script/style/svg/iframe/comments, no hidden nodes, allow-listed
//             attributes, long text truncated); counts how much hidden text was removed
//             (a prompt-injection signal)
//   auto   -> "full" if the page has a captcha/challenge (Turnstile, reCAPTCHA, hCaptcha,
//             Cloudflare challenge), otherwise "pruned"
namespace dom {

inline const char* kScript = R"JS((mode) => {
  const d = document, root = d.documentElement;
  const sel = [
    '.cf-turnstile', 'input[name="cf-turnstile-response"]', '.g-recaptcha', 'textarea#g-recaptcha-response',
    '.h-captcha', 'iframe[src*="challenges.cloudflare.com"]', 'iframe[src*="recaptcha"]', 'iframe[src*="hcaptcha"]',
    '#challenge-form', '#cf-challenge-running', '#challenge-stage', 'script[src*="turnstile"]'
  ];
  const captcha = sel.some(s => { try { return !!d.querySelector(s); } catch (e) { return false; } }) ||
                  /just a moment|attention required|verifying you are human/i.test(d.title || '');
  const full = root.outerHTML;
  const chosen = mode === 'auto' ? (captcha ? 'full' : 'pruned') : mode;
  if (chosen === 'text') {
    const lines = [], paths = []; let hid = 0, n = 0;
    const pathOf = (el) => { const p = []; while (el && el.nodeType === 1 && el !== d.documentElement) {
      if (el.id && d.querySelectorAll('#' + CSS.escape(el.id)).length === 1) { p.unshift('#' + CSS.escape(el.id)); break; }
      let i = 1, s = el; while ((s = s.previousElementSibling)) if (s.tagName === el.tagName) i++;
      p.unshift(el.tagName.toLowerCase() + ':nth-of-type(' + i + ')'); el = el.parentElement; } return p.join(' > '); };
    const reg = (el) => { paths.push(pathOf(el)); return ++n; };
    const vis = (el) => { const cs = getComputedStyle(el);
      if (cs.display === 'none' || cs.visibility === 'hidden' || cs.visibility === 'collapse' || parseFloat(cs.opacity) === 0 || cs.fontSize === '0px') return false;
      const r = el.getBoundingClientRect(); return !(r.right < -1000 || r.bottom < -1000 || r.left > 100000); };
    const SKIP = new Set(['SCRIPT','STYLE','NOSCRIPT','SVG','LINK','META','TEMPLATE','HEAD','CANVAS','IFRAME']);
    const clip = (t, m) => { t = (t || '').replace(/\s+/g, ' ').trim(); return t.length > m ? t.slice(0, m) + '…' : t; };
    const BLOCK = /^(P|DIV|LI|TR|SECTION|ARTICLE|MAIN|HEADER|FOOTER|NAV|UL|OL|TABLE|FORM|BR|H[1-6])$/;
    let buf = '';
    const flush = () => { const t = buf.replace(/\s+/g, ' ').trim(); if (t) lines.push(t); buf = ''; };
    const walk = (el) => {
      if (SKIP.has(el.tagName.toUpperCase())) return;
      if (el.tagName !== 'BODY' && !vis(el)) { hid += (el.textContent || '').trim().length; return; }
      const tg = el.tagName;
      if (tg === 'A' && el.getAttribute('href')) { buf += ' [' + reg(el) + ' link ' + clip(el.innerText || el.getAttribute('aria-label') || el.title, 120) + ' -> ' + clip(el.getAttribute('href'), 200) + '] '; return; }
      if (tg === 'BUTTON' || (tg === 'INPUT' && /^(submit|button|reset)$/i.test(el.type))) { buf += ' [' + reg(el) + ' button ' + clip(el.innerText || el.value || el.getAttribute('aria-label'), 80) + '] '; return; }
      if (tg === 'INPUT' || tg === 'TEXTAREA' || tg === 'SELECT') {
        const lab = el.getAttribute('aria-label') || el.placeholder || el.name || el.id || '';
        buf += ' [' + reg(el) + ' ' + tg.toLowerCase() + (el.type && tg === 'INPUT' ? ':' + el.type : '') + ' ' + clip(lab, 60) + (el.type === 'password' ? '' : (el.value ? ' =' + clip(el.value, 60) : '')) + '] '; return; }
      if (tg === 'IMG') { const a = clip(el.alt, 80); if (a) buf += ' [img ' + a + '] '; return; }
      const blk = BLOCK.test(tg); if (blk) flush();
      if (/^H[1-6]$/.test(tg)) buf += '#'.repeat(+tg[1]) + ' ';
      for (const c of el.childNodes) { if (c.nodeType === 3) buf += c.textContent; else if (c.nodeType === 1) walk(c); }
      if (blk) flush();
    };
    if (d.body) walk(d.body); flush();
    const text = (d.title ? 'TITLE: ' + d.title + '\n' : '') + lines.join('\n');
    return { captcha, mode: 'text', bytes_full: full.length, bytes_out: text.length, hidden_text_removed: hid, html: text, paths };
  }
  if (chosen === 'full') return { captcha, mode: 'full', bytes_full: full.length, bytes_out: full.length, hidden_text_removed: 0, html: full };

  const DROP = new Set(['SCRIPT','STYLE','NOSCRIPT','SVG','LINK','META','TEMPLATE','IFRAME','OBJECT','EMBED','CANVAS','VIDEO','AUDIO','PICTURE','SOURCE','HEAD']);
  const KEEP = new Set(['id','class','href','src','alt','title','name','type','value','placeholder','for','action','method','role','aria-label','aria-expanded','aria-checked','data-testid','colspan','rowspan','selected','checked','disabled','required']);
  let hidden = 0;
  const isHidden = (el) => {
    const cs = getComputedStyle(el);
    if (cs.display === 'none' || cs.visibility === 'hidden' || cs.visibility === 'collapse') return true;
    if (parseFloat(cs.opacity) === 0 || cs.fontSize === '0px') return true;
    const r = el.getBoundingClientRect();
    if (r.width === 0 && r.height === 0 && cs.overflow === 'hidden') return true;
    if (r.right < -1000 || r.bottom < -1000 || r.left > 100000) return true;
    return false;
  };
  const build = (src) => {
    if (src.nodeType === 3) { const t = src.textContent.replace(/\s+/g, ' '); return t.trim() ? d.createTextNode(t.length > 2000 ? t.slice(0, 2000) + '…' : t) : null; }
    if (src.nodeType !== 1) return null;
    if (DROP.has(src.tagName.toUpperCase())) return null;
    if (src.tagName !== 'BODY' && isHidden(src)) { hidden += (src.textContent || '').trim().length; return null; }
    const out = d.createElement(src.tagName.toLowerCase());
    for (const a of src.attributes) {
      if (!KEEP.has(a.name)) continue;
      let v = a.value; if (v.length > 300) v = v.slice(0, 300) + '…';
      out.setAttribute(a.name, v);
    }
    for (const c of src.childNodes) { const n = build(c); if (n) out.appendChild(n); }
    return out;
  };
  const body = d.body ? build(d.body) : null;
  const html = '<title>' + (d.title || '').replace(/</g, '&lt;') + '</title>' + (body ? body.outerHTML : '');
  return { captcha, mode: 'pruned', bytes_full: full.length, bytes_out: html.length, hidden_text_removed: hidden, html };
})JS";

}  // namespace dom
