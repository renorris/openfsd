// SPDX-FileCopyrightText: 2026 Reese Norris
// SPDX-License-Identifier: MIT

"use strict";
const strips = location.pathname.endsWith("/strips");
const key = location.hash.slice(1);
const find = selector => document.querySelector(selector);
const modal = find("dialog"), main = find("main"), nav = find("nav");
const statusLine = find("#status");
let session, records, art, stamp, documentAt = 0, updating = false, acting = false, diff = true;
const element = (tag, parent, text = "", cls = "") => {
    const el = document.createElement(tag);
    el.className = cls;
    el.textContent = text;
    parent.append(el);
    return el;
};
function button(parent, text, onClick, cls) {
    const b = element("button", parent, text, cls);
    b.onclick = onClick;
    return b;
}
function input(parent, name, value = "", max = 160) {
    const i = element("input", element("label", parent, name));
    i.maxLength = max;
    i.value = value;
    return i;
}
function select(parent, name, choices, value) {
    const box = element("select", element("label", parent, name));
    for (const [v, label] of choices) element("option", box, label).value = v;
    if (value !== undefined) box.value = value;
    return box;
}
function panel(name) {
    const box = element("section", main);
    element("h2", box, name);
    return box;
}
function editor(title) {
    const body = find("dialog div");
    body.replaceChildren();
    find("dialog output").textContent = "";
    const top = element("div", body, "", "row");
    button(top, "Close", () => modal.close());
    element("strong", top, title);
    modal.showModal();
    return body;
}
async function request(path, action) {
    const options = {headers: {"X-Display-Key": key}, cache: "no-store", redirect: "error"};
    if (action) Object.assign(options, {method: "POST", body: JSON.stringify(action)});
    const response = await fetch(path, options);
    if (!response.ok) throw new Error(await response.text());
    return response;
}
async function send(...args) {
    if (acting) return;
    acting = true;
    try {
        await request("action", args);
        modal.close();
        stamp = null;
    } catch (e) {
        if (!modal.open) editor("Display message");
        find("dialog output").textContent = e.message;
    } finally {
        acting = false;
        if (!modal.open) refresh();
    }
}
const types = ["Departure", "Arrival", "Handwritten", "White separator", "Red separator",
               "Green separator", "Half strip left", "Half strip right", "Blank"];
function stripEditor(f, s, places) {
    const body = editor(s ? s.flight || types[s.type] : "New strip");
    const tools = element("div", body, "", "row");
    const type = select(tools, "Type", types.map((v, i) => [i, v]).slice(s ? 0 : 2), s ? s.type : 8);
    type.disabled = !!s && s.type < 2;
    const offset = select(tools, "Offset", [[0, "Normal"], [1, "Offset"]], Number(!!s?.offset));
    const slots = places.filter(p => s || p.pos[0] === f.id);
    const target = select(tools, "Destination", slots.map((p, i) => [i, p.name]));
    const index = input(tools, "Insert at (1 = top, blank = end)", "", 5);
    const pos = () => [...slots[+target.value].pos, index.value ? Math.max(0, Number(index.value) - 1) : -1];
    if (s) {
        button(tools, "Move / push", () => send("move", [f.id, s.strip, pos()]));
        button(tools, "Remove", () => send("remove", [f.id, s.strip]), "danger");
        if (f.flightStripsConfiguration.lockSeparators && [3,4,5].includes(s.type)) return;
    }
    const grid = element("div", body, "", "grid");
    const boxes = [];
    const labels = ["Aircraft", "Revision", "Equipment", "CID", "Beacon", "Time / fix", "Altitude",
                    "Origin / estimate", "Route", "Remarks"];
    const populate = () => {
        const n = +type.value === 8 || +type.value < 2 ? Math.max(18, s?.fields.length || 0) : 1;
        grid.replaceChildren();
        boxes.length = 0;
        for (let i = 0; i < n; i++)
            boxes.push(input(grid, n === 1 ? "Text" : labels[i] || "Box " + (i + 1), s?.fields[i] || ""));
    };
    populate();
    type.onchange = populate;
    button(body, "Save", () => {
        const item = [s?.strip || "", s?.flight || "", false, +type.value, !!+offset.value, boxes.map(b => b.value)];
        if (s) send("edit", [f.id, item]);
        else send("new", [item, pos()]);
    }, "primary");
}
function stripView(f) {
    const cfg = f.flightStripsConfiguration;
    if (!cfg) {
        element("p", main, "No strip bays are configured for this position.");
        return;
    }
    const places = [{name: "Printer", pos: [f.id, "", 0]}];
    for (const b of cfg.stripBays || [])
        for (let i = 0; i < b.numberOfRacks; i++)
            places.push({name: b.name + " " + (i + 1), pos: [f.id, b.id, i]});
    for (const x of cfg.externalBays || []) {
        const b = art.get(x.facilityId)?.flightStripsConfiguration?.stripBays?.find(b => b.id === x.bayId);
        if (b) places.push({name: x.facilityId + " / " + b.name, pos: [x.facilityId, b.id, -1]});
    }
    if (!session.readonly) {
        button(nav, "Request flight strip", () => {
            const box = editor("Request strip");
            const aid = input(box, "Callsign", "", 15);
            button(box, "Print", () => send("print", f.id, aid.value.trim().toUpperCase()), "primary");
        });
        button(nav, "Blank strip", () => send("blank", f.id));
        button(nav, "New strip / separator", () => stripEditor(f, null, places));
    }
    const list = records.filter(s => s.strip && s.facility === f.id)
                        .sort((a,b) => a.order - b.order || a.strip.localeCompare(b.strip));
    function rack(title, items) {
        const lane = panel(title + " · " + items.length);
        for (const s of items) {
            const b = button(lane, "", () => stripEditor(f, s, places),
                             "strip t" + s.type + (s.offset ? " offset" : ""));
            b.disabled = !!session.readonly;
            if (s.away) element("strong", b, "×");
            for (const field of s.fields) if (field) element("span", b, field);
            if (!b.textContent) b.textContent = types[s.type];
        }
    }
    for (const p of places) {
        const [fac, bay, idx] = p.pos;
        if (fac !== f.id) continue;
        const rows = list.filter(s => bay ? s.bay === bay && s.rack === idx :
            !places.some(q => q.pos[0] === f.id && q.pos[1] && q.pos[1] === s.bay && q.pos[2] === s.rack));
        if (!bay && cfg.enableSeparateArrDepPrinters) {
            rack("Departure printer", rows.filter(s => s.type !== 1));
            rack("Arrival printer", rows.filter(s => s.type === 1));
        } else rack(p.name, rows);
    }
}
const fields = [
    ["Expect", "expects"], ["Sid", "sids"], ["Transition"], ["Climbout", "climbouts"],
    ["Climbvia", "climbvias"], ["InitialAlt", "initialAlts"], ["ContactInfo", "contactInfos"],
    ["LocalInfo", "localInfos"], ["DepFreq", "depFreqs"]
];
const primary = () => (session.hz / 1e6).toFixed(3);
function clearance(f, s, config) {
    const body = editor(s.aid + " · " + [s.dep, s.dest, s.cid].filter(Boolean).join(" / "));
    element("p", body, s.route);
    if (s.sent !== undefined) {
        element("p", body, s.sent);
        element("small", body, "Sent by " + s.by);
        return;
    }
    if (session.readonly) return;
    const cfg = f.tdlsConfiguration;
    const op = cfg.opConfigs?.find(x => x.id === config.opc) || cfg.opConfigs?.[0];
    const sids = (cfg.dclOpConfigsEnabled && op ? op.sids : cfg.sids) || [];
    const pick = s.picks.find(p => p[0] === (cfg.dclOpConfigsEnabled ? op?.id : "") ) || s.picks[0];
    const grid = element("div", body, "", "grid");
    const inputs = fields.map(([field, key], i) => {
        const values = i === 1 ? sids.map(x => x.name) : (cfg[key] || []).map(x => x.value);
        const box = select(grid, field.replace(/([a-z])([A-Z])/g, "$1 $2") + (cfg["mandatory" + field] ? " *" : ""),
                           ["", ...values].map(v => [v, v || "—"]));
        box.required = !!cfg["mandatory" + field];
        return box;
    });
    const sid = inputs[1], trans = inputs[2];
    const transitions = () => sids.find(x => x.name === sid.value)?.transitions || [];
    const defaults = () => {
        const t = transitions().find(x => x.name === trans.value);
        for (const [i, [name]] of fields.entries()) {
            if (i === 1 || i === 2) continue;
            const v = i === 8 && config.freq ? config.freq : t?.["default" + name] || "";
            if (v && !Array.from(inputs[i].options).some(o => o.value === v))
                element("option", inputs[i], v).value = v;
            inputs[i].value = v;
        }
    };
    sid.onchange = () => {
        trans.replaceChildren();
        element("option", trans, "—").value = "";
        for (const t of transitions()) element("option", trans, t.name).value = t.name;
        if (sid.value === pick?.[1]) trans.value = pick[2];
        defaults();
    };
    trans.onchange = defaults;
    sid.value = pick?.[1] || "";
    sid.onchange();
    const info = element("p", body);
    const values = () => inputs.map(i => i.value.replaceAll("$FREQ", primary()) || null);
    const submit = button(body, "Send PDC", () => send("send", s.aid, values()), "primary");
    grid.onchange = () => {
        submit.disabled = inputs.some(i => i.required && !i.value) || values().some(v => v && v.length > 32);
        info.textContent = submit.disabled ? "Check mandatory fields and the 32-character limit." :
            "PDC · " + values().filter(Boolean).join(" · ");
    };
    grid.onchange();
    button(body, "Dump from list", () => send("dump", s.aid), "danger");
}
function tdlsView(f) {
    const facilities = [];
    function add(x) {
        if (x.tdlsConfiguration) facilities.push(x);
        for (const child of x.childFacilities || []) add(child);
    }
    add(f);
    if (!facilities.length) {
        element("p", main, "No departure lists are configured for this position.");
        return;
    }
    button(nav, diff ? "Show staffed facilities" : "Hide staffed facilities", () => { diff = !diff; render(); });
    for (const x of facilities) {
        const hidden = x !== f && session.staffed.includes(x.id);
        if (hidden && diff) { element("small", nav, x.id + " staffed"); continue; }
        const config = records.find(r => r.config === x.id) || {};
        const panelTitle = x.id + (hidden ? " · staffed" : "");
        const lane = panel(panelTitle);
        const cfg = x.tdlsConfiguration;
        if (!session.readonly) button(lane, "Configuration", () => {
            const body = editor(panelTitle);
            const opts = cfg.dclOpConfigsEnabled ? (cfg.opConfigs || []).map(o => [o.id, o.name]) : [];
            const opc = select(body, "Operating configuration", opts.length ? opts : [["", "Default"]], config.opc);
            const freq = input(body, "Temporary departure frequency", config.freq || "", 7);
            button(body, "Use primary", () => { freq.value = primary(); });
            button(body, "Save", () => {
                if (freq.value && (!/^1[123]\d\.\d{1,3}$/.test(freq.value) || +freq.value < 118 || +freq.value >= 137)) {
                    find("dialog output").textContent = "Enter a frequency between 118 and 136.999 MHz.";
                    return;
                }
                send("config", x.id, [opc.value, freq.value]);
            }, "primary");
        });
        for (const sent of [false, true]) {
            const rows = records.filter(r => r.aid && (r.airport || r.dep) === x.id &&
                (r.sent !== undefined) === sent);
            element("h2", lane, (sent ? "PDC" : "DCL") + " · " + rows.length);
            for (const s of rows) button(lane, [s.aid, s.cid, s.dest, s.route].filter(Boolean).join("  "),
                () => clearance(x, s, config));
        }
    }
}
function render() {
    nav.replaceChildren();
    main.replaceChildren();
    const f = art.get(session.facility);
    if (!f) throw new Error("The facility changed. Reopen the position.");
    find("#position").textContent = session.position + (session.readonly ? " · Read only" : "");
    if (strips) stripView(f);
    else tdlsView(f);
}
async function refresh() {
    if (updating || acting || modal.open) return;
    updating = true;
    try {
        const data = await (await request("state")).text();
        const [next, ...rows] = JSON.parse(data);
        const reload = !art || session.artcc !== next.artcc || Date.now() - documentAt > 60000;
        if (reload) {
            const doc = await (await request("/api/artccs/" + encodeURIComponent(next.artcc))).json();
            const map = new Map();
            function walk(f) { map.set(f.id, f); for (const child of f.childFacilities || []) walk(child); }
            walk(doc.facility);
            art = map;
            documentAt = Date.now();
        }
        if (modal.open) return;
        if (reload || stamp !== data) {
            session = next;
            records = rows;
            render();
            stamp = data;
        }
        statusLine.textContent = "";
    } catch (e) {
        statusLine.textContent = e.message;
        main.replaceChildren();
        nav.replaceChildren();
        stamp = null;
    } finally {
        updating = false;
    }
}
find("#title").textContent = document.title = strips ? "Flight strips" : "Departure clearances";
refresh();
setInterval(refresh, 1500);
