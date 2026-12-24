import test from 'node:test';
import assert from 'node:assert/strict';
import { copyTextQuietly } from '../web/clipboard-data.js';
import { isClipboardShortcut } from '../web/input-soft-keyboard.js';

/** A page that is not on https. The copy command works only while the last click is recent. */
function setUp({ recentClick, hidden = false }) {
  const page = new EventTarget();
  const copied = [];
  page.hidden = hidden;
  page.execCommand = () => {
    const event = new Event('copy', { cancelable: true });
    event.clipboardData = { setData: (type, text) => copied.push([type, text]) };
    page.dispatchEvent(event);
    return true;
  };
  globalThis.document = page;
  Object.defineProperty(globalThis, 'navigator', { configurable: true, value: { userActivation: { isActive: recentClick } } });
  return copied;
}

test('text from the host is copied shortly after a click', () => {
  const copied = setUp({ recentClick: true });
  assert.equal(copyTextQuietly('héllo\nline 2'), true);
  assert.deepEqual(copied, [['text/plain', 'héllo\nline 2']]);
  document.execCommand();
  assert.equal(copied.length, 1, 'later copies are left alone');
});

test('without a recent click, or in a hidden tab, it says so and copies nothing', () => {
  const late = setUp({ recentClick: false });
  assert.equal(copyTextQuietly('x'), false);
  const hidden = setUp({ recentClick: true, hidden: true });
  assert.equal(copyTextQuietly('x'), false);
  assert.deepEqual([...late, ...hidden], []);
});

test('the usual shortcuts of terminals count as copy and paste', () => {
  assert.equal(isClipboardShortcut('KeyV', 2), 'paste');
  assert.equal(isClipboardShortcut('KeyV', 3), 'paste');
  assert.equal(isClipboardShortcut('Insert', 1), 'paste');
  assert.equal(isClipboardShortcut('Insert', 2), 'copy');
  assert.equal(isClipboardShortcut('Insert', 0), null);
  assert.equal(isClipboardShortcut('Insert', 5), null);
});
