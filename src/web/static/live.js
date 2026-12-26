// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

/* Overview: live tables and a traffic map, fed by /api/v1/live (SSE).
 *
 * Leaflet provides tiles and pan/zoom; every aircraft and controller is drawn
 * on one canvas inside a Leaflet pane, so panning moves it with the tiles at
 * no cost. Positions are projected to Web Mercator once per update, so a
 * redraw is a multiply-add per client plus a pre-rotated sprite blit. Data
 * updates, table writes and redraws coalesce into one animation frame.
 * All text reaches the DOM through textContent. Its words are in locale/
 * ([web.live] of web.toml); the page has them in the reader's language. */
(function () {
  'use strict';

  var LEAFLET = 'https://unpkg.com/leaflet@1.9.4/dist/';
  var LEAFLET_JS_SRI = 'sha256-20nQCchB9co0qIjJZRGuk2/Z9VM+kNiyxNV1lvTlZBo=';
  var LEAFLET_CSS_SRI = 'sha256-p4NxAoJBhIIN+hmNHrzRCf9tD/miZyoHS5obTRR9BMY=';
  var MAX_LAT = 85.0511287798;
  var ROTATIONS = 72; /* sprite headings: one per 5 degrees */
  var GLYPH = 22; /* aircraft sprite size, CSS pixels */
  var PICK_RADIUS = 12;
  var LABEL_ZOOM = 7; /* always label at or above this zoom ... */
  var LABEL_MAX = 150; /* ... or when this few are in view */

  /* ---------- texts ---------- */

  var TEXT = JSON.parse(document.getElementById('text').textContent);
  var plural;
  try {
    plural = new Intl.PluralRules(document.documentElement.lang);
  } catch (e) {
    plural = new Intl.PluralRules('en'); /* a language the browser has not heard of */
  }

  /* The text with its {placeholders} filled in: t('range', {miles: 40}). One
   * with plural forms (range.one, range.other) goes by its first value that
   * is a number. */
  function t(key, values) {
    var text = TEXT[key], n;
    if (text === undefined) {
      n = Object.values(values || {}).find(function (v) { return typeof v === 'number'; });
      text = TEXT[key + '.' + plural.select(n || 0)];
      if (text === undefined) text = TEXT[key + '.other'];
      if (text === undefined) return key;
    }
    return text.replace(/\{(\w+)\}/g, function (whole, name) {
      return values && name in values ? String(values[name]) : whole;
    });
  }

  var RATINGS = [t('rating_inactive'), t('rating_suspended'), 'OBS', 'S1', 'S2', 'S3', 'C1', 'C2', 'C3', 'I1', 'I2', 'I3', 'SUP', 'ADM'];
  var FACILITIES = ['OBS', 'FSS', 'DEL', 'GND', 'TWR', 'APP', 'CTR'];
  var FACILITY_COLORS = ['#8a8a85', '#7b2d26', '#2e8b57', '#2e8b57', '#2e8b57', '#d4880f', '#c0392b'];
  var BANDS = [
    { label: t('legend_ground'), color: '#8a8a85' },
    { label: t('legend_low'), color: '#16a085' },
    { label: t('legend_middle'), color: '#2f6fdf' },
    { label: t('legend_high'), color: '#8e44ad' }
  ];
  /* Top-down airliner, nose up, in a 24x24 box. */
  var AIRCRAFT = new Path2D('M12 1.8c.8 0 1.3.9 1.3 2.2v5l7.9 4.6v1.8l-7.9-2.4v5.3l2.5 1.8v1.5L12 20.6l-3.8 1v-1.5l2.5-1.8v-5.3l-7.9 2.4v-1.8l7.9-4.6V4c0-1.3.5-2.2 1.3-2.2z');

  /* Callsigns are not unique (two v2 sessions may share a label): clients
   * are keyed by session id, falling back to the callsign for older servers. */
  function key(c) { return c.id || c.callsign; }

  var clients = new Map(); /* key -> {c, wx, wy, tr} */
  var dirtyRows = new Set();
  var selected = null;
  var frame = 0;
  var hits = { x: [], y: [], cs: [], k: [] };
  var pointer = null;
  var map = null, canvas = null, ctx = null, tip = null, card = null;
  var sprites = null, spriteDpr = 0;
  var framed = 0; /* 0: no view yet, 1: default world view, 2: fitted to traffic */
  var synced = false; /* first snapshot in, or the stream is unavailable */
  var RETRY = 5000; /* ms until the stream is opened again, when the browser will not */

  var bodies = { atc: document.querySelector('#atc tbody'), pilot: document.querySelector('#pilots tbody') };
  var total = document.getElementById('n-total');
  var state = document.getElementById('live-state');
  var kick = document.getElementById('kick'); /* supervisors only: the form of a row's last cell */

  /* ---------- helpers ---------- */

  function el(tag, cls, text) {
    var e = document.createElement(tag);
    if (cls) e.className = cls;
    if (text != null) e.textContent = text;
    return e;
  }
  function setText(node, v) {
    if (node.textContent !== v) node.textContent = v;
  }
  function rating(r) {
    return RATINGS[r + 1] || '?';
  }
  function altitudeText(ft) {
    return ft >= 18000 ? 'FL' + String(Math.round(ft / 100)).padStart(3, '0') : t('altitude', { feet: ft.toLocaleString() });
  }
  function band(c) {
    if (c.groundspeed < 40) return 0;
    return c.altitude < 10000 ? 1 : c.altitude < 24000 ? 2 : 3;
  }
  function onMap(c) {
    return !(c.latitude === 0 && c.longitude === 0);
  }
  function schedule() {
    if (!frame) frame = requestAnimationFrame(render);
  }

  /* Web Mercator at zoom 0 (a 256-pixel world), as Leaflet's EPSG:3857. */
  function project(e) {
    var lat = Math.max(-MAX_LAT, Math.min(MAX_LAT, e.c.latitude));
    var s = Math.sin(lat * Math.PI / 180);
    e.wx = (e.c.longitude + 180) / 360 * 256;
    e.wy = (0.5 - Math.log((1 + s) / (1 - s)) / (4 * Math.PI)) * 256;
  }

  /* ---------- data ---------- */

  function upsert(c) {
    var e = clients.get(key(c));
    if (!e) {
      e = { c: c, wx: 0, wy: 0, tr: null };
      clients.set(key(c), e);
    }
    e.c = c;
    e.gone = false;
    project(e);
    dirtyRows.add(key(c));
  }

  function remove(cs) {
    if (!clients.has(cs)) return;
    dirtyRows.add(cs);
    clients.get(cs).gone = true;
  }

  function onSnapshot(d) {
    var seen = new Set();
    synced = true;
    d.clients.forEach(function (c) {
      seen.add(key(c));
      upsert(c);
    });
    clients.forEach(function (e, cs) {
      if (!seen.has(cs)) remove(cs);
    });
    fit();
    schedule();
  }

  function onDelta(d) {
    d.upsert.forEach(upsert);
    (d.remove_ids || d.remove).forEach(remove);
    schedule();
  }

  /* ---------- tables ---------- */

  function adoptRows() {
    document.querySelectorAll('tr[data-cs]').forEach(function (tr) {
      clients.set(tr.dataset.cs, { c: null, wx: 0, wy: 0, tr: tr });
    });
  }

  /* As the server draws it. The account behind may be rated higher than the
   * session; then the server refuses and says so. */
  function mayKick(c) {
    var mine = Number(kick.dataset.rating);
    return !!c.id && (mine >= 12 || c.network_rating < mine || String(c.cid) === kick.dataset.cid);
  }

  function rowFor(e) {
    if (e.tr) return e.tr;
    var tb = bodies[e.c.kind === 'atc' ? 'atc' : 'pilot'];
    if (!tb) return null;
    var empty = tb.querySelector('tr.empty');
    if (empty) empty.remove();
    var tr = el('tr');
    tr.dataset.cs = key(e.c);
    var n = tb.closest('table').tHead.rows[0].cells.length;
    for (var i = 0; i < n; i++) tr.appendChild(el('td'));
    tr.cells[0].className = 'cs';
    if (kick && tr.cells[7]) {
      tr.cells[7].className = 'act';
      if (mayKick(e.c)) {
        tr.cells[7].appendChild(kick.content.cloneNode(true));
        tr.cells[7].querySelector('[name=id]').value = e.c.id;
      }
    }
    tb.appendChild(tr);
    e.tr = tr;
    return tr;
  }

  function fillRow(e) {
    var c = e.c, tr = rowFor(e);
    if (!tr) return;
    var name = tr.cells[1], who = c.name + '\u0000' + c.cid;
    if (tr.dataset.label !== c.callsign) {
      tr.dataset.label = c.callsign;
      tr.cells[0].textContent = c.callsign;
      if (c.v2) {
        var mark = el('span', 'muted', 'v2');
        mark.title = t('v2_session');
        tr.cells[0].append(' ', mark);
      }
    }
    if (name.dataset.k !== who) {
      name.dataset.k = who;
      name.replaceChildren(document.createTextNode(c.name + ' '), el('span', 'muted', String(c.cid)));
    }
    setText(tr.cells[2], rating(c.network_rating));
    if (c.kind === 'atc') {
      setText(tr.cells[3], c.frequency || '—');
      setText(tr.cells[4], FACILITIES[c.facility] || '?');
      setText(tr.cells[5], t('range', { miles: c.visual_range }));
    } else {
      setText(tr.cells[3], t('altitude', { feet: c.altitude }));
      setText(tr.cells[4], t('speed', { knots: c.groundspeed }));
      setText(tr.cells[5], c.transponder);
    }
    setText(tr.cells[6], c.client || '—');
    tr.classList.toggle('sel', key(c) === selected);
  }

  function flushRows() {
    dirtyRows.forEach(function (cs) {
      var e = clients.get(cs);
      if (!e) return;
      if (e.gone) {
        if (e.tr) {
          var tb = e.tr.parentNode;
          e.tr.remove();
          if (tb && !tb.querySelector('tr[data-cs]')) {
            var row = el('tr', 'empty');
            var td = el('td', null, tb.parentNode.id === 'atc' ? t('no_controllers') : t('no_pilots'));
            td.colSpan = tb.parentNode.tHead.rows[0].cells.length;
            row.appendChild(td);
            tb.appendChild(row);
          }
        }
        clients.delete(cs);
        if (cs === selected) select(null);
      } else if (e.c) {
        fillRow(e);
      }
    });
    dirtyRows.clear();
    if (total) setText(total, String(clients.size));
    if (selected) fillCard();
  }

  function onRowClick(ev) {
    if (ev.target.closest('form, button, a, input')) return;
    var tr = ev.target.closest('tr[data-cs]');
    if (tr) select(tr.dataset.cs, true);
  }

  /* ---------- selection and card ---------- */

  function select(cs, pan) {
    var prev = selected && clients.get(selected);
    if (prev && prev.tr) prev.tr.classList.remove('sel');
    selected = cs;
    var e = cs && clients.get(cs);
    if (e && e.tr) e.tr.classList.add('sel');
    if (pan && map && framed && e && e.c && onMap(e.c)) map.panTo([e.c.latitude, e.c.longitude]);
    fillCard();
    schedule();
  }

  function buildCard(container) {
    card = el('div', 'map-card');
    card.hidden = true;
    var close = el('button', null, '×');
    close.type = 'button';
    close.setAttribute('aria-label', t('close'));
    close.addEventListener('click', function () { select(null); });
    card.append(close, el('h3'), el('div', 'sub'), el('dl'));
    L.DomEvent.disableClickPropagation(card);
    L.DomEvent.disableScrollPropagation(card);
    container.appendChild(card);
  }

  function fillCard() {
    if (!card) return;
    var e = selected && clients.get(selected), c = e && e.c;
    card.hidden = !c;
    if (!c) return;
    var rows = [], fp = c.flight_plan, sub = c.name + ' · ' + c.cid;
    if (c.kind === 'atc') {
      rows.push([t('card_frequency'), c.frequency], [t('card_facility'), FACILITIES[c.facility] || '?'],
        [t('card_rating'), rating(c.network_rating)], [t('card_range'), t('range', { miles: c.visual_range })]);
    } else {
      if (fp && fp.aircraft_short) sub += ' · ' + fp.aircraft_short;
      rows.push([t('card_altitude'), altitudeText(c.altitude)],
        [t('card_speed'), t('speed', { knots: c.groundspeed })],
        [t('card_heading'), String(c.heading).padStart(3, '0') + '°'], [t('card_squawk'), c.transponder]);
      if (fp) rows.push([t('card_flight'), (fp.departure || '????') + ' → ' + (fp.arrival || '????')],
        [t('card_cruise'), fp.altitude || '—']);
    }
    card.children[1].textContent = c.callsign;
    card.children[2].textContent = sub;
    var dl = el('dl');
    rows.forEach(function (r) { dl.append(el('dt', null, r[0]), el('dd', null, r[1])); });
    if (c.kind !== 'atc' && fp && fp.route) dl.append(el('dd', 'route', fp.route));
    card.children[3].replaceWith(dl);
  }

  /* ---------- drawing ---------- */

  function buildSprites(dpr) {
    var px = Math.ceil(GLYPH * dpr);
    sprites = BANDS.map(function (b) {
      var set = [];
      for (var i = 0; i < ROTATIONS; i++) {
        var s = document.createElement('canvas');
        s.width = s.height = px;
        var g = s.getContext('2d');
        g.translate(px / 2, px / 2);
        g.rotate(i * 2 * Math.PI / ROTATIONS);
        g.scale(px / 24, px / 24);
        g.translate(-12, -12);
        g.lineJoin = 'round';
        g.lineWidth = 2;
        g.strokeStyle = 'rgba(255,255,255,.9)';
        g.stroke(AIRCRAFT);
        g.fillStyle = b.color;
        g.fill(AIRCRAFT);
        set.push(s);
      }
      return set;
    });
    spriteDpr = dpr;
  }

  /* The canvas lives in a Leaflet pane, so panning moves it with the tiles
   * for free; it covers the view plus PAD on every side and is redrawn only
   * when a pan ends, the zoom changes or data arrives. Everything below is in
   * Leaflet layer pixels; hits are kept in the same space for picking. */
  var PAD = 0.5;
  var drawn = null; /* {origin, zoom, x, y}: the view the canvas was drawn for */
  var zooming = false;

  function render() {
    frame = 0;
    if (dirtyRows.size) flushRows();
    if (map && framed && !zooming) draw();
  }

  function draw() {
    var size = map.getSize(), dpr = window.devicePixelRatio || 1;
    var px = Math.round(size.x * PAD), py = Math.round(size.y * PAD);
    var cw = size.x + 2 * px, chh = size.y + 2 * py;
    var tl = map.containerPointToLayerPoint([-px, -py]).round();
    var w = Math.round(cw * dpr), h = Math.round(chh * dpr);
    if (canvas.width !== w || canvas.height !== h) {
      canvas.width = w;
      canvas.height = h;
      canvas.style.width = cw + 'px';
      canvas.style.height = chh + 'px';
    }
    if (spriteDpr !== dpr) buildSprites(dpr);
    L.DomUtil.setPosition(canvas, tl);
    drawn = { origin: map.getPixelOrigin(), zoom: map.getZoom(), x: tl.x, y: tl.y };

    /* Layer pixel of a client: its zoom-0 Mercator point scaled, minus the
     * pixel origin. Canvas pixel: that minus the canvas's top-left. */
    var k = Math.pow(2, drawn.zoom), world = 256 * k, half = GLYPH / 2;
    var origin = map.getPixelOrigin(), ox = origin.x + tl.x, oy = origin.y + tl.y;
    var sel = null, n = 0;
    ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
    ctx.clearRect(0, 0, cw, chh);
    hits.x.length = hits.y.length = hits.cs.length = hits.k.length = 0;

    /* A client is drawn once per world copy in view. */
    function each(e, fn) {
      var y = e.wy * k - oy;
      if (y < -GLYPH || y > chh + GLYPH) return;
      var x = e.wx * k - ox;
      for (x -= world * Math.floor((x + GLYPH) / world); x < cw + GLYPH; x += world) {
        fn(x, y);
        hits.x.push(x + tl.x);
        hits.y.push(y + tl.y);
        hits.cs.push(e.c.callsign);
        hits.k.push(key(e.c));
        if (key(e.c) === selected && !sel) sel = { e: e, x: x, y: y };
      }
    }

    /* Controllers first, so aircraft draw on top. */
    ctx.lineWidth = 2;
    ctx.strokeStyle = '#fff';
    clients.forEach(function (e) {
      var c = e.c;
      if (!c || e.gone || c.kind !== 'atc' || !onMap(c)) return;
      ctx.fillStyle = FACILITY_COLORS[c.facility] || FACILITY_COLORS[0];
      each(e, function (x, y) {
        ctx.beginPath();
        ctx.arc(x, y, c.facility === 0 ? 3.5 : 5.5, 0, 2 * Math.PI);
        ctx.fill();
        ctx.stroke();
      });
    });
    clients.forEach(function (e) {
      var c = e.c;
      if (!c || e.gone || c.kind === 'atc' || !onMap(c)) return;
      var img = sprites[band(c)][Math.round((((c.heading % 360) + 360) % 360) * ROTATIONS / 360) % ROTATIONS];
      each(e, function (x, y) {
        ctx.drawImage(img, x - half, y - half, GLYPH, GLYPH);
        if (x >= px && x <= px + size.x && y >= py && y <= py + size.y) n++;
      });
    });

    if (sel) drawSelection(sel, k);
    drawLabels(n, tl);
  }

  function drawSelection(s, k) {
    var c = s.e.c;
    if (c.kind === 'atc' && c.visual_range > 0) {
      var mpp = 40075016.686 * Math.cos(c.latitude * Math.PI / 180) / (256 * k);
      ctx.beginPath();
      ctx.arc(s.x, s.y, c.visual_range * 1852 / mpp, 0, 2 * Math.PI);
      ctx.fillStyle = 'rgba(192,57,43,.08)';
      ctx.fill();
      ctx.lineWidth = 1.5;
      ctx.strokeStyle = 'rgba(192,57,43,.6)';
      ctx.stroke();
    }
    ctx.beginPath();
    ctx.arc(s.x, s.y, 13, 0, 2 * Math.PI);
    ctx.lineWidth = 2.5;
    ctx.strokeStyle = '#f2b705';
    ctx.stroke();
  }

  /* Callsign labels right of each symbol. A label is skipped if it would
   * overlap one already placed; the selected client is placed first.
   * Placed boxes are bucketed on a coarse grid, so each check is O(1). */
  var LABEL_H = 14, CELL_W = 64, CELL_H = 32;
  var labelWidth = new Map();

  function drawLabels(inView, tl) {
    var all = map.getZoom() >= LABEL_ZOOM || inView <= LABEL_MAX;
    var grid = new Map(), order = [];
    for (var i = 0; i < hits.cs.length; i++) {
      if (hits.k[i] === selected) order.unshift(i);
      else if (all) order.push(i);
    }
    ctx.font = '600 11px system-ui, -apple-system, "Segoe UI", sans-serif';
    ctx.textBaseline = 'middle';
    ctx.lineJoin = 'round';
    ctx.lineWidth = 3;
    ctx.strokeStyle = 'rgba(255,255,255,.9)';
    ctx.fillStyle = '#1d1d1b';
    order.forEach(function (j) {
      var cs = hits.cs[j], w = labelWidth.get(cs);
      if (w === undefined) {
        w = Math.ceil(ctx.measureText(cs).width) + 4;
        labelWidth.set(cs, w);
      }
      var x = hits.x[j] - tl.x + 10, y = hits.y[j] - tl.y - LABEL_H / 2;
      var gx0 = Math.floor(x / CELL_W), gx1 = Math.floor((x + w) / CELL_W);
      var gy0 = Math.floor(y / CELL_H), gy1 = Math.floor((y + LABEL_H) / CELL_H), gx, gy, b, q;
      for (gx = gx0; gx <= gx1; gx++) for (gy = gy0; gy <= gy1; gy++) {
        b = grid.get(gx + ',' + gy);
        if (b) for (q = 0; q < b.length; q += 4)
          if (x < b[q] + b[q + 2] && b[q] < x + w && y < b[q + 1] + LABEL_H && b[q + 1] < y + LABEL_H) return;
      }
      for (gx = gx0; gx <= gx1; gx++) for (gy = gy0; gy <= gy1; gy++) {
        var key = gx + ',' + gy;
        b = grid.get(key);
        if (!b) grid.set(key, b = []);
        b.push(x, y, w, 0);
      }
      ctx.strokeText(cs, x, y + LABEL_H / 2);
      ctx.fillText(cs, x, y + LABEL_H / 2);
    });
  }

  /* Leaflet's zoom animation: scale the last drawing into the new view, as
   * Leaflet's own vector renderers do; zoomend then redraws it crisp. Pixel
   * coordinates scale exactly with 2^zoom, so the canvas corner maps to
   * (origin + corner) * scale - new origin. */
  function animateZoom(ev) {
    zooming = true;
    if (!drawn) return;
    var scale = map.getZoomScale(ev.zoom, drawn.zoom);
    var newOrigin = map.project(ev.center, ev.zoom).subtract(map.getSize().divideBy(2))
      .subtract(map.containerPointToLayerPoint([0, 0])).round();
    var corner = drawn.origin.add([drawn.x, drawn.y]).multiplyBy(scale).subtract(newOrigin);
    L.DomUtil.setTransform(canvas, corner, scale);
  }

  /* ---------- pointer ---------- */

  function pick(cp) {
    var p = map.containerPointToLayerPoint(cp), best = null, bd = PICK_RADIUS * PICK_RADIUS;
    for (var i = 0; i < hits.cs.length; i++) {
      var dx = hits.x[i] - p.x, dy = hits.y[i] - p.y, d = dx * dx + dy * dy;
      if (d <= bd) {
        bd = d;
        best = hits.k[i];
      }
    }
    return best;
  }

  function hover() {
    var cs = pointer && pick(pointer), e = cs && clients.get(cs);
    map.getContainer().classList.toggle('hot', !!e);
    tip.hidden = !e;
    if (!e) return;
    var c = e.c;
    tip.textContent = c.callsign + ' · ' + (c.kind === 'atc' ? c.frequency : altitudeText(c.altitude));
    tip.style.left = pointer.x + 'px';
    tip.style.top = pointer.y + 'px';
  }

  /* ---------- map ---------- */

  /* Frame the traffic once, when the first positions are known. The map has
   * no view (and fetches no tiles) until then, so it never loads a throwaway
   * world view first. */
  function fit() {
    if (!map || !synced || framed === 2) return;
    var pts = [];
    clients.forEach(function (e) {
      if (e.c && !e.gone && onMap(e.c)) pts.push([e.c.latitude, e.c.longitude]);
    });
    if (!pts.length) {
      if (!framed) map.setView([53.42, -6.27], 5); /* EIDW, Dublin Airport */
      framed = framed || 1;
      return;
    }
    framed = 2;
    map.fitBounds(pts, { maxZoom: 6, padding: [40, 40], animate: false });
  }

  function legend(container) {
    var box = el('div', 'map-legend');
    BANDS.concat([{ label: t('legend_atc'), color: FACILITY_COLORS[6], ring: true }]).forEach(function (b) {
      var item = el('span', null, b.label), dot = el('i');
      dot.style.background = b.color;
      if (b.ring) dot.style.boxShadow = '0 0 0 1.5px #fff inset';
      item.prepend(dot);
      box.appendChild(item);
    });
    container.appendChild(box);
  }

  /* Leaflet takes the credit as HTML: ours is the link, and the words around
   * and in it are escaped. */
  function credit() {
    return t('map_credit', { link_start: '\u0001', link_end: '\u0002' })
      .replace(/&/g, '&amp;').replace(/</g, '&lt;').replace(/>/g, '&gt;')
      .replace('\u0001', '<a href="https://www.openstreetmap.org/copyright">').replace('\u0002', '</a>');
  }

  function startMap() {
    var box = document.getElementById('map');
    if (!box || !window.L) return;
    box.hidden = false;
    map = L.map(box, { worldCopyJump: true, minZoom: 2, maxZoom: 12 });
    fit();
    L.tileLayer('https://tile.openstreetmap.org/{z}/{x}/{y}.png', {
      maxZoom: 12,
      referrerPolicy: 'strict-origin-when-cross-origin',
      attribution: credit()
    }).addTo(map);

    var pane = map.createPane('traffic');
    pane.style.zIndex = 450; /* above tiles and overlays, below markers and popups */
    pane.style.pointerEvents = 'none';
    canvas = el('canvas', 'traffic leaflet-zoom-animated');
    ctx = canvas.getContext('2d');
    pane.appendChild(canvas);
    tip = el('div', 'map-tip');
    tip.hidden = true;
    box.appendChild(tip);
    buildCard(box);
    legend(box);

    map.on('moveend resize viewreset', schedule);
    map.on('zoomend', function () {
      zooming = false;
      schedule();
    });
    map.on('zoomanim', animateZoom);
    map.on('mousemove', function (ev) {
      pointer = ev.containerPoint;
      hover();
    });
    map.on('mouseout', function () {
      pointer = null;
      hover();
    });
    map.on('click', function (ev) { select(pick(ev.containerPoint)); });
    document.addEventListener('keydown', function (ev) {
      if (ev.key === 'Escape' && selected) select(null);
    });
    schedule();
  }

  function loadLeaflet() {
    var css = el('link');
    css.rel = 'stylesheet';
    css.href = LEAFLET + 'leaflet.css';
    css.integrity = LEAFLET_CSS_SRI;
    css.crossOrigin = '';
    var js = el('script');
    js.src = LEAFLET + 'leaflet.js';
    js.integrity = LEAFLET_JS_SRI;
    js.crossOrigin = '';
    js.onload = startMap;
    document.head.append(css, js);
  }

  /* ---------- start ---------- */

  adoptRows();
  Object.keys(bodies).forEach(function (k) {
    if (bodies[k]) bodies[k].addEventListener('click', onRowClick);
  });
  function unsynced() {
    if (synced) return;
    synced = true;
    fit();
  }

  /* Whether what is on the page is what is happening. */
  var live = null; /* not known yet */
  function tell(now) {
    if (!state || now === live) return;
    live = now;
    state.classList.toggle('stale', !live);
    setText(state, live ? t('updating')
      : t('not_updating', { time: new Date().toLocaleTimeString([], { hour: '2-digit', minute: '2-digit' }) }));
  }

  /* The browser reopens a stream that broke, but gives up for good on an
   * answer that is none: a proxy's 502 while the server restarts, or 503
   * when too many are watching. Then it is up to us. */
  var stream = null, retry = 0;
  function listen() {
    var es = stream = new EventSource('/api/v1/live');
    es.addEventListener('error', function () {
      if (es !== stream) return;
      unsynced();
      tell(false);
      if (es.readyState !== 2) return; /* 2: closed */
      stream = null;
      retry = setTimeout(watch, RETRY + Math.random() * RETRY);
    });
    es.addEventListener('snapshot', function (ev) {
      if (es !== stream) return;
      onSnapshot(JSON.parse(ev.data));
      tell(true);
    });
    es.addEventListener('delta', function (ev) {
      if (es === stream) onDelta(JSON.parse(ev.data));
    });
  }

  /* Only while someone looks. A browser has six connections to a server
   * (without HTTP/2) and a stream keeps one: with the overview open in six
   * tabs, no further page of the site would load. */
  function watch() {
    clearTimeout(retry);
    if (document.hidden) {
      if (stream) stream.close();
      stream = null;
    } else if (!stream) {
      listen();
    }
  }
  if (window.EventSource) {
    document.addEventListener('visibilitychange', watch);
    watch();
    setTimeout(unsynced, 3000);
  } else {
    synced = true;
  }
  loadLeaflet();
})();
