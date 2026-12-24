import { PAD_BITS, neutralPad } from './gamepad.js';
import { t } from './i18n.js';

/* On-screen controls for touch screens: a gamepad, or keys and sticks of your own. Both are plain
 * lists of controls, so one renderer and one editor serve them. A control is
 *   { type, act, ax, ay, x, y, s, stay }
 * where x and y are the distance of its middle from the edges ax ('l','c','r') and ay ('t','b'), in
 * units that shrink with the screen, so a layout holds up when the phone is turned. */

const STORE = 'tailremote.touchControls';
const SIZES = { button: [52, 52], wide: [62, 36], dpad: [118, 118], stick: [124, 124], look: [170, 118] };
const LOOK_GAIN = 1.6;
const STICK_MOUSE_SPEED = 950; // pixels per second at full tilt
const WHEEL_STEP = 100;

const letters = [...'ABCDEFGHIJKLMNOPQRSTUVWXYZ'].map((c) => ['key:Key' + c, c]);
const digits = [...'1234567890'].map((c) => ['key:Digit' + c, c]);
const fkeys = Array.from({ length: 12 }, (_, i) => ['key:F' + (i + 1), 'F' + (i + 1)]);
const numpad = [...'0123456789'].map((c) => ['key:Numpad' + c, 'Num ' + c]);
const KEYS = [
  ['key:Space', 'Space'], ['key:Enter', 'Enter'], ['key:Escape', 'Esc'], ['key:Tab', 'Tab'],
  ['key:ShiftLeft', 'Shift'], ['key:ControlLeft', 'Ctrl'], ['key:AltLeft', 'Alt'], ['key:MetaLeft', 'Super'],
  ['key:ShiftRight', 'R Shift'], ['key:ControlRight', 'R Ctrl'], ['key:AltRight', 'R Alt'],
  ['key:Backspace', '⌫'], ['key:Delete', 'Del'], ['key:Insert', 'Ins'], ['key:Home', 'Home'], ['key:End', 'End'],
  ['key:PageUp', 'PgUp'], ['key:PageDown', 'PgDn'],
  ['key:ArrowUp', '▲'], ['key:ArrowDown', '▼'], ['key:ArrowLeft', '◀'], ['key:ArrowRight', '▶'],
  ...letters, ...digits, ...fkeys,
  ['key:Minus', '-'], ['key:Equal', '='], ['key:BracketLeft', '['], ['key:BracketRight', ']'], ['key:Semicolon', ';'],
  ['key:Quote', "'"], ['key:Comma', ','], ['key:Period', '.'], ['key:Slash', '/'], ['key:Backslash', '\\'], ['key:Backquote', '`'],
  ...numpad,
];
const MOUSE = [['mouse:0', 'LMB'], ['mouse:2', 'RMB'], ['mouse:1', 'MMB'], ['wheel:-1', 'Wheel ▲'], ['wheel:1', 'Wheel ▼']];
const PAD = [
  ['pad:A', 'A'], ['pad:B', 'B'], ['pad:X', 'X'], ['pad:Y', 'Y'], ['pad:LB', 'LB'], ['pad:RB', 'RB'], ['pad:LT', 'LT'], ['pad:RT', 'RT'],
  ['pad:L3', 'L3'], ['pad:R3', 'R3'], ['pad:BACK', '⧉'], ['pad:START', '☰'], ['pad:GUIDE', '⊗'],
  ['pad:UP', 'D-pad ▲'], ['pad:DOWN', 'D-pad ▼'], ['pad:LEFT', 'D-pad ◀'], ['pad:RIGHT', 'D-pad ▶'],
];
const LABELS = new Map([...KEYS, ...MOUSE, ...PAD]);
const PAD_NAMES = { 'pad:BACK': 'Back', 'pad:START': 'Start', 'pad:GUIDE': 'Xbox' };
const DIRECTIONS = {
  wasd: ['key:KeyW', 'key:KeyS', 'key:KeyA', 'key:KeyD'],
  arrows: ['key:ArrowUp', 'key:ArrowDown', 'key:ArrowLeft', 'key:ArrowRight'],
  hat: ['pad:UP', 'pad:DOWN', 'pad:LEFT', 'pad:RIGHT'],
};
const directionNames = () => [
  ['wasd', 'WASD'], ['arrows', t('ctl.arrows')], ['mouse', t('ctl.moveMouse')],
  ['left', t('ctl.leftStick')], ['right', t('ctl.rightStick')], ['hat', t('ctl.dpad')],
];

const at = (type, act, ax, x, ay, y, more) => ({ type, act, ax, ay, x, y, s: 1, ...more });
/* Ready-made layouts. Each kind starts with all of its own, and a new layout can start from any. */
const PRESETS = {
  pad: {
    full: [
      at('stick', 'left', 'l', 95, 'b', 92),
      at('dpad', 'hat', 'l', 95, 'b', 220),
      at('wide', 'pad:LB', 'l', 46, 'b', 304),
      at('wide', 'pad:LT', 'l', 116, 'b', 304),
      at('button', 'pad:L3', 'l', 178, 'b', 158, { s: 0.7 }),
      at('button', 'pad:A', 'r', 92, 'b', 44),
      at('button', 'pad:B', 'r', 44, 'b', 92),
      at('button', 'pad:X', 'r', 140, 'b', 92),
      at('button', 'pad:Y', 'r', 92, 'b', 140),
      at('stick', 'right', 'r', 92, 'b', 226, { s: 0.88 }),
      at('wide', 'pad:RB', 'r', 46, 'b', 304),
      at('wide', 'pad:RT', 'r', 116, 'b', 304),
      at('button', 'pad:R3', 'r', 174, 'b', 158, { s: 0.7 }),
      at('button', 'pad:BACK', 'c', -46, 'b', 350, { s: 0.7 }),
      at('button', 'pad:GUIDE', 'c', 0, 'b', 350, { s: 0.7 }),
      at('button', 'pad:START', 'c', 46, 'b', 350, { s: 0.7 }),
    ],
    classic: [
      at('dpad', 'hat', 'l', 100, 'b', 120, { s: 1.25 }),
      at('button', 'pad:A', 'r', 100, 'b', 56, { s: 1.1 }),
      at('button', 'pad:B', 'r', 46, 'b', 110, { s: 1.1 }),
      at('button', 'pad:X', 'r', 154, 'b', 110, { s: 1.1 }),
      at('button', 'pad:Y', 'r', 100, 'b', 164, { s: 1.1 }),
      at('wide', 'pad:LB', 'l', 60, 'b', 236, { s: 1.2 }),
      at('wide', 'pad:RB', 'r', 60, 'b', 236, { s: 1.2 }),
      at('wide', 'pad:BACK', 'c', -32, 'b', 26, { s: 0.8 }),
      at('wide', 'pad:START', 'c', 32, 'b', 26, { s: 0.8 }),
    ],
    racing: [
      at('stick', 'left', 'l', 100, 'b', 105, { s: 1.15 }),
      at('wide', 'pad:RT', 'r', 60, 'b', 60, { s: 1.5 }),
      at('wide', 'pad:LT', 'r', 160, 'b', 60, { s: 1.5 }),
      at('button', 'pad:A', 'r', 44, 'b', 130),
      at('button', 'pad:X', 'r', 100, 'b', 130),
      at('button', 'pad:B', 'r', 156, 'b', 130),
      at('button', 'pad:Y', 'r', 100, 'b', 188),
      at('wide', 'pad:LB', 'l', 46, 'b', 240),
      at('wide', 'pad:RB', 'r', 46, 'b', 240),
      at('button', 'pad:BACK', 'c', -26, 'b', 240, { s: 0.7 }),
      at('button', 'pad:START', 'c', 26, 'b', 240, { s: 0.7 }),
    ],
  },
  keys: {
    wasd: [
      at('stick', 'wasd', 'l', 95, 'b', 92),
      at('wide', 'key:ShiftLeft', 'l', 46, 'b', 190),
      at('wide', 'key:ControlLeft', 'l', 116, 'b', 190),
      at('wide', 'key:Escape', 'l', 46, 'b', 240),
      at('wide', 'key:Tab', 'l', 116, 'b', 240),
      at('button', 'mouse:0', 'r', 46, 'b', 52, { s: 1.15 }),
      at('button', 'mouse:2', 'r', 112, 'b', 44),
      at('button', 'key:Space', 'r', 46, 'b', 116),
      at('button', 'key:KeyE', 'r', 106, 'b', 104),
      at('button', 'key:KeyR', 'r', 164, 'b', 72),
      at('look', 'mouse', 'r', 98, 'b', 214),
    ],
    arrows: [
      at('dpad', 'arrows', 'l', 95, 'b', 100, { s: 1.15 }),
      at('wide', 'key:Escape', 'l', 46, 'b', 200),
      at('wide', 'key:Enter', 'l', 116, 'b', 200),
      at('button', 'key:Space', 'r', 46, 'b', 56, { s: 1.15 }),
      at('button', 'key:KeyX', 'r', 110, 'b', 52),
      at('button', 'key:KeyZ', 'r', 168, 'b', 52),
      at('button', 'key:KeyC', 'r', 46, 'b', 122),
      at('wide', 'key:ShiftLeft', 'r', 114, 'b', 108),
      at('wide', 'key:ControlLeft', 'r', 114, 'b', 152),
    ],
    // RetroArch's own keyboard defaults, placed like the buttons they stand for.
    retroarch: [
      at('dpad', 'arrows', 'l', 100, 'b', 120, { s: 1.25 }),
      at('button', 'key:KeyZ', 'r', 100, 'b', 56, { s: 1.1 }),
      at('button', 'key:KeyX', 'r', 46, 'b', 110, { s: 1.1 }),
      at('button', 'key:KeyA', 'r', 154, 'b', 110, { s: 1.1 }),
      at('button', 'key:KeyS', 'r', 100, 'b', 164, { s: 1.1 }),
      at('wide', 'key:KeyQ', 'l', 60, 'b', 236, { s: 1.2 }),
      at('wide', 'key:KeyW', 'r', 60, 'b', 236, { s: 1.2 }),
      at('wide', 'key:ShiftRight', 'c', -32, 'b', 26, { s: 0.8 }),
      at('wide', 'key:Enter', 'c', 32, 'b', 26, { s: 0.8 }),
      at('wide', 'key:F1', 'c', 0, 'b', 236, { s: 0.8 }),
    ],
    driving: [
      at('button', 'key:ArrowLeft', 'l', 56, 'b', 70, { s: 1.5 }),
      at('button', 'key:ArrowRight', 'l', 144, 'b', 70, { s: 1.5 }),
      at('button', 'key:ArrowUp', 'r', 56, 'b', 82, { s: 1.6 }),
      at('button', 'key:ArrowDown', 'r', 146, 'b', 62, { s: 1.4 }),
      at('button', 'key:Space', 'r', 50, 'b', 164),
      at('wide', 'key:ShiftLeft', 'r', 130, 'b', 128),
      at('button', 'key:KeyC', 'r', 114, 'b', 182),
      at('wide', 'key:Escape', 'l', 46, 'b', 146),
      at('button', 'key:KeyR', 'l', 116, 'b', 146),
    ],
  },
};
const MAX_LAYOUTS = 40;
const MAX_NAME = 30;

const clamp = (n, lo, hi) => Math.max(lo, Math.min(hi, n));

export const labelOf = (act) => LABELS.get(act) ?? '';

/* Which of up, down, left, right a thumb at (x, y) means; eight ways, y grows downwards. */
export function directions(x, y, dead = 0.3) {
  const len = Math.hypot(x, y);
  if (len < dead) return [false, false, false, false];
  const slant = 0.383 * len; // sin 22.5°
  return [y < -slant, y > slant, x < -slant, x > slant];
}

export function cleanLayout(list, fallback) {
  if (!Array.isArray(list)) return fallback.map((c) => ({ ...c }));
  const known = new Set(directionNames().map(([id]) => id));
  return list.slice(0, 60).filter((c) => {
    if (!c || !SIZES[c.type] || ![c.x, c.y, c.s].every(Number.isFinite)) return false;
    if (!'lcr'.includes(c.ax) || !'tb'.includes(c.ay) || !c.ax || !c.ay) return false;
    return c.type === 'button' || c.type === 'wide' ? LABELS.has(c.act) : known.has(c.act);
  }).map((c) => ({ ...c, s: clamp(c.s, 0.5, 2.5) }));
}

const copyOf = (controls) => controls.map((c) => ({ ...c }));
const presetControls = (kind, preset) => copyOf(PRESETS[kind][preset] || []);
export const cleanName = (name) => (typeof name === 'string' ? name.replace(/\s+/g, ' ').trim().slice(0, MAX_NAME).trim() : '');

/* The saved layouts of each kind, as { name, own, preset, controls }. A layout without a name shows
 * the translated name of its preset, or "My layout" when own. Earlier versions kept a single list of
 * controls per kind; if it was changed, it stays the chosen one. */
export function loadLayouts(saved) {
  const out = { pad: null, keys: null, current: {} };
  for (const kind of ['pad', 'keys']) {
    const list = Array.isArray(saved?.layouts?.[kind]) ? saved.layouts[kind] : [];
    out[kind] = list.filter((l) => Array.isArray(l?.controls)).slice(0, MAX_LAYOUTS).map((l) => ({
      name: cleanName(l.name),
      own: Boolean(l.own),
      preset: Object.hasOwn(PRESETS[kind], l.preset) ? l.preset : 'blank',
      controls: cleanLayout(l.controls, []),
    }));
    if (!out[kind].length) {
      out[kind] = Object.keys(PRESETS[kind]).map((preset) => ({ name: '', own: false, preset, controls: presetControls(kind, preset) }));
      const [first] = out[kind];
      const before = cleanLayout(saved?.[kind], first.controls);
      if (JSON.stringify(before) !== JSON.stringify(first.controls)) {
        out[kind].unshift({ name: '', own: true, preset: first.preset, controls: before });
      }
    }
    const index = saved?.current?.[kind];
    out.current[kind] = Number.isInteger(index) && index >= 0 && index < out[kind].length ? index : 0;
  }
  return out;
}

const nameOf = (l) => l.name || t(l.own ? 'layout.mine' : 'layout.' + l.preset);

function el(tag, css, text) {
  const node = document.createElement(tag);
  if (css) node.className = css;
  if (text) node.textContent = text;
  return node;
}

/* For a button that throws work away: the first tap asks, the second within 3 seconds does it. */
export function askTwice(button, run) {
  const text = button.textContent;
  let timer = 0;
  button.onclick = () => {
    if (timer) {
      clearTimeout(timer);
      timer = 0;
      button.textContent = text;
      run();
      return;
    }
    button.textContent = t('ctl.sure');
    timer = setTimeout(() => {
      timer = 0;
      button.textContent = text;
    }, 3000);
  };
}

export function installTouchControls({ touchViewer, layer, input, gamepads, getHost, keyBar }) {
  const saved = (() => {
    try {
      return JSON.parse(localStorage.getItem(STORE)) || {};
    } catch {
      return {};
    }
  })();
  const layouts = loadLayouts(saved);
  const chosen = () => layouts[mode][layouts.current[mode]];
  let mode = ['pad', 'keys'].includes(saved.mode) ? saved.mode : 'off';
  let look = ['faint', 'normal', 'strong'].includes(saved.look) ? saved.look : 'normal';
  let editing = false;
  let selected = null;
  let scale = 1;
  const nodes = new Map();
  const holds = new Map(); // action -> how many controls hold it
  const analog = new Map(); // control -> [stick, x, y]
  const releases = new Set(); // resets the look of a control that is held
  const wheels = new Map();
  let mouseTilt = null;
  let mouseRaf = 0;

  function save() {
    try {
      localStorage.setItem(STORE, JSON.stringify({
        mode, look, current: layouts.current, layouts: { pad: layouts.pad, keys: layouts.keys },
      }));
    } catch {}
  }

  const usesPad = () =>
    mode === 'pad' ||
    (mode === 'keys' && chosen().controls.some((c) => c.act.startsWith('pad:') || ['left', 'right', 'hat'].includes(c.act)));

  function sendPad() {
    if (!usesPad() || editing) {
      gamepads.setVirtual(null);
      return;
    }
    const pad = neutralPad();
    for (const act of holds.keys()) {
      if (!act.startsWith('pad:')) continue;
      const name = act.slice(4);
      if (name === 'LT') pad.lt = 1;
      else if (name === 'RT') pad.rt = 1;
      else pad.buttons |= PAD_BITS[name];
    }
    for (const [side, x, y] of analog.values()) {
      if (side === 'left') [pad.lx, pad.ly] = [x, y];
      else [pad.rx, pad.ry] = [x, y];
    }
    gamepads.setVirtual(pad);
  }

  function apply(act, down) {
    const [kind, name] = act.split(':');
    if (kind === 'key') input.holdKey(name, down);
    else if (kind === 'mouse') input.holdButton(Number(name), down);
    else if (kind === 'pad') sendPad();
    else if (kind === 'wheel') {
      clearInterval(wheels.get(act));
      wheels.delete(act);
      if (!down) return;
      const turn = () => input.scroll(0, Number(name) * WHEEL_STEP);
      turn();
      wheels.set(act, setInterval(turn, 110));
    }
  }

  function hold(act, down) {
    const count = holds.get(act) || 0;
    if (down) {
      holds.set(act, count + 1);
      if (!count) apply(act, true);
    } else if (count > 1) {
      holds.set(act, count - 1);
    } else if (count === 1) {
      holds.delete(act);
      apply(act, false);
    }
  }

  function turnMouse(now) {
    mouseRaf = 0;
    if (!mouseTilt) return;
    const dt = Math.min(0.05, (now - (mouseTilt.last || now)) / 1000);
    mouseTilt.last = now;
    const { x, y } = mouseTilt;
    const push = Math.hypot(x, y) ** 0.7 * STICK_MOUSE_SPEED * dt;
    if (x || y) input.moveRelative(x * push, y * push);
    mouseRaf = requestAnimationFrame(turnMouse);
  }

  /* A stick or D-pad pushed to (x, y), each -1 to 1; null when let go. */
  function steer(c, to) {
    const [x, y] = to || [0, 0];
    if (DIRECTIONS[c.act]) {
      const want = directions(x, y);
      const was = c.held || [false, false, false, false];
      c.held = want;
      DIRECTIONS[c.act].forEach((act, i) => {
        if (want[i] !== was[i]) hold(act, want[i]);
      });
      nodes.get(c)?.querySelectorAll('.tcArrow').forEach((a, i) => a.classList.toggle('on', want[i]));
    } else if (c.act === 'mouse') {
      mouseTilt = to ? { ...mouseTilt, x, y } : null;
      if (to && !mouseRaf) mouseRaf = requestAnimationFrame(turnMouse);
    } else {
      if (to) analog.set(c, [c.act, x, y]);
      else analog.delete(c);
      sendPad();
    }
  }

  /* tell: also send the releases. Not needed when the input side has just let go of everything. */
  function letGo(tell) {
    const held = [...holds.keys()];
    for (const reset of releases) reset();
    releases.clear();
    for (const id of wheels.values()) clearInterval(id);
    wheels.clear();
    holds.clear();
    analog.clear();
    mouseTilt = null;
    for (const c of nodes.keys()) c.held = null;
    if (tell) for (const act of held) if (/^(key|mouse):/.test(act)) apply(act, false);
    sendPad();
  }

  function wirePress(c, node) {
    let finger = null;
    let on = false;
    const reset = () => {
      on = false;
      finger = null;
      node.classList.remove('on');
    };
    const set = (down) => {
      if (on === down) return;
      on = down;
      node.classList.toggle('on', down);
      if (down) releases.add(reset);
      else releases.delete(reset);
      hold(c.act, down);
    };
    node.addEventListener('pointerdown', (e) => {
      if (editing || finger !== null) return;
      finger = e.pointerId;
      try { node.setPointerCapture(finger); } catch {}
      try { navigator.vibrate?.(8); } catch {}
      set(c.stay ? !on : true);
    });
    const up = (e) => {
      if (e.pointerId !== finger) return;
      finger = null;
      if (!c.stay) set(false);
    };
    node.addEventListener('pointerup', up);
    node.addEventListener('pointercancel', up);
    node.addEventListener('lostpointercapture', up);
  }

  function wireStick(c, node) {
    const knob = node.querySelector('.tcKnob');
    let finger = null;
    let box = null;
    const show = (x, y) => {
      if (knob) knob.style.transform = `translate(calc(-50% + ${x.toFixed(1)}px), calc(-50% + ${y.toFixed(1)}px))`;
    };
    const reset = () => {
      finger = null;
      node.classList.remove('on');
      show(0, 0);
      node.querySelectorAll('.tcArrow').forEach((a) => a.classList.remove('on'));
    };
    const follow = (e) => {
      const reach = box.width * (c.type === 'dpad' ? 0.42 : 0.36);
      let x = (e.clientX - box.left - box.width / 2) / reach;
      let y = (e.clientY - box.top - box.height / 2) / reach;
      const len = Math.hypot(x, y);
      if (len > 1) [x, y] = [x / len, y / len];
      show(x * reach, y * reach);
      steer(c, len < 0.08 ? [0, 0] : [x, y]);
    };
    node.addEventListener('pointerdown', (e) => {
      if (editing || finger !== null) return;
      finger = e.pointerId;
      box = node.getBoundingClientRect();
      try { node.setPointerCapture(finger); } catch {}
      node.classList.add('on');
      releases.add(reset);
      follow(e);
    });
    node.addEventListener('pointermove', (e) => {
      if (e.pointerId === finger) follow(e);
    });
    const up = (e) => {
      if (e.pointerId !== finger) return;
      releases.delete(reset);
      reset();
      steer(c, null);
    };
    node.addEventListener('pointerup', up);
    node.addEventListener('pointercancel', up);
    node.addEventListener('lostpointercapture', up);
  }

  function wireLook(c, node) {
    let finger = null;
    let last = null;
    node.addEventListener('pointerdown', (e) => {
      if (editing || finger !== null) return;
      finger = e.pointerId;
      last = [e.clientX, e.clientY];
      try { node.setPointerCapture(finger); } catch {}
      node.classList.add('on');
    });
    node.addEventListener('pointermove', (e) => {
      if (e.pointerId !== finger) return;
      input.moveRelative((e.clientX - last[0]) * LOOK_GAIN, (e.clientY - last[1]) * LOOK_GAIN);
      last = [e.clientX, e.clientY];
    });
    const up = (e) => {
      if (e.pointerId !== finger) return;
      finger = null;
      node.classList.remove('on');
    };
    node.addEventListener('pointerup', up);
    node.addEventListener('pointercancel', up);
    node.addEventListener('lostpointercapture', up);
  }

  function place(c, node = nodes.get(c)) {
    const [w, h] = SIZES[c.type];
    const st = node.style;
    st.width = w * c.s * scale + 'px';
    st.height = h * c.s * scale + 'px';
    st.fontSize = clamp((c.type === 'wide' ? 14 : 16) * c.s * scale, 9, 30) + 'px';
    const W = layer.clientWidth;
    const H = layer.clientHeight;
    const x = c.ax === 'l' ? c.x * scale : c.ax === 'r' ? W - c.x * scale : W / 2 + c.x * scale;
    const y = c.ay === 't' ? c.y * scale : H - c.y * scale;
    st.left = clamp(x, 14, Math.max(14, W - 14)) + 'px';
    st.top = clamp(y, 14, Math.max(14, H - 14)) + 'px';
  }

  /* Remember a dropped control by its nearest edges. */
  function dropAt(c, x, y) {
    const W = layer.clientWidth;
    const H = layer.clientHeight;
    x = clamp(x, 14, W - 14);
    y = clamp(y, 14, H - 14);
    c.ax = Math.abs(x - W / 2) < W * 0.12 ? 'c' : x < W / 2 ? 'l' : 'r';
    c.ay = y < H * 0.3 ? 't' : 'b';
    c.x = (c.ax === 'l' ? x : c.ax === 'r' ? W - x : x - W / 2) / scale;
    c.y = (c.ay === 't' ? y : H - y) / scale;
    place(c);
  }

  function wireEdit(c, node) {
    let drag = null;
    node.addEventListener('pointerdown', (e) => {
      if (!editing || drag) return;
      const r = node.getBoundingClientRect();
      drag = { id: e.pointerId, dx: r.left + r.width / 2 - e.clientX, dy: r.top + r.height / 2 - e.clientY, x: e.clientX, y: e.clientY, moved: false };
      try { node.setPointerCapture(e.pointerId); } catch {}
      select(c);
    });
    node.addEventListener('pointermove', (e) => {
      if (!drag || e.pointerId !== drag.id) return;
      if (!drag.moved && Math.hypot(e.clientX - drag.x, e.clientY - drag.y) < 6) return;
      drag.moved = true;
      const o = layer.getBoundingClientRect();
      dropAt(c, e.clientX + drag.dx - o.left, e.clientY + drag.dy - o.top);
    });
    const up = (e) => {
      if (!drag || e.pointerId !== drag.id) return;
      if (drag.moved) save();
      drag = null;
    };
    node.addEventListener('pointerup', up);
    node.addEventListener('pointercancel', up);
  }

  function build(c) {
    const node = el('div', `tc tc-${c.type}`);
    if (c.type === 'button' || c.type === 'wide') {
      node.append(el('span', 'tcLabel', labelOf(c.act)));
      node.dataset.act = c.act;
      if (c.stay) node.classList.add('stay');
      wirePress(c, node);
    } else if (c.type === 'look') {
      node.append(el('span', 'tcLabel', t('ctl.look')));
      wireLook(c, node);
    } else {
      if (c.type === 'dpad') for (const d of ['up', 'down', 'left', 'right']) node.append(el('i', 'tcArrow ' + d));
      else node.append(el('i', 'tcKnob'));
      if (editing) node.append(el('span', 'tcLabel', directionNames().find(([id]) => id === c.act)?.[1]));
      wireStick(c, node);
    }
    if (c === selected) node.classList.add('selected');
    wireEdit(c, node);
    return node;
  }

  function render() {
    letGo(true);
    nodes.clear();
    layer.querySelectorAll('.tc').forEach((n) => n.remove());
    const typing = keyBar && !keyBar.hidden;
    layer.hidden = !touchViewer || mode === 'off' || (typing && !editing);
    layer.dataset.look = look;
    layer.classList.toggle('editing', editing);
    if (layer.hidden) {
      gamepads.setVirtual(null);
      return;
    }
    scale = clamp(Math.min(layer.clientWidth, layer.clientHeight) / 400, 0.6, 1.25);
    for (const c of chosen().controls) {
      const node = build(c);
      nodes.set(c, node);
      layer.append(node);
      place(c, node);
    }
    sendPad();
  }

  // ---- editor ----

  const bar = el('div', 'tcBar');
  bar.setAttribute('role', 'toolbar');
  bar.hidden = true;
  layer.append(bar);

  function select(c) {
    if (selected === c) return;
    nodes.get(selected)?.classList.remove('selected');
    selected = c;
    nodes.get(c)?.classList.add('selected');
    renderBar();
  }

  function options(select, list, value) {
    for (const [id, name] of list) select.append(new Option(PAD_NAMES[id] || name, id, false, id === value));
  }

  function change(patch) {
    Object.assign(selected, patch);
    save();
    const node = build(selected);
    nodes.get(selected).replaceWith(node);
    nodes.set(selected, node);
    place(selected, node);
    renderBar();
  }

  function renderBar() {
    bar.replaceChildren();
    const button = (text, label, run, css) => {
      const b = el('button', css, text);
      b.type = 'button';
      b.setAttribute('aria-label', label);
      b.onclick = run;
      bar.append(b);
      return b;
    };
    if (selected) {
      const c = selected;
      const press = c.type === 'button' || c.type === 'wide';
      const type = el('select');
      type.setAttribute('aria-label', t('ctl.type'));
      options(type, [['button', t('ctl.button')], ['wide', t('ctl.wide')], ['dpad', t('ctl.dpad')], ['stick', t('ctl.stick')], ['look', t('ctl.look')]], c.type);
      type.onchange = () => {
        const next = type.value;
        const nextPress = next === 'button' || next === 'wide';
        const act = next === 'look' ? 'mouse' : nextPress === press && c.type !== 'look' ? c.act : nextPress ? 'key:Space' : 'wasd';
        change({ type: next, act, stay: nextPress ? c.stay : undefined });
      };
      bar.append(type);
      if (c.type !== 'look') {
        const act = el('select');
        act.setAttribute('aria-label', t('ctl.does'));
        if (press) {
          for (const [title, list] of [[t('ctl.keyboard'), KEYS], [t('toolbar.mouse'), MOUSE], [t('toolbar.gamepad'), PAD]]) {
            const group = el('optgroup');
            group.label = title;
            options(group, list, c.act);
            act.append(group);
          }
        } else {
          options(act, directionNames(), c.act);
        }
        act.onchange = () => change({ act: act.value });
        bar.append(act);
      }
      button('−', t('ctl.smaller'), () => change({ s: clamp(c.s - 0.1, 0.5, 2.5) }));
      button('+', t('ctl.larger'), () => change({ s: clamp(c.s + 0.1, 0.5, 2.5) }));
      if (press) button(t('ctl.stay'), t('ctl.stay'), () => change({ stay: !c.stay })).setAttribute('aria-pressed', String(Boolean(c.stay)));
      button(t('ctl.delete'), t('ctl.delete'), () => {
        chosen().controls = chosen().controls.filter((other) => other !== c);
        selected = null;
        save();
        render();
        renderBar();
      }, 'danger');
    } else {
      const hint = el('span', 'tcHint');
      hint.append(el('b', '', nameOf(chosen())), ' ' + t('ctl.hint'));
      bar.append(hint);
      if (chosen().preset !== 'blank') {
        askTwice(button(t('ctl.reset'), t('ctl.reset')), () => {
          chosen().controls = presetControls(mode, chosen().preset);
          save();
          render();
          renderBar();
        });
      }
    }
    button(t('ctl.add'), t('ctl.add'), () => {
      const c = at('button', mode === 'pad' ? 'pad:A' : 'key:Space', 'c', 0, 'b', layer.clientHeight / 2 / scale);
      chosen().controls.push(c);
      selected = c;
      save();
      render();
      renderBar();
    });
    button(t('ctl.done'), t('ctl.done'), () => edit(false), 'primary');
  }

  function edit(on) {
    editing = Boolean(on) && mode !== 'off' && touchViewer;
    selected = null;
    bar.hidden = !editing;
    render();
    if (editing) renderBar();
  }

  if (touchViewer) {
    // Keeps the taps from moving the focus, scrolling the page or zooming it.
    layer.addEventListener('touchstart', (e) => {
      if (!bar.contains(e.target) && e.cancelable) e.preventDefault();
    }, { passive: false });
    layer.addEventListener('contextmenu', (e) => e.preventDefault());
    window.addEventListener('resize', () => {
      if (!layer.hidden) render();
    });
    if (keyBar) new MutationObserver(render).observe(keyBar, { attributes: true, attributeFilter: ['hidden'] });
    input.onReleaseAll = () => letGo(false);
    render();
  }

  return {
    refresh: render,
    edit,
    needsHost: () => usesPad() && getHost()?.gamepads === false,
    get mode() {
      return mode;
    },
    /* The layouts of the kind on screen: all of these need a mode other than 'off'. */
    get names() {
      return layouts[mode].map(nameOf);
    },
    get current() {
      return layouts.current[mode];
    },
    get full() {
      return layouts[mode].length >= MAX_LAYOUTS;
    },
    get presets() {
      return [...Object.keys(PRESETS[mode]), 'blank'].map((id) => [id, t('layout.' + id)]);
    },
    use(index) {
      if (!layouts[mode][index]) return;
      layouts.current[mode] = index;
      save();
      edit(false);
    },
    /* from: a preset, or 'copy' for the layout in use. */
    create(name, from) {
      if (this.full) return;
      const source = chosen();
      layouts[mode].push(from === 'copy'
        ? { name: cleanName(name), own: true, preset: source.preset, controls: copyOf(source.controls) }
        : { name: cleanName(name), own: true, preset: from, controls: presetControls(mode, from) });
      this.use(layouts[mode].length - 1);
    },
    rename(name) {
      chosen().name = cleanName(name);
      save();
    },
    remove() {
      if (layouts[mode].length < 2) return;
      layouts[mode].splice(layouts.current[mode], 1);
      this.use(Math.max(0, layouts.current[mode] - 1));
    },
    setMode(next) {
      letGo(true);
      mode = ['pad', 'keys'].includes(next) ? next : 'off';
      save();
      edit(false);
    },
    get look() {
      return look;
    },
    setLook(next) {
      look = next;
      layer.dataset.look = look;
      save();
    },
  };
}
