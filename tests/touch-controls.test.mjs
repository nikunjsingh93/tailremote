import assert from 'node:assert/strict';
import test from 'node:test';
import { cleanName, loadLayouts } from '../web/touch-controls.js';

const again = (state) => JSON.parse(JSON.stringify({ current: state.current, layouts: { pad: state.pad, keys: state.keys } }));

test('a new browser gets every ready-made layout', () => {
  const s = loadLayouts({});
  assert.deepEqual(s.pad.map((l) => l.preset), ['full', 'classic', 'racing']);
  assert.deepEqual(s.keys.map((l) => l.preset), ['wasd', 'arrows', 'retroarch', 'driving']);
  assert.deepEqual(s.current, { pad: 0, keys: 0 });
  for (const l of [...s.pad, ...s.keys]) assert.ok(l.controls.length > 5);
  assert.deepEqual(loadLayouts(again(s)), s, 'every ready-made control survives being saved');
});

test('the single layout of an earlier version is kept', () => {
  const plain = loadLayouts({});
  const changed = JSON.parse(JSON.stringify(plain.keys[0].controls));
  changed[0].x = 140;
  const s = loadLayouts({ mode: 'keys', pad: plain.pad[0].controls, keys: changed });
  assert.equal(s.pad.length, 3, 'an unchanged one is not listed twice');
  assert.equal(s.keys.length, 5);
  assert.equal(s.keys[0].own, true);
  assert.deepEqual(s.keys[0].controls, changed);
  assert.equal(s.current.keys, 0);
  assert.notEqual(s.keys[1].controls[0].x, 140);
});

test('layouts are separate copies', () => {
  const a = loadLayouts({});
  a.keys[0].controls[0].x = 1;
  assert.notEqual(loadLayouts({}).keys[0].controls[0].x, 1);
});

test('damaged storage does no harm', () => {
  for (const bad of [null, 5, { layouts: 7 }, { layouts: { pad: [null, 3, { controls: 'x' }] }, current: { pad: 99, keys: -1 } }]) {
    const s = loadLayouts(bad);
    assert.equal(s.pad.length, 3);
    assert.deepEqual(s.current, { pad: 0, keys: 0 });
  }
  const s = loadLayouts({ layouts: { keys: [{ name: 9, preset: 'constructor', controls: [{ type: 'button' }] }] } });
  assert.deepEqual(s.keys, [{ name: '', own: false, preset: 'blank', controls: [] }]);
});

test('names', () => {
  assert.equal(cleanName('  My \n game '), 'My game');
  assert.equal(cleanName('x'.repeat(50)).length, 30);
  assert.equal(cleanName(undefined), '');
});
