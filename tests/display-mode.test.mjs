import test from 'node:test';
import assert from 'node:assert/strict';
import { monitorSizeChoices } from '../web/display-mode.js';

const m = (width, height, refreshRate = 60) => ({ width, height, refreshRate });
const wide = { modes: [m(2560, 1600), m(2560, 1440), m(1920, 1200), m(1920, 1080), m(1280, 720), m(1024, 768)], custom: true, maxWidth: 3840, maxHeight: 2160 };
const panel = { ...wide, modes: [m(1920, 1200), m(1920, 1080), m(1280, 720)], maxWidth: 1920, maxHeight: 1200 };
const fixed = { modes: wide.modes, custom: false, maxWidth: 0, maxHeight: 0 };

test('a size the monitor has is used as it is', () => {
  const c = monitorSizeChoices(wide, m(2560, 1440));
  assert.deepEqual(c, { match: { width: 2560, height: 1440 }, shaped: [] });
});

test('an ultrawide gets its own shape', () => {
  const c = monitorSizeChoices(wide, m(3440, 1440));
  assert.deepEqual(c.match, { width: 3440, height: 1440 });
  assert.ok(c.shaped.length >= 3);
  for (const s of c.shaped) assert.ok(Math.abs(s.width / s.height - 3440 / 1440) < 0.03, JSON.stringify(s));
});

test('an ultrawide is shrunk to what a laptop panel can take', () => {
  const { match, shaped } = monitorSizeChoices(panel, m(3440, 1440));
  assert.equal(match.width, 1920);
  assert.ok(Math.abs(match.width / match.height - 3440 / 1440) < 0.03);
  for (const s of shaped) assert.ok(s.width <= 1920 && s.height <= 1200);
});

test('a phone held upright gets a readable wide desktop', () => {
  assert.deepEqual(monitorSizeChoices(wide, m(1080, 2400), true).match, { width: 1600, height: 720 });
  assert.deepEqual(monitorSizeChoices(wide, m(1080, 1920), true).match, { width: 1280, height: 720 });
});

test('without custom sizes the closest shape wins, then the closest size', () => {
  assert.deepEqual(monitorSizeChoices(fixed, m(3440, 1440)), { match: { width: 2560, height: 1440 }, shaped: [] });
  assert.deepEqual(monitorSizeChoices(fixed, m(1680, 1050)).match, { width: 1920, height: 1200 });
});

test('slow modes are not picked while smoother ones exist', () => {
  const slow = { ...fixed, modes: [m(3840, 2160, 30), m(1920, 1080)] };
  assert.deepEqual(monitorSizeChoices(slow, m(3840, 2160)).match, { width: 1920, height: 1080 });
});

test('nothing is offered without a list', () => {
  assert.deepEqual(monitorSizeChoices(null, m(1920, 1080)), { match: null, shaped: [] });
});
