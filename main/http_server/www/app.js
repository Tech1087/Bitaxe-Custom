'use strict';
/* Bitaxe web interface. No framework and nothing loaded from the internet. */
const $ = (q, r = document) => r.querySelector(q), $$ = (q, r = document) => [...r.querySelectorAll(q)];
const esc = s => String(s ?? '').replace(/[&<>"']/g, c => ({'&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;'}[c]));
const store = {
  get(k, d) { try { const v = localStorage.getItem(k); return v === null ? d : JSON.parse(v); } catch { return d; } },
  set(k, v) { try { localStorage.setItem(k, JSON.stringify(v)); } catch { /* private window */ } }
};
let ready = false, S = null, cores = null, T = null, U = null, asicOpts = null, fails = 0, restartNeeded = false, page = '', firstVersion = null, waitingForRestart = false;

/* ---------- numbers ---------- */
const has = v => typeof v === 'number' && isFinite(v);
const fx = (v, d = 0) => has(v) ? v.toLocaleString('en-US', {minimumFractionDigits: d, maximumFractionDigits: d}) : '–';
const pick = v => v >= 100 ? 0 : v >= 10 ? 1 : 2;
const si = (v, d) => {
  if (!has(v)) return '–';
  if (v < 1e5) return fx(v, v < 10 && v % 1 ? 2 : 0);
  const u = ['', 'K', 'M', 'G', 'T', 'P', 'E']; let i = 0;
  while (v >= 1000 && i < 6) { v /= 1000; i++; }
  return fx(v, d ?? pick(v)) + ' ' + u[i];
};
const words = v => { const u = ['', ' thousand', ' million', ' billion', ' trillion']; let i = 0; while (v >= 1000 && i < 4) { v /= 1000; i++; } return fx(v, v < 10 && i ? 1 : 0) + u[i]; };
/* How much larger a share must be to make a block. Tiny percentages are unreadable. */
const toBlock = (d, net) => !(d > 0) || !(net > 0) ? '–' : d >= net ? 'this was a block' : words(net / d) + ' × this';
const hash = gh => !has(gh) ? ['–', 'H/s'] : gh >= 1000 ? [fx(gh / 1000, 2), 'TH/s'] : [fx(gh, gh >= 100 ? 0 : 1), 'GH/s'];
const hs = gh => hash(gh).join(' ');
const ms = v => !has(v) || v < 0 ? '–' : fx(v, v < 10 ? 1 : 0);
const pct = (v, d = 2) => has(v) ? fx(v, d) + '%' : '–';
const dur = s => {
  if (!has(s) || s < 0) return '–';
  if (s < 60) return fx(s, s < 10 && s % 1 ? 1 : 0) + ' s';
  if (s < 3600) return Math.floor(s / 60) + ' min ' + Math.floor(s % 60) + ' s';
  if (s < 86400) return Math.floor(s / 3600) + ' h ' + Math.floor(s % 3600 / 60) + ' min';
  return Math.floor(s / 86400) + ' d ' + Math.floor(s % 86400 / 3600) + ' h';
};
const ago = s => has(s) && s >= 0 ? dur(s) + ' ago' : 'none yet';
const wrap = (html, cls) => cls ? `<span class="${cls}">${html}</span>` : html;

/* ---------- talking to the miner ---------- */
let token = store.get('token', '');
class ApiError extends Error { constructor(status, msg) { super(msg); this.status = status; } }
async function api(path, method = 'GET', body, opt = {}) {
  const h = {'X-Requested-With': 'XMLHttpRequest'};
  if (token) h.Authorization = 'Basic ' + token;
  if (body !== undefined) h['Content-Type'] = 'application/json';
  const c = new AbortController(), t = setTimeout(() => c.abort(), opt.timeout || 12000);
  let r;
  try { r = await fetch('/api/' + path, {method, headers: h, body: body === undefined ? undefined : JSON.stringify(body), signal: c.signal, cache: 'no-store'}); }
  catch { throw new ApiError(0, 'The miner did not answer.'); }
  finally { clearTimeout(t); }
  if (r.status === 401) {
    if (S && !S.authEnabled) throw new ApiError(401, 'The miner only accepts changes from its own network. Open it by its local address or name.');
    if (await login()) return api(path, method, body, opt);
    throw new ApiError(401, 'Password needed.');
  }
  const text = await r.text();
  if (!r.ok) {
    let m = text; try { const j = JSON.parse(text); m = j.error || j.message || text; } catch { /* plain text */ }
    throw new ApiError(r.status, (m || 'Error ' + r.status).slice(0, 200));
  }
  if (opt.text) return text;
  try { return JSON.parse(text); } catch { return {}; }
}
let loginOpen = null;
function login() {
  if (loginOpen) return loginOpen;
  loginOpen = new Promise(done => {
    const d = $('#dlg');
    d.innerHTML = `<form method="dialog"><h2>Password</h2><p>This miner is protected. Enter its interface password.</p>
      <input type="password" id="pw" autocomplete="current-password" aria-label="Password">
      <div class="btns"><button class="p" value="ok">Unlock</button><button value="" formnovalidate>Cancel</button></div></form>`;
    d.onclose = () => {
      const pw = $('#pw').value, ok = d.returnValue === 'ok' && pw;
      if (ok) { token = btoa(String.fromCharCode(...new TextEncoder().encode('admin:' + pw))); store.set('token', token); }
      loginOpen = null; done(!!ok);
    };
    d.returnValue = ''; d.showModal(); $('#pw').focus();
  });
  return loginOpen;
}
function ask(title, text, yes, danger) {
  return new Promise(done => {
    const d = $('#dlg');
    d.innerHTML = `<form method="dialog"><h2>${esc(title)}</h2><p>${esc(text)}</p><div class="btns"><button class="${danger ? 'd' : 'p'}" value="ok">${esc(yes)}</button><button value="">Cancel</button></div></form>`;
    d.onclose = () => done(d.returnValue === 'ok');
    d.returnValue = ''; d.showModal();
  });
}
let toastT;
function toast(msg, bad) {
  const t = $('#toast'); t.textContent = msg; t.className = 'on' + (bad ? ' bad' : '');
  clearTimeout(toastT); toastT = setTimeout(() => { t.className = bad ? 'bad' : ''; }, bad ? 6000 : 3200);
}
async function act(btn, fn, okMsg) {
  if (btn) btn.disabled = true;
  try { const r = await fn(); if (okMsg) toast(typeof okMsg === 'function' ? okMsg(r) : okMsg); return true; }
  catch (e) { toast(e.message, true); return false; }
  finally { if (btn) btn.disabled = false; }
}

/* ---------- histories kept while the page is open ---------- */
const H = {router: [], server: [], stratum: [], dom: []}, seen = {};
function remember(s) {
  const p = s.ping || {};
  for (const k of ['router', 'server']) {
    const o = p[k]; if (!o || o.sent === seen[k]) continue;
    if (seen[k] !== undefined || o.sent) H[k].push(o.answered === seen[k + 'a'] ? null : o.last);
    seen[k] = o.sent; seen[k + 'a'] = o.answered; if (H[k].length > 48) H[k].shift();
  }
  if (p.stratum && p.stratum.count !== seen.st) { if (p.stratum.count) H.stratum.push(p.stratum.last); seen.st = p.stratum.count; if (H.stratum.length > 48) H.stratum.shift(); }
  const now = doms(s), id = now.join(); if (id !== seen.dom) now.forEach((v, i) => { (H.dom[i] ||= []).push(v); if (H.dom[i].length > 22) H.dom[i].shift(); }); seen.dom = id;
}

/* ---------- drawing ---------- */
function ring(id, label, unit) {
  return `<div class="ring" id="ring-${id}"><svg viewBox="0 0 120 120" role="img" aria-label="${label}">
  <circle cx="60" cy="60" r="52" fill="none" stroke="#343a3b"/><circle class="v" cx="60" cy="60" r="52" fill="none" stroke="#f59b2b" stroke-width="3" pathLength="100" stroke-dasharray="0 100" transform="rotate(-90 60 60)"/>
  <g class="lim"></g><text x="60" y="66"></text><text class="u" x="60" y="83">${unit}</text></svg><p>${label}</p><small></small></div>`;
}
function setRing(id, v, max, d, note, state, limit) {
  const r = $('#ring-' + id); if (!r) return;
  const f = has(v) && v >= 0 ? Math.min(100, Math.max(0, v / max * 100)) : 0, c = $('.v', r);
  c.setAttribute('stroke-dasharray', f + ' 100'); c.setAttribute('stroke', state === 'bad' ? '#ff6a45' : state === 'teal' ? '#7ddcc7' : '#f59b2b');
  $('text', r).textContent = has(v) && v >= 0 ? fx(v, d) : '–'; $('small', r).textContent = note || '';
  if (has(limit)) { const a = limit / max * 2 * Math.PI - Math.PI / 2, x = Math.cos(a), y = Math.sin(a);
    $('.lim', r).innerHTML = `<line x1="${60 + 47 * x}" y1="${60 + 47 * y}" x2="${60 + 57 * x}" y2="${60 + 57 * y}" stroke="#a3adab" stroke-width="1.5"/>`; }
}
function ticks(el, list, color) {
  const n = 48, ok = list.filter(v => v !== null).sort((a, b) => a - b), max = Math.max(1, Math.min(ok[ok.length - 1] || 0, 3 * (ok[ok.length >> 1] || 0)));
  el.innerHTML = list.map((v, i) => { const x = (n - list.length + i) * 5 + 1, h = v === null ? 26 : Math.max(2, Math.min(26, v / max * 24));
    return `<rect x="${x}" y="${26 - h}" width="2" height="${h}" fill="${v === null ? '#ff6a45' : color}"/>`; }).join('') + '<rect y="25.5" width="240" height=".5" fill="#434a4b"/>';
}
/* One hairline per reading: amber up to the expected level, teal above it. */
function domBar(cv, list, expect) {
  const w = cv.parentElement.clientWidth, h = cv.parentElement.clientHeight; if (!w || !h) return;
  const k = devicePixelRatio || 1; if (cv.width !== Math.round(w * k)) { cv.width = Math.round(w * k); } if (cv.height !== Math.round(h * k)) cv.height = Math.round(h * k);
  const g = cv.getContext('2d'); g.setTransform(k, 0, 0, k, 0, 0); g.clearRect(0, 0, w, h);
  const N = 22, step = w / N, top = expect * 1.45, y = v => h - Math.min(1, v / top) * h, ey = y(expect);
  for (let i = 0; i < N; i++) {
    const x = i * step + step * .2, bw = step * .55, v = list[list.length - N + i];
    if (v === undefined) { g.fillStyle = '#22282a'; g.fillRect(x, ey, bw, h - ey); continue; }
    const vy = y(v), now = i === N - 1; g.globalAlpha = now ? 1 : .42 + .4 * i / N;
    g.fillStyle = '#f59b2b'; g.fillRect(x, Math.max(vy, ey), bw, h - Math.max(vy, ey));
    if (vy < ey) { g.fillStyle = '#7ddcc7'; g.fillRect(x, vy, bw, ey - vy); }
  }
  g.globalAlpha = 1; g.fillStyle = '#a3adab'; g.fillRect(0, Math.round(ey) - .5, w, 1);
}
const mix = (a, b, t) => 'rgb(' + a.map((v, i) => Math.round(v + (b[i] - v) * t)).join() + ')';
function coreColor(n, mean) {
  if (!n) return '#202526';
  /* Distance from the average, measured in the spread that chance alone gives. */
  const t = Math.max(-1, Math.min(1, (n - mean) / (3 * Math.sqrt(Math.max(mean, 1)))));
  return t < 0 ? mix([78, 160, 145], [30, 62, 58], -t) : mix([78, 160, 145], [255, 160, 46], t);
}
function coreGrid(el) {
  if (!el || !cores) return;
  const c = cores.cores, sum = c.reduce((a, b) => a + b, 0), mean = sum / c.length;
  if (el.childElementCount !== c.length) el.innerHTML = '<i></i>'.repeat(c.length);
  c.forEach((n, i) => { const e = el.children[i]; e.style.color = coreColor(n, mean); e.className = !n && mean >= 12 ? 'dead' : '';
    e.title = `Core ${i}: ${n} result${n === 1 ? '' : 's'}` + (mean ? `, average ${fx(mean, 1)}` : ''); });
}
function coreNote() {
  if (!cores) return '';
  const c = cores.cores, sum = c.reduce((a, b) => a + b, 0), mean = sum / c.length, active = c.filter(Boolean).length;
  if (!sum) return 'Waiting for the first results from the chip.';
  if (mean < 12) return `${active} of ${c.length} cores have returned a result so far. The map becomes meaningful at about 12 results per core (now ${fx(mean, 1)}).`;
  const dead = c.length - active;
  return dead ? `${dead} core${dead > 1 ? 's have' : ' has'} returned nothing where about ${fx(mean)} results were due. That usually means a weak or dead core.` : `All ${c.length} cores are returning results, ${fx(mean)} each on average.`;
}

/* ---------- derived values ---------- */
const ghExpect = s => s.expectedHashrate || s.actualFrequency * s.smallCoreCount * (s.asicCount || 1) / 1000;
const steady = s => s.hashRate > 0 && s.hashRate_1m > 0 ? s.hashRate_1m : s.hashRate;
/* Error rate over everything measured, not the last few seconds. */
const errAvg = s => { let e = 0, t = 0; for (const x of s.versionRolling?.results || []) { const w = x.counted * x.seconds; e += x.errorPercent * w; t += w; } return t > 0 ? e / t : s.errorPercentage; };
const bestRate = s => s.hashRate_1h || s.hashRate_10m || s.hashRate_1m || s.hashRate;
const eff = s => { const g = s.hashRate_10m || s.hashRate_1m || s.hashRate; return g > 0 ? s.power / (g / 1000) : NaN; };
/* What the miner is told right now. While the auto tuner tests, that is not the saved setting. */
const want = s => s.autotune || {mhz: s.frequency, mv: s.coreVoltage};
const tuning = s => s.autotune?.enabled && (s.autotune.phase === 2 || s.autotune.phase === 3);
const vrName = m => ['Auto', 'Follow clock', 'Fixed'][m] || '–';
const doms = s => (s.hashrateMonitor?.asics || []).flatMap(a => a.domains || []);
const worker = s => { const u = String((s.isUsingFallbackStratum ? s.fallbackStratumUser : s.stratumUser) || ''), i = u.lastIndexOf('.'); return i > 0 && u.length - i < 40 ? u.slice(i + 1) : ''; };
const odds = s => { const g = bestRate(s); if (!(g > 0) || !(s.networkDifficulty > 0)) return null; const sec = s.networkDifficulty * 4294967296 / (g * 1e9); return {years: sec / 31557600, day: sec / 86400}; };
const hot = (v, w, b) => !has(v) || v < 0 ? '' : v >= b ? 'bad' : v >= w ? 'warn' : '';

/* Every value the firmware can report about the chip. Each entry: label, value (HTML). */
const FACTS = {
  chip: ['Chip', s => `${s.asicCount > 1 ? s.asicCount + ' × ' : ''}${esc(s.ASICModel)}`],
  corecount: ['Cores', s => `${s.coreCount}<small>${fx(s.smallCoreCount)} small cores</small>`],
  sections: ['Hash sections', s => String(doms(s).length || '–')],
  clock: ['Clock', s => `${fx(s.actualFrequency, s.actualFrequency % 1 ? 2 : 0)} MHz<small>set ${fx(want(s).mhz, want(s).mhz % 1 ? 2 : 0)}</small>`],
  volt: ['Core voltage', s => wrap(`${fx(s.coreVoltageActual)} mV`, Math.abs(s.coreVoltageActual - want(s).mv) > 40 ? 'warn' : '') + `<small>set ${fx(want(s).mv)}</small>`],
  amp: ['Core current', s => `${fx(s.current / 1000, 2)} A`],
  corew: ['Core power', s => `${fx(s.current * s.coreVoltageActual / 1e6, 1)} W`],
  power: ['Board power', s => `${fx(s.power, 1)} W`],
  vin: ['Input voltage', s => wrap(`${fx(s.voltage / 1000, 2)} V`, s.nominalVoltage && (s.voltage < s.nominalVoltage * 960 || s.voltage > s.nominalVoltage * 1100) ? 'warn' : '')],
  eff: ['Efficiency', s => `${fx(eff(s), 1)} J/TH`],
  temp: ['Chip temperature', s => s.temp > 0 ? wrap(`${fx(s.temp, 1)} °C`, hot(s.temp, 68, 75)) : '–'],
  vrt: ['Voltage regulator', s => s.vrTemp > 0 ? wrap(`${fx(s.vrTemp, 1)} °C`, hot(s.vrTemp, 90, 105)) : '–'],
  fan: ['Fan', s => `${fx(s.fanspeed)}%<small>${fx(s.fanrpm)} rpm</small>`],
  err: ['Hardware errors', s => wrap(pct(errAvg(s)), hot(errAvg(s), 1, 3)) + `<small>now ${pct(s.errorPercentage)}</small>`],
  vr: ['VR frequency', s => `${fx(s.versionRolling.activeHz)} Hz<small>${vrName(s.versionRolling.mode)}</small>`],
  vrreg: ['VR register', s => `0x${(s.versionRolling.register || 0).toString(16).toUpperCase()}`],
  vrms: ['Time per version', s => `${fx(s.versionRolling.msPerVersion, s.versionRolling.msPerVersion < 10 ? 2 : 1)} ms`],
  job: ['One job lasts', s => dur(s.versionRolling.jobSeconds)],
  diff: ['Chip result difficulty', s => fx(s.asicDifficulty)],
  res: ['Results from the chip', s => fx(s.asicStats.nonces)],
  bad: ['Invalid results', s => wrap(fx(s.asicStats.badNonces), s.asicStats.badNonces > 10 && s.asicStats.badNonces / s.asicStats.nonces > .02 ? 'warn' : '')],
  dup: ['Repeated results', s => fx(s.asicStats.duplicateNonces)],
  dupb: ['Duplicate shares blocked', s => fx(s.asicStats.duplicateSharesBlocked)],
  seen: ['Cores heard from', s => `${cores ? cores.cores.filter(Boolean).length : s.asicStats.coresSeen} of ${s.coreCount}`],
  last: ['Last result', s => ago(s.asicStats.lastNonceAge)],
  work: ['Last new work', s => ago(s.asicStats.lastWorkAge)],
  exp: ['Shares expected', s => fx(s.asicStats.expectedShares, s.asicStats.expectedShares < 100 ? 1 : 0)],
  got: ['Shares accepted', s => fx(s.asicStats.sharesAccepted)],
  proc: ['Chip result to pool', s => has(s.processTime) && s.processTime > 0 ? `${fx(s.processTime, 1)} ms` : '–'],
  since: ['Counting since', s => ago(s.asicStats.seconds)]
};
const facts = list => '<dl>' + list.map(k => `<dt>${FACTS[k][0]}</dt><dd data-fact="${k}">–</dd>`).join('') + '</dl>';
const btc = v => (v / 1e8).toFixed(8).replace(/0{1,5}$/, '') + ' BTC';
/* Plain bound text: data-f="name" */
const TEXT = {
  hash: s => hash(steady(s))[0], hashu: s => hash(steady(s))[1],
  expect: s => `1 minute average, ${fx(steady(s) / ghExpect(s) * 100)}% of the ${hs(ghExpect(s))} this clock should give`,
  h1: s => hs(s.hashRate), h10: s => hs(s.hashRate_10m), h60: s => hs(s.hashRate_1h),
  l10: s => s.uptimeSeconds < 600 ? '10 min, so far' : '10 minutes', l60: s => s.uptimeSeconds < 3600 ? '1 hour, so far' : '1 hour',
  corenote: () => coreNote(),
  best: s => si(s.bestDiff), bests: s => si(s.bestSessionDiff), netd: s => si(s.networkDifficulty), height: s => s.blockHeight ? fx(s.blockHeight) : '–',
  pooldiff: s => si(s.poolDifficulty), bestpc: s => s.networkDifficulty ? `${toBlock(s.bestDiff, s.networkDifficulty).replace('× this', '× larger')}` : '–',
  odds: s => { const o = odds(s); return o ? `1 in ${fx(o.day)} per day` : '–'; }, years: s => { const o = odds(s); return o ? (o.years >= 10 ? fx(o.years) : fx(o.years, 1)) + ' years' : '–'; },
  payout: s => ({verified: 'Your address is in the block', not_found: 'Your address is not in the block', not_applicable: 'Not used by this pool type'}[s.coinbasePayoutStatus] || 'Not checked'),
  pool: s => { const f = s.isUsingFallbackStratum; return `${f ? s.fallbackStratumURL : s.stratumURL}:${f ? s.fallbackStratumPort : s.stratumPort}`; },
  nstate: s => { const n = s.node; return n.blocksWaiting ? 'Sending your block' : n.running ? (n.emptyJob ? 'Mining, reading the new block' : 'Mining') : n.error || 'Connecting'; },
  npoll: s => s.node.longPoll ? 'Reported at once' : 'Checked every 2 s', ntx: s => s.node.emptyJob ? 'none yet' : `${fx(s.node.transactions)}, ${fx(s.node.sizeKb / 1024, 2)} MB`,
  nfees: s => btc(s.node.fees), nreward: s => btc(s.node.reward), nread: s => s.node.readMs ? `${ago(s.node.age)}, in ${fx(s.node.readMs / 1000, 1)} s` : '–',
  nfound: s => s.node.blocksFound ? `${fx(s.node.blocksFound)}, accepted ${fx(s.node.blocksAccepted)}` : 'none yet', nlast: s => s.node.lastBlock ? s.node.lastResult : '–',
  user: s => s.isUsingFallbackStratum ? s.fallbackStratumUser : s.stratumUser, conn: s => s.poolConnectionInfo || '–',
  rssi: s => `${s.wifiRSSI} dBm`, bssid: s => s.wifi?.bssid || '–', chan: s => s.wifi?.channel || '–', phy: s => s.wifi?.phy || '–',
  ip: s => s.ipv4 || '–', ip6: s => s.ipv6 || 'none', mac: s => s.macAddr, ssidn: s => s.ssid || '–', full: s => s.fullHostname || s.hostname,
  drops: s => fx(s.wifi?.drops), lasto: s => s.wifi?.drops ? dur(s.wifi.lastOutageMs / 1000) : 'none', longo: s => s.wifi?.drops ? dur(s.wifi.longestOutageMs / 1000) : 'none',
  why: s => s.wifi?.drops ? 'code ' + s.wifi.lastDropReason : 'none',
  up: s => dur(s.uptimeSeconds), upall: s => dur(s.totalUptimeSeconds), ver: s => ver(s.version), idf: s => s.idfVersion, part: s => s.runningPartition, reset: s => s.resetReason,
  heap: s => `${fx(s.freeHeapInternal / 1024)} KB fast, ${fx(s.freeHeapSpiram / 1048576, 1)} MB large`, cpu: s => pct(s.cpuUsage, 0), board: s => `${s.deviceModel} ${s.boardVersion}`,
  work2: s => s.totalLog2Work ? `2^${fx(s.totalLog2Work, 2)} hashes` : '–',
  connects: s => fx(s.asicStats.poolConnects), resumed: s => fx(s.asicStats.sessionsResumed), held: s => fx(s.asicStats.sharesHeld), replayed: s => fx(s.asicStats.sharesReplayed), disc: s => fx(s.asicStats.sharesDiscarded),
  vrnow: s => { const v = s.versionRolling; return `Running at ${fx(v.activeHz)} Hz: a new block version every ${fx(v.msPerVersion, 2)} ms, and one job lasts ${dur(v.jobSeconds)}.` + (v.limited ? ' The value you set was outside the safe range for this clock, so the nearest safe value is used.' : ''); }
};
const lines = list => '<dl>' + list.map(([l, k]) => `<dt>${l}</dt><dd data-f="${k}">–</dd>`).join('') + '</dl>';
function bind(root, s) {
  for (const e of $$('[data-f]', root)) { let v; try { v = TEXT[e.dataset.f](s); } catch { v = '–'; } if (e.textContent !== v) e.textContent = v; }
  for (const e of $$('[data-fact]', root)) { let v; try { v = FACTS[e.dataset.fact][1](s); } catch { v = '–'; } if (e._v !== v) { e._v = v; e.innerHTML = v; } }
}

/* ---------- shared blocks ---------- */
const PINGS = [['server', 'Ping to pool server'], ['stratum', 'Ping to Stratum'], ['router', 'Ping to router']];
const pingBlock = () => PINGS.map(([k, l]) => `<div class="ping${k === 'stratum' ? ' t' : ''}" id="pg-${k}"><span>${l}</span><b>–</b><svg class="tk" viewBox="0 0 240 26" preserveAspectRatio="none" aria-hidden="true"></svg><small></small></div>`).join('');
function setPings(s, root) {
  const p = s.ping || {};
  for (const [k] of PINGS) {
    const e = $('#pg-' + k, root), o = p[k]; if (!e || !o) continue;
    if (k === 'stratum') e.hidden = !!S?.node; else if (k === 'server') $('span', e).textContent = S?.node ? 'Ping to your node' : 'Ping to pool server';
    const some = k === 'stratum' ? o.count : o.answered;
    $('b', e).innerHTML = some ? ms(o.last) + '<em>ms</em>' : '–';
    ticks($('svg', e), H[k], k === 'stratum' ? '#7ddcc7' : '#f59b2b');
    $('small', e).textContent = k === 'stratum' ? (some ? `Share sent to answer. Average ${ms(o.avg)}, 95% under ${ms(o.p95)} ms` : 'Measured when a share is answered')
      : some ? `Average ${ms(o.avg)}, best ${ms(o.min)}, worst ${ms(o.max)} ms, lost ${pct(o.loss, 1)}` : o.sent ? 'No answer. Some servers ignore pings' : 'Waiting for the first ping';
  }
}
const domBlock = () => '<div class="doms" data-doms></div><p class="cap">GH/s of each hash section, averaged over the lines shown. One line per reading, newest at the right. The thin line across is the expected level.</p>';
const avgOf = l => l?.length ? l.reduce((a, b) => a + b, 0) / l.length : undefined;
function setDoms(s, root) {
  const el = $('[data-doms]', root); if (!el) return;
  const d = doms(s), ex = ghExpect(s) / (d.length || 1);
  if (el.childElementCount !== d.length) el.innerHTML = d.map(() => `<div class="dom"><div class="cv"><canvas></canvas></div><b></b><small></small></div>`).join('');
  d.forEach((v, i) => { const e = el.children[i]; $('b', e).textContent = fx(avgOf(H.dom[i]) ?? v, 0); $('small', e).textContent = d.length > 4 ? `Chip ${Math.floor(i / 4) + 1}.${i % 4 + 1}` : 'Section ' + (i + 1); domBar($('canvas', e), H.dom[i] || [], ex); });
}
const coreBlock = () => `<div class="cores" data-cores></div><div class="key"><i></i><span>none yet</span><span>fewer</span><span class="ramp"></span><span>more results than average</span></div><p class="cap" data-f="corenote"></p>`;

/* ---------- pages ---------- */
const P = {};
P.dashboard = {
  title: 'Dashboard',
  html: () => `<div class="grid">
  <div class="r c4"><h2>Hashrate</h2><div class="big"><span data-f="hash">–</span><em data-f="hashu"></em></div><div class="meter"><b id="hm"></b></div><p class="cap" style="margin:-4px 0 14px" data-f="expect"></p>
    <div class="trio"><div><b data-f="h1"></b>This moment</div><div><b data-f="h10"></b><span data-f="l10"></span></div><div><b data-f="h60"></b><span data-f="l60"></span></div></div></div>
  <div class="r c5"><h2>Heat and power</h2><div class="rings">${ring('t', 'Chip', '°C') + ring('v', 'Regulator', '°C') + ring('p', 'Power', 'W') + ring('f', 'Fan', '%')}</div></div>
  <div class="r c3"><h2>Latency</h2>${pingBlock()}</div>
  <div class="r c12"><h2><span>ASIC <span data-fact="chip"></span></span></h2><div class="asic"><div>${domBlock()}</div><div>${coreBlock()}</div>
    <div class="fx two">${facts(['clock', 'volt', 'amp', 'corew', 'power', 'vin', 'eff', 'temp', 'vrt', 'err', 'corecount'])}${facts(['vr', 'vrms', 'job', 'diff', 'res', 'bad', 'dup', 'seen', 'last', 'work', 'proc'])}</div></div></div>
  <div class="r c4" data-show="node" hidden><h2>Your node <small>solo, without a pool</small></h2>${nodeLines()}</div>
  <div class="r c4" data-show="pool"><h2>Shares <small>since start</small></h2><div class="donut"><svg viewBox="0 0 120 120" role="img" aria-label="Accepted and rejected shares"><g id="dn"></g><text x="60" y="65"></text><text x="60" y="79">shares</text></svg><div class="leg" id="dl"></div></div></div>
  <div class="r c5"><h2>Block hunt</h2>${lines([['Best share ever', 'best'], ['Best since start', 'bests'], ['A block needs a share', 'bestpc'], ['Network difficulty', 'netd'], ['Block being mined', 'height'], ['Chance of a block', 'odds'], ['Average time to a block', 'years'], ['Payout', 'payout']])}</div>
  <div class="r c3"><h2>Connection</h2>${lines([['Pool', 'pool'], ['Share difficulty', 'pooldiff'], ['Connection', 'conn'], ['Wi-Fi', 'rssi'], ['Wi-Fi drops', 'drops'], ['Address', 'ip'], ['Running for', 'up']])}
    <div class="btns"><button data-do="pause"></button></div></div></div>`,
  update(s, el) {
    $('#hm').style.width = Math.min(100, steady(s) / ghExpect(s) * 100) + '%';
    setRing('t', s.temp, 90, 0, s.autofanspeed ? `target ${s.temptarget} °C` : 'limit 75 °C', s.temp >= 75 ? 'bad' : '', s.autofanspeed ? s.temptarget : 75);
    setRing('v', s.vrTemp, 120, 0, 'limit 105 °C', s.vrTemp >= 105 ? 'bad' : '', 105);
    setRing('p', s.power, s.maxPower || 40, 1, `${fx(eff(s), 1)} J/TH`, '');
    setRing('f', s.fanspeed, 100, 0, `${fx(s.fanrpm)} rpm`, 'teal');
    setPings(s, el); setDoms(s, el); coreGrid($('[data-cores]', el)); donut(s); nodeView(s, el);
    const b = $('[data-do=pause]', el); b.textContent = s.miningPaused ? 'Resume mining' : 'Pause mining';
  }
};
const nodeView = (s, el) => { for (const e of $$('[data-show]', el)) e.hidden = (e.dataset.show === 'node') !== !!s.node; };
function donut(s) {
  const t = s.asicStats || {}, a = t.sharesAccepted || 0, r = t.sharesRejected || 0, k = Math.min(a, t.sharesReplayed || 0), n = a + r; // the plain counters restart with every connection
  const seg = [[a - k, '#7ddcc7'], [k, '#2d6a60'], [r, '#f59b2b']]; let at = 0;
  $('#dn').innerHTML = '<circle cx="60" cy="60" r="48" fill="none" stroke="#262b2c" stroke-width="13"/>' + (n ? seg.filter(x => x[0] > 0).map(([v, c], _, all) => {
    const f = Math.max(v / n * 100, .8), gap = all.length > 1 ? .5 : 0, h = `<circle cx="60" cy="60" r="48" fill="none" stroke="${c}" stroke-width="13" pathLength="100" stroke-dasharray="${f - gap} ${100 - f + gap}" stroke-dashoffset="${-at}" transform="rotate(-90 60 60)"/>`; at += f; return h; }).join('') : '');
  { const t = $('.donut text'), v = si(n); t.textContent = v; t.style.fontSize = v.length > 5 ? '17px' : ''; }
  const row = (c, l, v) => `<div><i style="background:${c}"></i>${l} <b>${v}</b></div>`;
  $('#dl').innerHTML = row('#7ddcc7', 'Accepted', fx(a - k)) + row('#2d6a60', 'Accepted after a dropout', fx(k)) + row('#f59b2b', 'Rejected', `${fx(r)}${n ? ' (' + pct(r / n * 100) + ')' : ''}`) +
    (s.sharesRejectedReasons || []).map(x => `<div>${esc(x.message)}: <b>${fx(x.count)}</b></div>`).join('') + `<div>Duplicates blocked here: <b>${fx(s.asicStats?.duplicateSharesBlocked)}</b></div>`;
}

P.asic = {
  title: 'ASIC',
  html: () => `<div class="grid">
  <div class="r c5"><h2>Hash sections</h2><div style="margin-top:14px">${domBlock()}</div>
    <div class="scroll"><table><thead><tr><th>Section</th><th class="num">Now</th><th class="num">Average</th><th class="num">Of expected</th></tr></thead><tbody id="dt"></tbody></table></div></div>
  <div class="r c7"><h2>Core map <small>by core number, not position on the chip</small></h2><div style="margin-top:14px;max-width:62rem">${coreBlock()}</div></div>
  <div class="r c4"><h2>Power and heat</h2>${facts(['chip', 'corecount', 'sections', 'clock', 'volt', 'amp', 'corew', 'power', 'vin', 'eff', 'temp', 'vrt', 'fan'])}</div>
  <div class="r c4"><h2>Work and results</h2>${facts(['err', 'diff', 'res', 'bad', 'dup', 'dupb', 'seen', 'exp', 'got', 'last', 'work', 'proc', 'since'])}</div>
  <div class="r c4"><h2>Version rolling</h2>${facts(['vr', 'vrreg', 'vrms', 'job'])}<div class="sub"><span>Results per small core</span><small>16 per core</small></div><div id="sm" class="cores" style="gap:4px"></div>
    <p class="cap" id="smn"></p><p class="cap">The chip has no sensor inside it that this firmware can read, so there is no temperature or voltage per core. Chip temperature comes from the sensor next to it.</p>
    <div class="btns"><button data-do="clear">Clear the counters</button></div></div></div>`,
  update(s, el) {
    setDoms(s, el); coreGrid($('[data-cores]', el));
    const d = doms(s), ex = ghExpect(s) / (d.length || 1);
    $('#dt').innerHTML = d.map((v, i) => `<tr><td>${i + 1}</td><td class="num">${hs(v)}</td><td class="num">${hs(avgOf(H.dom[i]) ?? v)}</td><td class="num">${pct((avgOf(H.dom[i]) ?? v) / ex * 100, 0)}</td></tr>`).join('');
    if (cores?.smallCores) { const m = cores.smallCores, avg = m.reduce((a, b) => a + b, 0) / m.length; const e = $('#sm');
      if (!e.childElementCount) e.innerHTML = '<i></i>'.repeat(m.length); m.forEach((n, i) => { e.children[i].style.color = coreColor(n, avg); e.children[i].title = `Small core ${i}: ${n} results`; });
      $('#smn').textContent = avg ? `Lowest ${fx(Math.min(...m))}, average ${fx(avg, 1)}, highest ${fx(Math.max(...m))} results.` : 'No results yet.'; }
  }
};

/* ---------- form helpers ---------- */
const row = (id, label, field, hint) => `<div class="f"><label for="${id}">${label}</label>${field}${hint ? `<small>${hint}</small>` : ''}</div>`;
const inp = (id, type = 'text', extra = '') => `<input type="${type}" id="${id}" name="${id}" ${extra}>`;
const chk = (id, label, text, hint) => `<div class="f"><span class="lb">${label}</span><label class="ck"><input type="checkbox" id="${id}" name="${id}"> ${text}</label>${hint ? `<small>${hint}</small>` : ''}</div>`;
const rng = (id, min, max, unit) => `<div class="rng"><input type="range" id="${id}" name="${id}" min="${min}" max="${max}" data-unit="${unit}"><output></output></div>`;
const sel = (id, list) => `<select id="${id}" name="${id}">${list.map(([v, l]) => `<option value="${esc(v)}">${esc(l)}</option>`).join('')}</select>`;
const val = e => e.type === 'checkbox' ? (e.checked ? 1 : 0) : e.type === 'number' || e.type === 'range' || e.dataset.num !== undefined ? (e.value === '' ? null : Number(e.value)) : e.value;
const fields = f => [...f.elements].filter(e => e.name && e.type !== 'radio');
const showRange = r => { const o = r.parentElement.querySelector('output'); if (o) o.textContent = r.value + r.dataset.unit; };
function fill(form, data) {
  for (const e of fields(form)) {
    const v = data[e.name]; if (v === undefined || v === null) continue;
    if (e.type === 'checkbox') e.checked = !!v; else { if (e.tagName === 'SELECT' && ![...e.options].some(o => o.value === String(v))) e.add(new Option(String(v), String(v))); e.value = v; }
    if (e.type === 'range') showRange(e);
  }
  for (const e of fields(form)) e._was = val(e);
  form._dirty = false;
}
const changes = form => Object.fromEntries(fields(form).filter(e => val(e) !== e._was && !e.disabled).map(e => [e.name, val(e)]));
function setupForm(form, onSave, onInput) {
  form.addEventListener('input', e => { form._dirty = true; if (e.target.type === 'range') showRange(e.target); onInput?.(); });
  form.addEventListener('submit', e => { e.preventDefault(); onSave($('button.p', form)); });
}
const LIVE = new Set(['frequency', 'coreVoltage', 'overclockEnabled', 'autofanspeed', 'minFanSpeed', 'manualFanSpeed', 'temptarget', 'vrMode', 'vrFrequency', 'displayTimeout', 'hostname', 'axeosPassword', 'authReadRequired', 'statsFrequency', 'overheat_mode', 'useFallbackStratum', 'otaButtonRequired', 'useCustomWWW', 'stratumKeepAlive']);
async function save(btn, data, done = 'Saved.') {
  const k = Object.keys(data); if (!k.length) { toast('Nothing to save.'); return false; }
  const need = k.some(x => !LIVE.has(x));
  const ok = await act(btn, () => api('system', 'PATCH', data), need ? 'Saved. Restart the miner to use it.' : done);
  if (ok && need) { restartNeeded = true; notices(); }
  if (ok) await poll();
  return ok;
}

/* ---------- auto tuner ---------- */
const mw = (mhz, mv) => `${fx(mhz, mhz % 1 ? 2 : 0)} MHz at ${fx(mv)} mV`;
const STOP = ['', 'It is the highest clock in your search range.', 'A faster clock needs more voltage than your search range allows.', 'At a faster clock, more voltage no longer lowers the errors.', 'A faster clock goes over your power limit.',
  'A faster clock makes the chip hotter than your limit.', 'A faster clock makes the voltage regulator hotter than your limit.', 'At a faster clock the power supply could not keep up.'];
const OUT = ['', 'too many errors', 'hashrate too low', 'chip stopped', 'over power limit', 'chip too hot', 'regulator too hot', 'supply voltage sagged', 'regulator switched off', 'miner restarted'];
const WHY = ['', '', '', '', 'over power limit', 'chip too hot', 'regulator too hot', 'supply not strong enough'];
const PT = ([mhz, mv, ghs, err, w, temp, vr, vin, fan, sec, acc, rej, out, level, verdict, why]) => ({mhz, mv, ghs, err, w, temp, vr, vin, fan, sec, acc, rej, out, level, verdict, why});
/* Words for one result. The firmware judges it against the limits set now. */
const ptText = p => p.verdict === 1 ? (p.level > 1 ? 'stable, long test passed' : 'stable') : p.verdict === 3 ? WHY[p.why] || OUT[p.out] : p.verdict === 2 ? OUT[p.out] || (p.rej >= 3 ? 'too many rejected shares' : 'too many errors') : 'needs a new test';
const LIM = ['power', 'chipTemp', 'vrTemp', 'errors', 'minMhz', 'maxMhz', 'stepMhz', 'minMv', 'maxMv', 'stepMv', 'testSeconds', 'longMinutes', 'mode'];
let tuneAll = false, tuneBusy = false;
const tuneHtml = () => `<div class="r c12"><h2><span>Auto tuner</span><small id="tst"></small></h2><div class="tune">
  <form id="ftune">
    ${row('power', 'Most power', rng('power', 8, 40, ' W'), '<span id="tpw"></span>')}${row('chipTemp', 'Hottest chip', rng('chipTemp', 45, 72, ' °C'))}${row('vrTemp', 'Hottest regulator', rng('vrTemp', 60, 100, ' °C'))}
    ${row('errors', 'Most hardware errors', '<div class="ck">' + inp('errors', 'number', 'style="width:6rem"') + '%</div>', 'Tests above this are not kept. 0.02 to 5, and 0.1 is a good start. A higher limit can reach a faster clock, but every error is lost work.')}
    <details><summary>Search range and test time</summary>
      ${row('minMhz', 'Clock from', '<div class="ck">' + inp('minMhz', 'number') + 'to' + inp('maxMhz', 'number', 'aria-label="Highest clock"') + 'MHz</div>')}
      ${row('minMv', 'Voltage from', '<div class="ck">' + inp('minMv', 'number') + 'to' + inp('maxMv', 'number', 'aria-label="Highest voltage"') + 'mV</div>')}
      ${row('stepMhz', 'Clock step', sel('stepMhz', [[10, '10 MHz'], [25, '25 MHz'], [50, '50 MHz']]))}${row('stepMv', 'Voltage step', sel('stepMv', [[10, '10 mV'], [20, '20 mV'], [25, '25 mV']]))}
      ${row('testSeconds', 'Each test', sel('testSeconds', [[60, '1 minute'], [120, '2 minutes'], [300, '5 minutes'], [600, '10 minutes']]))}${row('longMinutes', 'Final test', sel('longMinutes', [[10, '10 minutes'], [30, '30 minutes'], [60, '1 hour'], [120, '2 hours'], [240, '4 hours']]))}
      ${row('mode', 'Method', sel('mode', [[0, 'Smart search'], [1, 'Complete map']]), 'Smart search measures only what it needs. Complete map finds the best setting first, then also measures the whole range in coarser steps.')}
    </details>
    <div class="btns"><button class="p" id="tgo"></button><button type="button" data-do="tstop" hidden>Stop</button><button type="button" data-do="tsave">Save limits</button></div><p class="cap" id="test"></p></form>
  <div class="tres"><p id="tsay"></p><div class="meter" id="tmt"><b id="tbar"></b></div><div class="trio" id="tbest"></div>
    <div class="tmap" id="tmap"></div><div class="key" id="tkey"><svg viewBox="-7 -7 14 14"><use href="#mk1"/></svg><span>stable</span><svg viewBox="-7 -7 14 14"><use href="#mk3"/></svg><span>over a limit</span><svg viewBox="-9 -9 18 18"><use href="#mk1"/><use href="#mkb"/></svg><span>best</span></div>
    <svg width="0" height="0" style="position:absolute" aria-hidden="true"><defs><circle id="mk1" r="5" fill="#7ddcc7"/><path id="mk3" d="M0-5 5 4H-5Z" fill="none" stroke="#f59b2b" stroke-width="2" stroke-linejoin="round"/><circle id="mkb" r="8" fill="none" stroke="#f59b2b" stroke-width="2"/></defs></svg></div></div>
  <div class="sub" id="trh" hidden><span>Saved benchmarks</span><small id="tcnt"></small></div><div class="scroll"><table id="ttab" hidden><thead><tr><th class="num">Clock</th><th class="num">Voltage</th><th class="num">Hashrate</th><th class="num">Errors</th><th class="num">Power</th><th class="num">Efficiency</th><th class="num">Chip</th><th class="num">Regulator</th><th class="num">Fan</th><th class="num">Rejected</th><th class="num">Measured</th><th>Result</th><th></th></tr></thead><tbody id="tpts"></tbody></table></div>
  <div class="btns" id="tbt" hidden><button data-do="tall"></button><button data-do="tcsv">Download as CSV</button><button data-do="tback" hidden></button><button class="d" data-do="tclear">Delete benchmarks</button></div></div>`;
async function pollTune() {
  if (tuneBusy || page !== 'tuning') return; tuneBusy = true;
  try { T = await api('autotune'); T.pts = T.points.map(PT); if (page === 'tuning') tuneDraw(); } catch { /* next time */ } finally { tuneBusy = false; }
}
const tuneLimits = f => { const o = {}; for (const k of LIM) if (f[k].value !== '') o[k] = Number(f[k].value); return o; };
/* About one test per clock step and a dozen more to find the voltages. The map has up to 100. */
const tuneTime = f => { const n = k => +f[k].value, clocks = Math.ceil((n('maxMhz') - n('minMhz')) / n('stepMhz')) + 1, map = n('mode') ? Math.min(100, clocks * (Math.floor((n('maxMv') - n('minMv')) / Math.max(20, n('stepMv'))) + 1)) * .8 : 0;
  return ((clocks + 15 + map) * (32 + n('testSeconds')) / 60 + n('longMinutes')) / 60; };
async function tuneInit() {
  const f = $('#ftune'); await pollTune(); if (!T || !f.isConnected) return;
  for (const k of LIM) { const e = f[k], lo = T.lowest[k], hi = T.highest[k]; if (e.type === 'range' || e.type === 'number') { e.min = lo; e.max = hi; e.step = k === 'power' ? .5 : k === 'errors' ? .01 : k.endsWith('Mhz') ? 5 : k.endsWith('Mv') ? 10 : 1; } }
  f.maxMhz.min = T.lowest.minMhz; f.maxMv.min = T.lowest.minMv; fill(f, T.limits);
  const note = () => { const w = +f.power.value, five = S.nominalVoltage === 5; $('#tpw').textContent = five ? `${fx(w / 30 * 100)}% of a 30 W supply (5 V, 6 A).${w > 27 ? ' Too much for the stock supply.' : ''} The board estimates its power, so allow for a watt or two.` : 'The board estimates its power, so allow for a few watts.'; const h = tuneTime(f); $('#test').textContent = T.enabled ? '' : T.pts.length ? 'Keeps the saved benchmarks and measures only what is missing. Delete them first for a complete new run.' : `Takes about ${h < 1.5 ? fx(h * 60, 0) + ' minutes' : fx(h) + ' hours'}. Mining goes on meanwhile, and you can close this page.`; };
  f._note = note; note(); setupForm(f, () => DO.tstart($('#tgo')), note); tuneDraw();
}
function tuneSay() {
  const t = T.test, end = T.ended, now = S.autotune ? mw(S.autotune.mhz, S.autotune.mv) : '';
  switch (T.phase) {
    case 1: return S.miningPaused ? 'Waiting. Mining is paused.' : 'Waiting for steady mining.';
    case 2: return `Test ${T.tests + 1}: <b>${mw(t.mhz, t.mv)}</b>. Waiting for the heat to settle.`;
    case 3: return `${t.long ? 'Final test' : 'Test ' + (T.tests + 1)}: <b>${mw(t.mhz, t.mv)}</b>. Measured ${dur(t.seconds)} of ${dur(t.of)}${t.errors >= 0 ? `, ${hs(t.ghs)} with ${pct(t.errors)} errors` : ''}.`;
    case 4: return `Running at the best stable setting. ${STOP[T.stop] || ''}`;
    case 5: return `Too hot or too much power for the best setting, so it runs <b>${mw(T.eased.mhz, T.eased.mv)}</b> for now. ${T.easedSeconds ? `It tries the best setting again in ${dur(T.easedSeconds)} if it is cooler.` : 'It goes back once it is cooler.'}`;
  }
  return [T.pts.length ? 'Off.' : 'Off. Set your limits and start it. It looks for the highest clock at the lowest stable voltage, then keeps the miner there.', `Stopped. Running ${now}.`, `Off, because the clock or voltage was changed by hand. Running ${now}.`,
    `No setting stayed within your limits. ${STOP[T.stop].replace('A faster clock', 'Even the lowest clock').replace('At a faster clock', 'Even at the lowest clock').replace('At a faster clock', 'Even at the lowest clock')}${T.stop === 2 || T.stop === 3 ? ' Try a lower clock, a higher voltage or a higher limit for hardware errors.' : T.stop > 3 ? ' Try higher limits or better cooling.' : ''} Running ${now} again.`,
    'Stopped after several restarts during tests. The power supply is probably too weak for these limits.', 'Stopped, because the chip did not answer after a failed test. The miner restarted with the saved setting.'][end] || 'Off.';
}
function tuneDraw() {
  const f = $('#ftune'); if (!T || !f || !S) return;
  const on = T.enabled, best = T.best, ok = T.pts.filter(p => p.verdict === 1), top = best && T.pts.find(p => p.mhz === best.mhz && p.mv === best.mv);
  $('#tst').textContent = on ? 'on' : 'off'; const say = tuneSay(), e = $('#tsay'); if (e._h !== say) { e._h = say; e.innerHTML = say; }
  $('#tgo').textContent = on ? 'Save limits' : T.pts.length ? 'Start again with these limits' : 'Start auto tuner'; $('[data-do=tsave]').hidden = on; $('[data-do=tstop]').hidden = !on;
  $('#tmt').hidden = !T.test; if (T.test) $('#tbar').style.width = Math.min(100, T.test.seconds / T.test.of * 100) + '%';
  const eff2 = p => p.ghs ? p.w / (p.ghs / 1000) : NaN, thrifty = ok.reduce((a, p) => !a || eff2(p) < eff2(a) ? p : a, null);
  $('#tbest').innerHTML = (top ? [[mw(top.mhz, top.mv), 'Best stable setting'], [hs(top.ghs), 'Hashrate'], [fx(top.w, 1) + ' W', 'Power'], [fx(eff2(top), 1) + ' J/TH', 'Efficiency'], [pct(top.err), 'Hardware errors']] : []).concat(thrifty && thrifty !== top ? [[mw(thrifty.mhz, thrifty.mv), `Least energy, ${fx(eff2(thrifty), 1)} J/TH`]] : []).map(([a, b]) => `<div><b>${a}</b>${b}</div>`).join('');
  tuneMap(); $('#tkey').hidden = !T.pts.length;
  for (const id of ['#trh', '#ttab', '#tbt']) $(id).hidden = !T.pts.length;
  $('#tcnt').textContent = T.saveFailed ? 'could not be saved, the settings memory is full' : `${T.pts.length} saved${T.failed ? `, ${T.failed} failed and not kept` : ''}`;
  const low = new Map(); for (const p of ok) if (!low.has(p.mhz) || low.get(p.mhz).mv > p.mv) low.set(p.mhz, p);
  const list = (tuneAll ? [...T.pts] : [...low.values()]).sort((a, b) => b.mhz - a.mhz || a.mv - b.mv);
  const h = list.map(p => `<tr${p === top ? ' class="top"' : ''}><td class="num">${p.mhz} MHz</td><td class="num">${fx(p.mv)} mV</td><td class="num">${p.ghs ? hs(p.ghs) : '–'}</td><td class="num">${p.ghs ? pct(p.err) : '–'}</td><td class="num">${p.w ? fx(p.w, 1) + ' W' : '–'}</td><td class="num">${p.ghs ? fx(eff2(p), 1) + ' J/TH' : '–'}</td><td class="num">${p.temp > 0 ? fx(p.temp, 1) + ' °C' : '–'}</td><td class="num">${p.vr > 0 ? fx(p.vr, 1) + ' °C' : '–'}</td><td class="num">${p.temp > 0 ? p.fan + '%' : '–'}</td><td class="num">${p.rej} of ${p.acc + p.rej}</td><td class="num">${dur(p.sec)}</td><td>${p === top ? 'best, ' : ''}${ptText(p)}</td><td class="num">${p.verdict === 1 ? `<button class="x" data-do="tuse" data-mhz="${p.mhz}" data-mv="${p.mv}">Use this</button>` : ''}</td></tr>`).join('') || '<tr><td colspan="13">No stable setting yet.</td></tr>';
  const b = $('#tpts'); if (b._h !== h) { b._h = h; b.innerHTML = h; }
  $('[data-do=tall]').textContent = tuneAll ? 'Show only the lowest stable voltages' : 'Show every test'; $('[data-do=tclear]').disabled = on;
  const back = $('[data-do=tback]'), old = T.before; back.hidden = !old || (old.mhz === S.frequency && old.mv === S.coreVoltage); if (old) back.textContent = `Go back to ${mw(old.mhz, old.mv)}`;
}
/* Clock across, voltage up. One mark per benchmark, with its own shape per result. */
function tuneMap() {
  const el = $('#tmap'), w = el.clientWidth; if (!w) return;
  if (!T.pts.length && !T.test) { if (el.innerHTML) el.innerHTML = ''; el._k = ''; return; }
  const all = T.pts.concat(T.test ? [T.test] : []), l = T.limits, x0 = Math.min(l.minMhz, ...all.map(p => p.mhz)), x1 = Math.max(l.maxMhz, ...all.map(p => p.mhz), x0 + 50), y0 = Math.min(l.minMv, ...all.map(p => p.mv)), y1 = Math.max(l.maxMv, ...all.map(p => p.mv), y0 + 50);
  const key = [w, x0, x1, y0, y1, JSON.stringify(T.points), JSON.stringify(T.best), T.test?.mhz, T.test?.mv].join(); if (el._k === key) return; el._k = key;
  const H0 = Math.round(Math.max(220, Math.min(420, w * .45))), L = 52, R = 14, B = 46, X = v => L + (v - x0) / (x1 - x0) * (w - L - R), Y = v => H0 - B - (v - y0) / (y1 - y0) * (H0 - B - 32);
  const steps = (a, b, n) => { const s = [10, 20, 25, 50, 100, 200].find(s => (b - a) / s <= n) || 500, r = []; for (let v = Math.ceil(a / s) * s; v <= b; v += s) r.push(v); return r; };
  el.innerHTML = `<svg width="${w}" height="${H0}" role="img" aria-label="Map of the benchmarks by clock and voltage. The table below has the same values.">` +
    steps(y0, y1, 6).map(v => `<line x1="${L}" x2="${w - R}" y1="${Y(v)}" y2="${Y(v)}" stroke="#2c3132"/><text x="${L - 9}" y="${Y(v) + 4}" text-anchor="end">${fx(v)}</text>`).join('') +
    steps(x0, x1, w / 70).map(v => `<text x="${X(v)}" y="${H0 - B + 32}" text-anchor="middle">${v}</text>`).join('') + `<text x="${L - 9}" y="14" text-anchor="end">mV</text><text x="${w - R}" y="${H0 - 1}" text-anchor="end">MHz</text>` +
    T.pts.map((p, i) => `<g class="pt" data-i="${i}" transform="translate(${X(p.mhz)} ${Y(p.mv)})"><rect x="-9" y="-9" width="18" height="18" fill="transparent"/><use href="#mk${p.verdict}"/>${T.best && p.mhz === T.best.mhz && p.mv === T.best.mv ? '<use href="#mkb"/>' : ''}</g>`).join('') +
    (T.test ? `<circle class="now" cx="${X(T.test.mhz)}" cy="${Y(T.test.mv)}" r="9" fill="none" stroke="#dde3e1" stroke-width="2"/>` : '') + '</svg><div class="tip" hidden></div>';
  const tip = $('.tip', el), svg = $('svg', el);
  svg.onpointermove = svg.onpointerdown = ev => { const r = svg.getBoundingClientRect(), mx = ev.clientX - r.left, my = ev.clientY - r.top; let near = null, d = 24;
    for (const p of T.pts) { const q = Math.hypot(X(p.mhz) - mx, Y(p.mv) - my); if (q < d) { d = q; near = p; } }
    if (!near) { tip.hidden = true; return; } const p = near;
    tip.innerHTML = `<b>${mw(p.mhz, p.mv)}</b><br>${ptText(p)}` + (p.ghs ? `<br>${hs(p.ghs)}, ${pct(p.err)} errors` : '') + (p.w ? `<br>${fx(p.w, 1)} W${p.temp > 0 ? `, chip ${fx(p.temp, 1)} °C` : ''}` : ''); tip.hidden = false;
    const tw = tip.offsetWidth, th = tip.offsetHeight; tip.style.left = Math.max(0, Math.min(w - tw, X(p.mhz) - tw / 2)) + 'px'; tip.style.top = (Y(p.mv) - th - 14 > 0 ? Y(p.mv) - th - 14 : Y(p.mv) + 14) + 'px'; };
  svg.onpointerleave = () => { tip.hidden = true; };
}

P.tuning = {
  title: 'Tuning',
  html: () => `<div class="grid">${tuneHtml()}<div class="r c6"><h2>Clock and voltage <small>by hand</small></h2><form id="fclk">
    ${row('frequency', 'Clock', '<span id="fqw"></span>')}${row('coreVoltage', 'Core voltage', '<span id="cvw"></span>')}
    ${chk('overclockEnabled', 'Custom values', 'Let me type any clock and voltage', 'Values above the listed ones add heat and hardware errors, and can damage the chip.')}
    <p class="cap" id="clkn"></p><p class="cap" id="clkl" hidden>The auto tuner sets these now. Stop it to change them by hand.</p><div class="btns"><button class="p">Save clock and voltage</button></div></form></div>
  <div class="r c6"><h2>Cooling</h2><form id="ffan">${chk('autofanspeed', 'Fan control', 'Automatic, hold a chip temperature')}
    ${row('temptarget', 'Hold chip at', rng('temptarget', 35, 66, ' °C'), 'Cooler chips make fewer hardware errors and use a little less power.')}${row('minFanSpeed', 'Slowest fan speed', rng('minFanSpeed', 0, 99, '%'))}${row('manualFanSpeed', 'Fixed fan speed', rng('manualFanSpeed', 0, 100, '%'))}
    <p class="cap"><span data-fact="temp"></span> now, fan <span data-fact="fan"></span></p><div class="btns"><button class="p">Save cooling</button></div></form></div>
  <div class="r c6"><h2>VR frequency <small>version rolling</small></h2><form id="fvr"><div class="f"><span class="lb">Mode</span><div class="opts">
      <label class="opt"><input type="radio" name="vm" value="0"><b>Auto</b><small>Each version gets one complete pass over its nonces. Nothing is searched twice. Recommended for one chip.</small></label>
      <label class="opt"><input type="radio" name="vm" value="1"><b>Follow the clock</b><small>Your base frequency at the stock clock, raised and lowered together with the clock.</small></label>
      <label class="opt"><input type="radio" name="vm" value="2"><b>Fixed</b><small>Always your base frequency.</small></label></div></div>
    ${row('vrFrequency', 'Base frequency', `<div class="ck">${inp('vrFrequency', 'number', 'min="100" max="60000" step="1"')} Hz</div>`, '25,011 Hz is the usual value on boards with several BM1370 chips.')}
    <p class="cap" data-f="vrnow"></p><div class="btns"><button class="p">Save VR frequency</button></div></form></div>
  <div class="r c6"><h2>Measured results <small id="cmps"></small></h2><div class="scroll"><table><thead><tr><th>Mode</th><th class="num">Time</th><th class="num">Hashrate</th><th class="num">Proven by results</th><th class="num">Errors</th><th class="num">Repeats</th></tr></thead><tbody id="cmp"></tbody></table></div>
    <p class="cap" id="cmpn"></p><div class="btns"><button data-do="compare"></button><button data-do="clear">Clear the counters</button></div></div></div>`,
  async init(el) {
    tuneInit();
    asicOpts ||= await api('system/asic').catch(() => null);
    const f = $('#fclk'), oc = () => { const on = f.overclockEnabled.checked, a = asicOpts || {}, cur = {frequency: f.frequency?.value ?? S.frequency, coreVoltage: f.coreVoltage?.value ?? S.coreVoltage}, was = {frequency: f.frequency?._was, coreVoltage: f.coreVoltage?._was};
      const list = (o, d, u) => (o || []).map(v => [v, `${v} ${u}${v === d ? ' (stock)' : ''}`]);
      $('#fqw').innerHTML = on ? inp('frequency', 'number', 'min="50" max="1200" step="any"') : sel('frequency', list(a.frequencyOptions, a.defaultFrequency, 'MHz')); $('#cvw').innerHTML = on ? inp('coreVoltage', 'number', 'min="900" max="1400" step="1"') : sel('coreVoltage', list(a.voltageOptions, a.defaultVoltage, 'mV'));
      for (const k of ['frequency', 'coreVoltage']) { const e = f[k]; e.dataset.num = ''; if (e.tagName === 'SELECT' && ![...e.options].some(o => o.value === String(cur[k]))) e.add(new Option(`${cur[k]} ${k === 'frequency' ? 'MHz' : 'mV'} (custom)`, cur[k])); e.value = cur[k]; e._was = was[k] ?? S[k]; } note(); };
    const note = () => { const mhz = +f.frequency.value; $('#clkn').textContent = mhz ? `Expected hashrate at ${fx(mhz, mhz % 1 ? 2 : 0)} MHz: ${hs(mhz * S.smallCoreCount * (S.asicCount || 1) / 1000)}.` : ''; };
    f.overclockEnabled.checked = !!S.overclockEnabled; f.overclockEnabled._was = S.overclockEnabled ? 1 : 0; oc();
    f.overclockEnabled.addEventListener('change', oc);
    setupForm(f, async b => {
      const c = changes(f), a = asicOpts || {}, mf = Math.max(...(a.frequencyOptions || [690])), mv = Math.max(...(a.voltageOptions || [1250]));
      if ((c.frequency > mf || c.coreVoltage > mv) && !await ask('Above the listed range', `${f.frequency.value} MHz at ${f.coreVoltage.value} mV is higher than the values tested for this board. It can overheat or damage the chip. Watch the temperature and hardware errors after saving.`, 'Use these values', true)) return;
      if (await save(b, c)) for (const k in c) if (f[k]) f[k]._was = c[k];
    }, note);
    const g = $('#ffan'), fan = () => { const a = g.autofanspeed.checked; g.temptarget.disabled = g.minFanSpeed.disabled = !a; g.manualFanSpeed.disabled = a; };
    fill(g, S); fan(); setupForm(g, async b => { if (await save(b, changes(g))) fill(g, S); }, fan);
    const v = $('#fvr'), v0 = S.versionRolling, fixed = () => { v.vrFrequency.disabled = v.vm.value === '0'; };
    v.vm.value = String(v0.mode); v.vrFrequency.value = v0.baseHz; fixed();
    setupForm(v, async b => { const d = {vrMode: +v.vm.value}; if (d.vrMode && +v.vrFrequency.value) d.vrFrequency = +v.vrFrequency.value; await save(b, d); }, fixed);
  },
  update(s) {
    const lockd = !!s.autotune?.enabled; for (const e of $('#fclk').elements) e.disabled = lockd; $('#clkl').hidden = !lockd;
    if (lockd) for (const k of ['frequency', 'coreVoltage']) { const e = $('#fclk')[k]; if (!e || +e.value === s[k]) continue; if (e.tagName === 'SELECT' && ![...e.options].some(o => +o.value === s[k])) e.add(new Option(`${s[k]} ${k === 'frequency' ? 'MHz' : 'mV'}`, s[k])); e.value = s[k]; e._was = s[k]; $('#clkn').textContent = ''; } $('[data-do=compare]').disabled = lockd; tuneDraw();
    const v = s.versionRolling, on = v.comparing; $('#cmps').textContent = on ? 'comparing now' : '';
    $('#cmp').innerHTML = v.results.map((r, i) => `<tr><td>${vrName(i)}</td>` + (r.seconds ? `<td class="num">${dur(r.seconds)}</td><td class="num">${hs(r.counted)}</td><td class="num">${hs(r.verified)}${r.nonces ? ` ± ${fx(100 / Math.sqrt(r.nonces), 1)}%` : ''}</td><td class="num">${pct(r.errorPercent)}</td><td class="num">${fx(r.duplicates)}</td>` : '<td class="num" colspan="5">not measured yet</td>') + '</tr>').join('');
    const t = Math.min(v.results[0].seconds, v.results[1].seconds), n = Math.min(v.results[0].nonces, v.results[1].nonces);
    $('#cmpn').textContent = 'Compare switches between Auto and Follow the clock every 10 minutes, so both run in the same conditions. “Proven by results” counts only what the chip really found, and swings a lot at first. ' +
      (t ? `So far it is accurate to about ±${fx(200 / Math.sqrt(Math.max(n, 1)), 1)}%.` : 'Leave it running for a day for a fair answer.');
    $('[data-do=compare]').textContent = on ? 'Stop comparing' : 'Compare modes';
  }
};

const poolForm = (n, title) => `<div class="r c6"><h2>${title}</h2><form id="pool${n}">
  ${row('p' + n + 'r', 'Type', `<select id="p${n}r" name="stratumProtocol"><option value="SV1">Pool, Stratum V1</option><option value="SV2">Pool, Stratum V2</option><option value="NODE">My own Bitcoin node, without a pool</option></select>`)}
  ${row('p' + n + 'u', 'Pool address', `<input type="text" id="p${n}u" name="stratumURL" autocomplete="off" spellcheck="false">`)}${row('p' + n + 'o', 'Port', `<input type="number" id="p${n}o" name="stratumPort" min="1" max="65535">`)}
  ${row('p' + n + 'w', 'User', `<input type="text" id="p${n}w" name="stratumUser" autocomplete="off" spellcheck="false">`, 'x')}
  ${row('p' + n + 'p', 'Password', `<input type="password" id="p${n}p" name="stratumPassword" autocomplete="off">`, 'x')}
  <div data-when="node"><details class="help"><summary>What the node needs</summary><p>Bitcoin Core 29 or newer, fully synced. It can be pruned. Add these lines to its <b>bitcoin.conf</b> and restart it:</p><pre data-conf></pre>
    <p>Make the <b>rpcauth</b> line and its password with <b>rpcauth.py</b>, which comes with Bitcoin Core: <b>python3 share/rpcauth/rpcauth.py bitaxe</b>. Then enter <b>bitaxe:</b> and that password as the node login. With the last two lines, this login can only mine. Other logins keep their rights.</p>
    <p>The login is sent without encryption, so use a node in your own network and never open its RPC port to the internet.</p></details></div>
  <div data-when="pool">${row('p' + n + 'd', 'Ask for difficulty', `<input type="number" id="p${n}d" name="stratumSuggestedDifficulty" min="0">`, '0 lets the pool decide.')}
  ${row('p' + n + 't', 'Encryption', `<select id="p${n}t" name="stratumTLS" data-num><option value="0">None</option><option value="1">TLS</option><option value="2">TLS with my certificate</option></select>`)}</div>
  <div data-when="cert">${row('p' + n + 'c', 'Certificate', `<textarea id="p${n}c" name="stratumCert" spellcheck="false" placeholder="-----BEGIN CERTIFICATE-----"></textarea>`)}</div>
  <div data-when="v2">${row('p' + n + 'k', 'Pool public key', `<input type="text" id="p${n}k" name="stratumV2AuthorityPubkey" spellcheck="false">`)}${row('p' + n + 'h', 'Channel type', `<select id="p${n}h" name="stratumV2ChannelType"><option value="extended">Extended</option><option value="standard">Standard</option></select>`)}</div>
  ${chk('stratumDecodeCoinbase', 'Block contents', 'Read each block and check that it pays you').replaceAll('id="stratumDecodeCoinbase"', '')}<div data-when="pool">${chk('stratumShareWarning', 'Warnings', 'Warn about rejected shares').replaceAll('id="stratumShareWarning"', '')}${chk('stratumExtranonceSubscribe', 'Extranonce', 'Subscribe to extranonce changes').replaceAll('id="stratumExtranonceSubscribe"', '')}</div>
  <div class="btns"><button class="p">Save</button></div></form></div>`;
const nodeConf = ip => `server=1
rpcbind=0.0.0.0
rpcallowip=127.0.0.1
rpcallowip=${ip || 'the miner’s address'}
# replace the next line with the one from rpcauth.py
rpcauth=bitaxe:…
rpcwhitelist=bitaxe:getblocktemplate,submitblock,waitfornewblock,getbestblockhash,getmininginfo
rpcwhitelistdefault=0`;
/* Same fields, other words: a node is set up like a pool. */
function poolWords(f, n) {
  const p = f.stratumProtocol.value, node = p === 'NODE', label = (k, t) => { $(`label[for=p${n}${k}]`, f).textContent = t; };
  for (const [k, on] of [['node', node], ['pool', !node], ['v2', p === 'SV2'], ['cert', !node && f.stratumTLS.value === '2']]) $$(`[data-when=${k}]`, f).forEach(e => { e.hidden = !on; });
  label('u', node ? 'Node address' : 'Pool address'); label('o', node ? 'RPC port' : 'Port'); label('w', node ? 'Payout address' : 'User'); label('p', node ? 'Node login' : 'Password');
  f.stratumUser.nextElementSibling.textContent = node ? 'The whole block reward goes to this Bitcoin address.' : 'Usually your Bitcoin address, a dot, then a worker name.';
  f.stratumPassword.nextElementSibling.textContent = node ? 'User and password with a colon between them, such as bitaxe:password.' : 'Most pools accept any password, such as x.';
  $('[data-conf]', f).textContent = nodeConf(S.ipv4);
}
const nodeLines = () => lines([['Node', 'pool'], ['State', 'nstate'], ['New blocks', 'npoll'], ['Block being mined', 'height'], ['Transactions', 'ntx'], ['Fees', 'nfees'], ['Reward if you find it', 'nreward'], ['Block contents read', 'nread'], ['Blocks found', 'nfound'], ['Last found block', 'nlast']]);

P.pools = {
  title: 'Pools',
  html: () => `<div class="grid"><div class="r c8" data-show="node" hidden><h2>Your node</h2>${nodeLines()}</div><div class="r c8" data-show="pool"><h2>Current connection</h2><div class="two">${lines([['Pool', 'pool'], ['User', 'user'], ['Connection', 'conn'], ['Share difficulty', 'pooldiff'], ['Block height', 'height'], ['Payout', 'payout']])}${lines([['Connections made', 'connects'], ['Sessions resumed', 'resumed'], ['Shares saved in a dropout', 'held'], ['Sent afterwards', 'replayed'], ['Too old to send', 'disc']])}</div>
    <p class="cap" id="ban"></p></div>
  <div class="r c4"><h2>Latency</h2>${pingBlock()}</div>${poolForm(0, 'Main pool')}${poolForm(1, 'Backup pool <small>used when the main pool is down, empty address removes it</small>')}
  <div class="r c6"><h2>Keep alive</h2><form id="fka">${chk('stratumKeepAlive', 'Keep alive', 'Check a silent pool connection', 'On: a dead connection is noticed after about 35 seconds. Off: after about 3 minutes, with slightly less traffic. Leave it on unless your pool or router has trouble with it.')}<div class="btns"><button class="p">Save keep alive</button></div></form></div>
  <div class="r c6"><h2>Choose the pool by hand</h2><div class="btns"><button data-do="fallback"></button></div></div></div>`,
  init() {
    const k = $('#fka'); fill(k, S); setupForm(k, async b => { if (await save(b, changes(k), 'Saved. Connecting to the pool again.')) fill(k, S); });
    for (const n of [0, 1]) {
      const f = $('#pool' + n), src = (S.pools || []).find(p => p.id === n) || {stratumURL: '', stratumPort: 3333, stratumUser: '', stratumPassword: '', stratumSuggestedDifficulty: 0, stratumTLS: 0, stratumCert: '', stratumProtocol: 'SV1', stratumV2ChannelType: 'extended', stratumV2AuthorityPubkey: '', stratumDecodeCoinbase: true, stratumShareWarning: true, stratumExtranonceSubscribe: false};
      const vis = () => {
        const node = f.stratumProtocol.value === 'NODE';    // suggest the usual port after a change
        if (vis.was !== undefined && vis.was !== node) { if (node && f.stratumPort.value !== '8332') f.stratumPort.value = 8332; else if (!node && f.stratumPort.value === '8332') f.stratumPort.value = 3333; if (f.stratumPassword.value === '*****') f.stratumPassword.value = ''; }
        vis.was = node; poolWords(f, n);
      };
      fill(f, src); vis();
      setupForm(f, async b => {
        const d = Object.fromEntries(fields(f).map(e => [e.name, e.type === 'checkbox' ? e.checked : val(e)]));
        d.stratumURL = d.stratumURL.trim(); d.stratumUser = d.stratumUser.trim(); d.stratumSuggestedDifficulty ||= 0;
        const m = d.stratumURL.match(/^(?:stratum\+?\w*:\/\/)?([^/:]+)(?::(\d+))?\/?$/); if (m) { d.stratumURL = m[1]; if (m[2]) d.stratumPort = +m[2]; }
        if (!n && !d.stratumURL) return toast('The main pool needs an address.', true);
        if (n && !d.stratumURL) { if (await act(b, () => api('system/pools/1', 'DELETE'), 'Backup pool removed.')) { await poll(); go(true); } return; }
        if (!(d.stratumPort > 0 && d.stratumPort < 65536)) return toast('The port must be between 1 and 65535.', true);
        const node = d.stratumProtocol === 'NODE';
        if (!d.stratumUser) return toast(node ? 'Enter the Bitcoin address that gets the reward.' : 'The pool needs a user, usually your Bitcoin address.', true);
        if (node && d.stratumPassword !== '*****' && !/^[^:]+:.+/.test(d.stratumPassword)) return toast('The node login has to be user:password.', true);
        if (node) { d.stratumTLS = 0; d.stratumSuggestedDifficulty = 0; }
        if (await act(b, () => api('system/pools/' + n, 'PUT', d), 'Saved. The miner reconnects by itself.')) { await poll(); fill(f, d); vis(); }
      }, vis);
    }
  },
  update(s, el) { setPings(s, el); nodeView(s, el); $('#ban').textContent = s.poolBanner ? 'Message from the pool: ' + s.poolBanner : ''; const b = $('[data-do=fallback]', el); b.textContent = s.useFallbackStratum ? 'Go back to the main pool' : 'Use the backup pool now'; b.disabled = !s.useFallbackStratum && !s.fallbackStratumURL; }
};

P.network = {
  title: 'Network',
  html: () => `<div class="grid"><div class="r c4"><h2>Wi-Fi link</h2>${lines([['Network', 'ssidn'], ['Signal', 'rssi'], ['Channel', 'chan'], ['Standard', 'phy'], ['Access point', 'bssid'], ['Drops since start', 'drops'], ['Last outage', 'lasto'], ['Longest outage', 'longo'], ['Reason of last drop', 'why'], ['Address', 'ip'], ['IPv6', 'ip6'], ['MAC address', 'mac'], ['Name on the network', 'full']])}</div>
  <div class="r c4"><h2>Latency</h2>${pingBlock()}</div>
  <div class="r c4"><h2>Networks nearby</h2><div class="btns"><button data-do="scan">Search</button></div><div id="nets"></div></div>
  <div class="r c6"><h2>Wi-Fi settings</h2><form id="fnet">${row('ssid', 'Network name', inp('ssid', 'text', 'maxlength="32" autocomplete="off" spellcheck="false"'))}${row('wifiPass', 'Password', inp('wifiPass', 'password', 'maxlength="64" autocomplete="new-password" placeholder="unchanged"'))}${row('hostname', 'Miner name', inp('hostname', 'text', 'maxlength="32" pattern="[A-Za-z0-9\\-]+" autocomplete="off" spellcheck="false"'), 'Letters, numbers and dashes.')}
    ${chk('useNTP', 'Clock', 'Set the time from the internet (NTP)', 'Off: the time comes from the pool.')}<div class="btns"><button class="p">Save network</button></div></form></div>
  <div class="r c6"><h2>Setup hotspot</h2><p class="cap">If Wi-Fi stays away for 5 minutes, the miner opens its own network so you can fix the settings. That network is protected: the password is on the miner’s screen, or set your own here.</p><form id="fap">${row('apPassword', 'Hotspot password', inp('apPassword', 'password', 'minlength="8" maxlength="63" autocomplete="new-password" placeholder="unchanged"'), '8 to 63 characters.')}<div class="btns"><button class="p">Save hotspot password</button></div></form></div></div>`,
  init() {
    const f = $('#fnet'); fill(f, S); f.wifiPass._was = '';
    setupForm(f, async b => { if (f.ssid.value === '') return toast('The network name is empty.', true); if (await save(b, changes(f))) { f.wifiPass.value = ''; fill(f, S); f.wifiPass._was = ''; } });
    const a = $('#fap'); a.apPassword._was = ''; setupForm(a, async b => { if (await save(b, changes(a))) a.apPassword.value = ''; });
  },
  update(s, el) { setPings(s, el); }
};

P.best = {
  title: 'Best shares',
  html: () => `<div class="r"><h2>Best shares found by this miner</h2><div class="scroll"><table><thead><tr><th class="num">Rank</th><th class="num">Difficulty</th><th class="num">A block needs</th><th>Found</th><th>Job</th><th>Nonce</th><th>Extranonce 2</th><th>Version bits</th></tr></thead><tbody id="sc"></tbody></table></div></div>`,
  async init() {
    try { const l = await api('system/scoreboard');
      $('#sc').innerHTML = l.length ? l.map((x, i) => `<tr><td class="num">${i + 1}</td><td class="num"><b>${si(x.difficulty)}</b></td><td class="num">${toBlock(x.difficulty, S.networkDifficulty)}</td><td>${x.ntime ? new Date(x.ntime * 1000).toLocaleString() : '–'}</td><td>${esc(x.job_id)}</td><td>${esc(x.nonce)}</td><td>${esc(x.extranonce2)}</td><td>${esc(x.version_bits)}</td></tr>`).join('') : '<tr><td colspan="8">No shares yet.</td></tr>';
    } catch (e) { toast(e.message, true); }
  }
};

/* ---------- log ---------- */
let ws = null, logHold = false, logBuf = '', logWait = '';
const logSeen = new Set(); // the history and the live stream overlap by a few lines
const logLine = t => { const c = t.replace(/\x1b\[[0-9;]*m/g, '').replace(/[\u200b-\u200d\u2060]/g, ''), k = /^([EWID]) \(/.exec(c); const d = document.createElement('div'); d.className = k ? k[1] : ''; d.textContent = c; return d; };
const logShow = d => { const q = $('#lq')?.value.toLowerCase() || '', only = $('#lw')?.checked; d.hidden = (q && !d.textContent.toLowerCase().includes(q)) || (only && d.className !== 'W' && d.className !== 'E'); };
function logAdd(text) {
  const el = $('#log'); if (!el) return;
  if (logWait !== null) { logWait += text; return; } // live lines wait until the history is in
  logBuf += text; const parts = logBuf.split('\n'); logBuf = parts.pop(); if (!parts.length) return;
  const f = document.createDocumentFragment(); for (const p of parts) if (p.trim()) { if (logSeen.has(p)) continue; logSeen.add(p); if (logSeen.size > 600) logSeen.delete(logSeen.values().next().value); const d = logLine(p); logShow(d); f.append(d); } el.append(f);
  while (el.childElementCount > 2500) el.firstChild.remove(); if (!logHold) el.scrollTop = el.scrollHeight;
}
function logOpen() {
  if (ws || page !== 'log') return;
  ws = new WebSocket(`${location.protocol === 'https:' ? 'wss' : 'ws'}://${location.host}/api/ws${token ? '?auth=' + encodeURIComponent(token) : ''}`);
  ws.onmessage = async e => logAdd(typeof e.data === 'string' ? e.data : await e.data.text()); ws.onclose = () => { ws = null; setTimeout(logOpen, 3000); };
}
P.log = {
  title: 'Log',
  html: () => `<div class="r"><h2>Live log</h2><div class="tools" style="margin-top:12px"><input type="text" id="lq" placeholder="Filter" aria-label="Filter"><label class="ck"><input type="checkbox" id="lw"> Warnings and errors only</label><button data-do="hold">Pause</button><button data-do="logdl">Download</button></div><div id="log" tabindex="0" aria-label="Log"></div></div>`,
  async init() {
    logBuf = ''; logWait = ''; logHold = false; logSeen.clear(); $('#log').textContent = 'Loading the log…'; $('#lq').oninput = $('#lw').onchange = () => $$('#log>div').forEach(logShow);
    logOpen(); let t = '';
    try { t = await api('system/logs?tail=40000', 'GET', undefined, {text: true, timeout: 30000}); } catch (e) { toast(e.message, true); }
    if (page !== 'log') return; $('#log').textContent = ''; const live = logWait; logWait = null; logAdd(t.slice(t.indexOf('\n') + 1, t.lastIndexOf('\n') + 1)); logAdd(live);
  },
  leave() { const w = ws; ws = null; if (w) { w.onclose = null; w.close(); } }
};

/* ---------- other miners ---------- */
let farm = store.get('miners', []), scanning = false;
async function peek(ip, t = 2500) {
  const c = new AbortController(), k = setTimeout(() => c.abort(), t);
  try { const r = await fetch(`http://${ip}/api/system/info`, {signal: c.signal}); if (!r.ok) return r.status === 401 ? {locked: true} : null; const j = await r.json(); return has(j.hashRate) || j.ASICModel ? j : null; } catch { return null; } finally { clearTimeout(k); }
}
function drawFarm() {
  const el = $('#farm'); if (!el) return;
  const live = farm.filter(m => m.d && !m.d.locked), rate = live.reduce((a, m) => a + (m.d.hashRate || 0), 0), w = live.reduce((a, m) => a + (m.d.power || 0), 0);
  $('#fsum').textContent = live.length ? `${live.length} online, ${hs(rate)}, ${fx(w, 0)} W, ${fx(w / (rate / 1000), 1)} J/TH` : '';
  el.innerHTML = farm.length ? farm.map((m, i) => { const d = m.d; return `<tr><td><a href="http://${esc(m.ip)}/" target="_blank" rel="noopener">${esc(d?.hostname || m.ip)}</a></td><td>${esc(m.ip)}</td>` + (d && !d.locked ? `<td>${esc(d.ASICModel || '')}</td><td class="num">${hs(d.hashRate)}</td><td class="num">${fx(d.temp, 0)} °C</td><td class="num">${fx(d.power, 1)} W</td><td class="num">${fx(d.sharesAccepted)} / ${fx(d.sharesRejected)}</td><td class="num">${typeof d.bestDiff === 'number' ? si(d.bestDiff) : esc(d.bestDiff || '–')}</td>` : `<td colspan="6">${d?.locked ? 'needs a password' : 'no answer'}</td>`) + `<td><button class="x" data-do="rm" data-i="${i}">Remove</button></td></tr>`; }).join('') : '<tr><td colspan="9">No miners yet. Search your network or add an address.</td></tr>';
}
async function farmRefresh() { if (scanning) return; await Promise.all(farm.map(async m => { m.d = await peek(m.ip, 5000); })); drawFarm(); }
P.miners = {
  title: 'Other miners',
  html: () => `<div class="r"><h2>Miners on your network <small id="fsum"></small></h2><div class="tools" style="margin-top:12px"><button class="p" data-do="find">Search the network</button><input type="text" id="fip" placeholder="bitaxe.local" aria-label="Address"><button data-do="addm">Add address</button><span id="fpr" class="cap" style="margin:0"></span></div>
  <div class="scroll"><table><thead><tr><th>Name</th><th>Address</th><th>Chip</th><th class="num">Hashrate</th><th class="num">Chip temp</th><th class="num">Power</th><th class="num">Accepted / rejected</th><th class="num">Best</th><th></th></tr></thead><tbody id="farm"></tbody></table></div></div>`,
  init() { drawFarm(); farmRefresh(); this.t = setInterval(farmRefresh, 15000); }, leave() { clearInterval(this.t); }
};

/* ---------- system ---------- */
P.system = {
  title: 'System',
  html: () => `<div class="grid"><div class="r c6"><h2><span>Firmware</span><small id="fwv"></small></h2><p class="cap" id="lock"></p>
    <p id="upsay" style="margin-top:0.75rem"></p><details id="upnd" hidden><summary>What is new</summary><p class="cap" id="upnotes" style="white-space:pre-wrap"></p></details>
    <div class="btns"><button class="p" data-do="upcheck">Check for updates</button><button class="p" data-do="upget" hidden></button></div>
    <div class="sub"><span>Install from a file</span></div>
    <div class="tools" style="margin-top:12px"><input type="file" id="bin" accept=".bin" hidden><button data-do="pickbin">Choose esp-miner.bin</button><span id="binn"></span></div><progress id="prog" max="100" value="0" hidden></progress>
    <div class="sub"><span>Original firmware</span></div><p class="cap">Downloads the newest ESP-Miner from its makers on GitHub. Your Wi-Fi and pool settings stay. Clock and voltage go back to normal, because the original has no auto tuner.</p>
    <div class="btns"><button data-do="upback">Go back to the original firmware</button></div>
    <div class="sub"><span>Installed versions</span></div><p class="cap" id="slotn"></p><div class="scroll"><table><thead><tr><th>Slot</th><th>Version</th><th>Built</th><th></th></tr></thead><tbody id="parts"></tbody></table></div></div>
  <div class="r c6"><h2>Device</h2>${lines([['Board', 'board'], ['Firmware', 'ver'], ['ESP-IDF', 'idf'], ['Running from', 'part'], ['Running for', 'up'], ['Total time mined', 'upall'], ['Total work', 'work2'], ['Last restart', 'reset'], ['Processor load', 'cpu'], ['Free memory', 'heap']])}
    <div class="btns"><button data-do="identify">Show “Hi!” on the screen</button><button data-do="pause"></button><button class="d" data-do="restart">Restart</button></div></div>
  <div class="r c6"><h2>Screen</h2><form id="fscr">${row('display', 'Screen type', sel('display', ['NONE', 'SSD1306 (128x32)', 'SSD1309 (128x64)', 'SH1107 (64x128)', 'SH1107 (128x128)', 'ST7789 (320x170)'].map(x => [x, x === 'NONE' ? 'None' : x])))}${row('rotation', 'Rotation', `<select id="rotation" name="rotation" data-num><option value="0">0°</option><option value="90">90°</option><option value="180">180°</option><option value="270">270°</option></select>`)}
    ${row('displayTimeout', 'Turn off after', `<select id="displayTimeout" name="displayTimeout" data-num>${[[-1, 'Never'], [0, 'Screen always off'], [1, '1 minute'], [2, '2 minutes'], [5, '5 minutes'], [15, '15 minutes'], [30, '30 minutes'], [60, '1 hour'], [120, '2 hours'], [240, '4 hours'], [480, '8 hours']].map(([v, l]) => `<option value="${v}">${l}</option>`).join('')}</select>`)}${chk('invertscreen', 'Colors', 'Invert')}<div class="btns"><button class="p">Save screen</button></div></form></div>
  <div class="r c6"><h2>Access</h2><form id="fsec">${row('axeosPassword', 'Interface password', inp('axeosPassword', 'password', 'autocomplete="new-password" placeholder="unchanged"'), 'Needed to change settings from any device on your network.')}${chk('authReadRequired', 'Viewing', 'Ask for the password to view this page too')}${chk('otaButtonRequired', 'Updates', 'Only after pressing the BOOT button on the miner', 'Keep this on. It stops anyone on your network from replacing the firmware.')}
    <div class="btns"><button class="p">Save access</button><button type="button" data-do="nopw">Remove password</button><button type="button" data-do="logout">Forget password on this device</button></div></form></div></div>`,
  init() {
    pollUpd(); const f = $('#fscr'); fill(f, S); setupForm(f, async b => { if (await save(b, changes(f))) fill(f, S); });
    const g = $('#fsec'); fill(g, S); g.axeosPassword._was = '';
    setupForm(g, async b => { const c = changes(g), pw = c.axeosPassword; if (await save(b, c)) { if (pw) { token = btoa(String.fromCharCode(...new TextEncoder().encode('admin:' + pw))); store.set('token', token); } g.axeosPassword.value = ''; fill(g, S); g.axeosPassword._was = ''; } });
    $('#bin').onchange = e => { const x = e.target.files[0]; e.target.value = ''; if (x) flash(x); };
  },
  update(s, el) {
    const left = s.otaUnlockRemaining, need = s.otaButtonRequired && !(left > 0);
    $('#lock').textContent = need ? 'Locked. Press the BOOT button on the miner once: updates unlock for 2 minutes.' : left > 0 ? `Unlocked for ${left} more seconds.` : 'Unlocked. Updates do not need the BOOT button.';
    $('[data-do=pickbin]').disabled = need || uploading; upDraw(need);
    const h = (s.partitions || []).map(p => `<tr><td>${esc(p.label)}</td><td>${p.version ? ver(p.version) + (p.base ? '' : ' <small>original</small>') : 'empty'}</td><td>${p.compileDate ? esc(p.compileDate + ' ' + (p.compileTime || '').slice(0, 5)) : '–'}</td><td class="num">${p.isCurrent ? '<span class="ok">running</span>' : p.version ? `<button class="x" data-do="boot" data-p="${esc(p.label)}" ${need ? 'disabled' : ''}>Start this one</button>` : ''}</td></tr>`).join('');
    const e = $('#parts'); if (e._h !== h) { e._h = h; e.innerHTML = h; }
    $('[data-do=pause]', el).textContent = s.miningPaused ? 'Resume mining' : 'Pause mining';
  }
};
let uploading = false;
/* ---------- updates from GitHub ---------- */
const ver = v => esc(String(v || '').replace(/^v(?=\d)/, ''));
async function pollUpd() {
  if (page !== 'system' || uploading || waitingForRestart) return;
  const was = U;
  try { U = await api('update'); } catch { if (was?.job > 1 && was.percent > 0) { U = null; waitingForRestart = true; } return; }
  if (U.restarting) waitingForRestart = true;
  if (was?.job && !U.job && U.error) toast(U.error, true);
  if (page === 'system' && S) { const need = S.otaButtonRequired && !(S.otaUnlockRemaining > 0); upDraw(need); }
  if (U.job) setTimeout(pollUpd, 1000);
}
function upDraw(need) {
  if (!$('#upsay') || !U) return;
  const busy = U.job > 0 || U.restarting, pr = $('#prog');
  $('#fwv').textContent = ver(U.version) + ', based on ' + U.base;
  $('#upsay').textContent = busy ? U.step + (U.percent > 0 && !U.restarting ? ` ${U.percent}%` : '') : U.error ? U.error : !U.checked ? 'Looks for a new version on GitHub only when you ask.' : U.newer ? `Version ${String(U.latest).replace(/^v/, '')} is ready to install (${fx(U.latestSize / 1048576, 1)} MB).${U.canVerify ? '' : ' This build cannot check its signature, so download the file from GitHub and install it below.'}` : 'You have the newest version.';
  $('#upnd').hidden = busy || !U.newer || !U.notes; $('#upnotes').textContent = U.notes;
  if (!uploading) { pr.hidden = !(U.job > 1 || U.restarting); pr.value = U.percent; }
  const get = $('[data-do=upget]'); get.hidden = !U.newer || !U.canVerify; get.textContent = `Install ${String(U.latest).replace(/^v/, '')}`; get.disabled = busy || need;
  $('[data-do=upcheck]').disabled = busy; $('[data-do=upback]').disabled = busy || need; if (busy) $('[data-do=pickbin]').disabled = true;
  const n = S?.partitions?.some(p => p.version && !p.isCurrent && p.label !== 'factory') ? U.clearsIn : 0; $('#slotn').textContent = (U.onTrial ? 'This version is new. If it keeps crashing, the previous one starts again. ' : '') + (n > 0 ? `After ${dur(n)} of good mining, only the factory slot and the running version are kept.` : 'Only the factory slot and the running version are kept.');
}
const upInstall = (b, firmware) => act(b, () => api('update/install', 'POST', {firmware}), 'Download started. Mining goes on until it is installed.').then(pollUpd);
async function flash(file) {
  const b = new DataView(await file.slice(0, 288).arrayBuffer()), str = o => { let s = ''; for (let i = 0; i < 32; i++) { const c = b.getUint8(o + i); if (!c) break; s += String.fromCharCode(c); } return s; };
  if (b.byteLength < 288 || b.getUint8(0) !== 0xE9 || b.getUint32(32, true) !== 0xABCD5432) return toast('That is not an app image. Choose build/esp-miner.bin.', true);
  const ver = str(48), name = str(80);
  if (name !== 'esp-miner') return toast(`That file is “${name}”, not esp-miner.`, true);
  if (!await ask('Install this firmware?', `esp-miner ${ver}, ${fx(file.size / 1048576, 2)} MB. Mining stops for about a minute. Your settings are kept.`, 'Install')) return;
  uploading = true; const pr = $('#prog'); pr.hidden = false; $('#binn').textContent = 'Sending…';
  const x = new XMLHttpRequest(); x.open('POST', '/api/system/OTA'); x.setRequestHeader('X-Requested-With', 'XMLHttpRequest'); if (token) x.setRequestHeader('Authorization', 'Basic ' + token); x.setRequestHeader('Content-Type', 'application/octet-stream');
  x.upload.onprogress = e => { if (e.lengthComputable) { pr.value = e.loaded / e.total * 100; $('#binn').textContent = `Sent ${fx(pr.value)}%`; } };
  x.onload = () => { uploading = false; if (x.status === 200) { $('#binn').textContent = 'Installed. The miner is restarting.'; waitingForRestart = true; } else { pr.hidden = true; $('#binn').textContent = ''; toast(x.responseText.slice(0, 200) || 'The update failed.', true); } };
  x.onerror = () => { uploading = false; pr.hidden = true; $('#binn').textContent = ''; waitingForRestart = true; toast('The connection closed before the miner confirmed the update. If it restarts, check the version here. If not, try again.', true); };
  /* The miner answers once it has checked the file. Do not wait forever if that answer gets lost. */
  x.upload.onload = () => setTimeout(() => { if (uploading) { x.abort(); x.onerror(); } }, 120000);
  x.send(file);
}

/* ---------- buttons ---------- */
const DO = {
  pause: b => act(b, () => api('system/' + (S.miningPaused ? 'resume' : 'pause'), 'POST'), S.miningPaused ? 'Mining resumes.' : 'Mining paused.').then(poll),
  async restart(b) { if (!await ask('Restart the miner?', 'Mining stops for about 20 seconds.', 'Restart')) return; if (await act(b, () => api('system/restart', 'POST'), 'Restarting…')) { waitingForRestart = true; restartNeeded = false; notices(); } },
  identify: b => act(b, () => api('system/identify', 'POST'), r => r.message || 'Done.'),
  async clear(b) { if (await ask('Clear the counters?', 'The core map, share counts for each VR mode and result counters start again from zero. Your best shares stay.', 'Clear') && await act(b, () => api('system/stats/reset', 'POST'), 'Counters cleared.')) { cores = null; await poll(); await pollCores(); } },
  compare: b => act(b, () => api('system/vr/compare/' + (S.versionRolling.comparing ? 'stop' : 'start'), 'POST'), S.versionRolling.comparing ? 'Comparison stopped.' : 'Comparison started.').then(poll),
  async tsave(b) { const f = $('#ftune'); if (!f.reportValidity()) return false; if (!await act(b, () => api('autotune', 'PATCH', tuneLimits(f)), 'Limits saved.')) return false; await pollTune(); fill(f, T.limits); f._note(); return true; },
  async tstart(b) {
    const f = $('#ftune'); if (!f.reportValidity()) { const d = $('details', f); if (!d.open) { d.open = true; f.reportValidity(); } return; }
    const w = +f.power.value, a = asicOpts || {}, high = +f.maxMhz.value > Math.max(...(a.frequencyOptions || [690])) || +f.maxMv.value > Math.max(...(a.voltageOptions || [1250])), warn = [];
    if (S.nominalVoltage === 5 && w > 27) warn.push(`${fx(w, 1)} W is close to or over what the stock 30 W supply can give. Only use this with a stronger supply.`);
    if (high) warn.push('Your search range goes above the clock or voltage listed for this board. That can shorten the life of the chip.');
    if (T.enabled) { if (warn.length && !await ask('Use these limits?', warn.join('\n\n'), 'Use these limits', true)) return; await DO.tsave(b); return; }
    const h = tuneTime(f), long = h < 1.5 ? fx(h * 60, 0) + ' minutes' : fx(h) + ' hours';
    if (!await ask('Start the auto tuner?', (warn.length ? warn.join('\n\n') + '\n\n' : '') + `${T.pts.length ? 'It continues from the saved benchmarks. A complete run takes' : 'It takes'} about ${long}. Mining goes on, but the hashrate moves up and down and the fan can get louder. After a restart the miner uses its last stable setting and the tuner carries on.`, 'Start', warn.length > 0)) return;
    if (await act(b, async () => { await api('autotune', 'PATCH', tuneLimits(f)); await api('autotune/start', 'POST', {}); }, 'Auto tuner started.')) { await poll(); await pollTune(); fill(f, T.limits); f._note(); }
  },
  tstop: b => act(b, () => api('autotune/stop', 'POST', {}), 'Auto tuner stopped.').then(async () => { await poll(); await pollTune(); $('#ftune')?._note(); }),
  tall() { tuneAll = !tuneAll; tuneDraw(); },
  async tuse(b) { const {mhz: f, mv: v} = b.dataset; if (T.enabled && !await ask('Use this setting?', `This stops the auto tuner and runs ${mw(+f, +v)}.`, 'Use it')) return; if (await act(b, () => api('autotune/use', 'POST', {mhz: +f, mv: +v}), `Running ${mw(+f, +v)}.`)) { await poll(); go(true); } },
  async tback(b) { if (await act(b, () => api('autotune/restore', 'POST', {}), 'Your earlier setting is back.')) { await poll(); go(true); } },
  async tclear(b) { if (await ask('Delete the benchmarks?', 'The next run starts from zero. The clock and voltage in use stay as they are.', 'Delete', true) && await act(b, () => api('autotune/clear', 'POST', {}), 'Benchmarks deleted.')) await pollTune(); },
  tcsv() {
    const head = 'clock_mhz,voltage_mv,hashrate_ghs,error_percent,power_w,j_per_th,chip_c,regulator_c,input_mv,fan_percent,seconds,accepted,rejected,long_test,result', a = document.createElement('a');
    const csv = [head, ...[...T.pts].sort((x, y) => x.mhz - y.mhz || x.mv - y.mv).map(p => [p.mhz, p.mv, p.ghs, p.err, p.w, p.ghs ? (p.w / p.ghs * 1000).toFixed(2) : '', p.temp, p.vr, p.vin, p.fan, p.sec, p.acc, p.rej, p.level > 1 ? 1 : 0, ptText(p).replace(/,/g, '')].join())].join('\n');
    a.href = URL.createObjectURL(new Blob([csv], {type: 'text/csv'})); a.download = `${S.hostname || 'bitaxe'}-benchmarks.csv`; a.click(); setTimeout(() => URL.revokeObjectURL(a.href), 1000);
  },
  fallback: b => save(b, {useFallbackStratum: S.useFallbackStratum ? 0 : 1}),
  async scan(b) { b.textContent = 'Searching…'; await act(b, async () => { const r = await api('system/wifi/scan', 'GET', undefined, {timeout: 25000}), m = new Map(); for (const n of r.networks || []) if (n.ssid && (!m.has(n.ssid) || m.get(n.ssid) < n.rssi)) m.set(n.ssid, n.rssi);
    $('#nets').innerHTML = m.size ? '<table><tbody>' + [...m].sort((a, c) => c[1] - a[1]).map(([n, r2]) => `<tr><td>${esc(n)}</td><td class="num">${r2} dBm</td><td class="num"><button class="x" data-do="usenet" data-n="${esc(n)}">Use</button></td></tr>`).join('') + '</tbody></table>' : '<p class="cap">No networks found.</p>'; }); b.textContent = 'Search again'; },
  usenet(b) { const f = $('#fnet'); f.ssid.value = b.dataset.n; f.wifiPass.value = ''; f.wifiPass.focus(); },
  hold(b) { logHold = !logHold; b.textContent = logHold ? 'Resume' : 'Pause'; },
  logdl: b => act(b, async () => { const t = await api('system/logs', 'GET', undefined, {text: true, timeout: 30000}), a = document.createElement('a'); a.href = URL.createObjectURL(new Blob([t], {type: 'text/plain'})); a.download = `${S.hostname || 'bitaxe'}-log.txt`; a.click(); setTimeout(() => URL.revokeObjectURL(a.href), 1000); }),
  pickbin: () => $('#bin').click(),
  async upcheck(b) { if (await act(b, () => api('update/check', 'POST', {}), 'Asking GitHub.')) { U = {...U, job: 1, step: 'Asking GitHub', percent: 0}; await pollUpd(); } },
  async upget(b) { if (await ask('Install this update?', `Version ${String(U.latest).replace(/^v/, '')} is downloaded from GitHub and checked. Mining stops for about a minute while it is installed. Your settings and benchmarks stay.`, 'Install')) await upInstall(b, 'custom'); },
  async upback(b) { if (await ask('Go back to the original firmware?', `This downloads the newest ESP-Miner${U?.original ? ' ' + U.original.replace(/^v/, '') : ''} from GitHub and installs it. The auto tuner, VR frequency and this interface are gone then. Clock and voltage go back to the board's normal values.${S?.pools?.some(p => p.stratumProtocol === 'NODE') ? '\n\nThe original cannot mine on your own node. Choose a pool on the Pools page first.' : ''}\n\nTo return later, install esp-miner.bin from ${U?.repo || 'this project'} on GitHub in the original's update page.`, 'Install the original', true)) await upInstall(b, 'original'); },
  async boot(b) { if (await ask('Start the other version?', `The miner restarts from slot ${b.dataset.p}. You can switch back the same way.`, 'Start it') && await act(b, () => api('system/boot', 'POST', {partition: b.dataset.p}), 'Restarting…')) waitingForRestart = true; },
  async nopw(b) { if (await ask('Remove the password?', 'Anyone on your network will be able to change the settings.', 'Remove password', true) && await save(b, {axeosPassword: '', authReadRequired: 0})) { token = ''; store.set('token', ''); } },
  logout() { token = ''; store.set('token', ''); toast('Forgotten on this device.'); },
  dismiss: b => act(b, () => api('system/blockFound/dismiss', 'POST')).then(poll),
  cool: b => save(b, {overheat_mode: 0}),
  rm(b) { farm.splice(+b.dataset.i, 1); keepFarm(); drawFarm(); },
  async addm(b) { const ip = $('#fip').value.trim().replace(/^https?:\/\//, '').replace(/\/.*$/, ''); if (!/^[\w.\-:]+$/.test(ip)) return toast('Enter an address such as bitaxe.local.', true); if (!farm.some(m => m.ip === ip)) farm.push({ip}); keepFarm(); $('#fip').value = ''; await farmRefresh(); },
  async find(b) {
    const base = String(S.ipv4 || location.hostname).split('.').slice(0, 3); if (base.length < 3) return toast('The network address is not known yet.', true);
    scanning = true; b.disabled = true; let next = 1, done = 0;
    await Promise.all(Array.from({length: 24}, async () => { while (next < 255) { const ip = [...base, next++].join('.'); if (ip !== S.ipv4) { const d = await peek(ip); if (d) { const m = farm.find(x => x.ip === ip); m ? m.d = d : farm.push({ip, d}); drawFarm(); } } $('#fpr') && ($('#fpr').textContent = `Checked ${++done} of 254`); } }));
    farm.sort((a, c) => a.ip.localeCompare(c.ip, undefined, {numeric: true})); keepFarm(); scanning = false; b.disabled = false; $('#fpr') && ($('#fpr').textContent = ''); drawFarm();
  }
};
const keepFarm = () => store.set('miners', farm.map(m => ({ip: m.ip})));
document.addEventListener('click', e => { const b = e.target.closest('[data-do]'); if (b && !b.disabled) { e.preventDefault(); DO[b.dataset.do](b); } });

/* ---------- notices ---------- */
let noticeHtml = '';
function notices() {
  const s = S, n = [], add = (c, t, b = '') => n.push(`<div class="note ${c}"><span>${t}</span>${b}</div>`);
  if (fails > 2) add('bad', waitingForRestart ? 'The miner is restarting. This page comes back by itself.' : 'No answer from the miner. Trying again…');
  if (s && fails <= 2) {
    if (s.showNewBlock) add('good', `<b>This miner found a block!</b> ${s.blockFound > 1 ? fx(s.blockFound) + ' so far. ' : ''}Congratulations.`, '<button data-do="dismiss">Close</button>');
    if (s.hardware_fault) add('bad', `Hardware fault: ${esc(s.hardware_fault)}. Mining has stopped.`);
    if (s.power_fault) add('bad', `Power fault: ${esc(s.power_fault)}. Check the power supply and its cable.`);
    if (s.overheat_mode) add('bad', 'The miner overheated and lowered its clock and voltage. Fix the cooling, then set your clock again under Tuning.', '<button data-do="cool">Clear the warning</button>');
    if (tuning(s) && page !== 'tuning') add('', `The auto tuner is testing ${mw(s.autotune.mhz, s.autotune.mv)}, so the hashrate moves up and down.`, '<a href="#/tuning">Show</a>');
    if (s.miningPaused) add('', 'Mining is paused.', '<button data-do="pause">Resume mining</button>');
    if (s.isUsingFallbackStratum) add('', `Mining on the backup pool${s.primaryPoolError ? ': the main pool says “' + esc(s.primaryPoolError) + '”' : ''}.`); else if (s.primaryPoolError) add('bad', `The pool cannot be reached: ${esc(s.primaryPoolError)}`);
    if (s.coinbasePayoutStatus === 'not_found') add('bad', 'Your address was not found in the block this pool is mining. Check the pool and user under Pools.');
    if (s.voltage > 0 && s.nominalVoltage === 5 && s.voltage < 4800) add('', `The input voltage is low (${fx(s.voltage / 1000, 2)} V). Use a stronger 5 V supply or a thicker cable.`);
    if (s.apEnabled && s.ssid) add('', 'The setup hotspot is open.');
    if (restartNeeded) add('', 'Restart the miner to use the saved settings.', '<button class="p" data-do="restart">Restart now</button>');
  }
  const h = n.join(''); if (h !== noticeHtml) { noticeHtml = h; $('#notices').innerHTML = h; }
}

/* ---------- running it ---------- */
function render() {
  if (!S) return;
  const s = S, name = worker(s) || s.hostname || 'Bitaxe'; $('#name').textContent = name; document.title = `${hs(steady(s))} ${name}`;
  $('#led').className = fails > 2 || s.hardware_fault || s.power_fault ? 'bad' : s.miningPaused || !(s.hashRate > 0) ? 'warn' : 'on'; $('#upt').textContent = 'Running ' + dur(s.uptimeSeconds);
  const el = $('#pg-' + page + '-page'); if (el) { bind(el, s); P[page].update?.(s, el); } notices();
}
let polling = null;
function poll() {
  return polling ||= (async () => {
    try {
      const s = await api('system/info');
      if (firstVersion && waitingForRestart && s.uptimeSeconds < 120 && (!S || s.uptimeSeconds < S.uptimeSeconds)) { location.reload(); return; }
      firstVersion ||= s.version; S = s; fails = 0; remember(s); if (!ready && page) start(); render();
    } catch (e) { fails = e.status === 401 ? 0 : fails + 1; notices(); if (S && fails > 2) $('#led').className = 'bad'; }
  })().finally(() => { polling = null; });
}
async function pollCores() { try { cores = await api('system/asic/cores'); if (S) render(); } catch { /* next time */ } }
async function go(again) {
  const id = location.hash.replace(/^#\/?/, '') || 'dashboard', next = P[id] ? id : 'dashboard';
  if (next === page && again !== true) return; if (page) P[page].leave?.(); page = next;
  $$('#nav a').forEach(a => a.dataset.p === next ? a.setAttribute('aria-current', 'page') : a.removeAttribute('aria-current'));
  const cur = $('#nav a[aria-current]'); if (cur) $('#nav').scrollLeft = cur.offsetLeft - 60;
  $('#main').innerHTML = `<section id="pg-${next}-page" class="on">${P[next].html()}</section>`; scrollTo(0, 0);
  ready = false; if (S) start(); else await poll();
}
/* Runs once per page, as soon as there is data to fill it with. */
async function start() {
  ready = true; const p = page;
  if (p === 'dashboard' || p === 'asic') pollCores();
  await P[p].init?.($('#main')); if (page === p) render();
}
$('#nav').innerHTML = Object.entries(P).map(([k, p]) => `<a href="#/${k}" data-p="${k}">${p.title}</a>`).join('');
addEventListener('hashchange', go); addEventListener('resize', () => render());
document.addEventListener('visibilitychange', () => { if (!document.hidden) tick(); });
let timer;
async function tick() { clearTimeout(timer); if (!document.hidden && !uploading) await poll(); timer = setTimeout(tick, document.hidden ? 15000 : 2000); }
setInterval(() => { if (!document.hidden && S && page === 'tuning') pollTune(); }, 3000);
setInterval(() => { if (!document.hidden && S && page === 'system' && !U?.job) pollUpd(); }, 5000);
setInterval(() => { if (!document.hidden && S && (page === 'dashboard' || page === 'asic')) pollCores(); }, 6000);
go().then(tick);
