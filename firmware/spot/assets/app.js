// spot control page. Talks to python/main.py over the Web UI brick's Socket.IO (see the message list there).

const ui = new WebUI();
const $ = (s) => document.querySelector(s);
const conn = $('#conn');
const statusEl = $('#status');

const MODE_NAME = { 0: 'Off', 3: 'Rest', 4: 'Stand', 5: 'Walk' };
const MODE_KEY = { 0: 'off', 3: 'rest', 4: 'stand', 5: 'walk' };
const GAIT_KEY = { 0: 'trot', 1: 'crawl', 2: 'auto' };

function say(text, error = false) {
  statusEl.textContent = text;
  statusEl.classList.toggle('error', error);
}

// ---------------------------------------------------------------- connection

ui.on_connect(() => { conn.textContent = 'connected'; conn.classList.add('ok'); say(''); });
ui.on_disconnect(() => {
  conn.textContent = 'disconnected: is the app running?';
  conn.classList.remove('ok');
  centre();
});

for (const t of ['mode', 'gait', 'imu_motion']) {
  ui.on_message(`${t}_response`, (r) => {
    if (r && r.ok === false) say(`Didn't work: ${r.error || 'no answer from the sketch'}.`, true);
  });
}

// ---------------------------------------------------------------- mode and gait

document.querySelectorAll('[data-mode]').forEach((b) =>
  b.addEventListener('click', () => { ui.send_message('mode', { mode: b.dataset.mode }); say(`${b.textContent}…`); }));
document.querySelectorAll('[data-gait]').forEach((b) =>
  b.addEventListener('click', () => ui.send_message('gait', { gait: b.dataset.gait })));
$('#imu').addEventListener('change', (e) => ui.send_message('imu_motion', { on: e.target.checked }));

function markActive(attr, key) {
  document.querySelectorAll(`[data-${attr}]`).forEach((b) => b.classList.toggle('active', b.dataset[attr] === key));
}

// ---------------------------------------------------------------- sticks
// Leika's sticks (speed_model.py): ly forward, lx to the right, rx counter-clockwise; all -1..1.

const input = { lx: 0, ly: 0, rx: 0, ry: 0 };
const touch = { move: null, turn: null };  // stick positions while held, x/y -1..1 (y down)
const keys = new Set();

function stick(id, horizontalOnly) {
  const el = document.getElementById(id);
  const knob = el.querySelector('.knob');
  let pointer = null;
  const place = (x, y) => { knob.style.transform = `translate(calc(-50% + ${x * 50}%), calc(-50% + ${y * 50}%))`; };
  const update = (e) => {
    const r = el.getBoundingClientRect();
    let x = ((e.clientX - r.left) / r.width) * 2 - 1;
    let y = horizontalOnly ? 0 : ((e.clientY - r.top) / r.height) * 2 - 1;
    const len = Math.hypot(x, y);
    if (len > 1) { x /= len; y /= len; }
    touch[id] = { x, y };
    knob.style.transform = `translate(calc(-50% + ${x * 97}%), calc(-50% + ${y * 97}%))`;
    send();
  };
  el.addEventListener('pointerdown', (e) => { pointer = e.pointerId; el.setPointerCapture(pointer); update(e); });
  el.addEventListener('pointermove', (e) => { if (e.pointerId === pointer) update(e); });
  const release = (e) => {
    if (e.pointerId !== pointer) return;
    pointer = null;
    touch[id] = null;
    place(0, 0);
    send();
  };
  el.addEventListener('pointerup', release);
  el.addEventListener('pointercancel', release);
}
stick('move', false);
stick('turn', true);

const KEYS = { w: 'w', a: 'a', s: 's', d: 'd', q: 'q', e: 'e', arrowup: 'w', arrowdown: 's', arrowleft: 'a', arrowright: 'd' };
addEventListener('keydown', (e) => {
  const k = KEYS[e.key.toLowerCase()];
  if (!k || e.target.tagName === 'INPUT' && e.target.type !== 'range') return;
  e.preventDefault();
  if (!keys.has(k)) { keys.add(k); send(); }
});
addEventListener('keyup', (e) => {
  const k = KEYS[e.key.toLowerCase()];
  if (k && keys.delete(k)) send();
});
addEventListener('blur', () => { keys.clear(); send(); });

function sticks() {
  const m = touch.move, t = touch.turn;
  const kx = (keys.has('d') ? 1 : 0) - (keys.has('a') ? 1 : 0);
  const ky = (keys.has('w') ? 1 : 0) - (keys.has('s') ? 1 : 0);
  const kt = (keys.has('q') ? 1 : 0) - (keys.has('e') ? 1 : 0);
  return {
    lx: m ? m.x : kx,
    ly: m ? -m.y : ky,
    rx: t ? -t.x : kt,   // stick right = turn right = clockwise = negative
    ry: 0,
  };
}

// ---------------------------------------------------------------- height, speed, step height

const sliders = ['h', 's', 's1'].map((id) => document.getElementById(id));
for (const el of sliders) {
  const out = document.querySelector(`output[for="${el.id}"]`);
  const show = () => { out.textContent = Number(el.value).toFixed(2); };
  show();
  el.addEventListener('input', () => { show(); send(); });
}

// ---------------------------------------------------------------- sending
// While a stick is off centre the input goes out every 100 ms (Leika stops a walk that hears nothing for 0.5 s);
// when everything is centred, one last centred message, then nothing until the next change.

let timer = null;
function send() {
  Object.assign(input, sticks());
  const msg = { ...input };
  for (const el of sliders) msg[el.id] = Number(el.value);
  if (ui) ui.send_message('input', msg);
  const active = input.lx || input.ly || input.rx || input.ry;
  if (active && !timer) timer = setInterval(send, 100);
  if (!active && timer) { clearInterval(timer); timer = null; }
}
function centre() {
  touch.move = touch.turn = null;
  keys.clear();
  document.querySelectorAll('.knob').forEach((k) => { k.style.transform = ''; });
  if (timer) { clearInterval(timer); timer = null; }
}
document.addEventListener('visibilitychange', () => { if (document.hidden) { centre(); send(); } });

// ---------------------------------------------------------------- telemetry

ui.on_message('telemetry', (t) => {
  $('#r-mode').textContent = (MODE_NAME[t.mode] ?? `mode ${t.mode}`) + (t.jog ? ' (jog)' : '');
  $('#r-servos').textContent = t.awake ? 'on' : 'off';
  $('#r-rp').textContent = `${t.roll.toFixed(1)}° / ${t.pitch.toFixed(1)}°`;
  markActive('mode', MODE_KEY[t.mode]);
});

ui.on_message('status', (s) => {
  markActive('gait', GAIT_KEY[s.gait]);
  $('#imu').checked = !!s.imu_motion;
  const warn = [];
  if (!s.pca) warn.push('servo board not found');
  if (!s.imu) warn.push('IMU not found');
  if (s.failed_writes) warn.push(`${s.failed_writes} servo writes failed`);
  $('#r-loop').textContent = `${(s.tick_us / 1000).toFixed(1)} ms, ${s.overruns} late`;
  if (warn.length) say(warn.join('; '), true);
  else if (statusEl.classList.contains('error') && !statusEl.textContent.startsWith("Didn't")) say('');
});

// ---------------------------------------------------------------- calibration

const LEGS = [['FL', 'Front left'], ['FR', 'Front right'], ['RL', 'Rear left'], ['RR', 'Rear right']];
const JOINTS = ['Shoulder', 'Hip', 'Knee'];
const LEVEL_TEXT = {
  1: 'Levelling… keep still.',
  2: 'Levelled: {t}° of tilt taken out, saved.',
  3: "The robot moved while levelling: try again, hands off.",
  4: 'Tilted {t}°, over 15°: is it sitting level? Nothing changed.',
};
let trims = Array(12).fill(0);
let robotOff = false;
let levelAsked = 0;  // when Level IMU was pressed; the status before the run starts still shows the last result

const trimOut = [];
const trimsEl = $('#trims');
LEGS.forEach(([, name], leg) => {
  const box = document.createElement('div');
  box.className = 'leg';
  box.innerHTML = `<h4>${name}</h4>`;
  JOINTS.forEach((jname, j) => {
    const joint = leg * 3 + j;
    const row = document.createElement('div');
    row.className = 'trim';
    const btn = (label, delta) => {
      const b = document.createElement('button');
      b.textContent = label;
      b.title = `${name} ${jname.toLowerCase()} ${label}°`;
      b.addEventListener('click', () => setTrim(joint, delta === null ? 0 : trims[joint] + delta));
      return b;
    };
    const name_ = document.createElement('span');
    name_.className = 'name';
    name_.textContent = jname;
    const out = document.createElement('output');
    trimOut[joint] = out;
    row.append(name_, btn('−2', -2), btn('−½', -0.5), out, btn('+½', 0.5), btn('+2', 2));
    out.addEventListener('dblclick', () => setTrim(joint, 0));
    box.append(row);
  });
  trimsEl.append(box);
});

function showTrims() {
  trims.forEach((t, i) => { trimOut[i].textContent = `${t > 0 ? '+' : ''}${t.toFixed(1)}°`; });
}
showTrims();

function setTrim(joint, deg) {
  trims[joint] = Math.max(-30, Math.min(30, Math.round(deg * 2) / 2));
  showTrims();
  ui.send_message('trim', { joint, deg: trims[joint] });
}
ui.on_message('trim_response', (r) => {
  if (r && r.trims) { trims = r.trims; showTrims(); }
  if (r && r.ok === false) say(`Trim didn't reach the robot: ${r.error || 'no answer'}.`, true);
});

ui.on_connect(() => ui.send_message('calibration', {}));
ui.on_message('calibration_response', (c) => { if (c && c.trims) { trims = c.trims; showTrims(); } });

$('#jog-straight').addEventListener('click', () => ui.send_message('jog', { joint: -1, deg: 0 }));
$('#jog-off').addEventListener('click', () => ui.send_message('jog_off', {}));
for (const t of ['jog', 'jog_off', 'level']) {
  ui.on_message(`${t}_response`, (r) => {
    if (r && r.ok === false) say(`Didn't work: ${r.error || 'no answer from the sketch'}.`, true);
  });
}

$('#level').addEventListener('click', () => {
  levelAsked = Date.now();
  $('#level-result').textContent = LEVEL_TEXT[1];
  ui.send_message('level', {});
});

ui.on_message('status', (s) => {
  robotOff = s.mode === 0;
  $('#jog-straight').disabled = !robotOff;
  if (levelAsked && Date.now() - levelAsked > 1500 && LEVEL_TEXT[s.level]) {
    $('#level-result').textContent = LEVEL_TEXT[s.level].replace('{t}', Number(s.level_tilt).toFixed(1));
    if (s.level !== 1) levelAsked = 0;
  }
});
