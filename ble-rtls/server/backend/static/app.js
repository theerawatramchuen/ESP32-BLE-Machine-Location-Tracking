/* Machine location dashboard – dependency-free (works on an isolated factory network). */
'use strict';

const S = {
  me: null, refreshS: 60, tab: 'map', floors: [], floorId: null, map: null, view: null,
  highlight: null, selZone: null, machines: [], sort: {}, timer: null,
};
const $ = (id) => document.getElementById(id);
const SVGNS = 'http://www.w3.org/2000/svg';

// ------------------------------------------------------------------ helpers
function esc(v) {
  return String(v ?? '').replace(/[&<>"']/g, (c) => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;' }[c]));
}
function fmtTime(t) {
  if (!t) return '–';
  const d = new Date(t);
  return d.toLocaleString(undefined, { year: 'numeric', month: 'short', day: '2-digit', hour: '2-digit', minute: '2-digit' });
}
function ago(t) {
  if (!t) return '–';
  const s = Math.max(0, (Date.now() - new Date(t).getTime()) / 1000);
  if (s < 90) return `${Math.round(s)} s ago`;
  if (s < 5400) return `${Math.round(s / 60)} min ago`;
  if (s < 172800) return `${Math.round(s / 3600)} h ago`;
  return `${Math.round(s / 86400)} d ago`;
}
function stateBadge(s) { return s ? `<span class="state ${esc(s)}">${esc(s)}</span>` : '<span class="muted">no fix</span>'; }
function battBar(pct) {
  if (pct == null) return '<span class="muted">–</span>';
  const c = pct < 10 ? 'var(--missing)' : pct < 25 ? 'var(--moving)' : 'var(--known)';
  return `<span class="bar"><i style="width:${Math.max(2, pct)}%;background:${c}"></i></span>${Math.round(pct)}%`;
}
function days(d) { return d == null ? '–' : d > 3650 ? '>10 y' : `${Math.round(d)} d`; }
function canRole(r) { const o = { viewer: 1, maintenance: 2, admin: 3 }; return S.me && o[S.me.role] >= o[r]; }

async function api(path, opts = {}) {
  const res = await fetch(path, { credentials: 'same-origin', headers: { 'Content-Type': 'application/json' }, ...opts });
  if (res.status === 401 && S.me?.auth_mode !== 'proxy') { showLogin(); throw new Error('not authenticated'); }
  if (!res.ok) {
    let msg = res.statusText;
    try { msg = (await res.json()).detail || msg; } catch (_) { /* ignore */ }
    throw new Error(typeof msg === 'string' ? msg : JSON.stringify(msg));
  }
  return res.json();
}

// sortable table renderer: cols = [{k, t, f(row)->html, sort(row)->value}]
function renderTable(el, cols, data, { onRow, key } = {}) {
  const sk = key || el.id;
  const st = S.sort[sk];
  let d = data;
  if (st) {
    const col = cols.find((c) => c.k === st.k);
    const val = col?.sort || ((r) => r[st.k]);
    d = [...data].sort((a, b) => {
      const va = val(a), vb = val(b);
      if (va == null && vb == null) return 0;
      if (va == null) return 1;
      if (vb == null) return -1;
      return (va > vb ? 1 : va < vb ? -1 : 0) * st.dir;
    });
  }
  el.innerHTML = `<thead><tr>${cols.map((c) => `<th data-k="${c.k}">${esc(c.t)}${st?.k === c.k ? (st.dir > 0 ? ' ▲' : ' ▼') : ''}</th>`).join('')}</tr></thead>
    <tbody>${d.map((r, i) => `<tr data-i="${i}" class="${onRow ? 'click' : ''}">${cols.map((c) => `<td>${c.f ? c.f(r) : esc(r[c.k] ?? '–')}</td>`).join('')}</tr>`).join('')
    || `<tr><td colspan="${cols.length}" class="muted">No data</td></tr>`}</tbody>`;
  el.querySelectorAll('th').forEach((th) => th.onclick = () => {
    const k = th.dataset.k;
    S.sort[sk] = { k, dir: S.sort[sk]?.k === k ? -S.sort[sk].dir : 1 };
    renderTable(el, cols, data, { onRow, key });
  });
  if (onRow) {
    el.querySelectorAll('tbody tr[data-i]').forEach((tr) => tr.onclick = (ev) => {
      if (ev.target.closest('button')) return;
      onRow(d[+tr.dataset.i]);
    });
  }
  return d;
}

// ------------------------------------------------------------------ auth
function showLogin() { $('loginModal').classList.remove('hidden'); }
$('loginForm').onsubmit = async (e) => {
  e.preventDefault();
  const f = new FormData(e.target);
  try {
    await fetch('/api/auth/login', {
      method: 'POST', headers: { 'Content-Type': 'application/json' }, credentials: 'same-origin',
      body: JSON.stringify({ username: f.get('username'), password: f.get('password') }),
    }).then(async (r) => { if (!r.ok) throw new Error((await r.json()).detail || 'login failed'); });
    $('loginModal').classList.add('hidden');
    init();
  } catch (err) { $('loginError').textContent = err.message; }
};
$('logoutBtn').onclick = async () => { await fetch('/api/auth/logout', { method: 'POST' }); location.reload(); };

// ------------------------------------------------------------------ header
async function loadSummary() {
  const s = await api('/api/summary');
  const st = s.states || {};
  const openAlerts = (s.alerts || []).reduce((a, x) => a + x.n, 0);
  const crit = (s.alerts || []).filter((x) => x.severity === 'critical').reduce((a, x) => a + x.n, 0);
  const g = s.gateways || {};
  $('chips').innerHTML = [
    `<span class="chip" data-go="machines">Machines <b>${s.machines}</b></span>`,
    ...['KNOWN', 'MOVING', 'UNCERTAIN', 'MISSING', 'GATEWAY_FAULT'].map((k) =>
      `<span class="chip ${k === 'MISSING' && st[k] ? 'warn' : ''}" data-go="machines" data-state="${k}">${k.replace('_', ' ').toLowerCase()} <b>${st[k] || 0}</b></span>`),
    `<span class="chip ${crit ? 'warn' : ''}" data-go="alerts">alerts <b>${openAlerts}</b></span>`,
    `<span class="chip ${g.online < g.total ? 'warn' : ''}" data-go="gateways">gateways <b>${g.online ?? 0}/${g.total ?? 0}</b></span>`,
  ].join('');
  $('chips').querySelectorAll('.chip').forEach((c) => c.onclick = () => {
    if (c.dataset.state) $('stateFilter').value = c.dataset.state;
    switchTab(c.dataset.go);
  });
  const b = $('alertBadge');
  b.textContent = openAlerts;
  b.classList.toggle('hidden', !openAlerts);
}

// ------------------------------------------------------------------ tabs
document.querySelectorAll('#tabs button').forEach((b) => b.onclick = () => switchTab(b.dataset.tab));
function switchTab(tab) {
  S.tab = tab;
  document.querySelectorAll('#tabs button').forEach((b) => b.classList.toggle('active', b.dataset.tab === tab));
  document.querySelectorAll('.tab').forEach((s) => s.classList.toggle('active', s.id === `tab-${tab}`));
  refreshTab().catch(console.error);
}
async function refreshTab() {
  switch (S.tab) {
    case 'map': return loadMap();
    case 'machines': return loadMachines();
    case 'alerts': return loadAlerts();
    case 'battery': return loadBattery();
    case 'gateways': return loadGateways();
    case 'unknown': return loadUnknown();
    default: return null;
  }
}

// ------------------------------------------------------------------ floor map (SVG)
async function loadFloors() {
  S.floors = await api('/api/floors');
  const opts = S.floors.map((f) => `<option value="${esc(f.id)}">${esc(f.building)} / ${esc(f.name)}</option>`).join('');
  $('floorSelect').innerHTML = opts;
  $('machineFloorFilter').innerHTML = '<option value="">All floors</option>' + opts;
  if (!S.floorId && S.floors.length) S.floorId = S.floors[0].id;
  $('floorSelect').value = S.floorId || '';
}
$('floorSelect').onchange = (e) => { S.floorId = e.target.value; S.view = null; S.selZone = null; loadMap(); };
$('showGateways').onchange = () => drawMap();
$('showLabels').onchange = () => $('map').classList.toggle('nolabels', !$('showLabels').checked);
$('resetView').onclick = () => { S.view = null; drawMap(); };

async function loadMap() {
  if (!S.floorId) { $('map').innerHTML = ''; return; }
  S.map = await api(`/api/floors/${encodeURIComponent(S.floorId)}/map`);
  drawMap();
  if (S.selZone) showZone(S.selZone);
}

function el(tag, attrs, parent) {
  const e = document.createElementNS(SVGNS, tag);
  for (const [k, v] of Object.entries(attrs || {})) e.setAttribute(k, v);
  if (parent) parent.appendChild(e);
  return e;
}

function layoutMachines(zones, machines) {
  // Only the zone is known (10 m zone accuracy) – machines are laid out on a grid inside it.
  const byZone = {};
  machines.forEach((m) => { if (m.zone_id) (byZone[m.zone_id] ||= []).push(m); });
  const pos = {};
  zones.forEach((z) => {
    const ms = byZone[z.id];
    if (!ms) return;
    const xs = z.polygon.map((p) => p[0]), ys = z.polygon.map((p) => p[1]);
    const bw = Math.max(...xs) - Math.min(...xs), bh = Math.max(...ys) - Math.min(...ys);
    const cols = Math.ceil(Math.sqrt(ms.length * bw / Math.max(bh, 0.1)));
    const rows = Math.ceil(ms.length / cols);
    const sx = Math.min(bw * 0.8 / cols, 2.2), sy = Math.min(bh * 0.7 / rows, 2.2);
    ms.forEach((m, i) => {
      const c = i % cols, r = Math.floor(i / cols);
      pos[m.id] = { x: z.cx + (c - (cols - 1) / 2) * sx, y: z.cy + (r - (rows - 1) / 2) * sy + 0.8, r: Math.max(0.25, Math.min(0.6, Math.min(sx, sy) * 0.35)) };
    });
  });
  return pos;
}

function drawMap() {
  const svg = $('map');
  const d = S.map;
  svg.innerHTML = '';
  if (!d) return;
  const W = d.floor.width_m, H = d.floor.height_m;
  if (!S.view) S.view = { x: -1, y: -1, w: W + 2, h: H + 2 };
  setView();
  el('rect', { x: 0, y: 0, width: W, height: H, fill: '#fafbfc', stroke: '#c5cfd9', 'stroke-width': 0.1 }, svg);
  if (d.floor.plan_url) {
    el('image', { href: d.floor.plan_url, x: 0, y: 0, width: W, height: H, preserveAspectRatio: 'none', opacity: 0.55 }, svg);
  } else {
    const g = el('g', { stroke: '#eef1f4', 'stroke-width': 0.05 }, svg);
    for (let x = 0; x <= W; x += 5) el('line', { x1: x, y1: 0, x2: x, y2: H }, g);
    for (let y = 0; y <= H; y += 5) el('line', { x1: 0, y1: y, x2: W, y2: y }, g);
  }
  const zg = el('g', {}, svg);
  d.zones.forEach((z) => {
    const p = el('polygon', { points: z.polygon.map((q) => q.join(',')).join(' '), class: 'zone' + (S.selZone === z.id ? ' sel' : '') }, zg);
    p.onclick = () => { S.selZone = z.id; drawMap(); showZone(z.id); };
    const xs = z.polygon.map((q) => q[0]), ys = z.polygon.map((q) => q[1]);
    el('text', { x: Math.min(...xs) + 0.3, y: Math.min(...ys) + 1.3, class: 'zone-label' }, zg).textContent = z.name;
  });
  if ($('showGateways').checked) {
    const gg = el('g', {}, svg);
    d.gateways.filter((g) => g.x_m != null).forEach((g) => {
      const r = el('rect', { x: g.x_m - 0.35, y: g.y_m - 0.35, width: 0.7, height: 0.7, class: `gw ${g.status}` }, gg);
      tip(r, () => `<b>${esc(g.id)}</b><br>${esc(g.status)} · heartbeat ${ago(g.last_heartbeat)}`);
    });
  }
  const pos = layoutMachines(d.zones, d.machines);
  const mg = el('g', {}, svg);
  d.machines.forEach((m) => {
    const p = pos[m.id];
    if (!p) return;
    const c = el('circle', { cx: p.x, cy: p.y, r: p.r, class: `m ${m.state || 'UNCERTAIN'}` }, mg);
    c.onclick = (e) => { e.stopPropagation(); openMachine(m.id); };
    tip(c, () => `<b>${esc(m.id)}</b> ${esc(m.name)}<br>${esc(m.zone_name || m.zone_id)} · ${esc(m.state)} · conf ${m.confidence ?? '–'}<br>last seen ${ago(m.last_seen)} · battery ${m.battery_pct != null ? Math.round(m.battery_pct) + '%' : '–'}`);
    el('text', { x: p.x + p.r + 0.1, y: p.y + 0.2, class: 'm-label' }, mg).textContent = m.id;
    if (S.highlight === m.id) {
      el('circle', { cx: p.x, cy: p.y, r: p.r + 0.6, class: 'hl' }, mg);
    }
  });
  svg.classList.toggle('nolabels', !$('showLabels').checked);
}

function setView() {
  const v = S.view;
  $('map').setAttribute('viewBox', `${v.x} ${v.y} ${v.w} ${v.h}`);
}

function tip(node, html) {
  const t = $('mapTip');
  node.addEventListener('mouseenter', () => { t.innerHTML = html(); t.classList.remove('hidden'); });
  node.addEventListener('mousemove', (e) => {
    const r = $('map').getBoundingClientRect();
    t.style.left = `${e.clientX - r.left + 14}px`; t.style.top = `${e.clientY - r.top + 14}px`;
  });
  node.addEventListener('mouseleave', () => t.classList.add('hidden'));
}

(function mapInteraction() {
  const svg = $('map');
  let drag = null;
  const toSvg = (e) => {
    const r = svg.getBoundingClientRect();
    const v = S.view;
    // viewBox is letter-boxed (preserveAspectRatio xMidYMid meet)
    const sc = Math.max(v.w / r.width, v.h / r.height);
    const ox = (r.width * sc - v.w) / 2, oy = (r.height * sc - v.h) / 2;
    return { x: v.x - ox + (e.clientX - r.left) * sc, y: v.y - oy + (e.clientY - r.top) * sc, sc };
  };
  svg.addEventListener('wheel', (e) => {
    if (!S.view) return;
    e.preventDefault();
    const p = toSvg(e);
    const f = e.deltaY > 0 ? 1.2 : 1 / 1.2;
    const v = S.view;
    const nw = Math.min(Math.max(v.w * f, 4), 4000), nh = v.h * (nw / v.w);
    S.view = { x: p.x - (p.x - v.x) * (nw / v.w), y: p.y - (p.y - v.y) * (nh / v.h), w: nw, h: nh };
    setView();
  }, { passive: false });
  svg.addEventListener('pointerdown', (e) => {
    if (!S.view || e.button !== 0) return;
    drag = { x: e.clientX, y: e.clientY, v: { ...S.view }, sc: toSvg(e).sc, moved: false };
  });
  window.addEventListener('pointermove', (e) => {
    if (!drag) return;
    const dx = e.clientX - drag.x, dy = e.clientY - drag.y;
    if (Math.abs(dx) + Math.abs(dy) > 3) { drag.moved = true; svg.classList.add('dragging'); }
    S.view = { ...drag.v, x: drag.v.x - dx * drag.sc, y: drag.v.y - dy * drag.sc };
    setView();
  });
  let justDragged = false;
  window.addEventListener('pointerup', () => {
    if (drag?.moved) { justDragged = true; setTimeout(() => { justDragged = false; }, 0); }
    drag = null; svg.classList.remove('dragging');
  });
  // swallow the click that ends a drag so it does not select a zone / machine
  svg.addEventListener('click', (e) => { if (justDragged) e.stopPropagation(); }, true);
})();

function showZone(zoneId) {
  const z = S.map?.zones.find((x) => x.id === zoneId);
  if (!z) return;
  const ms = S.map.machines.filter((m) => m.zone_id === zoneId);
  const gws = S.map.gateways.filter((g) => g.zone_id === zoneId);
  $('zoneInfo').innerHTML = `<b>${esc(z.name)}</b> <span class="muted">${esc(z.area || '')}</span><br>
    ${ms.length} machine(s), ${gws.length} gateway(s)
    <ul>${ms.map((m) => `<li data-id="${esc(m.id)}">${stateBadge(m.state)} ${esc(m.id)} – ${esc(m.name)}</li>`).join('')}</ul>`;
  $('zoneInfo').querySelectorAll('li').forEach((li) => li.onclick = () => openMachine(li.dataset.id));
}

async function focusMachine(id) {
  const d = await api(`/api/machines/${encodeURIComponent(id)}`);
  const m = d.machine;
  if (m.floor_id) {
    S.floorId = m.floor_id; $('floorSelect').value = m.floor_id;
    S.highlight = m.id; S.selZone = m.zone_id;
    switchTab('map');
    await loadMap();
    const z = S.map.zones.find((x) => x.id === m.zone_id);
    if (z) { S.view = { x: z.cx - 15, y: z.cy - 10, w: 30, h: 20 }; drawMap(); }
  }
  renderMachine(d);
}

// ------------------------------------------------------------------ global search
let searchT = null;
$('globalSearch').addEventListener('input', (e) => {
  clearTimeout(searchT);
  const q = e.target.value.trim();
  if (!q) { $('searchResults').classList.add('hidden'); return; }
  searchT = setTimeout(async () => {
    const rs = await api(`/api/machines?q=${encodeURIComponent(q)}&limit=30`);
    const box = $('searchResults');
    box.innerHTML = rs.map((m) => `<div data-id="${esc(m.id)}"><b>${esc(m.id)}</b> ${esc(m.name)}<br>
      <span class="muted">${esc(m.building || '')} ${esc(m.floor_name || '')} · ${esc(m.zone_name || m.zone_id || 'no fix')}</span> ${stateBadge(m.state)}</div>`).join('')
      || '<div class="muted">No match</div>';
    box.classList.remove('hidden');
    box.querySelectorAll('div[data-id]').forEach((d) => d.onclick = () => {
      box.classList.add('hidden'); $('globalSearch').value = '';
      focusMachine(d.dataset.id);
    });
  }, 250);
});
document.addEventListener('click', (e) => { if (!e.target.closest('.search')) $('searchResults').classList.add('hidden'); });

// ------------------------------------------------------------------ machine drawer
async function openMachine(id) {
  renderMachine(await api(`/api/machines/${encodeURIComponent(id)}`));
}
$('drawerClose').onclick = () => { $('drawer').classList.add('hidden'); S.highlight = null; if (S.tab === 'map') drawMap(); };

function battChart(points) {
  if (!points.length) return '<p class="muted">No battery readings.</p>';
  const W = 480, H = 120, P = 28;
  const t0 = new Date(points[0].time).getTime(), t1 = new Date(points[points.length - 1].time).getTime() || t0 + 1;
  const vmin = Math.min(3400, ...points.map((p) => p.mv)), vmax = Math.max(4250, ...points.map((p) => p.mv));
  const x = (t) => P + (W - P - 4) * ((new Date(t).getTime() - t0) / Math.max(1, t1 - t0));
  const y = (v) => 4 + (H - 20) * (1 - (v - vmin) / (vmax - vmin));
  const pts = points.map((p) => `${x(p.time).toFixed(1)},${y(p.mv).toFixed(1)}`).join(' ');
  const grid = [3500, 3700, 3900, 4100].map((v) => `<line x1="${P}" x2="${W}" y1="${y(v)}" y2="${y(v)}" stroke="#eee"/><text x="0" y="${y(v) + 4}" font-size="10" fill="#888">${v}</text>`).join('');
  return `<svg viewBox="0 0 ${W} ${H}" width="100%">${grid}
    <line x1="${P}" x2="${W}" y1="${y(3550)}" y2="${y(3550)}" stroke="#f08c00" stroke-dasharray="4"/>
    <polyline fill="none" stroke="#0b6bcb" stroke-width="1.5" points="${pts}"/>
    <text x="${P}" y="${H - 2}" font-size="10" fill="#888">${esc(fmtTime(points[0].time))}</text>
    <text x="${W}" y="${H - 2}" font-size="10" fill="#888" text-anchor="end">${esc(fmtTime(points[points.length - 1].time))}</text></svg>`;
}

function renderMachine(d) {
  const m = d.machine;
  const ld = d.location_detail || {};
  S.highlight = m.id;
  $('drawerBody').innerHTML = `
    <h2>${esc(m.id)}</h2><div class="muted">${esc(m.name)}</div>
    <h4>Current location</h4>
    <div class="kv">
      <div>Building</div><div>${esc(m.building || '–')}</div>
      <div>Floor</div><div>${esc(m.floor_name || '–')}</div>
      <div>Area</div><div>${esc(m.zone_area || m.area || '–')}</div>
      <div>Zone</div><div>${esc(m.zone_name || m.zone_id || '–')} ${m.candidate_zone ? `<span class="muted">(candidate ${esc(m.candidate_zone)})</span>` : ''}</div>
      <div>State</div><div>${stateBadge(m.state)}</div>
      <div>Confidence</div><div>${m.confidence ?? '–'} / 100 <span class="muted">(${m.n_gateways ?? 0} gateways, margin ${m.margin_db ?? '–'} dB)</span></div>
      <div>Last detection</div><div>${fmtTime(m.last_seen)} <span class="muted">(${ago(m.last_seen)})</span></div>
      <div>In zone since</div><div>${fmtTime(m.since)}</div>
      <div>Top zones</div><div>${(ld.top || []).map((t) => `${esc(t[0])} ${t[1]} dB`).join(' · ') || '–'}</div>
      <div>Tag</div><div>${esc(m.tag_id || 'not assigned')}</div>
      <div>Battery</div><div>${battBar(m.battery_pct)} ${m.last_battery_mv ? `${m.last_battery_mv} mV` : ''} · ${days(m.battery_days_left)} left</div>
    </div>
    ${canRole('maintenance') && m.tag_id ? `<p><button class="primary" id="swapBtn">Record battery swap / charge</button></p>` : ''}
    ${m.floor_id ? '<p><button id="showOnMap">Show on map</button></p>' : ''}
    <h4>Battery (loaded voltage)</h4>${battChart(d.battery)}
    <h4>Relocation log</h4>
    <table class="grid"><tr><th>Time</th><th>Event</th><th>From</th><th>To</th><th>Conf.</th></tr>
      ${d.events.map((e) => `<tr><td>${fmtTime(e.time)}</td><td>${esc(e.event_type)}</td><td>${esc(e.from_name || e.from_zone || '–')}</td><td>${esc(e.to_name || e.to_zone)}</td><td>${e.confidence ?? ''}</td></tr>`).join('')
      || '<tr><td colspan="5" class="muted">No events</td></tr>'}</table>
    <h4>Tag history</h4>
    <table class="grid"><tr><th>Tag</th><th>From</th><th>To</th></tr>
      ${d.tag_history.map((t) => `<tr><td>${esc(t.tag_id)}</td><td>${fmtTime(t.valid_from)}</td><td>${t.valid_to ? fmtTime(t.valid_to) : 'current'}</td></tr>`).join('')}</table>
    <h4>Maintenance</h4>
    <table class="grid"><tr><th>Time</th><th>Action</th><th>User</th><th>Note</th></tr>
      ${d.maintenance.map((x) => `<tr><td>${fmtTime(x.time)}</td><td>${esc(x.action)}</td><td>${esc(x.user_name || '')}</td><td>${esc(x.note || '')}</td></tr>`).join('')
      || '<tr><td colspan="4" class="muted">None</td></tr>'}</table>`;
  $('drawer').classList.remove('hidden');
  const sb = $('swapBtn');
  if (sb) sb.onclick = () => recordSwap(m.tag_id, () => openMachine(m.id));
  const om = $('showOnMap');
  if (om) om.onclick = () => focusMachine(m.id);
  if (S.tab === 'map') drawMap();
}

async function recordSwap(tagId, after) {
  const note = prompt(`Record battery swap/charge for tag ${tagId}. Note (optional):`, '');
  if (note === null) return;
  try {
    await api('/api/maintenance', { method: 'POST', body: JSON.stringify({ tag_id: tagId, action: 'BATTERY_SWAP', note }) });
    if (after) after();
  } catch (e) { alert(e.message); }
}

// ------------------------------------------------------------------ machines tab
$('machineFilter').oninput = () => renderMachines();
$('stateFilter').onchange = () => loadMachines();
$('machineFloorFilter').onchange = () => loadMachines();
async function loadMachines() {
  const st = $('stateFilter').value, fl = $('machineFloorFilter').value;
  const qs = new URLSearchParams({ limit: '2000' });
  if (st) qs.set('state', st);
  if (fl) qs.set('floor', fl);
  S.machines = await api(`/api/machines?${qs}`);
  renderMachines();
}
function renderMachines() {
  const q = $('machineFilter').value.trim().toLowerCase();
  const data = q ? S.machines.filter((m) => [m.id, m.name, m.area, m.zone_name, m.tag_id].some((v) => (v || '').toLowerCase().includes(q))) : S.machines;
  $('machineCount').textContent = `${data.length} machine(s)`;
  renderTable($('machineTable'), [
    { k: 'id', t: 'Machine' }, { k: 'name', t: 'Name' }, { k: 'building', t: 'Building' },
    { k: 'floor_name', t: 'Floor' }, { k: 'area', t: 'Area', f: (m) => esc(m.zone_area || m.area || '–') },
    { k: 'zone_name', t: 'Zone', f: (m) => esc(m.zone_name || m.zone_id || '–') },
    { k: 'state', t: 'State', f: (m) => stateBadge(m.state) },
    { k: 'confidence', t: 'Conf.', f: (m) => m.confidence ?? '–' },
    { k: 'last_seen', t: 'Last detection', f: (m) => `<span title="${esc(fmtTime(m.last_seen))}">${ago(m.last_seen)}</span>` },
    { k: 'battery_pct', t: 'Battery', f: (m) => battBar(m.battery_pct) },
    { k: 'tag_id', t: 'Tag' },
  ], data, { onRow: (m) => openMachine(m.id) });
}

// ------------------------------------------------------------------ alerts tab
$('alertStatus').onchange = () => loadAlerts();
$('alertType').onchange = () => loadAlerts();
async function loadAlerts() {
  const qs = new URLSearchParams({ status: $('alertStatus').value });
  if ($('alertType').value) qs.set('type', $('alertType').value);
  const data = await api(`/api/alerts?${qs}`);
  renderTable($('alertTable'), [
    { k: 'severity', t: 'Severity', f: (a) => `<span class="sev-${esc(a.severity)}">${esc(a.severity)}</span>` },
    { k: 'type', t: 'Type' },
    { k: 'subject_id', t: 'Subject', f: (a) => `${esc(a.subject_type)} ${esc(a.subject_id)}` },
    { k: 'machine_id', t: 'Machine', f: (a) => a.machine_id ? `${esc(a.machine_id)} <span class="muted">${esc(a.machine_name || '')}</span>` : '–' },
    { k: 'message', t: 'Message' },
    { k: 'created_at', t: 'Raised', f: (a) => fmtTime(a.created_at) },
    { k: 'updated_at', t: 'Updated', f: (a) => ago(a.updated_at) },
    { k: 'acked_at', t: 'Ack', f: (a) => a.resolved_at ? `resolved ${ago(a.resolved_at)}` : a.acked_at ? `${esc(a.acked_by)} ${ago(a.acked_at)}`
      : canRole('maintenance') ? `<button data-ack="${a.id}">Acknowledge</button>` : '–' },
  ], data, { onRow: (a) => a.machine_id && openMachine(a.machine_id) });
  $('alertTable').querySelectorAll('button[data-ack]').forEach((b) => b.onclick = async () => {
    await api(`/api/alerts/${b.dataset.ack}/ack`, { method: 'POST' });
    loadAlerts();
  });
}

// ------------------------------------------------------------------ battery tab
async function loadBattery() {
  const data = await api('/api/battery/worklist');
  renderTable($('batteryTable'), [
    { k: 'battery_days_left', t: 'Days left', f: (r) => `<b>${days(r.battery_days_left)}</b>` },
    { k: 'battery_pct', t: 'Charge', f: (r) => battBar(r.battery_pct) },
    { k: 'last_battery_mv', t: 'mV (loaded)' },
    { k: 'battery_method', t: 'Estimate' },
    { k: 'tag_id', t: 'Tag' },
    { k: 'machine_id', t: 'Machine', f: (r) => `${esc(r.machine_id || '–')} <span class="muted">${esc(r.machine_name || '')}</span>` },
    { k: 'zone_name', t: 'Location', f: (r) => `${esc(r.floor_name || '')} ${esc(r.zone_name || r.zone_id || '–')}` },
    { k: 'last_service', t: 'Last service', f: (r) => fmtTime(r.last_service) },
    { k: 'interval_s', t: 'Interval', f: (r) => `${r.interval_s} s` },
    { k: 'act', t: '', f: (r) => canRole('maintenance') ? `<button data-swap="${esc(r.tag_id)}">Swapped</button>` : '' },
  ], data, { onRow: (r) => r.machine_id && openMachine(r.machine_id) });
  $('batteryTable').querySelectorAll('button[data-swap]').forEach((b) => b.onclick = () => recordSwap(b.dataset.swap, loadBattery));
}

// ------------------------------------------------------------------ gateways tab
async function loadGateways() {
  const data = await api('/api/gateways');
  renderTable($('gatewayTable'), [
    { k: 'id', t: 'Gateway' }, { k: 'status', t: 'Status', f: (g) => stateBadge(g.status) },
    { k: 'floor_id', t: 'Floor' }, { k: 'zone_id', t: 'Zone' },
    { k: 'last_heartbeat', t: 'Heartbeat', f: (g) => ago(g.last_heartbeat) },
    { k: 'last_data', t: 'Last data', f: (g) => ago(g.last_data) },
    { k: 'tags_last_win', t: 'Tags / 10 s' }, { k: 'ip', t: 'IP' }, { k: 'fw', t: 'FW' },
    { k: 'uptime_s', t: 'Uptime', f: (g) => g.uptime_s != null ? `${(g.uptime_s / 86400).toFixed(1)} d` : '–' },
    { k: 'min_heap', t: 'Min heap' },
  ], data);
}

// ------------------------------------------------------------------ unknown tags tab
async function loadUnknown() {
  const data = await api('/api/unknown-tags');
  renderTable($('unknownTable'), [
    { k: 'tag_id', t: 'Tag ID' }, { k: 'reason', t: 'Reason' },
    { k: 'last_seen', t: 'Last seen', f: (r) => ago(r.last_seen) },
    { k: 'last_gateway', t: 'Strongest gateway' }, { k: 'last_rssi', t: 'RSSI' },
    { k: 'seen_count', t: 'Packets' }, { k: 'first_seen', t: 'First seen', f: (r) => fmtTime(r.first_seen) },
  ], data);
}

// ------------------------------------------------------------------ boot
async function refreshAll() {
  try {
    await loadSummary();
    await refreshTab();
    $('lastRefresh').textContent = `updated ${new Date().toLocaleTimeString()}`;
  } catch (e) { console.error(e); $('lastRefresh').textContent = `refresh failed: ${e.message}`; }
}

async function init() {
  try {
    S.me = await api('/api/me');
  } catch (e) { return; }
  $('userInfo').textContent = `${S.me.user} (${S.me.role})`;
  $('logoutBtn').classList.toggle('hidden', S.me.auth_mode !== 'ldap');
  S.refreshS = S.me.refresh_s || 60;
  await loadFloors();
  await refreshAll();
  clearInterval(S.timer);
  S.timer = setInterval(refreshAll, S.refreshS * 1000);
}

window.addEventListener('resize', () => { if (S.tab === 'map' && S.view) setView(); });
init();
