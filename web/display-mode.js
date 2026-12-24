import { api } from './api.js';
import { applyDomI18n, t } from './i18n.js';

const size = (width, height) => width + ' × ' + height;
let displayModeVersion = 0;

export function getDisplayModeVersion() {
  return displayModeVersion;
}

function bumpDisplayModeVersion() {
  displayModeVersion++;
}

function screenOrientation(scr, win) {
  const type = scr?.orientation?.type;
  if (typeof type === 'string') {
    if (type.startsWith('landscape')) return 'landscape';
    if (type.startsWith('portrait')) return 'portrait';
  }
  if (typeof win?.orientation === 'number' && Number.isFinite(win.orientation)) {
    const angle = Math.abs(win.orientation) % 180;
    if (angle === 90) return 'landscape';
    if (angle === 0) return 'portrait';
  }
  return null;
}

export function viewerScreenSize() {
  const doc = typeof document !== 'undefined' ? document : null;
  const fsEl = doc?.fullscreenElement || null;
  const win = typeof window !== 'undefined' ? window : null;
  const nav = win?.navigator ?? (typeof navigator !== 'undefined' ? navigator : null);
  const matches = (query) =>
    typeof win?.matchMedia === 'function' && Boolean(win.matchMedia(query)?.matches);
  const isFullscreen =
    Boolean(fsEl) ||
    (matches('(display-mode: fullscreen)') &&
      win.outerHeight > 0 &&
      Math.abs(win.outerHeight - win.innerHeight) <= 2);
  const isTouchStandalone =
    Boolean(nav?.standalone) ||
    (matches('(display-mode: standalone)') && matches('(pointer: coarse)'));
  if (isFullscreen || isTouchStandalone) {
    const stageRect = doc?.getElementById('stage')?.getBoundingClientRect?.();
    const rect = stageRect?.width > 0 && stageRect?.height > 0 ? stageRect : fsEl?.getBoundingClientRect?.();
    if (rect?.width > 0 && rect?.height > 0) {
      return { width: Math.round(rect.width), height: Math.round(rect.height) };
    }
    if (win?.innerWidth > 0 && win?.innerHeight > 0) {
      return { width: Math.round(win.innerWidth), height: Math.round(win.innerHeight) };
    }
  }
  const scr = typeof screen !== 'undefined' ? screen : null;
  let width = Math.round(scr?.width || 0);
  let height = Math.round(scr?.height || 0);
  const orientation = screenOrientation(scr, win);
  if ((orientation === 'landscape' && width < height) || (orientation === 'portrait' && width > height)) {
    [width, height] = [height, width];
  }
  return { width, height };
}

export function normalizeMacVirtualTarget({ width, height, hiDPI }) {
  const limit = hiDPI ? 4096 : 8192;
  if (!(width >= 1 && height >= 1 && width <= limit && height <= limit)) {
    return { width, height, hiDPI };
  }
  const minWidth = 640;
  const minHeight = 600;
  if (width >= minWidth && height >= minHeight) {
    return { width, height, hiDPI };
  }
  const scale = Math.max(minWidth / width, minHeight / height);
  const scaledW = Math.max(minWidth, Math.round((width * scale) / 2) * 2);
  const scaledH = Math.max(minHeight, Math.round((height * scale) / 2) * 2);
  if (scaledW > limit || scaledH > limit) {
    return { width, height, hiDPI };
  }
  return { width: scaledW, height: scaledH, hiDPI };
}

export function viewerMatchTarget(platform, { hiDPI, virtual = false } = {}) {
  const { width, height } = viewerScreenSize();
  const dpr = Math.max(1, (typeof window !== 'undefined' ? window.devicePixelRatio : 1) || 1);
  if (platform === 'windows') {
    return { width: Math.round(width * dpr), height: Math.round(height * dpr), hiDPI: false };
  }
  const target = { width, height, hiDPI: hiDPI ?? dpr >= 1.5 };
  return virtual ? normalizeMacVirtualTarget(target) : target;
}

export function resolveOfferMaxSize(touchViewer, display = null, dataSaver = false) {
  if (touchViewer) {
    const longCap = dataSaver ? 1920 : 3840;
    const shortCap = dataSaver ? 1080 : 2160;
    const hostW = Number(display?.pixelWidth ?? display?.width) || 0;
    const hostH = Number(display?.pixelHeight ?? display?.height) || 0;
    const hostPortrait = hostW > 0 && hostH > 0 && hostH > hostW;
    return hostPortrait
      ? { maxWidth: shortCap, maxHeight: longCap }
      : { maxWidth: longCap, maxHeight: shortCap };
  }
  const scr = typeof screen !== 'undefined' ? screen : null;
  const win = typeof window !== 'undefined' ? window : null;
  const dpr = win?.devicePixelRatio || 1;
  const cssW = Math.max(scr?.width || 0, win?.innerWidth || 0);
  const cssH = Math.max(scr?.height || 0, win?.innerHeight || 0);
  const rawW = Math.floor(Math.round(cssW * dpr) / 2) * 2;
  const rawH = Math.floor(Math.round(cssH * dpr) / 2) * 2;
  return Number.isFinite(rawW) && Number.isFinite(rawH) && rawW >= 320 && rawH >= 320
    ? { maxWidth: rawW, maxHeight: rawH }
    : null;
}

export function sameOfferMaxSize(a, b) {
  if (!a && !b) return true;
  if (!a || !b) return false;
  return a.maxWidth === b.maxWidth && a.maxHeight === b.maxHeight;
}

export function displayModeControls(content, id, onChange, initialHost) {
  const box = document.getElementById('displayMode').content.firstElementChild.cloneNode(true);
  applyDomI18n(box);
  content.append(box);
  const scaleButtons = Array.from(box.querySelectorAll('[data-scale]'));
  const note = box.querySelector('[data-scale-note]');
  const match = box.querySelector('[data-match]');
  const restore = box.querySelector('[data-restore]');
  const modeActions = box.querySelector('.modeActions');
  const virtual = box.querySelector('[data-virtual]');
  const message = box.querySelector('[data-message]');
  const path = '/api/displays/' + encodeURIComponent(id) + '/mode';
  const controller = new AbortController();
  const active = () => !controller.signal.aborted && box.isConnected;
  let busy = false;
  let display = initialHost?.displays?.find((item) => item.id === id);
  let hasVirtual = Boolean(initialHost?.displays?.some((item) => item.isVirtual));
  let customScale;
  let fallbackVirtual = false;
  const hostScale = () => (display && display.pixelWidth / display.width >= 1.5 ? '2' : '1');
  const matchScale = () => customScale ?? (window.devicePixelRatio >= 1.5 ? '2' : '1');
  const target = (hiDPI = matchScale() === '2', isVirtual = Boolean(display?.isVirtual)) =>
    viewerMatchTarget('macos', { hiDPI, virtual: isVirtual });
  const supportsMode = (w, h, hiDPI) =>
    display.isVirtual ||
    !Array.isArray(display.modes) ||
    display.modes.some(([mw, mh, ms]) => mw === w && mh === h && ms === (hiDPI ? 2 : 1));
  const syncScaleButtons = () => {
    const activeScale = display ? hostScale() : matchScale();
    const checkScale = Boolean(display && !display.isVirtual && Array.isArray(display.modes));
    for (const button of scaleButtons) {
      const isActive = button.dataset.scale === activeScale;
      button.setAttribute('aria-pressed', String(isActive));
      button.disabled =
        !display ||
        (checkScale && !isActive && !supportsMode(display.width, display.height, button.dataset.scale === '2'));
    }
  };

  function render() {
    const dpr = window.devicePixelRatio;
    const { width, height, hiDPI } = target();
    note.hidden = dpr === 1 || dpr === 2;
    syncScaleButtons();
    if (!display) return;
    const noPhysicalModes = !display.isVirtual && Array.isArray(display.modes) && display.modes.length === 0;
    box.hidden = noPhysicalModes;
    if (noPhysicalModes) return;
    const matched =
      display.width === width &&
      display.height === height &&
      display.pixelWidth === width * (hiDPI ? 2 : 1) &&
      display.pixelHeight === height * (hiDPI ? 2 : 1);
    const canMatch = supportsMode(width, height, hiDPI);
    if (!display.isVirtual && !canMatch) {
      match.hidden = true;
      virtual.hidden = true;
    } else {
      match.hidden = false;
      match.disabled = matched;
      match.textContent = matched
        ? t('mode.matchedSize', { size: size(width, height) })
        : t('mode.matchSize', { size: size(width, height) });
      match.title = display.isVirtual
        ? t('mode.matchVirtualTitle')
        : t('mode.matchPhysicalTitle');
      virtual.hidden = display.isVirtual || !fallbackVirtual;
    }
    restore.hidden = !display.canRestore;
    if (modeActions) modeActions.hidden = match.hidden && restore.hidden;
  }

  function report(text) {
    message.textContent = text;
    message.hidden = !text;
  }
  async function refresh() {
    if (!active() || busy) return;
    const version = getDisplayModeVersion();
    try {
      const host = await api('/api/status');
      if (!active() || busy || version !== getDisplayModeVersion()) return;
      display = host.displays.find((item) => item.id === id);
      hasVirtual = host.displays.some((item) => item.isVirtual);
      if (!display) throw new Error(t('conn.displayGone'));
      onChange(display, false);
      render();
    } catch (error) {
      if (!active()) return;
      match.disabled = true;
      report(error.message);
    }
  }
  async function apply(action, nextScale) {
    if (!active() || busy) return;
    bumpDisplayModeVersion();
    busy = box.disabled = true;
    fallbackVirtual = false;
    virtual.hidden = true;
    report('');
    try {
      if (action === 'virtual') {
        const route = hasVirtual ? '/api/displays/virtual/mode' : '/api/displays';
        const next = await api(route, 'POST', target(matchScale() === '2', true));
        if (!active()) return;
        location.assign('/display/' + encodeURIComponent(next.id));
        return;
      }
      const body =
        action === 'restore'
          ? { restore: true }
          : action === 'scale'
            ? { width: display.width, height: display.height, hiDPI: nextScale === '2' }
            : target();
      display = await api(path, 'POST', body);
      bumpDisplayModeVersion();
      if (active()) {
        if (action === 'scale') customScale = nextScale;
        if (action === 'restore') customScale = undefined;
        render();
      }
      await onChange(display, true);
    } catch (error) {
      if (!active()) return;
      if (error.status === 422 && !display?.isVirtual && (action === 'match' || action === 'scale')) {
        fallbackVirtual = true;
        virtual.hidden = false;
        report('');
      } else {
        report(error.message);
        render();
      }
    } finally {
      busy = box.disabled = false;
    }
  }
  match.onclick = () => apply('match');
  restore.onclick = () => apply('restore');
  virtual.onclick = () => apply('virtual');
  for (const button of scaleButtons) {
    button.onclick = () => {
      const next = button.dataset.scale;
      if (!display || hostScale() === next) return;
      apply('scale', next);
    };
  }
  render();
  refresh();
  const { signal } = controller;
  window.addEventListener('focus', refresh, { signal });
  window.addEventListener('resize', render, { signal });
  screen?.orientation?.addEventListener?.('change', render, { signal });
  document.addEventListener('fullscreenchange', render, { signal });
  return () => controller.abort();
}
export function windowsDisplayModes(content, display, onChange, sessionID) {
  const box = document.getElementById('displayMode').content.firstElementChild.cloneNode(true);
  applyDomI18n(box);
  const field = box.querySelector('.field');
  const select = document.createElement('select');
  select.setAttribute('aria-label', t('mode.hostResolution'));
  const label = document.createElement('span');
  label.textContent = t('mode.hostResolution');
  field.replaceChildren(label, select);
  const match = box.querySelector('[data-match]');
  const restore = box.querySelector('[data-restore]');
  const modeActions = box.querySelector('.modeActions');
  const message = box.querySelector('[data-message]');
  const base = '/api/displays/' + encodeURIComponent(display.id);
  const sizeKey = (w,h) => w + ' × ' + h;
  const target = () => {
    const { width, height } = viewerMatchTarget('windows');
    return [width, height];
  };
  const controller = new AbortController();
  const active = () => !controller.signal.aborted && box.isConnected;
  const winModesCache = windowsDisplayModes._cache || (windowsDisplayModes._cache = new Map());
  let busy = false;
  let availableModes = Array.isArray(display.modes)
    ? display.modes
    : (winModesCache.get(display.id) ?? null);
  function render() {
    const [w,h] = target();
    const matched = w === display.pixelWidth && h === display.pixelHeight;
    const modes = Array.isArray(display.modes) ? display.modes : availableModes;
    match.hidden = !matched && (!Array.isArray(modes) || !modes.some((m) => m.width === w && m.height === h));
    match.textContent = matched
      ? t('mode.matchedSize', { size: sizeKey(w, h) })
      : t('mode.matchSize', { size: sizeKey(w, h) });
    match.disabled = matched;
    restore.hidden = !display.canRestore;
    if (modeActions) modeActions.hidden = match.hidden && restore.hidden;
    select.value = sizeKey(display.pixelWidth,display.pixelHeight);
  }
  async function apply(body) {
    if (!active() || busy) return;
    bumpDisplayModeVersion();
    busy = box.disabled = true;
    message.hidden = true;
    try {
      display = await api(base + '/mode','POST',{...body,sessionID:sessionID()});
      bumpDisplayModeVersion();
      if (active()) render();
      await onChange(display,true);
    } catch (err) {
      if (!active()) return;
      render();
      message.textContent = err.message;
      message.hidden = false;
    } finally { busy = box.disabled = false; }
  }
  match.onclick = () => {
    const [width,height] = target();
    apply({width,height});
  };
  restore.onclick = () => apply({restore:true});
  select.onchange = () => {
    const option = select.selectedOptions[0];
    if (!option) return;
    apply({width:Number(option.dataset.width),height:Number(option.dataset.height)});
  };
  const populateOptions = (modes) => {
    const list = Array.isArray(modes) ? modes.slice() : [];
    if (!list.some((m) => m.width === display.pixelWidth && m.height === display.pixelHeight)) {
      list.unshift({ width: display.pixelWidth, height: display.pixelHeight });
    }
    const options = list.map(({width,height}) => {
      const option = new Option(sizeKey(width,height));
      Object.assign(option.dataset,{width,height});
      return option;
    });
    if (options.length) select.replaceChildren(...options);
  };
  if (Array.isArray(availableModes) && availableModes.length) {
    populateOptions(availableModes);
  } else {
    const currentOption = new Option(sizeKey(display.pixelWidth, display.pixelHeight));
    Object.assign(currentOption.dataset, { width: display.pixelWidth, height: display.pixelHeight });
    select.append(currentOption);
  }
  content.append(box);
  render();
  api(base + '/modes').then(modes => {
    if (!active()) return;
    if (Array.isArray(modes)) {
      availableModes = modes;
      winModesCache.set(display.id, modes);
      populateOptions(modes);
    }
    render();
  }).catch(err => { if (!active()) return; message.textContent=err.message; message.hidden=false;});
  window.addEventListener('resize', render, {signal:controller.signal});
  screen?.orientation?.addEventListener?.('change', render, {signal:controller.signal});
  document.addEventListener('fullscreenchange', render, {signal:controller.signal});
  return () => controller.abort();
}

const landscape = ({ width, height }) => (width >= height ? { width, height } : { width: height, height: width });
const sameShape = (a, b, slack = 0.015) =>
  Math.abs(Math.log((a.width / a.height) / (b.width / b.height))) <= slack;
const even = (n, step = 2) => Math.max(step, Math.round(n / step) * step);

/* A desktop of the given height in the viewer's shape, shrunk if the monitor cannot go that far. */
function shapedSize(viewer, height, limits) {
  const ratio = viewer.width / viewer.height;
  let h = height;
  if (h > limits.maxHeight) h = limits.maxHeight;
  if (h * ratio > limits.maxWidth) h = limits.maxWidth / ratio;
  return { width: Math.min(limits.maxWidth, even(h * ratio, 8)), height: even(h) };
}

/*
 * What to offer for a real monitor. listed: { modes, custom, maxWidth, maxHeight } from the host.
 * match: closest thing to the viewer's own screen. shaped: extra sizes in the viewer's shape,
 * for screens (ultrawide, phones) whose shape the monitor does not list.
 */
export function monitorSizeChoices(listed, viewer, touch = false) {
  const modes = Array.isArray(listed?.modes) ? listed.modes : [];
  const screenSize = landscape(viewer);
  if (!(screenSize.height > 0) || !modes.length) return { match: null, shaped: [] };
  /* A phone has many pixels on little glass: 720 lines keep text readable there. */
  const wantHeight = touch ? 720 : screenSize.height;
  const smooth = modes.filter((m) => !(m.refreshRate > 0 && m.refreshRate < 50));
  const pool = smooth.length ? smooth : modes;
  const inShape = pool.filter((m) => sameShape(m, screenSize));
  const usable = Boolean(listed.custom) && listed.maxWidth > 0 && listed.maxHeight > 0;

  const shaped = [];
  if (usable && !inShape.length) {
    for (const height of [720, 900, 1080, 1440]) {
      const s = shapedSize(screenSize, height, listed);
      if (s.width >= 640 && s.height >= 480 && !shaped.some((o) => o.width === s.width)) shaped.push(s);
    }
  }
  const wanted = { width: (wantHeight * screenSize.width) / screenSize.height, height: wantHeight };
  const distance = (m) => Math.abs(Math.log((m.width * m.height) / (wanted.width * wanted.height)));
  const exact = !touch && pool.find((m) => m.width === screenSize.width && m.height === screenSize.height);
  let match = exact || null;
  if (!match && usable) {
    const fits =
      !touch &&
      screenSize.width <= listed.maxWidth &&
      screenSize.height <= listed.maxHeight &&
      screenSize.width % 2 === 0 &&
      screenSize.height % 2 === 0;
    const near = inShape.filter((m) => distance(m) < 0.2).sort((a, b) => distance(a) - distance(b))[0];
    match = near || (fits ? screenSize : shapedSize(screenSize, wantHeight, listed));
    if (match.width < 640 || match.height < 480) match = null;
  }
  if (!match) {
    const shapeGap = (m) => Math.abs(Math.log((m.width / m.height) / (screenSize.width / screenSize.height)));
    const bestGap = Math.min(...pool.map(shapeGap));
    match = pool.filter((m) => shapeGap(m) <= bestGap + 0.015).sort((a, b) => distance(a) - distance(b))[0];
  }
  return { match: { width: match.width, height: match.height }, shaped };
}

const SHAPES = [
  [5 / 4, '5:4'], [4 / 3, '4:3'], [3 / 2, '3:2'], [16 / 10, '16:10'], [16 / 9, '16:9'], [2, '18:9'],
  [19.5 / 9, '19.5:9'], [20 / 9, '20:9'], [21 / 9, '21:9'], [2.389, '21:9'], [32 / 9, '32:9'],
];

/* The name people know a shape by: 1368 × 768 is sold as 16:9, 3440 × 1440 as 21:9. */
export function aspectLabel(width, height) {
  const ratio = width / height;
  const off = ([value]) => Math.abs(Math.log(ratio / value));
  const best = SHAPES.reduce((a, b) => (off(b) < off(a) ? b : a));
  if (off(best) <= 0.0125) return best[1];
  const near = Math.round(ratio * 9);
  return (Math.abs(ratio * 9 - near) <= 0.1 ? near : (ratio * 9).toFixed(1)) + ':9';
}

/* Real monitors on Linux: any listed size, the viewer's own shape, and a way back. */
export function monitorDisplayModes(content, display, onChange, touch) {
  const box = document.getElementById('displayMode').content.firstElementChild.cloneNode(true);
  applyDomI18n(box);
  const field = box.querySelector('.field');
  const select = document.createElement('select');
  select.setAttribute('aria-label', t('mode.hostResolution'));
  const label = document.createElement('span');
  label.textContent = t('mode.hostResolution');
  field.replaceChildren(label, select);
  const match = box.querySelector('[data-match]');
  const restore = box.querySelector('[data-restore]');
  const modeActions = box.querySelector('.modeActions');
  const message = box.querySelector('[data-message]');
  const note = document.createElement('p');
  note.className = 'sub';
  note.textContent = t('mode.restoreNote');
  modeActions.after(note);
  const base = '/api/displays/' + encodeURIComponent(display.id);
  const controller = new AbortController();
  const active = () => !controller.signal.aborted && box.isConnected;
  let busy = false;
  let listed = null;
  let choices = { match: null, shaped: [] };

  const option = (m) => {
    const slow = m.refreshRate > 0 && m.refreshRate < 50 ? ', ' + m.refreshRate + ' Hz' : '';
    const o = new Option(size(m.width, m.height) + ' (' + aspectLabel(m.width, m.height) + slow + ')', m.width + 'x' + m.height);
    Object.assign(o.dataset, { width: m.width, height: m.height });
    return o;
  };
  function render() {
    const current = { width: display.pixelWidth, height: display.pixelHeight };
    choices = monitorSizeChoices(listed, viewerMatchTarget('windows'), touch);
    const modes = listed?.modes ?? [];
    const has = (list) => list.some((m) => m.width === current.width && m.height === current.height);
    const nodes = [];
    if (!has(modes) && !has(choices.shaped)) nodes.push(option(current));
    if (choices.shaped.length) {
      const group = document.createElement('optgroup');
      group.label = t('mode.shaped');
      group.append(...choices.shaped.map(option));
      const rest = document.createElement('optgroup');
      rest.label = t('mode.monitorSizes');
      rest.append(...modes.map(option));
      nodes.push(group, rest);
    } else {
      nodes.push(...modes.map(option));
    }
    select.replaceChildren(...nodes);
    select.value = current.width + 'x' + current.height;
    select.disabled = nodes.length < 1 || !modes.length;
    const m = choices.match;
    const matched = Boolean(m) && m.width === current.width && m.height === current.height;
    match.hidden = !m;
    match.disabled = matched;
    if (m) match.textContent = t(matched ? 'mode.matchedSize' : 'mode.matchSize', { size: size(m.width, m.height) });
    restore.hidden = !display.canRestore;
    modeActions.hidden = match.hidden && restore.hidden;
    note.hidden = !display.canRestore;
  }
  async function apply(body) {
    if (!active() || busy) return;
    bumpDisplayModeVersion();
    busy = box.disabled = true;
    message.hidden = true;
    try {
      const before = display.pixelWidth * display.pixelHeight;
      display = await api(base + '/mode', 'POST', body);
      bumpDisplayModeVersion();
      if (active()) render();
      /* The codec level was agreed for the old size, so a bigger picture needs a new session. */
      const reconnectRequired = display.pixelWidth * display.pixelHeight > before;
      await onChange({ ...display, reconnectRequired }, true);
    } catch (err) {
      if (!active()) return;
      render();
      message.textContent = err.message;
      message.hidden = false;
    } finally {
      busy = box.disabled = false;
    }
  }
  match.onclick = () => choices.match && apply(choices.match);
  restore.onclick = () => apply({ restore: true });
  select.onchange = () => {
    const chosen = select.selectedOptions[0];
    if (chosen) apply({ width: Number(chosen.dataset.width), height: Number(chosen.dataset.height) });
  };
  content.append(box);
  render();
  api(base + '/modes').then((result) => {
    if (!active()) return;
    listed = result;
    /* Someone else's own scaling is in place: nothing we could safely change. */
    box.hidden = !result?.modes?.length;
    if (!busy) render();
  }).catch((err) => {
    if (!active()) return;
    message.textContent = err.message;
    message.hidden = false;
  });
  const { signal } = controller;
  const redraw = () => { if (!busy) render(); };
  window.addEventListener('resize', redraw, { signal });
  screen?.orientation?.addEventListener?.('change', redraw, { signal });
  document.addEventListener('fullscreenchange', redraw, { signal });
  return () => controller.abort();
}
