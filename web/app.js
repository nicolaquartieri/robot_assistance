'use strict';
const $ = (id) => document.getElementById(id);
let settings = null, online = false, liveOn = false, lastSeq = null, waitingAnswer = false;

// ---- helpers ----
async function api(path, method = 'GET', body) {
  const opt = { method, headers: {} };
  if (method !== 'GET') { opt.headers['X-TARS'] = '1'; opt.headers['Content-Type'] = 'application/json'; opt.body = JSON.stringify(body || {}); }
  const r = await fetch('/api/' + path, opt);
  const ct = r.headers.get('content-type') || '';
  const data = ct.includes('json') ? await r.json() : await r.text();
  if (!r.ok) throw new Error((data && data.error) || r.statusText);
  return data;
}
let toastTimer;
function toast(msg, bad) {
  const t = $('toast');
  t.textContent = msg; t.style.background = bad ? 'var(--danger)' : ''; t.classList.add('show');
  clearTimeout(toastTimer); toastTimer = setTimeout(() => t.classList.remove('show'), 2200);
}
async function run(fn, okMsg) {
  try { const r = await fn(); if (okMsg) toast(okMsg); return r; } catch (e) { toast(e.message, true); }
}
function debounce(fn, ms = 250) { let t; return (...a) => { clearTimeout(t); t = setTimeout(() => fn(...a), ms); }; }
function btn(label, fn, cls) { const b = document.createElement('button'); b.textContent = label; if (cls) b.className = cls; b.onclick = fn; return b; }

// ---- tabs ----
document.querySelectorAll('#tabs button').forEach((b) => b.onclick = () => {
  document.querySelectorAll('#tabs button').forEach((x) => x.classList.toggle('on', x === b));
  document.querySelectorAll('.tab').forEach((t) => t.classList.toggle('on', t.id === b.dataset.tab));
  if (b.dataset.tab === 'mind') loadMind();
  if (b.dataset.tab === 'camera') loadPhotos();
  if (b.dataset.tab === 'system') loadLog();
});

// ---- settings form builders ----
function slider(parent, label, min, max, step, get, set, fmt = (v) => v) {
  const l = document.createElement('label'), s = document.createElement('input'), o = document.createElement('output');
  l.append(label, s, o);
  Object.assign(s, { type: 'range', min, max, step });
  const send = debounce(() => set(Number(s.value)));
  s.oninput = () => { o.textContent = fmt(Number(s.value)); send(); };
  parent.append(l);
  return (v) => { s.value = v; o.textContent = fmt(Number(v)); };
}
function check(parent, label, set) {
  const l = document.createElement('label'), c = document.createElement('input');
  c.type = 'checkbox'; c.onchange = () => set(c.checked);
  l.append(c, label); parent.append(l);
  return (v) => { c.checked = !!v; };
}
const post = (obj) => run(() => api('settings', 'POST', obj));
const fill = {};

function buildForms() {
  const fx = $('fxForm');
  fill.fxOn = check(fx, 'voice effect on', (v) => post({ fx: { on: v } }));
  fill.pitch = slider(fx, 'Pitch (lower = deeper)', 0.6, 1.3, 0.01, null, (v) => post({ fx: { pitch: v } }));
  fill.hp = slider(fx, 'High-pass Hz', 20, 1000, 10, null, (v) => post({ fx: { hp: v } }));
  fill.lp = slider(fx, 'Low-pass Hz', 1000, 11000, 100, null, (v) => post({ fx: { lp: v } }));
  fill.ring = slider(fx, 'Metallic ring amount', 0, 1, 0.01, null, (v) => post({ fx: { ring: v } }));
  fill.ringhz = slider(fx, 'Ring frequency Hz', 10, 500, 5, null, (v) => post({ fx: { ringhz: v } }));
  fill.drive = slider(fx, 'Drive', 0.5, 6, 0.1, null, (v) => post({ fx: { drive: v } }));
  const wk = $('wakeForm');
  fill.wakeOn = check(wk, 'wake word listening', (v) => post({ wake: { enabled: v } }));
  fill.cutoff = slider(wk, 'Cutoff', 0.5, 1, 0.01, null, (v) => post({ wake: { cutoff: v } }));
  fill.window = slider(wk, 'Window', 1, 16, 1, null, (v) => post({ wake: { window: v } }));
  fill.gain = slider(wk, 'Mic gain', 0.5, 60, 0.5, null, (v) => post({ wake: { gain: v } }));
  fill.volume = (v) => { $('volume').value = v; $('volumeOut').textContent = Number(v).toFixed(2); };
  $('volume').oninput = () => { $('volumeOut').textContent = Number($('volume').value).toFixed(2); sendVolume(); };
  const sendVolume = debounce(() => post({ volume: Number($('volume').value) }));
}

function applySettings(s) {
  settings = s;
  fill.volume(s.volume);
  fill.fxOn(s.fx.on); fill.pitch(s.fx.pitch); fill.hp(s.fx.hp); fill.lp(s.fx.lp); fill.ring(s.fx.ring); fill.ringhz(s.fx.ringhz); fill.drive(s.fx.drive);
  fill.wakeOn(s.wake.enabled); fill.cutoff(s.wake.cutoff); fill.window(s.wake.window); fill.gain(s.wake.gain);
  $('ttsModel').value = s.tts.model; $('ttsVoice').value = s.tts.voice; $('ttsRate').value = s.tts.rate;
  $('historyTurns').value = s.history_turns; $('logConv').checked = s.log.conversations; $('logMax').value = s.log.max_kb; $('tz').value = s.tz_offset_min;
  $('webEnabled').checked = s.web.enabled;
  $('brainBackend').value = s.brain.backend; $('brainUrl').value = s.brain.local_url;
  const res = $('res');
  if (!res.options.length) s.camera.resolutions.split(' ').forEach((r) => res.add(new Option(r.toUpperCase(), r)));
  res.value = s.camera.resolution;
  $('quality').value = s.camera.quality; $('qualityOut').textContent = s.camera.quality;
  $('vflip').checked = s.camera.vflip; $('hmirror').checked = s.camera.hmirror;
}

// ---- control tab ----
async function buildFace() {
  const e = await api('emotions');
  e.emotions.forEach((n) => $('emotions').append(btn(n, () => run(() => api('emotion', 'POST', { name: n })))));
  e.chimes.forEach((n) => $('chimes').append(btn(n, () => run(() => api('chime', 'POST', { name: n })))));
}
$('say').onclick = () => { const t = $('talk').value.trim(); if (t) run(() => api('say', 'POST', { text: t }), 'Speaking'); };
$('ask').onclick = async () => {
  const t = $('talk').value.trim();
  if (!t) return;
  const ok = await run(() => api('ask', 'POST', { text: t, silent: $('silent').checked }));
  if (ok) { waitingAnswer = true; $('answer').hidden = false; $('heard').textContent = 'You: ' + t; $('reply').textContent = 'TARS is thinking…'; $('replyPhoto').hidden = true; $('talk').value = ''; }
};
$('talk').onkeydown = (e) => { if (e.key === 'Enter') $('ask').click(); };

async function pollLast() {
  const x = await api('last');
  if (lastSeq === null) { lastSeq = x.seq; return; }  // ignore what happened before the page opened
  if (x.seq !== lastSeq) {
    lastSeq = x.seq;
    if (waitingAnswer || x.seq) {
      $('answer').hidden = false;
      $('heard').textContent = (x.heard ? 'You: ' + x.heard : '') ;
      $('reply').textContent = 'TARS [' + x.emotion + ']: ' + x.text;
      if (x.photo) { $('replyPhoto').src = '/api/last/photo?' + Date.now(); $('replyPhoto').hidden = false; } else $('replyPhoto').hidden = true;
      waitingAnswer = false;
    }
  }
}

// ---- camera tab ----
function show(src) { const v = $('view'); v.src = src; v.hidden = false; $('viewHint').hidden = true; }
$('snap').onclick = () => { if (liveOn) return toast('Stop the live video first', true); show('/api/snapshot?' + Date.now()); };
$('snapSave').onclick = async () => { const r = await run(() => api('snapshot/save', 'POST'), 'Saved'); if (r) { toast('Saved ' + r.name); loadPhotos(); } };
$('live').onclick = async () => {
  if (!liveOn) {
    const r = await run(() => api('stream/start', 'POST'));
    if (!r) return;
    liveOn = true; $('live').textContent = 'Stop live video';
    show(location.protocol + '//' + location.hostname + ':' + r.port + '/stream?' + Date.now());
    $('view').onerror = () => { if (liveOn) stopLive(); };
  } else stopLive();
};
async function stopLive() {
  liveOn = false; $('live').textContent = 'Start live video';
  $('view').onerror = null; $('view').removeAttribute('src'); $('view').hidden = true; $('viewHint').hidden = false; $('viewHint').textContent = 'Live video stopped.';
  run(() => api('stream/stop', 'POST'));
}
$('res').onchange = () => post({ camera: { resolution: $('res').value } }).then(() => toast('Resolution applies from the next picture'));
$('quality').oninput = debounce(() => { $('qualityOut').textContent = $('quality').value; post({ camera: { quality: Number($('quality').value) } }); });
$('vflip').onchange = $('hmirror').onchange = () => post({ camera: { vflip: $('vflip').checked, hmirror: $('hmirror').checked } });

async function loadPhotos() {
  const box = $('photos');
  const r = await run(() => api('photos'));
  if (!r) return;
  box.replaceChildren();
  const list = r.photos.sort((a, b) => b.name.localeCompare(a.name));
  if (!list.length) { box.textContent = 'No photos saved yet.'; return; }
  list.forEach((p) => {
    const row = document.createElement('div'), a = document.createElement('a');
    a.href = '/api/photo?name=' + encodeURIComponent(p.name); a.target = '_blank'; a.textContent = p.name + '  (' + Math.round(p.bytes / 1024) + ' KB)';
    row.append(a, btn('Delete', async () => { if (confirm('Delete ' + p.name + '?')) { await run(() => api('photo?name=' + encodeURIComponent(p.name), 'DELETE')); loadPhotos(); } }, 'small danger'));
    box.append(row);
  });
}
$('photosRefresh').onclick = loadPhotos;

// ---- voice tab ----
$('ttsApply').onclick = () => post({ tts: { model: $('ttsModel').value.trim(), voice: $('ttsVoice').value.trim(), rate: Number($('ttsRate').value) } }).then(() => toast('Applied'));
$('testVoice').onclick = () => run(() => api('say', 'POST', { text: 'Honesty setting, ninety percent.' }));

// ---- persona & memory ----
async function loadMind() {
  const p = await run(() => api('persona'));
  if (p) $('persona').value = p.text;
  const m = await run(() => api('memory'));
  if (!m) return;
  const box = $('facts');
  box.replaceChildren();
  if (!m.facts.length) box.textContent = 'Nothing remembered yet.';
  m.facts.forEach((f, i) => {
    const row = document.createElement('div'), t = document.createElement('span');
    t.textContent = (i + 1) + '. ' + f;
    row.append(t, btn('Forget', async () => { await run(() => api('memory/forget', 'POST', { n: i + 1 })); loadMind(); }, 'small'));
    box.append(row);
  });
}
$('personaSave').onclick = () => run(() => api('persona', 'PUT', { text: $('persona').value }), 'Persona saved');
$('personaReload').onclick = loadMind;
$('personaReset').onclick = async () => { if (confirm('Replace persona.txt with the built-in persona?')) { await run(() => api('persona/reset', 'POST'), 'Persona reset'); setTimeout(loadMind, 500); } };
$('forgetAll').onclick = async () => { if (confirm('Forget everything TARS remembers?')) { await run(() => api('memory/forget', 'POST', { n: 'all' }), 'Memory cleared'); loadMind(); } };
$('historyClear').onclick = () => run(() => api('history/clear', 'POST'), 'Conversation cleared');

// ---- system ----
$('behaviourApply').onclick = () => post({
  history_turns: Number($('historyTurns').value), tz_offset_min: Number($('tz').value),
  log: { conversations: $('logConv').checked, max_kb: Number($('logMax').value) },
}).then(() => toast('Applied'));
$('brainApply').onclick = () => post({ brain: { backend: $('brainBackend').value, local_url: $('brainUrl').value.trim() } }).then(() => toast('Brain: ' + $('brainBackend').value));
$('brainTest').onclick = async () => { const r = await run(() => api('brain/test', 'POST')); if (r) toast(r.message, !r.ok); };
$('webEnabled').onchange = () => post({ web: { enabled: $('webEnabled').checked } });
$('saveAll').onclick = () => run(() => api('save', 'POST'), 'Saved to the card');
$('webStop').onclick = async () => { if (confirm('Stop the web server? Start it again from the console (web on) or Telegram (/web on).')) { await run(() => api('web/stop', 'POST')); setConn(false); } };
async function loadLog() { const t = await run(() => api('log?bytes=6000')); if (t !== undefined) { const l = $('log'); l.textContent = t || '(empty)'; l.scrollTop = l.scrollHeight; } }
$('logRefresh').onclick = loadLog;

function setConn(ok) { online = ok; const c = $('conn'); c.textContent = ok ? 'connected' : 'offline'; c.className = 'pill ' + (ok ? 'ok' : 'bad'); }
function fmtUp(s) { return Math.floor(s / 3600) + 'h ' + Math.floor(s / 60 % 60) + 'm'; }
function renderRules(s) {
  const t = $('envTable'); t.replaceChildren();
  const e = s.env || {};
  const rows = e.temperature_c === undefined ? [['Sensor', e.sensor ? 'waiting for the first reading' : 'not found']]
    : [['Temperature', e.temperature_c + ' °C'], ['Humidity', e.humidity_percent + ' %'], ['Pressure', e.pressure_hpa + ' hPa'], ['Gas resistance', e.gas_resistance_kohm + ' kΩ']];
  rows.forEach(([k, v]) => { const tr = t.insertRow(); tr.insertCell().textContent = k; tr.insertCell().textContent = v; });
  const box = $('ruleList');
  box.replaceChildren();
  if (!s.rules || !s.rules.length) { box.textContent = 'No rules yet.'; return; }
  s.rules.forEach((r) => {
    const row = document.createElement('div'), t1 = document.createElement('div'), t2 = document.createElement('div');
    t1.textContent = r.name + (r.enabled ? '' : ' (off)') + ': ' + r.when;
    t2.className = 'muted';
    t2.textContent = 'now ' + (r.now || 'no reading') + (r.triggered ? ' (condition met)' : '') + ' | fired ' + r.fired + ' time(s)'
      + (r.last_fired_s_ago !== undefined ? ', last ' + fmtUp(r.last_fired_s_ago) + ' ago' : '') + ' | ' + r.actions.join(', ');
    row.append(t1, t2);
    box.append(row);
  });
}
async function pollStatus() {
  try {
    const s = await api('status');
    setConn(true);
    $('state').textContent = s.state;
    $('wakeBest').textContent = s.wake.best; $('wakeDet').textContent = s.wake.detections;
    const rows = [['Uptime', fmtUp(s.uptime_s)], ['Last reset', s.reset_reason], ['WiFi', s.ip + ', ' + s.rssi + ' dBm'], ['Chip temperature', s.chip_temp_c.toFixed(1) + ' °C'],
      ['Internal heap', s.heap_internal_kb + ' KB free, largest block ' + s.heap_largest_kb + ' KB'], ['PSRAM', s.psram_free_kb + ' KB free'],
      ['Language model', s.llm], ['Speech', s.tts.model + ', voice ' + s.tts.voice], ['Memory', s.memory_facts >= 0 ? s.memory_facts + ' fact(s) on the Mac' : 'kept on the Mac'], ['SD card', s.sd],
      ['Camera', s.camera.resolution.toUpperCase() + ', quality ' + s.camera.quality], ['Live video', s.stream.active ? 'someone is watching' : 'off']];
    const t = $('statusTable'); t.replaceChildren();
    rows.forEach(([k, v]) => { const tr = t.insertRow(); tr.insertCell().textContent = k; tr.insertCell().textContent = v; });
    renderRules(s);
    if (liveOn && !s.stream.active && !$('view').complete) { /* connecting */ }
    await pollLast();
  } catch (e) { setConn(false); }
}

(async function init() {
  buildForms();
  try { await buildFace(); applySettings(await api('settings')); } catch (e) { toast(e.message, true); }
  await pollStatus();
  setInterval(() => { if (!document.hidden) pollStatus(); }, 2000);
})();
