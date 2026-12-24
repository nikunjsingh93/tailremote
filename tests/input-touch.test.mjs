import test from 'node:test';
import assert from 'node:assert/strict';

class FakeElement extends EventTarget {
  style = {};
  dataset = {};
  hidden = true;
  classList = { add() {}, remove() {}, toggle() {}, contains: () => false };
  focus() { this.focused = true; }
  blur() {}
  setAttribute() {}
}
globalThis.document = Object.assign(new FakeElement(), { getElementById: () => null, activeElement: null });
globalThis.window = Object.assign(new FakeElement(), { visualViewport: new FakeElement() });
globalThis.cancelAnimationFrame ??= () => {};
globalThis.requestAnimationFrame ??= () => 0;
const { installTouchInput } = await import('../web/input-touch.js');

const wait = (ms) => new Promise((r) => setTimeout(r, ms));

/** A 100 x 200 picture at the top left. Records what would be sent to the host. */
function setUp({ touchViewer, android, mode = 'direct' }) {
  const stage = new FakeElement();
  const sent = [];
  const state = { pos: null, buttons: 0, latched: new Set() };
  const noop = () => {};
  installTouchInput({
    stage,
    zoom: { frame: { left: 0, top: 0, width: 100, height: 200 }, viewport: { left: 0, top: 0, width: 100, height: 200 }, scale: 1, pan: noop },
    touchViewer,
    touchCursor: null,
    softKeyboard: new FakeElement(),
    mode: () => mode,
    state,
    modifiers: () => 0,
    pointAt: (x, y) => ({ x: x / 100, y: y / 200 }),
    pointer: (action) => sent.push(`${action} ${state.pos.x},${state.pos.y}`),
    commitTap: noop,
    send: (m) => sent.push(`${m.type} ${m.dx},${m.dy}`),
    transmit: noop,
    emitKey: noop,
    enqueue: (f) => f(),
    paste: noop,
    keyTap: noop,
    clearLatched: noop,
    consumeLatched: noop,
    releaseLatchedCodes: noop,
    onBeforePaste: noop,
    onRemoteClipboardAction: noop,
    touchHost: () => android,
    changePinch: (at, amount) => sent.push(`pinch ${amount}`),
    endPinch: () => sent.push('pinch end'),
  });
  const fire = (type, ...points) => {
    const touches = points.map(([clientX, clientY], identifier) => ({ identifier, clientX, clientY }));
    const e = Object.assign(new Event(type, { cancelable: true }), { touches, targetTouches: touches, changedTouches: touches });
    stage.dispatchEvent(e);
    return e;
  };
  return { stage, sent, fire };
}

for (const [name, touchViewer, mode] of [['a phone', true, 'direct'], ['a laptop with a touch screen', false, 'mouse']]) {
  test(`one finger on ${name} swipes on an Android host`, () => {
    const { sent, fire } = setUp({ touchViewer, android: true, mode });
    assert.equal(fire('touchstart', [50, 150]).defaultPrevented, true);
    fire('touchmove', [50, 100]);
    fire('touchmove', [50, 50]);
    fire('touchend');
    assert.deepEqual(sent, ['move 0.5,0.75', 'down 0.5,0.75', 'move 0.5,0.5', 'move 0.5,0.25', 'move 0.5,0.25', 'up 0.5,0.25']);
  });
}

test('a quick tap and a hold reach an Android host', async () => {
  const { stage, sent, fire } = setUp({ touchViewer: false, android: true });
  fire('touchstart', [10, 20]);
  fire('touchend');
  assert.deepEqual(sent.splice(0), ['move 0.1,0.1', 'down 0.1,0.1', 'move 0.1,0.1', 'up 0.1,0.1']);
  assert.equal(stage.focused, true, 'typing goes to the host afterwards');
  fire('touchstart', [10, 20]);
  await wait(110);
  assert.deepEqual(sent, ['move 0.1,0.1', 'down 0.1,0.1']);
  fire('touchend');
  assert.equal(sent.at(-1), 'up 0.1,0.1');
});

test('two fingers pinch without a tap', () => {
  const { sent, fire } = setUp({ touchViewer: false, android: true });
  fire('touchstart', [40, 100]);
  fire('touchstart', [40, 100], [60, 100]);
  fire('touchmove', [20, 100], [80, 100]);
  fire('touchend');
  assert.deepEqual(sent, ['pinch 2', 'pinch end']);
});

test('a laptop with a touch screen leaves touches on a computer to the browser', () => {
  const { sent, fire } = setUp({ touchViewer: false, android: false });
  assert.equal(fire('touchstart', [50, 150]).defaultPrevented, false);
  fire('touchmove', [50, 50]);
  fire('touchend');
  assert.deepEqual(sent, []);
});
