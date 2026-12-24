const $ = (id) => document.getElementById(id);
const list = $('devices');

const SHAPES = {
  computer: 'M4 5h16v11H4zM9 20h6M12 16v4',
  laptop: 'M5 5h14v10H5zM2.5 19h19',
  phone: 'M7.5 3h9v18h-9zM11 18h2',
  tablet: 'M5 3h14v18H5zM11 18h2',
};
const KIND_NAMES = { computer: 'Computer', laptop: 'Laptop', phone: 'Phone', tablet: 'Tablet' };

let devices = null;
let editing = false;
let drawn = '';

// Some phones cannot open .local names. If this page was opened by such a name, this browser can, and the name
// keeps working when a device gets another address.
const usesNames = location.hostname.endsWith('.local');
const urlOf = (d) => (usesNames && d.localUrl) || d.url;

function el(tag, props = {}, ...children) {
  const n = Object.assign(document.createElement(tag), props);
  n.append(...children);
  return n;
}

function icon(kind) {
  const ns = 'http://www.w3.org/2000/svg';
  const svg = document.createElementNS(ns, 'svg');
  svg.setAttribute('viewBox', '0 0 24 24');
  svg.setAttribute('aria-hidden', 'true');
  const path = document.createElementNS(ns, 'path');
  path.setAttribute('d', SHAPES[kind] || SHAPES.computer);
  svg.append(path);
  return svg;
}

function say(text) {
  $('message').textContent = text;
  $('message').hidden = !text;
}

async function api(path, body) {
  const r = await fetch(path, body && {
    method: 'POST',
    headers: { 'Content-Type': 'application/json' },
    body: JSON.stringify(body),
  });
  const data = await r.json();
  if (!r.ok) throw new Error(data.error);
  devices = data.devices;
}

async function change(path, body) {
  try {
    await api(path, body);
    say('');
    draw();
    return true;
  } catch (e) {
    say(e instanceof TypeError ? 'The start page is not answering.' : e.message);
    return false;
  }
}

const STATES = { true: ['on', 'Online'], false: ['off', 'Offline'], null: ['wait', 'Checking...'] };

function card(d) {
  const [css, text] = STATES[d.online];
  return el('li', {}, el('a', {
    className: `card ${css}`, href: urlOf(d), target: '_blank', rel: 'noopener noreferrer',
  }, icon(d.kind), el('span', { className: 'name', textContent: d.name }), el('span', { className: 'state', textContent: text })));
}

function editor(d, n, all) {
  const name = el('input', { value: d.name, maxLength: 60, ariaLabel: 'Name', autocomplete: 'off' });
  name.addEventListener('change', () => change(`/api/devices/${d.id}`, { name: name.value }));
  name.addEventListener('keydown', (e) => { if (e.key === 'Enter') name.blur(); });
  const kind = el('select', { ariaLabel: `Type of ${d.name}` },
    ...Object.entries(KIND_NAMES).map(([value, textContent]) => el('option', { value, textContent, selected: value === d.kind })));
  kind.addEventListener('change', () => change(`/api/devices/${d.id}`, { kind: kind.value }));
  const move = (by) => {
    const ids = all.map((x) => x.id);
    ids.splice(n + by, 0, ...ids.splice(n, 1));
    change('/api/order', { ids });
  };
  const up = el('button', { type: 'button', textContent: '↑', ariaLabel: `Move ${d.name} up`, disabled: n === 0 });
  const down = el('button', { type: 'button', textContent: '↓', ariaLabel: `Move ${d.name} down`, disabled: n === all.length - 1 });
  up.addEventListener('click', () => move(-1));
  down.addEventListener('click', () => move(1));
  const hide = el('button', { type: 'button', textContent: d.hidden ? 'Show' : 'Hide', ariaLabel: `${d.hidden ? 'Show' : 'Hide'} ${d.name}` });
  hide.addEventListener('click', () => change(`/api/devices/${d.id}`, { hidden: !d.hidden }));
  return el('li', { className: `row${d.hidden ? ' hiddenDevice' : ''}` }, icon(d.kind),
    el('div', { className: 'about' }, name, el('small', { textContent: d.address })), kind, el('div', { className: 'buttons' }, up, down, hide));
}

function draw() {
  if (!devices) return;
  const state = JSON.stringify([editing, devices]);
  if (state === drawn) return;
  drawn = state;
  const shown = editing ? devices : devices.filter((d) => !d.hidden);
  list.className = editing ? 'editing' : '';
  list.replaceChildren(...shown.map(editing ? editor : card));
  if (!shown.length) {
    list.append(el('li', { className: 'empty', textContent: 'No devices yet. Start TailRemote on a computer or phone on this network and it will appear here.' }));
  }
}

$('edit').addEventListener('click', () => {
  editing = !editing;
  $('edit').textContent = editing ? 'Done' : 'Edit';
  $('edit').setAttribute('aria-pressed', editing);
  $('add').hidden = !editing;
  say('');
  draw();
});

$('add').addEventListener('submit', async (e) => {
  e.preventDefault();
  if (await change('/api/devices', { address: $('address').value, name: $('name').value })) $('add').reset();
});

let timer = null;
async function refresh() {
  clearTimeout(timer);
  // Drawing again would take the text field away from whoever is typing in it.
  const busy = editing && list.contains(document.activeElement);
  if (!busy) {
    try {
      await api('/api/devices');
      if ($('message').dataset.offline) { delete $('message').dataset.offline; say(''); }
      draw();
    } catch {
      $('message').dataset.offline = '1';
      say('The start page is not answering. Trying again...');
    }
  }
  if (document.visibilityState === 'visible') timer = setTimeout(refresh, devices?.some((d) => d.online === null) || !devices?.length ? 1000 : 4000);
}
document.addEventListener('visibilitychange', () => { if (document.visibilityState === 'visible') refresh(); });
refresh();
