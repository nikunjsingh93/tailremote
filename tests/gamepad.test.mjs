import assert from 'node:assert/strict';
import test from 'node:test';
import { PAD_BITS, mergePads, neutralPad, packPad, padSender, readGamepad } from '../web/gamepad.js';
import { decodeHostMessage } from '../web/input-sender.js';

const button = (value = 0) => ({ pressed: value > 0.1, value });
const pad = (over = {}) => ({ ...neutralPad(), ...over });

test('the bytes are what the host expects', () => {
  // The same bytes are checked in linux/tests/test_host_media_wire.c.
  const bytes = packPad(2, pad({ buttons: PAD_BITS.A | PAD_BITS.UP | PAD_BITS.GUIDE, lt: 128 / 255, rt: 1, lx: 1, ly: -1, rx: 0.5 }), 0x1234);
  assert.deepEqual([...bytes], [0x0b, 2, 1, 0x34, 0x12, 0x01, 0x44, 128, 255, 0xff, 0x7f, 0x01, 0x80, 0x00, 0x40, 0, 0]);
  assert.deepEqual([...packPad(1, null, 7)], [0x0b, 1, 0, 7, 0, ...Array(12).fill(0)]);
});

test('a standard controller', () => {
  const buttons = Array.from({ length: 17 }, () => button());
  buttons[0] = button(1); buttons[6] = button(0.5); buttons[9] = button(1); buttons[15] = button(1); buttons[16] = button(1);
  assert.deepEqual(readGamepad({ mapping: 'standard', buttons, axes: [0.25, -1, 2, NaN] }),
    pad({ buttons: PAD_BITS.A | PAD_BITS.START | PAD_BITS.RIGHT | PAD_BITS.GUIDE, lt: 0.5, lx: 0.25, ly: -1, rx: 1 }));
});

test('a controller in plain Linux order', () => {
  const buttons = Array.from({ length: 11 }, () => button());
  buttons[7] = button(1);
  assert.deepEqual(readGamepad({ mapping: '', buttons, axes: [0, 0.5, -1, 0, -0.5, 1, 0, -1] }),
    pad({ buttons: PAD_BITS.START | PAD_BITS.UP, ly: 0.5, ry: -0.5, rt: 1 }));
});

test('screen and real controller together', () => {
  assert.equal(mergePads(null, null), null);
  assert.deepEqual(mergePads(pad({ buttons: 1, lx: 0.1, lt: 1 }), pad({ buttons: 2, lx: -0.9 })), pad({ buttons: 3, lx: -0.9, lt: 1 }));
});

test('buttons are sent reliably, stick movement quickly and then once more for safety', () => {
  const s = padSender(0);
  const out = [];
  let ok = true;
  const go = (p, now) => s.update(p, now, (bytes, reliable) => { if (ok) out.push([bytes[2], bytes[5], reliable, bytes[3]]); return ok; });
  go(null, 0);
  assert.equal(out.length, 0);
  go(pad(), 0);
  go(pad(), 4);
  assert.deepEqual(out.splice(0), [[1, 0, true, 1]]);
  go(pad({ lx: 0.5 }), 200);
  go(pad({ lx: 0.5 }), 230);
  go(pad({ lx: 0.5 }), 261);
  go(pad({ lx: 0.5 }), 400);
  assert.deepEqual(out.splice(0), [[1, 0, false, 2], [1, 0, true, 3]]);
  ok = false;
  go(pad({ lx: 0.5, buttons: 1 }), 410);
  ok = true;
  go(pad({ lx: 0.5, buttons: 1 }), 414);
  go(pad({ lx: 0.6, buttons: 1 }), 418);
  go(pad({ lx: 0.6, buttons: 1 }), 900);
  go(pad({ lx: 0.6, buttons: 1 }), 919);
  go(pad(), 1000);
  go(pad(), 9000);
  go(null, 9100);
  go(null, 9104);
  assert.deepEqual(out.splice(0), [[1, 1, true, 4], [1, 1, true, 5], [1, 1, true, 6], [1, 0, true, 7], [0, 0, true, 8]]);
});

test('rumble from the host', () => {
  assert.deepEqual(decodeHostMessage(new Uint8Array([0x17, 1, 200, 10, 2, 1]).buffer), { type: 'gamepad-rumble', slot: 1, strong: 200, weak: 10, ms: 258 });
  assert.equal(decodeHostMessage(new Uint8Array([0x17, 1]).buffer), null);
});
