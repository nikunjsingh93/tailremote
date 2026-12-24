import { api } from './api.js';
import { t } from './i18n.js';
import { installFloatingDrag } from './mobile-ui.js';

const RETRY_MS = 2500;
const BUTTONS = [
  ['AndroidBack', 'phone.back', '<path d="M10.5 3.5 5 8l5.5 4.5Z" />'],
  ['AndroidHome', 'phone.home', '<circle cx="8" cy="8" r="4.75" />'],
  ['AndroidRecents', 'phone.recents', '<rect x="3.75" y="3.75" width="8.5" height="8.5" rx="1.5" />'],
];

/** What only an Android phone needs: its Back, Home and Recents buttons, and what to do on the phone. */
export function installPhoneHost({ toolbar, video, getHost, input, reload, showToast, touchViewer }) {
  const isPhone = () => getHost()?.platform === 'android';
  const groups = [];
  let retry = null;
  let toldWatchOnly = false;
  let floating = null;
  let poll = null;

  function makeGroup(className) {
    const group = document.createElement('div');
    group.className = 'phoneNav ' + className;
    group.setAttribute('role', 'group');
    group.hidden = true;
    for (const [code, key, shape] of BUTTONS) {
      const b = document.createElement('button');
      b.type = 'button';
      b.className = 'iconOnly';
      b.dataset.label = key;
      b.innerHTML =
        '<svg class="icon" viewBox="0 0 16 16" fill="none" stroke="currentColor" stroke-width="1.5" stroke-linejoin="round" aria-hidden="true">' +
        shape + '</svg>';
      // Keep the focus (and the phone's keyboard) where it is.
      b.addEventListener('pointerdown', (e) => e.preventDefault());
      b.addEventListener('mousedown', (e) => e.preventDefault());
      b.dataset.code = code;
      b.addEventListener('click', (e) => {
        e.stopPropagation();
        if (group !== floating) input.keyTap(code);
      });
      group.append(b);
    }
    groups.push(group);
    return group;
  }

  toolbar.insertBefore(makeGroup('inToolbar'), document.getElementById('updateButton'));
  const beside = makeGroup('beside');
  document.body.append(beside);
  floating = makeGroup('floating');
  document.body.append(floating);
  // The group is moved as a whole, so it takes the press and works out which button was meant.
  let pressed = null;
  floating.addEventListener('pointerdown', (e) => { pressed = e.target.closest('button'); }, true);
  const drag = installFloatingDrag(floating, toolbar, touchViewer, 'tailremote.phoneNavSpot', { x: 1, y: 0.62 });
  floating.addEventListener('click', (e) => {
    e.stopPropagation();
    if (pressed && !drag.justDragged()) input.keyTap(pressed.dataset.code);
    pressed = null;
  });

  /** Next to the picture when there is room, so the buttons never cover the phone's screen. */
  function place() {
    const r = video.getBoundingClientRect();
    if (beside.hidden || !video.videoWidth || !r.width) return;
    const scale = Math.min(r.width / video.videoWidth, r.height / video.videoHeight);
    const width = video.videoWidth * scale;
    const right = r.left + (r.width + width) / 2;
    const room = window.innerWidth - right;
    beside.classList.toggle('noRoom', room < 64);
    beside.style.left = Math.round(right + 14) + 'px';
  }

  function refresh() {
    const on = isPhone() && Boolean(getHost().accessibility);
    for (const g of groups) {
      g.hidden = !on || (g === beside && touchViewer) || (g === floating && !touchViewer);
      for (const b of g.children) b.title = b.ariaLabel = t(b.dataset.label);
    }
    place();
    if (isPhone() && getHost().screenRecording && !getHost().accessibility && !toldWatchOnly) {
      toldWatchOnly = true;
      showToast(t('phone.watchOnly'), 7000);
    }
    clearTimeout(poll);
    if (isPhone() && !getHost().accessibility) poll = setTimeout(checkControl, 5000);
  }

  /** The owner may allow control while someone is already watching. */
  async function checkControl() {
    try {
      if (document.visibilityState === 'visible' && isPhone()) {
        const status = await api('/api/status');
        if (isPhone()) getHost().accessibility = status.accessibility;
      }
    } catch {}
    refresh();
  }

  window.addEventListener('resize', place);
  new ResizeObserver(place).observe(video);
  video.addEventListener('resize', place);
  video.addEventListener('playing', place);

  return {
    refresh,
    /** The message to show while there is no picture, looking again until there is one. */
    noDisplay() {
      if (!isPhone()) return t('conn.noDisplay');
      clearTimeout(retry);
      retry = setTimeout(() => {
        if (document.visibilityState === 'visible') reload();
        else document.addEventListener('visibilitychange', () => reload(), { once: true });
      }, RETRY_MS);
      return t('phone.notShared');
    },
    stopWaiting() {
      clearTimeout(retry);
    },
  };
}
