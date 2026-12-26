// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

/* Runs the overview page's script (src/web/static/live.js) without a browser:
 * against a small stand-in for the page, the stream and the map. People come,
 * move, change and go, the stream breaks and comes back, and after each step
 * the count, the tables and the map must show who is online.
 *
 * usage: node tests/web/live_check.js [live.js]      (make web-check)
 *
 * The columns of the tables are read from src/web/pages.c, so a column that
 * changes there and not in the script is found here. The texts are those of
 * locale/, which build/tools/text reads (make build/tools/text; TEXT_ARGS says
 * which files, as the Makefile does). */
'use strict';
const childProcess = require('child_process');
const fs = require('fs');
const path = require('path');
const vm = require('vm');

const root = path.join(__dirname, '..', '..');
const script = process.argv[2] || path.join(root, 'src/web/static/live.js');

/* A section of the locale: {key: text}. */
function texts(section) {
  const args = process.env.TEXT_ARGS ? process.env.TEXT_ARGS.split(/\s+/).filter(Boolean)
    : ['--lang', 'en', path.join(root, 'locale', 'en.toml')];
  const tool = path.resolve(root, process.env.BUILD || 'build', 'tools', 'text');
  return JSON.parse(childProcess.execFileSync(tool, args.concat('--json', section), { cwd: root, encoding: 'utf8' }));
}
const LIVE = texts('web.live'), PAGE = texts('web.overview');
/* One of the script's texts, filled in. */
function live(key, values) {
  if (!(key in LIVE)) throw new Error('no text web.live.' + key);
  return LIVE[key].replace(/\{(\w+)\}/g, (whole, name) => (values && name in values ? String(values[name]) : whole));
}
/* What comes before a text's first placeholder. */
const beginning = (key) => LIVE[key].split('{')[0];

let checks = 0, failures = 0, step = '';
function check(ok, what) {
  checks++;
  if (ok) return;
  failures++;
  console.log('FAIL [' + step + '] ' + what);
}
function same(got, want, what) {
  const g = JSON.stringify(got), w = JSON.stringify(want);
  check(g === w, what + ' is ' + g + ', want ' + w);
}

/* ---------- the page ---------- */

class Node_ {
  constructor(tag) {
    this.tagName = tag.toUpperCase();
    this.parentNode = null;
    this.childNodes = [];
    this.attributes = {};
    this.dataset = {};
    this.style = {};
    this.listeners = {};
    this.hidden = false;
    const names = () => (this.attributes.class || '').split(/\s+/).filter(Boolean);
    const set = (l) => { this.attributes.class = l.join(' '); };
    this.classList = {
      contains: (c) => names().includes(c),
      add: (c) => { if (!names().includes(c)) set(names().concat(c)); },
      remove: (c) => set(names().filter((x) => x !== c)),
      toggle: (c, on) => {
        const want = on === undefined ? !names().includes(c) : on;
        if (want) this.classList.add(c);
        else this.classList.remove(c);
        return want;
      }
    };
  }
  get className() { return this.attributes.class || ''; }
  set className(v) { this.attributes.class = v; }
  get id() { return this.attributes.id || ''; }
  setAttribute(k, v) { this.attributes[k] = String(v); }
  getAttribute(k) { return k in this.attributes ? this.attributes[k] : null; }
  get children() { return this.childNodes.filter((n) => n.tagName !== '#TEXT'); }
  get textContent() {
    return this.tagName === '#TEXT' ? this.data : this.childNodes.map((n) => n.textContent).join('');
  }
  set textContent(v) {
    this.replaceChildren();
    if (String(v) !== '') this.append(String(v));
  }
  append(...nodes) {
    nodes.forEach((n) => {
      if (typeof n === 'string') n = text(n);
      n.remove();
      n.parentNode = this;
      this.childNodes.push(n);
    });
  }
  appendChild(n) {
    /* a cloned template: its children move in */
    if (n.tagName === '#FRAGMENT') this.append(...n.childNodes.slice());
    else this.append(n);
    return n;
  }
  prepend(n) {
    this.append(n);
    this.childNodes.unshift(this.childNodes.pop());
  }
  remove() {
    if (!this.parentNode) return;
    const l = this.parentNode.childNodes;
    l.splice(l.indexOf(this), 1);
    this.parentNode = null;
  }
  replaceChildren(...nodes) {
    this.childNodes.slice().forEach((n) => n.remove());
    this.append(...nodes);
  }
  replaceWith(n) {
    const p = this.parentNode, i = p.childNodes.indexOf(this);
    this.remove();
    n.remove();
    n.parentNode = p;
    p.childNodes.splice(i, 0, n);
  }
  cloneNode(deep) {
    const n = this.tagName === '#TEXT' ? text(this.data) : new Node_(this.tagName.toLowerCase());
    Object.assign(n.attributes, this.attributes);
    Object.assign(n.dataset, this.dataset);
    if ('value' in this) n.value = this.value;
    if (deep) this.childNodes.forEach((c) => n.append(c.cloneNode(true)));
    return n;
  }
  /* "a b", "a, b"; each part: tag, #id, .class, [data-x], [x=y] */
  matches(sel) {
    return sel.split(',').some((alt) => {
      const parts = alt.trim().split(/\s+/);
      if (!this.is(parts.pop())) return false;
      let up = this.parentNode;
      while (parts.length) {
        while (up && !up.is(parts[parts.length - 1])) up = up.parentNode;
        if (!up) return false;
        parts.pop();
        up = up.parentNode;
      }
      return true;
    });
  }
  is(simple) {
    const m = simple.match(/^([a-z0-9]*)((?:#[\w-]+|\.[\w-]+|\[[\w-]+(?:=[\w-]+)?\])*)$/i);
    if (!m) throw new Error('the stand-in does not know the selector ' + simple);
    if (this.tagName.startsWith('#') || (m[1] && this.tagName !== m[1].toUpperCase())) return false;
    return (m[2].match(/#[\w-]+|\.[\w-]+|\[[^\]]+\]/g) || []).every((t) => {
      if (t[0] === '#') return this.id === t.slice(1);
      if (t[0] === '.') return this.classList.contains(t.slice(1));
      const [k, v] = t.slice(1, -1).split('=');
      const has = k.startsWith('data-') ? this.dataset[k.slice(5)] : this.getAttribute(k);
      return v === undefined ? has !== undefined && has !== null : has === v;
    });
  }
  closest(sel) {
    for (let n = this; n; n = n.parentNode) if (n.matches(sel)) return n;
    return null;
  }
  querySelectorAll(sel) {
    const out = [];
    this.children.forEach((c) => {
      if (c.matches(sel)) out.push(c);
      out.push(...c.querySelectorAll(sel));
    });
    return out;
  }
  querySelector(sel) { return this.querySelectorAll(sel)[0] || null; }
  get cells() { return this.children.filter((c) => c.tagName === 'TD' || c.tagName === 'TH'); }
  get rows() { return this.querySelectorAll('tr'); }
  get tHead() { return this.querySelector('thead'); }
  addEventListener(ev, fn) { (this.listeners[ev] = this.listeners[ev] || []).push(fn); }
  click() {
    for (let n = this; n; n = n.parentNode) (n.listeners.click || []).forEach((fn) => fn({ target: this }));
  }
  getContext() { return drawing(); }
}
function text(s) {
  const n = new Node_('#text');
  n.data = s;
  return n;
}
function make(tag, attrs, ...children) {
  const n = new Node_(tag);
  Object.entries(attrs || {}).forEach(([k, v]) => {
    if (k.startsWith('data-')) n.dataset[k.slice(5)] = v;
    else n.setAttribute(k, v);
    if (k === 'value') n.value = v;
  });
  n.append(...children);
  return n;
}

/* The tables' columns, from the page's source: the keys of their headings
 * (web.overview.column_callsign: "callsign"). */
function columns(table) {
  const src = fs.readFileSync(path.join(root, 'src/web/pages.c'), 'utf8');
  const list = src.match(new RegExp('text_ref ' + table + '_columns\\[\\w*\\] = \\{([^}]*)\\}'));
  if (!list || !new RegExp('live_head\\(q, "' + table + '", ' + table + '_columns, sup\\);').test(src))
    throw new Error('no columns for ' + table + ' in src/web/pages.c');
  return list[1].match(/web_overview_column_\w+/g).map((s) => s.slice('web_overview_column_'.length));
}
const COLUMNS = { atc: columns('atc'), pilots: columns('pilots') };

/* ---------- time, the stream, the map ---------- */

let now, timers, frames, streams, drawn, timerIds = 0;

function drawing() {
  const none = () => {};
  return new Proxy({}, {
    get: (t, k) => {
      if (k in t) return t[k];
      if (k === 'measureText') return (s) => ({ width: 6 * s.length });
      if (k === 'clearRect') return () => { drawn = { aircraft: 0, circles: 0, labels: [] }; };
      if (k === 'drawImage') return () => { drawn.aircraft++; };
      if (k === 'arc') return () => { drawn.circles++; };
      if (k === 'fillText') return (s) => { drawn.labels.push(s); };
      return none;
    },
    set: (t, k, v) => { t[k] = v; return true; }
  });
}

class Stream {
  constructor(url) {
    this.url = url;
    this.readyState = 0;
    this.on = {};
    streams.push(this);
  }
  addEventListener(ev, fn) { (this.on[ev] = this.on[ev] || []).push(fn); }
  close() { this.readyState = 2; }
  fire(ev, data) { (this.on[ev] || []).forEach((fn) => fn({ data: data && JSON.stringify(data) })); }
  snapshot(clients) {
    this.readyState = 1;
    this.fire('snapshot', { server: 'TEST', time: '', clients: clients });
  }
  /* The connection broke: the browser opens it again (stop false), or got an
   * answer that is no stream and gives up (stop true). */
  broken(stop) {
    this.readyState = stop ? 2 : 0;
    this.fire('error');
  }
}

function point(x, y) {
  const p = {
    x: x, y: y,
    round: () => point(Math.round(x), Math.round(y)),
    add: (q) => point(x + (q.x || q[0]), y + (q.y || q[1])),
    subtract: (q) => point(x - (q.x || q[0]), y - (q.y || q[1])),
    multiplyBy: (k) => point(x * k, y * k),
    divideBy: (k) => point(x / k, y / k)
  };
  return p;
}
/* As much of Leaflet as the script uses. */
function leaflet(box) {
  const map = {
    on: () => map,
    getSize: () => point(1024, 1024),
    getZoom: () => 3, /* the drawing is as wide as the world: everyone is on it once */
    getPixelOrigin: () => point(0, 0),
    getContainer: () => box,
    containerPointToLayerPoint: (p) => point(p.x === undefined ? p[0] : p.x, p.y === undefined ? p[1] : p.y),
    createPane: () => make('div'),
    setView: () => { map.view = 'default'; },
    fitBounds: (pts) => { map.view = pts.length; },
    panTo: (at) => { map.at = at; }
  };
  return {
    map: () => map,
    the: map,
    tileLayer: (url, options) => { map.credit = options.attribution; return { addTo: () => {} }; },
    DomUtil: { setPosition: () => {}, setTransform: () => {} },
    DomEvent: { disableClickPropagation: () => {}, disableScrollPropagation: () => {} }
  };
}

/* Everything that is due now: timers, and frames a browser would draw. */
function settle(ms) {
  const until = now + (ms || 0);
  for (;;) {
    if (frames.length) {
      frames.splice(0).forEach((fn) => fn(now));
      continue;
    }
    const due = timers.filter((t) => t.at <= until).sort((a, b) => a.at - b.at)[0];
    if (!due) break;
    timers.splice(timers.indexOf(due), 1);
    now = due.at;
    due.fn();
  }
  now = until;
}

/* The page as the server sends it, with the script running on it. other: {lang, texts} for a page that is not in
 * the language of LIVE. */
function open(who, viewer, other) {
  const doc = make('html');
  doc.lang = other ? other.lang : 'en';
  const head = make('head'), body = make('body');
  doc.append(head, body);
  const kick = () => make('form', { action: '/online/kick' }, make('input', { name: 'csrf', value: 'token' }),
    make('input', { name: 'id', value: '' }), make('input', { name: 'reason' }), make('button', {}, PAGE.kick));
  const extra = viewer ? [make('th', { class: 'act' })] : [];
  body.append(make('strong', { id: 'n-total' }, String(who.length)),
    make('span', { id: 'live-state' }, PAGE.no_script), make('div', { id: 'map' }),
    make('script', { id: 'text', type: 'application/json' }, JSON.stringify(other ? other.texts : LIVE)));
  if (viewer) {
    const t = make('template', { id: 'kick', 'data-cid': String(viewer.cid), 'data-rating': String(viewer.rating) });
    t.content = make('#fragment', {}, kick());
    body.append(t);
  }
  ['atc', 'pilots'].forEach((id) => {
    const mine = who.filter((c) => (c.kind === 'atc') === (id === 'atc'));
    const rows = mine.map((c) => make('tr', { 'data-cs': c.id }, make('td', { class: 'cs' }, c.callsign),
      ...COLUMNS[id].slice(1).map(() => make('td')), ...(viewer ? [make('td', { class: 'act' }, kick())] : [])));
    const none = make('tr', { class: 'empty' }, make('td', {}, id === 'atc' ? LIVE.no_controllers : LIVE.no_pilots));
    body.append(make('table', { id: id },
      make('thead', {}, make('tr', {}, ...COLUMNS[id].map((c) => make('th', {}, PAGE['column_' + c])), ...extra.map((n) => n.cloneNode()))),
      make('tbody', {}, ...(rows.length ? rows : [none]))));
  });

  now = 0;
  timers = [];
  frames = [];
  streams = [];
  drawn = { aircraft: 0, circles: 0, labels: [] };
  const document = {
    documentElement: doc,
    head: head,
    createElement: (t) => new Node_(t),
    createTextNode: text,
    getElementById: (id) => doc.querySelector('#' + id),
    querySelector: (s) => doc.querySelector(s),
    querySelectorAll: (s) => doc.querySelectorAll(s),
    hidden: false,
    listeners: {},
    addEventListener: (ev, fn) => { document.listeners[ev] = fn; }
  };
  const box = {
    document: document, console: console, EventSource: Stream, Path2D: function () {}, devicePixelRatio: 1,
    requestAnimationFrame: (fn) => frames.push(fn),
    setTimeout: (fn, ms) => { timers.push({ at: now + (ms || 0), fn: fn, id: ++timerIds }); return timerIds; },
    clearTimeout: (id) => { timers = timers.filter((t) => t.id !== id); }
  };
  box.window = box;
  vm.runInNewContext(fs.readFileSync(script, 'utf8'), box, { filename: script });
  /* Leaflet arrives a little later. */
  const js = head.querySelector('script');
  box.L = leaflet(document.getElementById('map'));
  js.onload();
  settle();

  const page = {
    get stream() { return streams[streams.length - 1]; },
    map: box.L.the,
    /* another tab comes to the front, or this one */
    hide: (yes) => { document.hidden = yes; document.listeners.visibilitychange(); settle(); },
    count: () => document.getElementById('n-total').textContent,
    state: () => document.getElementById('live-state').textContent,
    row: (c) => doc.querySelectorAll('tr[data-cs]').filter((tr) => tr.dataset.cs === c.id)[0],
    /* what the row says in a column */
    cell: (c, column) => {
      const tr = page.row(c), id = c.kind === 'atc' ? 'atc' : 'pilots';
      return tr ? tr.cells[COLUMNS[id].indexOf(column)].textContent : null;
    },
    rows: (id) => doc.querySelectorAll('#' + id + ' tr[data-cs]').map((tr) => tr.cells[0].textContent.split(' ')[0]).sort(),
    empty: (id) => doc.querySelectorAll('#' + id + ' tr.empty').map((tr) => tr.textContent),
    card: () => doc.querySelector('.map-card')
  };
  return page;
}

/* ---------- people ---------- */

let ids = 0;
function base(kind, callsign, more) {
  return Object.assign({
    kind: kind, id: (0x1000000000000 + ++ids).toString(16).padStart(16, '0'), callsign: callsign, cid: 1000 + ids,
    name: 'Name ' + ids, network_rating: 1, latitude: 53.42 + ids / 10, longitude: -6.27, logon_time: '', last_updated: '',
    server: 'TEST', client: 'client ' + ids, v2: true
  }, more);
}
function pilot(callsign, more) {
  return base('pilot', callsign, Object.assign({ altitude: 3000, groundspeed: 180, heading: 90, transponder: '1200' }, more));
}
function atc(callsign, more) {
  return base('atc', callsign, Object.assign({ network_rating: 4, frequency: '118.600', facility: 4, visual_range: 50,
    text_atis: [] }, more));
}

/* The page against who is online. */
function agree(page, who, what) {
  const names = (kind) => who.filter((c) => c.kind === kind).map((c) => c.callsign).sort();
  same(page.count(), String(who.length), what + ': the count');
  same(page.rows('pilots'), names('pilot'), what + ': the pilots');
  same(page.rows('atc'), names('atc'), what + ': the controllers');
  same([page.empty('pilots'), page.empty('atc')],
    [names('pilot').length ? [] : [live('no_pilots')], names('atc').length ? [] : [live('no_controllers')]],
    what + ': the rows "nobody online"');
  same([drawn.aircraft, drawn.circles], [names('pilot').length, names('atc').length], what + ': aircraft and controllers drawn');
  who.forEach((c) => {
    const cell = (n) => page.cell(c, n), id = c.callsign + ' ';
    same(cell('callsign'), c.callsign + (c.v2 ? ' v2' : ''), what + ': ' + id + 'callsign');
    same(cell('name'), c.name + ' ' + c.cid, what + ': ' + id + 'name');
    same(cell('rating'), ['OBS', 'S1', 'S2', 'S3'][c.network_rating - 1], what + ': ' + id + 'rating');
    same(cell('client'), c.client || '—', what + ': ' + id + 'client');
    if (c.kind === 'atc') {
      same([cell('frequency'), cell('facility'), cell('range')],
        [c.frequency, 'TWR', live('range', { miles: c.visual_range })], what + ': ' + id);
    } else {
      same([cell('altitude'), cell('speed'), cell('squawk')],
        [live('altitude', { feet: c.altitude }), live('speed', { knots: c.groundspeed }), c.transponder], what + ': ' + id);
    }
  });
}

/* ---------- what happens ---------- */

function run(name, fn) {
  step = name;
  try {
    fn();
  } catch (e) {
    checks++;
    failures++;
    console.log('FAIL [' + name + '] ' + (e && e.stack ? e.stack.split('\n').slice(0, 3).join('\n  ') : e));
  }
}
/* A step may stop the script; the browser would go on, and so do we. */
function send(page, ev, data) {
  try {
    if (ev === 'snapshot') page.stream.snapshot(data);
    else page.stream.fire(ev, data);
    settle();
  } catch (e) {
    check(false, 'the script stopped: ' + e.message);
  }
}
const delta = (upsert, remove) => ({ upsert: upsert, remove: remove.map((c) => c.callsign), remove_ids: remove.map((c) => c.id) });

run('people come, move, change and go', () => {
  const a = pilot('EIN100'), page = open([a]);
  same(page.stream.url, '/api/v1/live', 'the stream');
  send(page, 'snapshot', [a]);
  agree(page, [a], 'the first snapshot');
  same(page.map.view, 1, 'the map shows the one aircraft');
  const b = pilot('RYR1', { client: '', v2: false }), t = atc('EIDW_TWR');
  send(page, 'delta', delta([b], []));
  agree(page, [a, b], 'a pilot came');
  send(page, 'delta', delta([t], []));
  agree(page, [a, b, t], 'a controller came');
  Object.assign(b, { altitude: 5200, groundspeed: 250, heading: 270, latitude: 53.9, transponder: '4321' });
  send(page, 'delta', delta([Object.assign({}, b)], []));
  agree(page, [a, b, t], 'the pilot moved');
  Object.assign(t, { frequency: '121.800', visual_range: 40, name: 'Another Name' });
  Object.assign(a, { callsign: 'EIN200' });
  send(page, 'delta', delta([Object.assign({}, t), Object.assign({}, a)], []));
  agree(page, [a, b, t], 'a frequency, a name and a callsign changed');
  send(page, 'delta', delta([], [a]));
  agree(page, [b, t], 'a pilot went');
  send(page, 'delta', delta([], [b, t]));
  agree(page, [], 'everyone went');
  send(page, 'delta', delta([a], []));
  agree(page, [a], 'one came back');
});

run('two with the same callsign', () => {
  const a = pilot('DUP'), b = pilot('DUP', { altitude: 9000 }), page = open([]);
  send(page, 'snapshot', [a, b]);
  agree(page, [a, b], 'both');
  send(page, 'delta', delta([], [a]));
  agree(page, [b], 'one went');
});

run('the stream breaks and comes back', () => {
  const a = pilot('EIN100'), b = pilot('RYR1'), c = pilot('BAW7'), page = open([a, b]);
  send(page, 'snapshot', [a, b]);
  const well = page.state();
  same(well, live('updating'), 'the page while it is live');
  page.stream.broken(false);
  settle();
  check(page.state().startsWith(beginning('not_updating')), 'the page says that it is not live: ' + page.state());
  agree(page, [a, b], 'broken');
  same(streams.length, 1, 'streams while the browser tries again by itself');
  a.altitude = 7000;
  send(page, 'snapshot', [Object.assign({}, a), c]); /* who went meanwhile is not told apart */
  agree(page, [a, c], 'back');
  same(page.state(), well, 'the page says it is live again');
});

run('a proxy answers for the server while it restarts', () => {
  const a = pilot('EIN100'), b = pilot('RYR1'), page = open([a]);
  send(page, 'snapshot', [a]);
  for (let i = 1; i <= 3; i++) {
    page.stream.broken(true); /* 502: the browser gives up */
    settle(1000);
    same(streams.length, i, 'streams right after answer ' + i);
    settle(15000);
    same(streams.length, i + 1, 'streams 15 s after answer ' + i);
    check(page.state().startsWith(beginning('not_updating')), 'the page says that it is not live: ' + page.state());
  }
  send(page, 'snapshot', [b]);
  agree(page, [b], 'back');
  same(page.state(), live('updating'), 'the page while it is live');
});

run('a tab nobody looks at', () => {
  const a = pilot('EIN100'), b = pilot('RYR1'), page = open([a]);
  const running = () => streams.filter((s) => s.readyState !== 2).length;
  send(page, 'snapshot', [a]);
  page.hide(true);
  settle(60000);
  same(running(), 0, 'streams of a hidden tab');
  page.hide(false);
  same(running(), 1, 'streams when it is looked at again');
  send(page, 'snapshot', [b]);
  agree(page, [b], 'looked at again');
  page.stream.broken(true);
  page.hide(true);
  settle(60000);
  same(running(), 0, 'streams of a hidden tab whose stream broke');
  page.hide(false);
  settle(60000);
  same(running(), 1, 'streams after that');
});

run('nobody online, and the map', () => {
  const page = open([]);
  send(page, 'snapshot', []);
  agree(page, [], 'nobody');
  same(page.map.view, 'default', 'the map without traffic');
});

run('a row and its card', () => {
  const a = pilot('EIN100', { flight_plan: { aircraft_short: 'A320', departure: 'EIDW', arrival: 'EGLL', altitude: '35000', route: 'LIFFY' } });
  const page = open([a]);
  send(page, 'snapshot', [a]);
  same(page.card().hidden, true, 'the card before');
  page.row(a).cells[0].click();
  settle();
  same(page.card().hidden, false, 'the card');
  const says = () => page.card().querySelectorAll('dt').map((dt, i) => [dt.textContent, page.card().querySelectorAll('dd')[i].textContent]);
  same(page.card().querySelector('.sub').textContent, a.name + ' · ' + a.cid + ' · A320', 'under the callsign');
  same(says(), [[live('card_altitude'), live('altitude', { feet: '3,000' })], [live('card_speed'), live('speed', { knots: 180 })],
    [live('card_heading'), '090°'], [live('card_squawk'), '1200'], [live('card_flight'), 'EIDW → EGLL'],
    [live('card_cruise'), '35000']], 'the card');
  same([page.card().querySelector('h3').textContent, page.card().querySelector('.route').textContent], ['EIN100', 'LIFFY'],
    'callsign and route');
  same(page.map.at, [a.latitude, a.longitude], 'the map goes there');
  check(page.row(a).classList.contains('sel'), 'the row is marked');
  a.altitude = 4000;
  send(page, 'delta', delta([Object.assign({}, a)], []));
  same(says()[0][1], live('altitude', { feet: '4,000' }), 'the card follows');
  send(page, 'delta', delta([], [a]));
  same(page.card().hidden, true, 'the card of someone who went');
});

run('Kick, for who may', () => {
  const kick = (page, c) => {
    const f = page.row(c).querySelector('form');
    return f ? f.querySelector('[name=id]').value : null;
  };
  const p = pilot('EIN100'), sup = pilot('SUP1', { network_rating: 11, cid: 5 });
  let page = open([], { cid: 7, rating: 11 });
  send(page, 'snapshot', []);
  send(page, 'delta', delta([p, sup], []));
  same([kick(page, p), kick(page, sup)], [p.id, null], 'a supervisor: a pilot, another supervisor');
  same(page.row(p).cells.length, COLUMNS.pilots.length + 1, 'cells in the row');
  same(page.row(p).querySelector('[name=csrf]').value, 'token', 'the form carries its token');
  page = open([], { cid: 1, rating: 12 });
  send(page, 'snapshot', [p, sup]);
  same([kick(page, p), kick(page, sup)], [p.id, sup.id], 'an administrator');
  page = open([]);
  send(page, 'snapshot', [p]);
  same([kick(page, p), page.row(p).cells.length], [null, COLUMNS.pilots.length], 'a visitor');
});

run('the card of a controller', () => {
  const c = atc('EIDW_TWR', { network_rating: 0 }), page = open([c]);
  send(page, 'snapshot', [c]);
  page.row(c).cells[0].click();
  settle();
  same(page.card().querySelectorAll('dt').map((n) => n.textContent),
    ['card_frequency', 'card_facility', 'card_rating', 'card_range'].map((k) => live(k)), 'what each value is');
  same(page.card().querySelectorAll('dd').map((n) => n.textContent),
    ['118.600', 'TWR', live('rating_suspended'), live('range', { miles: 50 })], 'the values');
});

run('the map around the traffic', () => {
  const page = open([]), box = page.card().parentNode;
  same(box.querySelector('.map-legend').querySelectorAll('span').map((n) => n.textContent),
    ['ground', 'low', 'middle', 'high', 'atc'].map((k) => live('legend_' + k)), 'the legend');
  same(page.map.credit, live('map_credit', { link_start: '<a href="https://www.openstreetmap.org/copyright">', link_end: '</a>' }),
    'the credit');
  same(page.card().querySelector('button').getAttribute('aria-label'), live('close'), 'the button that closes the card');
});

/* Made-up texts: Polish has a form of its own for 2 to 4. */
run('a language with more plural forms, and markup in a text', () => {
  const texts = Object.assign({}, LIVE, { 'range.one': '{miles} mila', 'range.few': '{miles} mile', 'range.many': '{miles} mil',
    'range.other': '{miles} mili', updating: '<b>{nobody}</b>', map_credit: '<i>{link_start}A&B{link_end}' });
  delete texts.range;
  const who = [1, 3, 40].map((n, i) => atc('CTR' + i, { visual_range: n }));
  let page = open(who, null, { lang: 'pl', texts: texts });
  send(page, 'snapshot', who);
  same(who.map((c) => page.cell(c, 'range')), ['1 mila', '3 mile', '40 mil'], 'ranges');
  same(page.state(), '<b>{nobody}</b>', 'a text is text, and a placeholder nobody fills stays');
  same(page.map.credit, '&lt;i&gt;<a href="https://www.openstreetmap.org/copyright">A&amp;B</a>', 'the credit is escaped');
  page = open(who, null, { lang: 'not a language', texts: texts });
  send(page, 'snapshot', who);
  same(who.map((c) => page.cell(c, 'range')), ['1 mila', '3 mili', '40 mili'], 'ranges in a language nobody knows');
});

run('every text the script asks for is in the locale, and the other way round', () => {
  const src = fs.readFileSync(script, 'utf8');
  const asked = new Set(Array.from(src.matchAll(/\bt\('(\w+)'/g), (m) => m[1]));
  const there = new Set(Object.keys(LIVE).map((k) => k.replace(/\.\w+$/, '')));
  same(Array.from(asked).filter((k) => !there.has(k)), [], 'asked for and not there');
  same(Array.from(there).filter((k) => !asked.has(k)), [], 'there and never asked for');
});

run('what the script looks for is on the page', () => {
  const src = fs.readFileSync(path.join(root, 'src/web/pages.c'), 'utf8');
  const wanted = fs.readFileSync(script, 'utf8').match(/getElementById\('[^']+'\)/g).map((s) => s.slice(16, -2));
  check(wanted.length >= 3, 'ids looked for: ' + wanted);
  wanted.forEach((id) => check(src.includes('id=\\"' + id + '\\"'), 'src/web/pages.c has no id ' + id));
});

console.log('live.js: ' + checks + ' checks, ' + failures + ' failures');
process.exit(failures ? 1 : 0);
