// Pilot Light admin UI: Preact components written with htm, no build step.
// Talks to the REST API in docs/DESIGN.md 6.3. The session token lives in
// sessionStorage; every request carries X-PilotLight: 1 (CSRF rule).
import { h, render, createContext } from './vendor/preact.mjs';
import { useState, useEffect, useRef, useCallback, useContext } from './vendor/hooks.mjs';
import htm from './vendor/htm.mjs';

const html = htm.bind(h);
const TOKEN = 'pl_token';

// ---------------------------------------------------------------- API

class ApiError extends Error {
  constructor(status, message, data) {
    super(message);
    this.status = status;
    this.data = data;
  }
}

let onUnauthorized = () => {};

async function api(method, path, body) {
  const headers = { 'X-PilotLight': '1' };
  const token = sessionStorage.getItem(TOKEN);
  if (token) headers.Authorization = `Bearer ${token}`;
  const opt = { method, headers, cache: 'no-store' };
  if (body !== undefined) {
    headers['Content-Type'] = 'application/json';
    opt.body = JSON.stringify(body);
  }
  let res;
  try {
    res = await fetch(path, opt);
  } catch (e) {
    throw new ApiError(0, 'The device is not answering. It may be restarting, or out of reach from here.');
  }
  const type = res.headers.get('Content-Type') || '';
  const data = type.includes('application/json') ? await res.json().catch(() => null) : null;
  if (res.status === 401 && path !== '/api/login') {
    sessionStorage.removeItem(TOKEN);
    onUnauthorized();
  }
  if (!res.ok) throw new ApiError(res.status, (data && data.error) || `Request failed (${res.status})`, data);
  return data;
}

// Fetch a binary download with the session token and save it.
async function download(path, filename) {
  const res = await fetch(path, { headers: { Authorization: `Bearer ${sessionStorage.getItem(TOKEN)}` } });
  if (!res.ok) throw new ApiError(res.status, `Download failed (${res.status})`);
  saveBlob(await res.blob(), filename);
}

function saveBlob(blob, filename) {
  const url = URL.createObjectURL(blob);
  const a = document.createElement('a');
  a.href = url;
  a.download = filename;
  document.body.appendChild(a);
  a.click();
  a.remove();
  setTimeout(() => URL.revokeObjectURL(url), 1000);
}

// 422 {errors:[{path,message}]} -> {path: message}
function errorMap(e) {
  const out = {};
  if (e && e.data && Array.isArray(e.data.errors)) {
    for (const it of e.data.errors) out[it.path || ''] = it.message;
  }
  return out;
}

// ---------------------------------------------------------------- helpers

function useHash() {
  const get = () => (location.hash.replace(/^#\/?/, '') || 'status');
  const [route, setRoute] = useState(get());
  useEffect(() => {
    const f = () => setRoute(get());
    addEventListener('hashchange', f);
    return () => removeEventListener('hashchange', f);
  }, []);
  return route;
}

function duration(s) {
  if (s == null) return '';
  s = Math.floor(s);
  const d = Math.floor(s / 86400), hh = Math.floor((s % 86400) / 3600), m = Math.floor((s % 3600) / 60);
  if (d) return `${d} d ${hh} h`;
  if (hh) return `${hh} h ${m} min`;
  if (m) return `${m} min ${s % 60} s`;
  return `${s} s`;
}

// Local time, YYYY-MM-DD HH:MM:SS.
function localTime(ms) {
  const d = new Date(ms), p = (n) => String(n).padStart(2, '0');
  return `${d.getFullYear()}-${p(d.getMonth() + 1)}-${p(d.getDate())} ${p(d.getHours())}:${p(d.getMinutes())}:${p(d.getSeconds())}`;
}

const kb = (n) => `${Math.round(n / 1024)} KB`;
const lines = (text) => text.split('\n').map((l) => l.trim()).filter(Boolean);

function Flame({ state }) {
  // lit = connected; flicker = on its way; out = stopped or failed
  const cls = state === 'lit' ? 'flame' : state === 'flicker' ? 'flame flicker' : 'flame out';
  return html`<svg class=${cls} viewBox="0 0 46 62" aria-hidden="true">
    <path class="outer" d="M23 2C26 14 41 22 41 39a18 18 0 0 1-36 0C5 27 15 22 17 12c3 5 4 9 6 11 1-7 0-14 0-21z"/>
    <path class="inner" d="M23 30c2 6 9 9 9 17a9 9 0 0 1-18 0c0-5 4-8 5-12 1 2 3 3 4 4 1-3 0-6 0-9z"/>
  </svg>`;
}

const Field = ({ label, help, error, children }) => html`
  <div class="field">
    <label><span class="lt">${label}</span>${children}</label>
    ${help && html`<div class="help">${help}</div>`}
    ${error && html`<div class="err">${error}</div>`}
  </div>`;

const Check = ({ checked, onChange, children, help }) => html`
  <label class="check">
    <input type="checkbox" checked=${checked} onChange=${(e) => onChange(e.target.checked)}/>
    <span>${children}${help && html`<div class="help">${help}</div>`}</span>
  </label>`;

// The status poll, shared by the pages. status.seq numbers the polls in the order
// they started; pollNow() starts one at once and returns the seq it will carry.
const StatusCtx = createContext({ status: null, pollNow: () => Infinity });

// Load the settings once; save(patch) sends a merge-patch.
function useSettings() {
  const { status, pollNow } = useContext(StatusCtx);
  const [settings, setSettings] = useState(null);
  const [loadError, setLoadError] = useState(null);
  const [errors, setErrors] = useState({});
  const [result, setResult] = useState(null);
  const [busy, setBusy] = useState(false);
  const reload = useCallback(() => {
    api('GET', '/api/settings').then(setSettings, (e) => setLoadError(e.message));
  }, []);
  useEffect(reload, []);
  const save = async (patch) => {
    setBusy(true);
    setErrors({});
    setResult(null);
    try {
      const r = await api('PATCH', '/api/settings', patch);
      // On trial: follow it in the status poll, from a poll started after the change.
      if (r.revert_in_s) r.trial = { from: pollNow(), uptime: status ? status.device.uptime_s : 0 };
      setResult(r);
      reload();
      // A web-access change is kept only if a request still gets through
      // afterwards: send it from here (if this page can't, it's undone).
      if (r.needs_confirm) setTimeout(() => api('POST', '/api/settings/confirm', {}).catch(() => {}), 1500);
      return r;
    } catch (e) {
      const m = errorMap(e);
      setErrors(Object.keys(m).length ? m : { '': e.message });
      return null;
    } finally {
      setBusy(false);
    }
  };
  // The trial is over once a later poll shows nothing pending: kept, or undone
  // (the device restarts with the old settings, so its uptime starts again).
  useEffect(() => {
    const t = result && result.trial;
    if (!t || t.over || !status || status.seq < t.from || !status.recovery || status.recovery.pending) return;
    const undone = status.device.uptime_s < t.uptime;
    setResult({ ...result, trial: { ...t, over: undone ? 'undone' : 'kept', event: status.recovery.last_event } });
    if (undone) reload();
  }, [status, result]);
  // A success message has done its job after a few seconds.
  useEffect(() => {
    if (!result || (result.trial && result.trial.over !== 'kept')) return;
    const timer = setTimeout(() => setResult(null), 8000);
    return () => clearTimeout(timer);
  }, [result]);
  return { settings, loadError, errors, result, busy, save };
}

function SaveBar({ busy, result, errors, extra }) {
  const general = errors[''] || (Object.keys(errors).length ? 'Some fields need fixing; see the messages above.' : null);
  let done = null, bad = null;
  if (result) {
    const c = result.changes || [];
    const t = result.trial;
    const connect = c.includes('wifi') || c.includes('ethernet') || c.includes('tailscale');
    // While a change is on trial, the note at the top of the page has the countdown.
    if (!result.applied) done = 'Nothing changed.';
    else if (t && t.over === 'undone') bad = t.event || 'The device restarted before the change was kept; see Recovery.';
    else if (t && t.over === 'kept') done = connect ? 'Saved. Tailscale reconnected with the new settings.' : 'Saved.';
    else if (c.includes('wifi')) done = 'Saved. WiFi is reconnecting; this page may lose contact for a few seconds.';
    else if (c.includes('ethernet')) done = 'Saved. The device may switch between Ethernet and WiFi; this page may lose contact for a few seconds.';
    else if (c.includes('tailscale')) done = 'Saved. Tailscale is restarting with the new settings…';
    else if (t) done = 'Saved. Checking that this page still reaches the device…';
    else done = 'Saved and applied.';
  }
  const err = general || bad;
  return html`<div class="actions">
    <button class="primary" type="submit" disabled=${busy}>${busy ? 'Saving…' : 'Save'}</button>
    ${extra}
    ${err && html`<span class="err">${err}</span>`}
    ${!err && done && html`<span class="saved">${done}</span>`}
  </div>`;
}

// In an empty secret field whose value is saved on the device.
const SAVED_SECRET = '•••••••• (saved; leave empty to keep it)';

const Loading = ({ error }) => error ? html`<p class="note bad">${error}</p>` : html`<p class="muted">Loading…</p>`;

// ---------------------------------------------------------------- login

function Login({ onLogin }) {
  const [pw, setPw] = useState('');
  const [error, setError] = useState(null);
  const [busy, setBusy] = useState(false);
  const submit = async (e) => {
    e.preventDefault();
    setBusy(true);
    setError(null);
    try {
      const r = await api('POST', '/api/login', { password: pw });
      sessionStorage.setItem(TOKEN, r.token);
      onLogin();
    } catch (err) {
      setError(err.status === 401 ? 'That password is not right.' : err.message);
    } finally {
      setBusy(false);
      setPw('');
    }
  };
  return html`<div class="login">
    <${Flame} state="lit"/>
    <h1>Pilot Light</h1>
    <form onSubmit=${submit}>
      <${Field} label="Admin password"
        help=${html`To reset it, connect the device over USB, open its serial console and enter <code>password reset</code>.`}>
        <input type="password" autocomplete="current-password" value=${pw} onInput=${(e) => setPw(e.target.value)} autofocus/>
      <//>
      ${error && html`<p class="err">${error}</p>`}
      <button class="primary" disabled=${busy || !pw}>${busy ? 'Checking…' : 'Log in'}</button>
    </form>
  </div>`;
}

// Opened by the one-time link a USB install ends with (#/welcome/<token>).
function Welcome({ setup, onLogin }) {
  const [f, setF] = useState({ pw: '', again: '' });
  const [error, setError] = useState(null);
  const [used, setUsed] = useState(false);
  const [busy, setBusy] = useState(false);
  const submit = async (e) => {
    e.preventDefault();
    if (f.pw !== f.again) return setError('The two passwords are not the same.');
    setBusy(true);
    setError(null);
    try {
      const r = await api('POST', '/api/first-password', { setup, password: f.pw });
      sessionStorage.setItem(TOKEN, r.token);
      onLogin();
      location.replace('#/status');
      return;
    } catch (err) {
      if (err.status === 403) setUsed(true);
      else setError(err.message);
    }
    setBusy(false);
  };
  if (used) return html`<div class="login">
    <${Flame} state="lit"/>
    <h1>This link no longer works</h1>
    <p>It was used already, or has expired. Log in with your admin password, or reconnect the device over USB
      for a new link.</p>
    <p><a class="button primary" href="#/status">Log in</a></p>
  </div>`;
  return html`<div class="login">
    <${Flame} state="lit"/>
    <h1>Choose a password</h1>
    <p class="muted">You'll use it to log in to this device from now on.</p>
    <form onSubmit=${submit}>
      <${Field} label="Admin password" help="10 to 64 characters.">
        <input type="password" autocomplete="new-password" required minlength="10" maxlength="64" value=${f.pw}
          onInput=${(e) => setF({ ...f, pw: e.target.value })} autofocus/>
      <//>
      <${Field} label="Admin password again">
        <input type="password" autocomplete="new-password" required value=${f.again}
          onInput=${(e) => setF({ ...f, again: e.target.value })}/>
      <//>
      ${error && html`<p class="err">${error}</p>`}
      <button class="primary" disabled=${busy || !f.pw || !f.again}>${busy ? 'Saving…' : 'Save and continue'}</button>
    </form>
  </div>`;
}

// ---------------------------------------------------------------- status

function flameState(ts, uplinkUp) {
  if (!ts) return 'out';
  if (ts.state === 'connected') return 'lit';
  if (!uplinkUp || ['stopped', 'error', 'auth failed', 'idle'].includes(ts.state)) return 'out';
  return 'flicker';
}

function headline(ts, up) {
  if (!up) return ['No network', 'The device is not connected to WiFi. It keeps trying the networks in Settings > WiFi.'];
  switch (ts.state) {
    case 'connected': return ['Connected to your tailnet', null];
    case 'needs login': return ['Waiting for you to log in', 'Log in to Tailscale below to add this device to your tailnet.'];
    case 'auth failed': return ['Tailscale refused the login', 'The auth key may be expired or used up. Set a new one under Settings > Tailscale.'];
    case 'error': return ['Tailscale stopped with an error', 'See Diagnostics > Logs for the reason.'];
    case 'stopped': return ['Tailscale is not running', null];
    default: return ts.not_connected_for_s >= 60
      ? ["Can't reach Tailscale", `WiFi works, but Tailscale hasn't connected for ${duration(ts.not_connected_for_s)}. Check this network's internet access.`]
      : ['Connecting to Tailscale', `Currently: ${ts.state}.`];
  }
}

// "192.168.1.0/24,0.0.0.0/0" -> "subnet 192.168.1.0/24, exit node"
function describeRoutes(s) {
  const parts = (s || '').split(',').filter(Boolean);
  const subnets = parts.filter((r) => r !== '0.0.0.0/0' && r !== '::/0');
  const out = [];
  if (subnets.length) out.push(`${subnets.length > 1 ? 'subnets' : 'subnet'} ${subnets.join(', ')}`);
  if (parts.includes('0.0.0.0/0')) out.push('exit node');
  return out.join(', ') || 'nothing';
}

function UplinkPanel({ u, several }) {
  const eth = u.type === 'ethernet';
  const name = eth ? 'Ethernet' : 'WiFi';
  const role = !several || !u.up ? '' : u.active ? ' (in use)' : ' (standby)';
  let state;
  if (u.up) state = eth ? `connected, ${u.mbps} Mbit/s${u.full_duplex ? '' : ' half duplex'}` : `${u.ssid}, channel ${u.channel}, ${u.rssi} dBm`;
  else if (eth && u.link) state = 'cable connected, waiting for an address';
  else state = eth ? 'no cable' : 'not connected';
  return html`<div class="panel"><dl class="facts">
    <dt>${name}</dt><dd>${state}${role && html` <span class="muted">${role.trim()}</span>`}</dd>
    ${u.up && html`
      <dt>Address</dt><dd>${u.ipv4} <span class="muted">via ${u.gateway}</span></dd>
      <dt>IPv6</dt><dd>${(u.ipv6 || []).join(', ') || '–'}</dd>`}
  </dl></div>`;
}

function Status({ status, error }) {
  if (!status) return html`<${Loading} error=${error}/>`;
  const { tailscale: ts = {}, uplink: up = {}, device: dev = {}, firmware: fw = {} } = status;
  const [title, sub] = headline(ts, up.up);
  const peers = (ts.peers || []).slice().sort((a, b) => (b.online - a.online) || a.name.localeCompare(b.name));
  return html`
    <div class="hero">
      <${Flame} state=${flameState(ts, up.up)}/>
      <div>
        <h1>${title}</h1>
        <p>${sub || (ts.ipv4 ? `${ts.ipv4} as ${dev.hostname}` : dev.hostname)}</p>
      </div>
    </div>
    ${ts.login_url && html`<div class="note warn ts-login">
      <p><strong>Add this device to your tailnet.</strong> Log in to Tailscale and approve ${ts.dns_name || dev.hostname}.
        This page updates by itself once that's done.</p>
      <p><a class="button primary" href=${ts.login_url} target="_blank" rel="noopener noreferrer">Log in to Tailscale</a></p>
      <p class="muted">Or open this link on another device: <span class="mono select">${ts.login_url}</span></p>
    </div>`}
    ${fw.pending_verify && html`<p class="note warn">Firmware ${fw.version} was just installed and is
      being checked. See <a href="#/firmware">Firmware</a>.</p>`}
    ${fw.last_update && fw.last_update.result === 'rolled_back' && html`<p class="note bad">Firmware
      ${fw.last_update.version} was rolled back. See <a href="#/firmware">Firmware</a>.</p>`}
    <${RecoveryNotes} rc=${status.recovery}/>
    ${error && html`<p class="note warn">${error}</p>`}

    <h2>Tailscale</h2>
    <div class="panel"><dl class="facts">
      <dt>State</dt><dd>${ts.state}${ts.state === 'connected' && ` for ${duration(ts.connected_for_s)}`}</dd>
      ${ts.dns_name && html`<dt>Name</dt><dd><a href=${`http://${ts.dns_name}/`}>${ts.dns_name}</a></dd>`}
      <dt>Tailnet IPv4</dt><dd>${ts.ipv4 || '–'}</dd>
      <dt>Tailnet IPv6</dt><dd>${ts.ipv6 ? html`${ts.ipv6}${!ts.ipv6_in_use && html` <span class="muted">(not in use)</span>`}` : '–'}</dd>
      <dt>Advertising</dt><dd>${describeRoutes(ts.advertised_routes)}</dd>
      <dt>Relay (DERP)</dt><dd>${ts.derp_region ? `${ts.derp_region_name || `region ${ts.derp_region}`}, ${ts.derp_connected ? 'connected' : 'not connected'}` : '–'}</dd>
      <dt>Router port</dt><dd>${ts.port_mapping ? `${ts.port_mapping.ip}:${ts.port_mapping.port}, forwarded by ${ts.port_mapping.method}` : 'not forwarded'}</dd>
    </dl></div>

    <h2>Network</h2>
    ${(status.uplinks || [up]).map((u) => html`<${UplinkPanel} u=${u} several=${(status.uplinks || []).length > 1}/>`)}

    <h2>Peers <span class="muted">(${peers.filter((p) => p.online).length} online of ${peers.length})</span></h2>
    ${peers.length ? html`<div class="panel"><table>
      <thead><tr><th>Name</th><th>Address</th><th>Path</th></tr></thead>
      <tbody>${peers.map((p) => html`<tr>
        <td class="wrap"><span class=${p.online ? 'dot on' : 'dot'} title=${p.online ? 'online' : 'offline'}></span>${p.name}</td>
        <td>${p.ip}</td>
        <td class="muted">${p.online ? (p.direct ? 'direct' : 'relayed') : ''}</td>
      </tr>`)}</tbody></table></div>` : html`<p class="muted">No peers known yet.</p>`}

    <h2>Device</h2>
    <div class="panel"><dl class="facts">
      <dt>Running for</dt><dd>${duration(dev.uptime_s)} <span class="muted">(last start: ${dev.reset_reason})</span></dd>
      <dt>Clock</dt><dd>${dev.time_ms ? localTime(dev.time_ms) : 'not set yet'} <span class="muted">(${dev.time_synced_ago_s == null ? 'no answer from a time server since start' : `synced ${duration(dev.time_synced_ago_s)} ago`})</span></dd>
      <dt>Firmware</dt><dd>${fw.version}</dd>
      <dt>Free memory</dt><dd>${kb(dev.heap_internal_free)} <span class="muted">(lowest since start: ${kb(dev.heap_internal_min)})</span></dd>
      <dt>You're connected via</dt><dd>${dev.connection === 'tailnet' ? 'the tailnet' : 'the local network'}</dd>
    </dl></div>`;
}

// What recovery has done or is about to do, for the Status page.
function RecoveryNotes({ rc }) {
  if (!rc) return null;
  const ap = rc.rescue_ap || {};
  return html`
    ${rc.safe_mode && html`<p class="note bad"><strong>Safe mode.</strong> The device kept failing to start, even
      with older settings, so it is running on defaults (your stored settings are untouched).
      Choose what to start with on the <a href="#/settings/recovery">Recovery</a> page.</p>`}
    ${rc.last_event && html`<p class="note warn">${rc.last_event}
      ${rc.have_reverted && html` <a href="#/settings/recovery">Review or restore</a>.`}</p>`}
    ${rc.reboot_in_s > 0 && html`<p class="note warn">Tailscale isn't connected. If that lasts, the device restarts
      in ${duration(rc.reboot_in_s)}.</p>`}
    ${ap.on && html`<p class="note info">The rescue WiFi <strong>${ap.ssid}</strong> is on (${ap.reason}).
      ${ap.off_in_s > 0 && ` It turns off in ${duration(ap.off_in_s)}.`} See <a href="#/settings/recovery">Recovery</a>.</p>`}`;
}

// A change on trial, shown on every page.
function TrialBanner({ rc }) {
  const p = rc && rc.pending;
  const [busy, setBusy] = useState(false);
  if (!p) return null;
  const act = async (path) => {
    setBusy(true);
    try { await api('POST', path, {}); } catch (e) { /* the status poll shows the outcome */ }
    setBusy(false);
  };
  const waits = [p.needs_connect && 'Tailscale to reconnect', p.needs_confirm && 'you to keep it'].filter(Boolean).join(' and ');
  return html`<div class="note warn trial">
    <span>Settings change on trial: undone in <strong>${p.revert_in_s} s</strong> unless it works (waiting for ${waits}).</span>
    <span class="actions">
      ${p.needs_confirm && html`<button class="primary" disabled=${busy} onClick=${() => act('/api/settings/confirm')}>Keep it</button>`}
      <button disabled=${busy} onClick=${() => act('/api/settings/revert')}>Undo now</button>
    </span></div>`;
}

// ---------------------------------------------------------------- settings pages

function DevicePage() {
  const s = useSettings();
  const [d, setD] = useState(null);
  const [ntp, setNtp] = useState('');
  useEffect(() => { if (s.settings && !d) { setD({ ...s.settings.device }); setNtp(s.settings.time.ntp_server); } }, [s.settings]);
  if (!d) return html`<h1>Device</h1><${Loading} error=${s.loadError}/>`;
  const set = (k) => (v) => setD({ ...d, [k]: v });
  const submit = (e) => { e.preventDefault(); s.save({ device: d, time: { ntp_server: ntp.trim() } }); };
  return html`<h1>Device</h1>
    <form onSubmit=${submit}>
      <${Field} label="Hostname" error=${s.errors['device.hostname']}
        help="The name in your tailnet and on the local network. Lowercase letters, digits and hyphens.">
        <input type="text" value=${d.hostname} onInput=${(e) => set('hostname')(e.target.value)}/>
      <//>
      <${Check} checked=${d.led} onChange=${set('led')}
        help="A short flash every 5 seconds when all is well. When off, it still shows setup, login and safe mode.">Status LED<//>
      <${Field} label="Log detail" error=${s.errors['device.log_level']}>
        <select value=${d.log_level} onChange=${(e) => set('log_level')(e.target.value)}>
          ${['error', 'warn', 'info', 'debug', 'verbose', 'none'].map((l) => html`<option value=${l}>${l}</option>`)}
        </select>
      <//>
      <${Field} label="Time server (NTP)" error=${s.errors['time.ntp_server']}
        help="Optional. Leave empty to use public servers (Cloudflare, Google). Set one if your network blocks them.">
        <input type="text" value=${ntp} placeholder="Public servers (Cloudflare, Google)" onInput=${(e) => setNtp(e.target.value)} autocapitalize="off" spellcheck="false"/>
      <//>
      <${SaveBar} ...${s}/>
    </form>`;
}

function EthernetPage() {
  const s = useSettings();
  const [on, setOn] = useState(null);
  useEffect(() => { if (s.settings && on === null) setOn(s.settings.ethernet.enabled); }, [s.settings]);
  if (on === null) return html`<h1>Ethernet</h1><${Loading} error=${s.loadError}/>`;
  const submit = (e) => { e.preventDefault(); s.save({ ethernet: { enabled: on } }); };
  return html`<h1>Ethernet</h1>
    <form onSubmit=${submit}>
      <${Check} checked=${on} onChange=${setOn}
        help="With a cable connected, the device uses Ethernet and keeps WiFi ready: if the cable or its network goes, it carries on over WiFi, and back on Ethernet 10 seconds after it returns.">Use Ethernet<//>
      <${SaveBar} ...${s}/>
    </form>`;
}

function WifiPage() {
  const s = useSettings();
  const [w, setW] = useState(null);
  const [scan, setScan] = useState(null);
  const [scanning, setScanning] = useState(false);
  const [localErr, setLocalErr] = useState(null);
  useEffect(() => {
    if (!s.settings) return;
    const ws = s.settings.wifi;
    setW({
      country: ws.country, tx_power_dbm: ws.tx_power_dbm,
      networks: ws.networks.map((n) => ({ ssid: n.ssid, origSsid: n.ssid, hidden: n.hidden, saved: !!(n.password && n.password.set), pw: '', open: !(n.password && n.password.set) })),
    });
  }, [s.settings]);
  if (!w) return html`<h1>WiFi</h1><${Loading} error=${s.loadError}/>`;

  const setNet = (i, patch) => setW({ ...w, networks: w.networks.map((n, k) => (k === i ? { ...n, ...patch } : n)) });
  const move = (i, d) => {
    const n = w.networks.slice();
    [n[i], n[i + d]] = [n[i + d], n[i]];
    setW({ ...w, networks: n });
  };
  const remove = (i) => setW({ ...w, networks: w.networks.filter((_, k) => k !== i) });
  const add = (ssid = '', auth = 'wpa2') => setW({ ...w, networks: [...w.networks, { ssid, hidden: false, saved: false, pw: '', open: auth === 'open' }] });
  const doScan = async () => {
    setScanning(true);
    try { setScan((await api('GET', '/api/wifi/scan')).networks); } catch (e) { setScan(e.message); }
    setScanning(false);
  };

  const submit = (e) => {
    e.preventDefault();
    setLocalErr(null);
    const networks = [];
    for (const n of w.networks) {
      const keep = n.saved && n.ssid === n.origSsid;
      if (!n.pw && !n.open && !keep) {
        setLocalErr(`"${n.ssid || 'New network'}": enter its password, or tick "Open network".`);
        return;
      }
      const out = { ssid: n.ssid, hidden: n.hidden };
      if (n.pw) out.password = n.pw;
      else if (n.open) out.password = '';
      networks.push(out);          // no password field: the device keeps the saved one
    }
    s.save({ wifi: { networks, country: w.country, tx_power_dbm: Number(w.tx_power_dbm) } });
  };

  return html`<h1>WiFi</h1>
    <p class="lede">Networks are tried in this order. The device stays on the one that works until it drops.</p>
    <form onSubmit=${submit}>
      ${w.networks.map((n, i) => html`<div class="net">
        <div class="head">
          <strong>${n.ssid || 'New network'}</strong>
          <button type="button" class="small" disabled=${i === 0} onClick=${() => move(i, -1)} aria-label="Move up">Up</button>
          <button type="button" class="small" disabled=${i === w.networks.length - 1} onClick=${() => move(i, 1)} aria-label="Move down">Down</button>
          <button type="button" class="small danger" onClick=${() => remove(i)}>Remove</button>
        </div>
        <${Field} label="Network name (SSID)" error=${s.errors[`wifi.networks[${i}].ssid`]}>
          <input type="text" value=${n.ssid} onInput=${(e) => setNet(i, { ssid: e.target.value })}/>
        <//>
        ${!n.open && html`<${Field} label="Password" error=${s.errors[`wifi.networks[${i}].password`]}>
          <input type="password" autocomplete="new-password" value=${n.pw} onInput=${(e) => setNet(i, { pw: e.target.value })}
            placeholder=${n.saved && n.ssid === n.origSsid ? SAVED_SECRET : ''}/>
        <//>`}
        <div class="row">
          <${Check} checked=${n.open} onChange=${(v) => setNet(i, { open: v, pw: '' })}>Open network (no password)<//>
          <${Check} checked=${n.hidden} onChange=${(v) => setNet(i, { hidden: v })}>Hidden network<//>
        </div>
      </div>`)}
      <div class="row">
        <button type="button" onClick=${() => add()} disabled=${w.networks.length >= 8}>Add a network</button>
        <button type="button" onClick=${doScan} disabled=${scanning}>${scanning ? 'Scanning…' : 'Scan for networks'}</button>
      </div>
      ${scan && (typeof scan === 'string' ? html`<p class="err">${scan}</p>` : html`<div class="scan"><ul>
        ${scan.map((n) => html`<li>
          <span class="grow">${n.ssid}</span>
          <span class="muted">${n.rssi} dBm, ${n.auth}</span>
          <button type="button" class="small" disabled=${w.networks.some((x) => x.ssid === n.ssid)} onClick=${() => add(n.ssid, n.auth)}>Add</button>
        </li>`)}</ul></div>`)}

      <h2>Radio</h2>
      <div class="row">
        <div class="grow"><${Field} label="Country code" error=${s.errors['wifi.country']} help='Two letters, e.g. US or DE. "01" is a safe worldwide default.'>
          <input type="text" maxlength="2" value=${w.country} onInput=${(e) => setW({ ...w, country: e.target.value.toUpperCase() })}/>
        <//></div>
        <div class="grow"><${Field} label="Transmit power limit (dBm)" error=${s.errors['wifi.tx_power_dbm']} help="0 means the maximum the country allows.">
          <input type="number" min="0" max="20" value=${w.tx_power_dbm} onInput=${(e) => setW({ ...w, tx_power_dbm: e.target.value })}/>
        <//></div>
      </div>
      ${localErr && html`<p class="err">${localErr}</p>`}
      <${SaveBar} ...${s}/>
    </form>`;
}

function SecretField({ label, set, value, onChange, cleared, onClear, error, help }) {
  return html`<${Field} label=${label} error=${error} help=${help}>
      <input type="password" autocomplete="off" value=${value} disabled=${cleared}
        placeholder=${set && !cleared ? SAVED_SECRET : ''} onInput=${(e) => onChange(e.target.value)}/>
    <//>
    ${set && html`<${Check} checked=${cleared} onChange=${onClear}>Remove the saved key<//>`}`;
}

function TailscalePage() {
  const s = useSettings();
  const [t, setT] = useState(null);
  useEffect(() => {
    if (!s.settings) return;
    const ts = s.settings.tailscale;
    setT({ ...ts, keySet: !!(ts.auth_key && ts.auth_key.set), key: '', clearKey: false });
  }, [s.settings]);
  if (!t) return html`<h1>Tailscale</h1><${Loading} error=${s.loadError}/>`;
  const set = (k) => (v) => setT({ ...t, [k]: v });
  const submit = (e) => {
    e.preventDefault();
    const { keySet, key, clearKey, auth_key, ...rest } = t;
    const patch = { ...rest, derp_region: Number(rest.derp_region), max_peers: Number(rest.max_peers) };
    if (key) patch.auth_key = key;
    else if (clearKey) patch.auth_key = '';
    s.save({ tailscale: patch });
  };
  const custom = !!t.ctrl_host;
  return html`<h1>Tailscale</h1>
    <p class="lede">Saving restarts the Tailscale connection; it is back within a few seconds.</p>
    <form onSubmit=${submit}>
      <${SecretField} label="Auth key" set=${t.keySet} value=${t.key} onChange=${set('key')}
        cleared=${t.clearKey} onClear=${set('clearKey')} error=${s.errors['tailscale.auth_key']}
        help="Optional. Without one, the device keeps its current login, or shows a login link on the Status page."/>

      <h2>Control server</h2>
      <${Field} label="Server" error=${s.errors['tailscale.ctrl_host']} help="Empty for Tailscale. For Headscale, its hostname, e.g. headscale.example.com.">
        <input type="text" value=${t.ctrl_host} placeholder="controlplane.tailscale.com" autocapitalize="off" spellcheck="false" onInput=${(e) => set('ctrl_host')(e.target.value.trim())}/>
      <//>
      ${custom && html`<${Field} label="Server key" error=${s.errors['tailscale.ctrl_noise_key']}
        help="The server's Noise public key: 64 hex characters (a mkey: prefix is fine).">
        <input type="text" class="mono" value=${t.ctrl_noise_key} onInput=${(e) => set('ctrl_noise_key')(e.target.value.trim())}/>
      <//>`}
      <${Field} label="Connection" error=${s.errors['tailscale.ctrl_transport']}
        help="Automatic suits most networks. The traffic is encrypted either way.">
        <select value=${t.ctrl_transport} onChange=${(e) => set('ctrl_transport')(e.target.value)}>
          <option value="auto">Automatic</option><option value="tls">Always HTTPS</option><option value="plain">Always plain HTTP</option>
        </select>
      <//>

      <h2>Advanced</h2>
      <div class="row">
        <div class="grow"><${DerpRegionField} value=${t.derp_region} onChange=${set('derp_region')}
          error=${s.errors['tailscale.derp_region']}/></div>
        <div class="grow"><${Field} label="Maximum peers" error=${s.errors['tailscale.max_peers']} help="How many other devices in your tailnet it can talk to, 1 to 64.">
          <input type="number" min="1" max="64" value=${t.max_peers} onInput=${(e) => set('max_peers')(e.target.value)}/>
        <//></div>
      </div>
      <${Field} label="Priority peer" error=${s.errors['tailscale.priority_peer']} help="Optional tailnet IPv4 address that is always kept, even when the peer limit is reached.">
        <input type="text" value=${t.priority_peer} onInput=${(e) => set('priority_peer')(e.target.value.trim())}/>
      <//>
      <${Check} checked=${t.port_mapping} onChange=${set('port_mapping')}
        help="Helps other devices connect directly instead of through a relay. Your router needs UPnP, NAT-PMP or PCP turned on.">Ask the router to forward a port<//>
      <${Check} checked=${t.streaming_map_fetch} onChange=${set('streaming_map_fetch')}
        help="Try this if the device can't connect to a very large tailnet.">Large tailnet mode<//>
      <${SaveBar} ...${s}/>
    </form>`;
}

// The relay region, chosen by name from the DERP map the control server sent.
function DerpRegionField({ value, onChange, error }) {
  const [regions, setRegions] = useState(null);
  useEffect(() => {
    api('GET', '/api/derp-regions').then((r) => setRegions(r.regions), () => setRegions([]));
  }, []);
  const v = Number(value) || 0;
  const help = 'Used only when the control server doesn\'t assign one itself.';
  if (regions && !regions.length) {
    // No DERP map yet (Tailscale hasn't connected since the device started): by number.
    return html`<${Field} label="Relay region (DERP)" error=${error}
      help=${`${help} Enter a region number, or 0 for automatic. Names are listed once Tailscale has connected.`}>
      <input type="number" min="0" max="999" value=${value} onInput=${(e) => onChange(e.target.value)}/>
    <//>`;
  }
  const list = (regions || []).slice().sort((a, b) => (a.name || a.code).localeCompare(b.name || b.code));
  const known = v === 0 || list.some((r) => r.id === v);
  return html`<${Field} label="Relay region (DERP)" error=${error} help=${help}>
    <select value=${String(v)} onChange=${(e) => onChange(Number(e.target.value))} disabled=${!regions}>
      <option value="0">Automatic (default)</option>
      ${!known && html`<option value=${String(v)}>Region ${v} (not in the current map)</option>`}
      ${list.map((r) => html`<option value=${String(r.id)}>${r.name || r.code} (${r.code}, ${r.id})${r.avoid ? ', not recommended' : ''}</option>`)}
    </select>
  <//>`;
}

function RoutingPage() {
  const s = useSettings();
  const [r, setR] = useState(null);
  useEffect(() => {
    if (s.settings) setR({ routes: s.settings.routing.subnet_routes.join('\n'), exit: s.settings.routing.exit_node });
  }, [s.settings]);
  if (!r) return html`<h1>Routing</h1><${Loading} error=${s.loadError}/>`;
  const routeErr = Object.entries(s.errors).filter(([k]) => k.startsWith('routing.subnet_routes')).map(([, v]) => v).join(' ');
  const submit = (e) => { e.preventDefault(); s.save({ routing: { subnet_routes: lines(r.routes), exit_node: r.exit } }); };
  return html`<h1>Routing</h1>
    <p class="lede">What the device offers your tailnet. Each new route, and the exit node, must also be approved
      in the Tailscale admin console (Machines, then this device, then Edit route settings).</p>
    <form onSubmit=${submit}>
      <${Field} label="Subnet routes" error=${routeErr || null}
        help="One per line, e.g. 192.168.1.0/24. Tailnet devices reach these networks through this device.">
        <textarea value=${r.routes} onInput=${(e) => setR({ ...r, routes: e.target.value })}></textarea>
      <//>
      <${Check} checked=${r.exit} onChange=${(v) => setR({ ...r, exit: v })}
        help="Tailnet devices can send all their internet traffic out through this network.">Offer this device as an exit node<//>
      <${SaveBar} ...${s}/>
    </form>
    <p class="muted">Routing works one way: devices on your tailnet can reach this network, but devices on
      this network can't use it to reach your tailnet.</p>`;
}

function WebPage() {
  const s = useSettings();
  const [w, setW] = useState(null);
  useEffect(() => {
    if (s.settings) setW({ ...s.settings.web, hosts: s.settings.web.extra_hosts.join('\n') });
  }, [s.settings]);
  if (!w) return html`<h1>Web access</h1><${Loading} error=${s.loadError}/>`;
  const submit = (e) => {
    e.preventDefault();
    s.save({ web: { lan: w.lan, tailnet: w.tailnet, extra_hosts: lines(w.hosts) } });
  };
  return html`<h1>Web access</h1>
    <p class="lede">Where this page can be opened from. Turning off the network you're using now cuts you off.</p>
    <form onSubmit=${submit}>
      <${Check} checked=${w.lan} onChange=${(v) => setW({ ...w, lan: v })}
        help="From devices on the same WiFi network, by the device's local address.">Local network<//>
      <${Check} checked=${w.tailnet} onChange=${(v) => setW({ ...w, tailnet: v })}
        help="From your tailnet, by the device's tailnet address or name.">Tailnet<//>
      ${s.errors.web && html`<p class="err">${s.errors.web}</p>`}
      <${Field} label="Other names for this device" error=${Object.entries(s.errors).filter(([k]) => k.startsWith('web.extra_hosts')).map(([, v]) => v).join(' ') || null}
        help="Only needed if you open this page under a name of your own, e.g. from your own DNS server. Up to 4, one per line.">
        <textarea value=${w.hosts} onInput=${(e) => setW({ ...w, hosts: e.target.value })}></textarea>
      <//>
      <${SaveBar} ...${s}/>
    </form>`;
}

const RECOVERY_FIELDS = [
  ['recovery', 'ml_restart_after_s', 'Restart Tailscale after (s) offline'],
  ['recovery', 'reboot_after_s', 'Reboot after (s) offline'],
  ['recovery', 'reboot_after_max_s', 'Longest wait between reboots (s)'],
  ['recovery', 'lkg_after_failed_boots', 'Use the last working settings after this many failed starts'],
  ['recovery', 'rescue_after_failed_boots', 'Open the rescue WiFi after this many failed starts'],
  ['recovery', 'revert_window_s', 'Undo a risky change unless it connects within (s)'],
  ['recovery', 'lkg_promote_after_s', 'Settings count as working after (s) connected'],
  ['recovery', 'healthy_after_s', 'A start counts as good after (s) connected'],
  ['ota', 'confirm_timeout_s', 'A firmware update must connect within (s)'],
];

function RescueApPanel({ rc }) {
  const ap = (rc && rc.rescue_ap) || {};
  const [busy, setBusy] = useState(false);
  const toggle = async () => {
    setBusy(true);
    try { await api('POST', '/api/rescue-ap', { on: !ap.on }); } catch (e) { /* shown by the next poll */ }
    setBusy(false);
  };
  return html`<h2>Rescue WiFi</h2>
    <div class="panel"><dl class="facts">
      <dt>Network</dt><dd>${ap.ssid}</dd>
      <dt>Password</dt><dd class="mono">${ap.password}</dd>
      <dt>State</dt><dd>${ap.on ? html`on (${ap.reason}), ${ap.clients} connected${ap.off_in_s > 0 ? `, off in ${duration(ap.off_in_s)}` : ''}` : 'off'}</dd>
    </dl></div>
    <p class="muted">It comes on by itself when the device has no WiFi settings or keeps failing to start, and when
      BOOT is held for 5 seconds. Join it and open <code>http://192.168.4.1/</code>. Turned on here, it goes off after
      30 minutes if nobody joins.</p>
    <div class="actions"><button disabled=${busy || !rc} onClick=${toggle}>${ap.on ? 'Turn off' : 'Turn on'}</button></div>`;
}

function RecoveryState({ rc }) {
  const [msg, setMsg] = useState(null);
  if (!rc) return null;
  const post = async (path, body, ok) => {
    setMsg(null);
    try {
      const r = await api('POST', path, body);
      setMsg({ ok: r.revert_in_s ? `${ok} It's on trial for ${r.revert_in_s} s.` : ok });
    } catch (e) { setMsg({ err: e.message }); }
  };
  return html`<h2>State</h2>
    <div class="panel"><dl class="facts">
      <dt>Failed starts</dt><dd>${rc.failed_boots} <span class="muted">before this one</span></dd>
      <dt>Started with</dt><dd>${{ normal: 'the current settings', reverted: 'the settings from before the last change',
        'last-known-good': 'the last working settings', safe: 'defaults (safe mode)' }[rc.boot_settings]}</dd>
      <dt>Last working settings</dt><dd>${!rc.have_lkg ? 'none yet' : rc.lkg_is_current ? 'same as the current settings' : 'older than the current settings'}</dd>
      <dt>Tailscale restarts</dt><dd>${rc.tailscale_restarts} <span class="muted">since this start</span></dd>
      ${rc.last_event && html`<dt>Last event</dt><dd>${rc.last_event}</dd>`}
    </dl></div>
    <div class="actions">
      ${rc.have_reverted && !rc.safe_mode && html`<button onClick=${() => post('/api/settings/restore-reverted', {}, 'The undone settings are back.')}>
        Restore the undone settings</button>`}
      ${rc.safe_mode && html`
        <button class="primary" onClick=${() => post('/api/recovery/restore', { from: 'cur' }, 'Restarting with the stored settings.')}>Restart with the stored settings</button>
        ${rc.have_lkg && html`<button onClick=${() => post('/api/recovery/restore', { from: 'lkg' }, 'Restarting with the last working settings.')}>Use the last working settings</button>`}
        ${rc.have_reverted && html`<button onClick=${() => post('/api/recovery/restore', { from: 'revfrom' }, 'Restarting with the undone settings.')}>Use the undone settings</button>`}`}
    </div>
    ${msg && html`<p class=${msg.err ? 'err' : 'saved'}>${msg.err || msg.ok}</p>`}`;
}

function RecoveryPage({ status }) {
  const s = useSettings();
  const [v, setV] = useState(null);
  useEffect(() => {
    if (s.settings) setV({ recovery: { ...s.settings.recovery }, ota: { ...s.settings.ota } });
  }, [s.settings]);
  const rc = status && status.recovery;
  if (!v) return html`<h1>Recovery</h1><${RecoveryState} rc=${rc}/><${Loading} error=${s.loadError}/>`;
  const submit = (e) => {
    e.preventDefault();
    const num = (o) => Object.fromEntries(Object.entries(o).map(([k, x]) => [k, Number(x)]));
    s.save({ recovery: num(v.recovery), ota: num(v.ota) });
  };
  return html`<h1>Recovery</h1>
    <p class="lede">If the device loses its connection it tries to repair it by itself. A settings change that cuts it
      off is undone automatically.</p>
    <${RecoveryState} rc=${rc}/>
    <${RescueApPanel} rc=${rc}/>
    <h2>Timings</h2>
    <form onSubmit=${submit}>
      ${RECOVERY_FIELDS.map(([sec, key, label]) => html`<${Field} label=${label} error=${s.errors[`${sec}.${key}`]}>
        <input type="number" min="0" value=${v[sec][key]} onInput=${(e) => setV({ ...v, [sec]: { ...v[sec], [key]: e.target.value } })}/>
      <//>`)}
      <${SaveBar} ...${s}/>
    </form>`;
}

function PasswordPage() {
  const [f, setF] = useState({ old: '', nw: '', again: '' });
  const [msg, setMsg] = useState(null);
  const [busy, setBusy] = useState(false);
  const submit = async (e) => {
    e.preventDefault();
    if (f.nw !== f.again) return setMsg({ err: 'The new passwords are not the same.' });
    if (f.nw.length < 10 || f.nw.length > 64) return setMsg({ err: 'Use 10 to 64 characters.' });
    setBusy(true);
    try {
      await api('POST', '/api/password', { old: f.old, new: f.nw });
      setMsg({ ok: 'Password changed. Other sessions were logged out.' });
      setF({ old: '', nw: '', again: '' });
    } catch (err) {
      setMsg({ err: err.message });
    }
    setBusy(false);
  };
  const set = (k) => (e) => setF({ ...f, [k]: e.target.value });
  return html`<h1>Password</h1>
    <form onSubmit=${submit}>
      <${Field} label="Current password"><input type="password" autocomplete="current-password" value=${f.old} onInput=${set('old')}/><//>
      <${Field} label="New password" help="10 to 64 characters."><input type="password" autocomplete="new-password" value=${f.nw} onInput=${set('nw')}/><//>
      <${Field} label="New password again"><input type="password" autocomplete="new-password" value=${f.again} onInput=${set('again')}/><//>
      <div class="actions">
        <button class="primary" disabled=${busy || !f.old || !f.nw}>Change password</button>
        ${msg && (msg.err ? html`<span class="err">${msg.err}</span>` : html`<span class="saved">${msg.ok}</span>`)}
      </div>
    </form>`;
}

function BackupPage({ status }) {
  const [secrets, setSecrets] = useState(false);
  const [pw, setPw] = useState('');
  const [msg, setMsg] = useState(null);
  const [errs, setErrs] = useState({});
  const host = (status && status.device && status.device.hostname) || 'pilotlight';
  const doExport = async (e) => {
    e.preventDefault();
    setMsg(null);
    try {
      const doc = await api('POST', '/api/settings/export', secrets ? { include_secrets: true, password: pw } : {});
      saveBlob(new Blob([JSON.stringify(doc, null, 2)], { type: 'application/json' }), `${host}-settings${secrets ? '-with-secrets' : ''}.json`);
      setMsg({ ok: secrets ? 'Downloaded. The file holds WiFi passwords and the auth key: store it safely.' : 'Downloaded.' });
      setPw('');
    } catch (err) {
      setMsg({ err: err.message });
    }
  };
  const doImport = async (e) => {
    const file = e.target.files[0];
    e.target.value = '';
    if (!file) return;
    setMsg(null);
    setErrs({});
    let doc;
    try { doc = JSON.parse(await file.text()); } catch (err) { return setMsg({ err: `${file.name} is not a settings file (not valid JSON).` }); }
    try {
      const r = await api('POST', '/api/settings/import', doc);
      setMsg({ ok: r.applied ? `Imported ${file.name} and applied it.` : `${file.name} matches the current settings.` });
    } catch (err) {
      const m = errorMap(err);
      setErrs(m);
      setMsg({ err: Object.keys(m).length ? 'The file was not imported:' : err.message });
    }
  };
  return html`<h1>Backup</h1>
    <h2>Export</h2>
    <form onSubmit=${doExport}>
      <${Check} checked=${secrets} onChange=${setSecrets}
        help="Without them, an import onto this or another device keeps that device's own passwords.">Include WiFi passwords and the auth key<//>
      ${secrets && html`<${Field} label="Admin password"><input type="password" autocomplete="current-password" value=${pw} onInput=${(e) => setPw(e.target.value)}/><//>`}
      <button class="primary" disabled=${secrets && !pw}>Download settings</button>
    </form>
    <h2>Import</h2>
    <p class="muted">Replaces every setting with the file's. Passwords the file leaves out stay as they are.</p>
    <input type="file" accept=".json,application/json" onChange=${doImport}/>
    ${msg && html`<p class=${msg.err ? 'err' : 'saved'}>${msg.err || msg.ok}</p>`}
    ${Object.keys(errs).length > 0 && html`<ul>${Object.entries(errs).map(([p, m]) => html`<li><code>${p || 'file'}</code>: ${m}</li>`)}</ul>`}`;
}

// ---------------------------------------------------------------- diagnostics

function PingPage() {
  const [f, setF] = useState({ host: '', count: 4 });
  const [res, setRes] = useState(null);
  const [busy, setBusy] = useState(false);
  const submit = async (e) => {
    e.preventDefault();
    setBusy(true);
    setRes(null);
    try { setRes(await api('POST', '/api/diag/ping', { host: f.host.trim(), count: Number(f.count) })); } catch (err) { setRes({ error: err.message }); }
    setBusy(false);
  };
  return html`<h1>Ping</h1>
    <p class="lede">Sent from the device: a tailnet address tests the tunnel, a LAN or internet address tests the network.</p>
    <form onSubmit=${submit} class="row inline">
      <div class="grow"><${Field} label="Address or name"><input type="text" value=${f.host} onInput=${(e) => setF({ ...f, host: e.target.value })}/><//></div>
      <div style="width:6rem"><${Field} label="Count"><input type="number" min="1" max="10" value=${f.count} onInput=${(e) => setF({ ...f, count: e.target.value })}/><//></div>
      <button class="primary" disabled=${busy || !f.host.trim()}>${busy ? 'Pinging…' : 'Ping'}</button>
    </form>
    ${res && (res.error && !res.sent ? html`<p class="err">${res.error}</p>` : html`<div class="panel">
      <p>${res.addr}: ${res.received} of ${res.sent} replies</p>
      <table><tbody>${(res.rtt_ms || []).map((ms, i) => html`<tr><td>#${i + 1}</td><td>${ms == null ? html`<span class="muted">no reply</span>` : `${ms} ms`}</td></tr>`)}</tbody></table>
    </div>`)}`;
}

function TcpPage() {
  const [f, setF] = useState({ host: '', port: 443, timeout: 3000 });
  const [res, setRes] = useState(null);
  const [busy, setBusy] = useState(false);
  const submit = async (e) => {
    e.preventDefault();
    setBusy(true);
    setRes(null);
    try { setRes(await api('POST', '/api/diag/tcp', { host: f.host.trim(), port: Number(f.port), timeout_ms: Number(f.timeout) })); } catch (err) { setRes({ error: err.message }); }
    setBusy(false);
  };
  return html`<h1>TCP connection test</h1>
    <p class="lede">Opens a connection from the device to check that a service is reachable.</p>
    <form onSubmit=${submit} class="row inline">
      <div class="grow"><${Field} label="Address or name"><input type="text" value=${f.host} onInput=${(e) => setF({ ...f, host: e.target.value })}/><//></div>
      <div style="width:6rem"><${Field} label="Port"><input type="number" min="1" max="65535" value=${f.port} onInput=${(e) => setF({ ...f, port: e.target.value })}/><//></div>
      <div style="width:8rem"><${Field} label="Timeout (ms)"><input type="number" min="100" max="10000" value=${f.timeout} onInput=${(e) => setF({ ...f, timeout: e.target.value })}/><//></div>
      <button class="primary" disabled=${busy || !f.host.trim()}>${busy ? 'Connecting…' : 'Connect'}</button>
    </form>
    ${res && (res.ok ? html`<p class="saved">Connected to ${res.addr} in ${res.ms} ms.</p>`
      : html`<p class="err">${res.addr ? `${res.addr}: ` : ''}${res.error}${res.ms ? ` (after ${res.ms} ms)` : ''}</p>`)}`;
}

// Names for common mDNS service types; others show as announced.
const SERVICES = {
  '_http._tcp': 'Web page', '_https._tcp': 'Web page (HTTPS)', '_ssh._tcp': 'SSH', '_sftp-ssh._tcp': 'SFTP',
  '_smb._tcp': 'File sharing (SMB)', '_afpovertcp._tcp': 'File sharing (AFP)', '_nfs._tcp': 'File sharing (NFS)',
  '_adisk._tcp': 'Time Machine', '_webdav._tcp': 'WebDAV', '_ftp._tcp': 'FTP', '_rfb._tcp': 'Screen sharing (VNC)',
  '_rdp._tcp': 'Remote desktop', '_ipp._tcp': 'Printer (IPP)', '_ipps._tcp': 'Printer (IPPS)',
  '_printer._tcp': 'Printer (LPD)', '_pdl-datastream._tcp': 'Printer (raw)', '_uscan._tcp': 'Scanner',
  '_uscans._tcp': 'Scanner (secure)', '_scanner._tcp': 'Scanner', '_airplay._tcp': 'AirPlay', '_raop._tcp': 'AirPlay audio',
  '_googlecast._tcp': 'Google Cast', '_spotify-connect._tcp': 'Spotify Connect', '_sonos._tcp': 'Sonos',
  '_hap._tcp': 'HomeKit', '_hap._udp': 'HomeKit', '_homekit._tcp': 'HomeKit hub', '_matter._tcp': 'Matter',
  '_matterc._udp': 'Matter (ready to pair)', '_meshcop._udp': 'Thread border router', '_home-assistant._tcp': 'Home Assistant',
  '_esphomelib._tcp': 'ESPHome', '_mqtt._tcp': 'MQTT', '_shelly._tcp': 'Shelly', '_hue._tcp': 'Philips Hue',
  '_companion-link._tcp': 'Apple device link', '_workstation._tcp': 'Computer', '_device-info._tcp': 'Device info',
};

function Service({ device, service }) {
  const label = SERVICES[service.type] || service.type;
  const scheme = { '_http._tcp': 'http', '_https._tcp': 'https' }[service.type];
  const standard = { http: 80, https: 443 }[scheme] === service.port;
  // By address: .local names don't resolve over the tailnet.
  const text = scheme && !standard ? `${label}, port ${service.port}` : label;
  return scheme && device.ipv4 && service.port
    ? html`<a href=${`${scheme}://${device.ipv4}:${service.port}/`} target="_blank" rel="noopener noreferrer">${text}</a>`
    : html`<span title=${`${service.type}${service.port ? `, port ${service.port}` : ''}`}>${text}</span>`;
}

// What a device calls itself, where that says more than its host name.
function deviceNames(d) {
  const names = d.services.map((s) => s.name.replace(/^[0-9A-F]{12}@/i, '')).filter((n) => n && n.toLowerCase() !== d.name.toLowerCase());
  return [...new Set(names)].slice(0, 2).join(', ');
}

function NetworkPage() {
  const [res, setRes] = useState(null);
  const [error, setError] = useState(null);
  const running = !!(res && res.running);
  const load = async (method, body) => {
    try { setRes(await api(method, '/api/diag/network', body)); setError(null); } catch (e) { setError(e.message); }
  };
  useEffect(() => { load('GET'); }, []);
  useEffect(() => {
    if (!running) return;
    const t = setInterval(() => load('GET'), 1000);
    return () => clearInterval(t);
  }, [running]);
  const devices = res ? res.devices : [];
  return html`<h1>Network</h1>
    <p class="lede">mDNS discovery scan of the local network. Results can vary between scans.</p>
    <div class="row" style="margin-bottom:1rem">
      <button type="button" class="primary" disabled=${running || !res} onClick=${() => load('POST', {})}>${running ? 'Scanning…' : 'Scan'}</button>
      <span class="muted">${running ? (res.total ? `${res.done} of ${res.total} kinds of service checked` : 'Discovering services…')
        : res && res.age_s != null ? `${devices.length} ${devices.length === 1 ? 'device' : 'devices'}, ${duration(res.age_s)} ago` : 'Takes about 20 seconds.'}</span>
    </div>
    ${error && html`<p class="note warn">${error}</p>`}
    ${res && res.truncated && html`<p class="note warn">Some results were left out: this network has more than one scan can hold.</p>`}
    ${devices.length > 0 && html`<div class="panel"><table class="devices">
      <thead><tr><th>Device</th><th>Address</th><th>Services</th></tr></thead>
      <tbody>${devices.map((d) => html`<tr key=${d.name}>
        <td class="wrap">${d.name}${deviceNames(d) && html`<div class="muted">${deviceNames(d)}</div>`}</td>
        <td class="wrap">${d.ipv4 || d.ipv6 || '–'}</td>
        <td class="wrap">${d.services.map((s) => html`<div><${Service} device=${d} service=${s}/></div>`)}</td>
      </tr>`)}</tbody></table></div>`}`;
}

// A log line with the time in place of the milliseconds since start, e.g.
// "2026-12-15 12:34:56 I pl_ts: …". As logged while the clock isn't set.
function logText([, text, upMs], bootMs, format) {
  if (bootMs == null || upMs == null) return text;
  return `${format(bootMs + upMs)} ${text.replace(/^([EWIDV]) \(\d+\) /, '$1 ')}`;
}

function LogsPage() {
  const [bootMs, setBootMs] = useState(null);
  const [rows, setRows] = useState([]);
  const [paused, setPaused] = useState(false);
  const [error, setError] = useState(null);
  const after = useRef(0);
  const box = useRef(null);
  useEffect(() => {
    if (paused) return;
    let stop = false, timer;
    const tick = async () => {
      try {
        const r = await api('GET', `/api/logs?after=${after.current}`);
        setError(null);
        setBootMs(r.boot_ms);
        if (r.lines.length) {
          after.current = r.next;
          const el = box.current;
          const atBottom = !el || el.scrollHeight - el.scrollTop - el.clientHeight < 40;
          setRows((old) => old.concat(r.lines).slice(-2000));
          if (atBottom) requestAnimationFrame(() => { if (box.current) box.current.scrollTop = box.current.scrollHeight; });
        }
        if (!stop) timer = setTimeout(tick, r.more ? 50 : 2000);
      } catch (e) {
        setError(e.message);
        if (!stop) timer = setTimeout(tick, 4000);
      }
    };
    tick();
    return () => { stop = true; clearTimeout(timer); };
  }, [paused]);
  const saveLog = () => saveBlob(new Blob([rows.map((r) => logText(r, bootMs, (ms) => new Date(ms).toISOString())).join('\n') + '\n'], { type: 'text/plain' }), 'pilotlight-log.txt');
  return html`<h1>Logs</h1>
    <div class="row" style="margin-bottom:.75rem">
      <button type="button" onClick=${() => setPaused(!paused)}>${paused ? 'Resume' : 'Pause'}</button>
      <button type="button" onClick=${saveLog} disabled=${!rows.length}>Download</button>
      <span class="muted">Recent lines only. They are lost when the device restarts.${bootMs == null && rows.length > 0 && ' The clock isn\'t set yet: the numbers are milliseconds since start.'}</span>
    </div>
    ${error && html`<p class="note warn">${error}</p>`}
    <pre class="log" ref=${box}>${rows.map((r) => html`<div key=${r[0]} class=${r[1][0] === 'E' ? 'E' : r[1][0] === 'W' ? 'W' : ''}>${logText(r, bootMs, localTime)}</div>`)}</pre>`;
}

function CoredumpPage() {
  const [info, setInfo] = useState(null);
  const [msg, setMsg] = useState(null);
  const load = () => api('GET', '/api/coredump/info').then(setInfo, (e) => setMsg({ err: e.message }));
  useEffect(load, []);
  const erase = async () => {
    try { await api('DELETE', '/api/coredump'); setMsg({ ok: 'Crash report deleted.' }); load(); } catch (e) { setMsg({ err: e.message }); }
  };
  const get = async () => {
    try { await download('/api/coredump', 'pilotlight-coredump.bin'); } catch (e) { setMsg({ err: e.message }); }
  };
  return html`<h1>Crash report</h1>
    ${!info ? html`<${Loading} error=${msg && msg.err}/>` : !info.present ? html`<p>No crash has been recorded.</p>` : html`
      <p class="note warn">The device crashed at some point and saved a report.</p>
      <div class="panel"><dl class="facts">
        <dt>Task</dt><dd>${info.task}</dd>
        <dt>Reason</dt><dd>${info.reason || '–'}</dd>
        <dt>Address</dt><dd class="mono">${info.pc}</dd>
        <dt>Backtrace</dt><dd class="mono">${(info.backtrace || []).join(' ')}${info.backtrace_corrupted ? ' (corrupted)' : ''}</dd>
        <dt>Firmware</dt><dd class="mono">${info.app_sha256}</dd>
        <dt>Size</dt><dd>${kb(info.size)}</dd>
      </dl></div>
      <div class="row">
        <button type="button" class="primary" onClick=${get}>Download report</button>
        <button type="button" class="danger" onClick=${erase}>Delete report</button>
      </div>
      <p class="muted">For developers: read it with <code>espcoredump.py</code> and the <code>.elf</code> file of the
        same firmware version. It can contain private data, so don't post it publicly.</p>`}
    ${msg && html`<p class=${msg.err ? 'err' : 'saved'}>${msg.err || msg.ok}</p>`}`;
}

// ---------------------------------------------------------------- firmware, system

// POST the image with upload progress (fetch can't report it).
function uploadFirmware(file, force, onProgress) {
  return new Promise((resolve, reject) => {
    const x = new XMLHttpRequest();
    x.open('POST', `/api/ota${force ? '?force=1' : ''}`);
    x.setRequestHeader('X-PilotLight', '1');
    x.setRequestHeader('Content-Type', 'application/octet-stream');
    x.setRequestHeader('Authorization', `Bearer ${sessionStorage.getItem(TOKEN)}`);
    x.upload.onprogress = (e) => e.lengthComputable && onProgress(e.loaded / e.total);
    x.onload = () => {
      let data = null;
      try { data = JSON.parse(x.responseText); } catch (e) { /* not JSON */ }
      if (x.status === 200) resolve(data);
      else reject(new ApiError(x.status, (data && data.error) || `Upload failed (${x.status})`, data));
    };
    x.onerror = () => reject(new ApiError(0, 'The upload was cut off. Check the connection and try again.'));
    x.send(file);
  });
}

// version and project from the image's app description, read in the browser
async function readImage(file) {
  const b = new Uint8Array(await file.slice(0, 288).arrayBuffer());
  if (b.length < 288 || b[0] !== 0xe9) return null;
  const dv = new DataView(b.buffer);
  if (dv.getUint32(32, true) !== 0xabcd5432) return null;
  const text = (off) => new TextDecoder().decode(b.slice(32 + off, 32 + off + 32)).replace(/\0.*$/s, '');
  return { version: text(16), project: text(48) };
}

function FirmwarePage({ status }) {
  const [file, setFile] = useState(null);
  const [img, setImg] = useState(null);
  const [force, setForce] = useState(false);
  const [progress, setProgress] = useState(null);
  const [msg, setMsg] = useState(null);
  const fw = status && status.firmware;
  if (!fw) return html`<h1>Firmware</h1><${Loading}/>`;

  const pick = async (e) => {
    const f = e.target.files[0];
    setMsg(null);
    setFile(f || null);
    setImg(f ? await readImage(f) : null);
  };
  const upload = async () => {
    setMsg(null);
    setProgress(0);
    try {
      const r = await uploadFirmware(file, force, setProgress);
      setMsg({ ok: `Firmware ${r.version} installed. The device is restarting; log in again in about 30 seconds.` });
      setFile(null);
    } catch (err) {
      setMsg({ err: err.message });
    }
    setProgress(null);
  };
  const lu = fw.last_update;
  const notPilot = img && img.project !== 'pilotlight';
  return html`<h1>Firmware</h1>
    ${fw.pending_verify && html`<p class="note warn">This firmware was just installed and is being checked. If it
      can't connect within ${fw.confirm_left_s} s, the device goes back to ${fw.other_slot_version || 'the previous version'}.</p>`}
    ${lu && lu.result === 'rolled_back' && html`<p class="note bad"><strong>Firmware ${lu.version} was rolled back.</strong>
      It didn't reconnect in time after the update, so the device returned to ${fw.version}. Diagnostics > Logs may show why.</p>`}
    <div class="panel"><dl class="facts">
      <dt>Version</dt><dd>${fw.version}</dd>
      <dt>Built</dt><dd>${fw.build_date}</dd>
      ${lu && html`<dt>Last update</dt><dd>${lu.version}: ${lu.result === 'confirmed' ? 'installed' : 'rolled back'}</dd>`}
    </dl></div>

    <h2>Install an update</h2>
    <p class="muted">Choose the <code>.bin</code> file of a Pilot Light release.</p>
    <div class="field"><input type="file" accept=".bin,application/octet-stream" onChange=${pick} disabled=${progress != null}/></div>
    ${file && (img ? html`<p>${file.name}: ${img.project} ${img.version}, ${kb(file.size)}</p>`
      : html`<p class="err">${file.name} is not a firmware image. Use the .bin file, not the .elf.</p>`)}
    ${notPilot && html`<${Check} checked=${force} onChange=${setForce}>This image is not Pilot Light; install it anyway<//>`}
    <div class="actions">
      <button class="primary" disabled=${!img || (notPilot && !force) || progress != null || fw.pending_verify} onClick=${upload}>
        ${progress != null ? `Uploading ${Math.round(progress * 100)}%` : 'Install'}</button>
      ${fw.pending_verify && html`<span class="muted">Available once the last update has been checked.</span>`}
    </div>
    ${progress != null && html`<progress max="1" value=${progress}></progress>`}
    ${msg && html`<p class=${msg.err ? 'err' : 'saved'}>${msg.err || msg.ok}</p>`}`;
}

function SystemPage({ onLogout }) {
  const [armed, setArmed] = useState(false);
  const [confirm, setConfirm] = useState('');
  const [msg, setMsg] = useState(null);
  const reboot = async () => {
    if (!armed) return setArmed(true);
    try { await api('POST', '/api/reboot', {}); setMsg({ ok: 'Restarting. Log in again in about 20 seconds.' }); } catch (e) { setMsg({ err: e.message }); }
    setArmed(false);
  };
  const reset = async (e) => {
    e.preventDefault();
    try {
      await api('POST', '/api/factory-reset', { confirm: 'factory-reset' });
      setMsg({ ok: 'Erased. The device restarts as new: set it up again over USB or its rescue WiFi.' });
    } catch (err) { setMsg({ err: err.message }); }
  };
  return html`<h1>System</h1>
    <h2>Restart</h2>
    <p class="muted">Restarting takes about 20 seconds; everyone is logged out.</p>
    <div class="row">
      <button type="button" class=${armed ? 'danger' : ''} onClick=${reboot}>${armed ? 'Click again to restart' : 'Restart'}</button>
      ${armed && html`<button type="button" onClick=${() => setArmed(false)}>Cancel</button>`}
    </div>
    <h2>Factory reset</h2>
    <p class="muted">Erases every setting, the admin password and the device's Tailscale identity. It disappears
      from the network until it is set up again, and must be removed and re-added in the Tailscale admin console.</p>
    <form onSubmit=${reset} class="row inline">
      <div class="grow"><${Field} label='Type "factory-reset" to confirm'><input type="text" value=${confirm} onInput=${(e) => setConfirm(e.target.value)}/><//></div>
      <button class="danger" disabled=${confirm !== 'factory-reset'}>Erase everything</button>
    </form>
    <h2>Session</h2>
    <button type="button" onClick=${onLogout}>Log out</button>
    ${msg && html`<p class=${msg.err ? 'err' : 'saved'}>${msg.err || msg.ok}</p>`}`;
}

// ---------------------------------------------------------------- app shell

const NAV = [
  ['status', 'Status'],
  'Settings',
  ['settings/device', 'Device', true], ['settings/wifi', 'WiFi', true], ['settings/ethernet', 'Ethernet', true, 'ethernet'],
  ['settings/tailscale', 'Tailscale', true],
  ['settings/routing', 'Routing', true], ['settings/web', 'Web access', true], ['settings/recovery', 'Recovery', true],
  ['settings/password', 'Password', true], ['settings/backup', 'Backup', true],
  'Diagnostics',
  ['diag/network', 'Network', true], ['diag/ping', 'Ping', true], ['diag/tcp', 'TCP test', true], ['diag/logs', 'Logs', true], ['diag/coredump', 'Crash report', true],
  null,
  ['firmware', 'Firmware'], ['system', 'System'],
];

// ---------------------------------------------------------------- first setup (rescue WiFi, no settings yet)

function Setup() {
  const [f, setF] = useState({ ssid: '', password: '', auth_key: '', hostname: '', admin: '', admin2: '' });
  const [scan, setScan] = useState(null);
  const [err, setErr] = useState(null);
  const [busy, setBusy] = useState(false);
  const [done, setDone] = useState(false);
  const [h, setH] = useState(null);
  const set = (k) => (e) => setF({ ...f, [k]: e.target.value });
  const doScan = async () => {
    setScan('scanning');
    try { setScan((await api('GET', '/api/wifi/scan')).networks); } catch (e) { setScan(e.message); }
  };
  useEffect(() => { doScan(); }, []);
  useEffect(() => {
    if (!done) return;
    let stop = false, timer;
    const poll = async () => {
      try { const r = await api('GET', '/api/health'); if (!stop) setH(r); } catch (e) { /* the AP may be going */ }
      if (!stop) timer = setTimeout(poll, 2000);
    };
    poll();
    return () => { stop = true; clearTimeout(timer); };
  }, [done]);
  const submit = async (e) => {
    e.preventDefault();
    setErr(null);
    if (f.admin !== f.admin2) { setErr('The two admin passwords differ.'); return; }
    setBusy(true);
    try {
      await api('POST', '/api/setup', { ssid: f.ssid, password: f.password, auth_key: f.auth_key, hostname: f.hostname,
        admin_password: f.admin });
      setDone(true);
    } catch (e2) {
      const m = errorMap(e2);
      setErr(Object.keys(m).length ? Object.values(m).join(' ') : e2.message);
    }
    setBusy(false);
  };
  if (done) {
    const ts = h && h.ts_state;
    return html`<div class="setup"><div class="brand"><${Flame} state=${ts === 'connected' ? 'lit' : 'flicker'}/>Pilot Light</div>
      <h1>Setting up</h1>
      <div class="panel"><dl class="facts">
        <dt>WiFi</dt><dd>${h && h.lan_ip ? `connected to ${h.ssid}, address ${h.lan_ip}` : 'connecting…'}</dd>
        <dt>Tailscale</dt><dd>${ts || '…'}</dd>
      </dl></div>
      ${h && h.auth_url && html`<p class="note warn">No auth key was given: <a href=${h.auth_url} target="_blank" rel="noopener noreferrer">
        open the Tailscale login page</a> and approve this device (on a phone, you may need to switch back to your
        normal WiFi first; the link keeps working).</p>`}
      ${ts === 'connected' && html`<p class="note info">Done. This setup WiFi turns off in about a minute. From now on, open
        ${h.lan_ip ? html`<code>http://${h.lan_ip}/</code> on your network, or ` : ''}the device's tailnet address, and log
        in with the admin password you just chose.</p>`}
      <p class="muted">If the WiFi settings are wrong, the device keeps trying; this WiFi stays on, so you can come back
        here and log in (Settings › WiFi) with the admin password.</p></div>`;
  }
  const nets = Array.isArray(scan) ? scan : [];
  return html`<div class="setup"><div class="brand"><${Flame} state="flicker"/>Pilot Light</div>
    <h1>Set up this device</h1>
    <p class="lede">Which WiFi it should join, and how it joins your tailnet. Everything can be changed later.</p>
    <form onSubmit=${submit}>
      <${Field} label="WiFi network">
        <input type="text" list="ssids" value=${f.ssid} onInput=${set('ssid')} required maxlength="32" autocomplete="off"/>
        <datalist id="ssids">${nets.map((n) => html`<option value=${n.ssid}>${n.rssi} dBm, ${n.auth}</option>`)}</datalist>
      <//>
      <p class="muted">${scan === 'scanning' ? 'Looking for networks…' : typeof scan === 'string' ? scan
        : html`${nets.length} networks found. <a href="#" onClick=${(e) => { e.preventDefault(); doScan(); }}>Scan again</a>`}</p>
      <${Field} label="WiFi password" help="Empty for an open network.">
        <input type="password" value=${f.password} onInput=${set('password')} autocomplete="off"/>
      <//>
      <${Field} label="Tailscale auth key" help="Optional. Without one, a login link appears once WiFi is connected.">
        <input type="password" value=${f.auth_key} onInput=${set('auth_key')} autocomplete="off" placeholder="tskey-auth-…"/>
      <//>
      <${Field} label="Device name" help="Optional: its name in your tailnet.">
        <input type="text" value=${f.hostname} onInput=${set('hostname')} autocomplete="off"/>
      <//>
      <${Field} label="Admin password" help="For this web page from now on; 10 characters or more.">
        <input type="password" value=${f.admin} onInput=${set('admin')} required minlength="10" maxlength="64" autocomplete="new-password"/>
      <//>
      <${Field} label="Admin password again">
        <input type="password" value=${f.admin2} onInput=${set('admin2')} required autocomplete="new-password"/>
      <//>
      <div class="actions"><button class="primary" type="submit" disabled=${busy}>${busy ? 'Saving…' : 'Set up'}</button>
        ${err && html`<span class="err">${err}</span>`}</div>
    </form></div>`;
}

function App() {
  const [authed, setAuthed] = useState(!!sessionStorage.getItem(TOKEN));
  const [setup, setSetup] = useState(false);
  useEffect(() => {
    api('GET', '/api/health').then((r) => setSetup(!!r.setup), () => {});
  }, []);
  const [status, setStatus] = useState(null);
  const [statusErr, setStatusErr] = useState(null);
  const route = useHash();
  onUnauthorized = () => setAuthed(false);
  // On a phone the section list is one scrolling row: keep the current section in it.
  const navRef = useRef(null);
  useEffect(() => {
    const nav = navRef.current;
    const a = nav && nav.querySelector('[aria-current="page"]');
    if (a && nav.scrollWidth > nav.clientWidth) nav.scrollLeft = a.offsetLeft - nav.offsetLeft - (nav.clientWidth - a.offsetWidth) / 2;
  }, [route, authed]);

  const pollNow = useRef(() => Infinity);
  useEffect(() => {
    if (!authed) return;
    let stop = false, timer, seq = 0, busy = false, again = false;
    const poll = async () => {
      busy = true;
      const n = ++seq;
      try {
        const s = await api('GET', '/api/status');
        if (!stop) { setStatus({ ...s, seq: n }); setStatusErr(null); }
      } catch (e) {
        if (!stop && e.status !== 401) setStatusErr(e.message);
      }
      busy = false;
      if (!stop) timer = setTimeout(poll, again ? 0 : 2000);
      again = false;
    };
    pollNow.current = () => {
      if (busy) again = true;
      else { clearTimeout(timer); poll(); return seq; }
      return seq + 1;
    };
    poll();
    return () => { stop = true; clearTimeout(timer); pollNow.current = () => Infinity; };
  }, [authed]);

  if (setup) return html`<${Setup}/>`;
  if (route.startsWith('welcome/')) return html`<${Welcome} key=${route} setup=${route.slice(8)} onLogin=${() => setAuthed(true)}/>`;
  if (!authed) return html`<${Login} onLogin=${() => setAuthed(true)}/>`;

  const logout = async () => {
    try { await api('POST', '/api/logout', {}); } catch (e) { /* logged out either way */ }
    sessionStorage.removeItem(TOKEN);
    setAuthed(false);
    setStatus(null);
  };

  const pages = {
    'status': () => html`<${Status} status=${status} error=${statusErr}/>`,
    'settings/device': () => html`<${DevicePage}/>`,
    'settings/wifi': () => html`<${WifiPage}/>`,
    'settings/ethernet': () => html`<${EthernetPage}/>`,
    'settings/tailscale': () => html`<${TailscalePage}/>`,
    'settings/routing': () => html`<${RoutingPage}/>`,
    'settings/web': () => html`<${WebPage}/>`,
    'settings/recovery': () => html`<${RecoveryPage} status=${status}/>`,
    'settings/password': () => html`<${PasswordPage}/>`,
    'settings/backup': () => html`<${BackupPage} status=${status}/>`,
    'diag/network': () => html`<${NetworkPage}/>`,
    'diag/ping': () => html`<${PingPage}/>`,
    'diag/tcp': () => html`<${TcpPage}/>`,
    'diag/logs': () => html`<${LogsPage}/>`,
    'diag/coredump': () => html`<${CoredumpPage}/>`,
    'firmware': () => html`<${FirmwarePage} status=${status}/>`,
    'system': () => html`<${SystemPage} onLogout=${logout}/>`,
  };
  const page = pages[route] || pages.status;
  const lit = status ? flameState(status.tailscale, status.uplink && status.uplink.up) : 'out';
  return html`<${StatusCtx.Provider} value=${{ status, pollNow: () => pollNow.current() }}><div class="shell">
    <aside class="side">
      <div class="brand"><${Flame} state=${lit}/><div>Pilot Light
        ${status && html`<div class="host">${status.device.hostname}</div>`}</div></div>
      <nav ref=${navRef}>${NAV.filter((n) => !n || typeof n === 'string' || !n[3] || (status && status.device[n[3]])).map((n) => !n ? html`<div class="group"></div>`
        : typeof n === 'string' ? html`<div class="group">${n}</div>`
        : html`<a href=${`#/${n[0]}`} class=${n[2] ? 'sub' : ''} aria-current=${route === n[0] ? 'page' : null}>${n[1]}</a>`)}</nav>
    </aside>
    <main key=${route}><${TrialBanner} rc=${status && status.recovery}/>${route !== 'status' && status && status.tailscale.login_url
      && html`<p class="note warn">Tailscale is waiting for you to log in: <a href="#/status">see Status</a>.</p>`}${route !== 'status' && statusErr && html`<p class="note warn">${statusErr}</p>`}${page()}</main>
  </div><//>`;
}

document.getElementById('app').textContent = '';
render(html`<${App}/>`, document.getElementById('app'));
