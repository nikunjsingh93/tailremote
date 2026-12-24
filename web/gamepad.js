import { t } from './i18n.js';

export const PAD_BITS = {
  A: 1 << 0, B: 1 << 1, X: 1 << 2, Y: 1 << 3, LB: 1 << 4, RB: 1 << 5, BACK: 1 << 6, START: 1 << 7,
  L3: 1 << 8, R3: 1 << 9, UP: 1 << 10, DOWN: 1 << 11, LEFT: 1 << 12, RIGHT: 1 << 13, GUIDE: 1 << 14,
};
// Where each button sits in the browser's "standard" layout; 6 and 7 are the triggers.
const STANDARD = ['A', 'B', 'X', 'Y', 'LB', 'RB', null, null, 'BACK', 'START', 'L3', 'R3', 'UP', 'DOWN', 'LEFT', 'RIGHT', 'GUIDE'];
const SLOTS = 4;
const TICK_MS = 4;
const SETTLE_MS = 60;
const AFTER_BUTTON_MS = 100;
const STILL_HELD_MS = 500; // the host lets go of everything when it hears nothing for 2 s
const MAX_RUMBLE_MS = 5000;
const FOREVER = 65535;

const unit = (n) => Math.max(-1, Math.min(1, Number(n) || 0));
const trigger = (n) => Math.max(0, Math.min(1, Number(n) || 0));

export const neutralPad = () => ({ buttons: 0, lt: 0, rt: 0, lx: 0, ly: 0, rx: 0, ry: 0 });

export function readGamepad(gamepad) {
  const pad = neutralPad();
  const { buttons, axes } = gamepad;
  const down = (i) => Boolean(buttons[i]?.pressed);
  if (gamepad.mapping !== 'standard' && axes.length >= 8 && buttons.length <= 11) {
    // Plain Linux order: triggers are axes that rest at -1 and the D-pad is the last two axes.
    ['A', 'B', 'X', 'Y', 'LB', 'RB', 'BACK', 'START', 'GUIDE', 'L3', 'R3'].forEach((name, i) => {
      if (down(i)) pad.buttons |= PAD_BITS[name];
    });
    if (axes[6] < -0.5) pad.buttons |= PAD_BITS.LEFT;
    if (axes[6] > 0.5) pad.buttons |= PAD_BITS.RIGHT;
    if (axes[7] < -0.5) pad.buttons |= PAD_BITS.UP;
    if (axes[7] > 0.5) pad.buttons |= PAD_BITS.DOWN;
    return { ...pad, lx: unit(axes[0]), ly: unit(axes[1]), rx: unit(axes[3]), ry: unit(axes[4]), lt: trigger((axes[2] + 1) / 2), rt: trigger((axes[5] + 1) / 2) };
  }
  STANDARD.forEach((name, i) => {
    if (name && down(i)) pad.buttons |= PAD_BITS[name];
  });
  const pull = (i) => trigger(buttons[i]?.value || (down(i) ? 1 : 0));
  return { ...pad, lt: pull(6), rt: pull(7), lx: unit(axes[0]), ly: unit(axes[1]), rx: unit(axes[2]), ry: unit(axes[3]) };
}

export function mergePads(a, b) {
  if (!a || !b) return a || b || null;
  const far = (x, y) => (Math.abs(y) > Math.abs(x) ? y : x);
  return {
    buttons: a.buttons | b.buttons,
    lt: Math.max(a.lt, b.lt),
    rt: Math.max(a.rt, b.rt),
    lx: far(a.lx, b.lx),
    ly: far(a.ly, b.ly),
    rx: far(a.rx, b.rx),
    ry: far(a.ry, b.ry),
  };
}

export function packPad(slot, pad, seq) {
  const bytes = new Uint8Array(17);
  const view = new DataView(bytes.buffer);
  bytes[0] = 0x0b;
  bytes[1] = slot;
  bytes[2] = pad ? 1 : 0;
  view.setUint16(3, seq, true);
  if (!pad) return bytes;
  view.setUint16(5, pad.buttons, true);
  bytes[7] = Math.round(pad.lt * 255);
  bytes[8] = Math.round(pad.rt * 255);
  [pad.lx, pad.ly, pad.rx, pad.ry].forEach((n, i) => view.setInt16(9 + i * 2, Math.round(n * 32767), true));
  return bytes;
}

/* Decides what to send for one controller. Buttons go over the reliable channel; stick movement may
 * use the quick one, where a lost message does not hold up the next, followed by one reliable copy. */
export function padSender(slot) {
  let seq = 0;
  let sent; // undefined: the host knows nothing of this slot
  let buttonsAt = -Infinity;
  let settleAt = 0;
  let sentAt = 0;
  const same = (a, b) => a.length === b.length && a.every((n, i) => i === 3 || i === 4 || n === b[i]);
  return {
    forget() {
      seq = 0;
      sent = undefined;
      buttonsAt = -Infinity;
      settleAt = 0;
    },
    update(pad, now, send) {
      if (!pad && !sent) return;
      const next = packPad(slot, pad, (seq + 1) & 0xffff);
      const changed = !sent || !same(sent, next);
      const atRest = next.every((n, i) => i < 5 || n === 0);
      if (!changed && !(settleAt && now >= settleAt) && (atRest || now - sentAt < STILL_HELD_MS)) return;
      const buttons = !sent || sent[2] !== next[2] || sent[5] !== next[5] || sent[6] !== next[6];
      const rest = next.every((n, i) => i < 7 || n === 0);
      const reliable = buttons || rest || !changed || now - buttonsAt < AFTER_BUTTON_MS;
      if (!send(next, reliable)) return;
      seq = (seq + 1) & 0xffff;
      if (buttons) buttonsAt = now;
      settleAt = reliable ? 0 : now + SETTLE_MS;
      sentAt = now;
      sent = pad ? next : undefined;
    },
    get busy() {
      return Boolean(sent);
    },
  };
}

export function installGamepads({ getCurrent, getHost, showToast }) {
  const supported = typeof navigator.getGamepads === 'function';
  const senders = Array.from({ length: SLOTS }, (_, i) => padSender(i));
  const slotOf = new Map(); // browser's controller number -> our slot
  let enabled = true;
  try {
    enabled = localStorage.getItem('tailremote.controllers') !== '0';
  } catch {}
  let virtualPad = null;
  let lastSend = null;
  let timer = 0;
  const rumbles = Array.from({ length: SLOTS }, () => ({ timer: 0 }));

  function physical() {
    if (!supported) return [];
    try {
      return [...navigator.getGamepads()].filter((g) => g?.connected);
    } catch {
      return [];
    }
  }

  function assignSlots(pads) {
    for (const index of [...slotOf.keys()]) if (!pads.some((g) => g.index === index)) slotOf.delete(index);
    for (const g of pads) {
      if (slotOf.has(g.index)) continue;
      const taken = new Set(slotOf.values());
      const free = senders.findIndex((_, i) => !taken.has(i));
      if (free >= 0) slotOf.set(g.index, free);
    }
  }

  function tick() {
    clearTimeout(timer);
    timer = 0;
    const pads = enabled ? physical() : [];
    assignSlots(pads);
    const sendInput = getCurrent()?.sendInput;
    if (sendInput !== lastSend) {
      for (const s of senders) s.forget();
      lastSend = sendInput;
    }
    if (sendInput && getHost()?.gamepads) {
      // Like a keyboard, a controller only acts on the remote computer while this page has the focus.
      const focused = document.hasFocus() && !document.hidden;
      const now = performance.now();
      const wanted = Array(SLOTS).fill(null);
      for (const g of pads) {
        const slot = slotOf.get(g.index);
        if (slot != null) wanted[slot] = focused ? readGamepad(g) : neutralPad();
      }
      wanted[0] = mergePads(wanted[0], virtualPad);
      senders.forEach((s, i) => s.update(wanted[i], now, (bytes, reliable) => sendInput({ type: 'gamepad', bytes, reliable })));
    }
    if (pads.length || virtualPad || senders.some((s) => s.busy)) timer = setTimeout(tick, TICK_MS);
  }

  function vibrate(slot, strong, weak, ms) {
    const g = physical().find((pad) => slotOf.get(pad.index) === slot);
    const motor = g?.vibrationActuator;
    if (motor?.playEffect) {
      if (ms > 0) motor.playEffect('dual-rumble', { duration: ms, strongMagnitude: strong / 255, weakMagnitude: weak / 255 }).catch(() => {});
      else motor.reset?.().catch?.(() => {});
    } else if (!g && virtualPad && slot === 0) {
      try { navigator.vibrate?.(ms > 0 && Math.max(strong, weak) > 24 ? ms : 0); } catch {}
    }
  }

  function onRumble({ slot, strong, weak, ms }) {
    const r = rumbles[slot];
    if (!r) return;
    clearTimeout(r.timer);
    let left = strong || weak ? (ms === FOREVER ? Infinity : ms) : 0;
    const step = () => {
      const part = Math.min(MAX_RUMBLE_MS, left);
      vibrate(slot, strong, weak, part);
      left -= part;
      if (left > 0) r.timer = setTimeout(step, part - 40);
    };
    step();
  }

  const shortName = (g) => (g.id || '').replace(/\s*\((?:standard gamepad|vendor|stan)[^)]*\)?.*$/i, '').trim() || t('toolbar.gamepad');

  if (supported) {
    window.addEventListener('gamepadconnected', (e) => {
      if (enabled && getHost()?.gamepads !== undefined) {
        showToast?.(getHost().gamepads ? shortName(e.gamepad) : t('pad.hostBlocked'), getHost().gamepads ? 3000 : 7000);
      }
      if (!timer) tick();
    });
    window.addEventListener('gamepaddisconnected', tick);
  }
  window.addEventListener('blur', tick);
  document.addEventListener('visibilitychange', tick);

  return {
    supported,
    names: () => physical().map(shortName),
    onRumble,
    get enabled() {
      return enabled;
    },
    setEnabled(on) {
      enabled = Boolean(on);
      try {
        localStorage.setItem('tailremote.controllers', enabled ? '1' : '0');
      } catch {}
      tick();
    },
    /* The on-screen controller; null while it is switched off. */
    setVirtual(pad) {
      virtualPad = pad;
      tick();
    },
  };
}
