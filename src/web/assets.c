/* Static assets compiled into the binary: one stylesheet and one script. */
#include <string.h>

#include "web/internal.h"

static const char APP_CSS[] =
    ":root{--bg:#f7f7f5;--fg:#1d1d1b;--muted:#6b6b66;--card:#fff;--line:#e2e2dd;--accent:#1f5fbf;"
    "--danger:#b3261e;--ok:#1e7b34}"
    "@media (prefers-color-scheme:dark){:root{--bg:#141413;--fg:#ececea;--muted:#9a9a94;--card:#1e1e1c;"
    "--line:#33332f;--accent:#7aa7ff;--danger:#ff8a80;--ok:#7bd88f}}"
    "*{box-sizing:border-box}body{margin:0;font:15px/1.5 system-ui,-apple-system,Segoe UI,Roboto,sans-serif;"
    "background:var(--bg);color:var(--fg)}"
    "header{display:flex;flex-wrap:wrap;gap:1rem;align-items:center;justify-content:space-between;"
    "padding:.75rem 1.5rem;border-bottom:1px solid var(--line);background:var(--card)}"
    ".brand{font-weight:700;color:var(--fg);text-decoration:none;letter-spacing:.02em}"
    "nav{display:flex;flex-wrap:wrap;gap:1rem;align-items:center}nav a{color:var(--fg);text-decoration:none}"
    "nav a:hover{color:var(--accent)}main{max-width:1200px;margin:0 auto;padding:1.5rem}"
    "footer{color:var(--muted);text-align:center;padding:2rem;font-size:.85rem}"
    "h1{font-size:1.5rem;margin:.5rem 0 1rem}h2{font-size:1.1rem;margin:1.5rem 0 .5rem}"
    "a{color:var(--accent)}.muted{color:var(--muted)}"
    "table{width:100%;border-collapse:collapse;background:var(--card);border:1px solid var(--line);"
    "border-radius:8px;overflow:hidden}th,td{text-align:left;padding:.45rem .7rem;border-bottom:1px solid "
    "var(--line);vertical-align:middle}th{font-size:.8rem;text-transform:uppercase;letter-spacing:.05em;"
    "color:var(--muted)}tr:last-child td{border-bottom:0}td.cs{font-weight:600;font-variant-numeric:"
    "tabular-nums}tr.empty td{color:var(--muted);text-align:center}"
    ".card{background:var(--card);border:1px solid var(--line);border-radius:8px;padding:1rem 1.25rem;"
    "margin:1rem 0;max-width:640px}.card label{display:block;margin:.6rem 0}.card small{display:block;"
    "color:var(--muted)}"
    "input,select,textarea{font:inherit;padding:.4rem .55rem;border:1px solid var(--line);border-radius:6px;"
    "background:var(--bg);color:var(--fg)}.card input:not([type=checkbox]),.card select,.card textarea"
    "{display:block;width:100%;margin-top:.2rem}"
    "button,.button{font:inherit;padding:.4rem .9rem;border-radius:6px;border:1px solid var(--accent);"
    "background:var(--accent);color:#fff;cursor:pointer;text-decoration:none;display:inline-block}"
    "button.danger{background:var(--danger);border-color:var(--danger)}"
    "button.link{background:none;border:0;color:var(--fg);padding:0}"
    ".inline{display:inline}.row{display:flex;flex-wrap:wrap;gap:.5rem;align-items:center;margin:.5rem 0}"
    ".row input{flex:1;min-width:8rem}.flash{padding:.6rem 1rem;border-radius:6px;background:var(--card);"
    "border-left:4px solid var(--ok)}.flash.error{border-left-color:var(--danger)}"
    ".danger-zone{border-color:var(--danger)}.panel{margin:1rem 0}.panel summary{cursor:pointer}"
    ".stats{display:flex;gap:1.5rem;align-items:baseline;margin-bottom:1rem}.stats strong{font-size:1.6rem}"
    ".map{height:420px;border-radius:8px;border:1px solid var(--line);margin-bottom:1rem}"
    "code.token{display:block;word-break:break-all;padding:.5rem;background:var(--bg);border-radius:6px}"
    "dl.card dt{color:var(--muted);font-size:.85rem}dl.card dd{margin:0 0 .6rem}"
    "@media (max-width:700px){td:nth-child(n+5),th:nth-child(n+5){display:none}}";

/* Progressive enhancement for the overview: live counts, table rows and an
 * optional Leaflet map (loaded from unpkg with SRI if reachable). */
static const char LIVE_JS[] =
    "(function(){'use strict';\n"
    "var clients=new Map(),map=null,markers=new Map();\n"
    "function el(t,txt){var e=document.createElement(t);if(txt!=null)e.textContent=txt;return e}\n"
    "function loadMap(){var css=document.createElement('link');css.rel='stylesheet';"
    "css.href='https://unpkg.com/leaflet@1.9.4/dist/leaflet.css';"
    "css.integrity='sha256-p4NxAoJBhIIN+hmNHrzRCf9tD/miZyoHS5obTRR9BMY=';css.crossOrigin='';"
    "document.head.appendChild(css);var s=document.createElement('script');"
    "s.src='https://unpkg.com/leaflet@1.9.4/dist/leaflet.js';"
    "s.integrity='sha256-20nQCchB9co0qIjJZRGuk2/Z9VM+kNiyxNV1lvTlZBo=';s.crossOrigin='';"
    "s.onload=function(){var d=document.getElementById('map');d.hidden=false;"
    "map=L.map(d,{worldCopyJump:true}).setView([30,-40],2);"
    "L.tileLayer('https://tile.openstreetmap.org/{z}/{x}/{y}.png',{maxZoom:12,referrerPolicy:'strict-origin-when-cross-origin',"
    "attribution:'&copy; OpenStreetMap contributors'}).addTo(map);clients.forEach(draw)};"
    "document.head.appendChild(s)}\n"
    "function draw(c){if(!map)return;var m=markers.get(c.callsign);var ll=[c.latitude,c.longitude];"
    "if(c.latitude===0&&c.longitude===0){if(m){m.remove();markers.delete(c.callsign)}return}"
    "if(!m){m=c.kind==='atc'?L.circleMarker(ll,{radius:6,color:'#b3261e'}):"
    "L.circleMarker(ll,{radius:4,color:'#1f5fbf'});m.bindTooltip('');m.addTo(map);markers.set(c.callsign,m)}"
    "m.setLatLng(ll);m.setTooltipContent(document.createTextNode(c.callsign+(c.kind==='atc'?' '+c.frequency:' FL'+"
    "Math.round(c.altitude/100))))}\n"
    "function undraw(cs){var m=markers.get(cs);if(m){m.remove();markers.delete(cs)}}\n"
    "function rowFor(c){var tb=document.querySelector(c.kind==='atc'?'#atc tbody':'#pilots tbody');"
    "if(!tb)return;var tr=tb.querySelector('tr[data-cs=\"'+CSS.escape(c.callsign)+'\"]');"
    "if(!tr){var e=tb.querySelector('tr.empty');if(e)e.remove();tr=el('tr');tr.dataset.cs=c.callsign;"
    "var n=tb.closest('table').tHead.rows[0].cells.length;for(var i=0;i<n;i++)tr.appendChild(el('td'));"
    "tr.cells[0].className='cs';tb.appendChild(tr)}var v=c.kind==='atc'?[c.callsign,c.name+' '+c.cid,"
    "c.network_rating,c.frequency,c.facility,c.visual_range+' nm']:[c.callsign,c.name+' '+c.cid,"
    "c.network_rating,c.altitude+' ft',c.groundspeed+' kt',c.transponder];"
    "for(var k=0;k<v.length;k++){if(k===2)continue;tr.cells[k].textContent=v[k]}}\n"
    "function count(){var n=document.getElementById('n-total');if(n)n.textContent=clients.size}\n"
    "function upsert(c){clients.set(c.callsign,c);rowFor(c);draw(c)}\n"
    "function remove(cs){clients.delete(cs);undraw(cs);var tr=document.querySelector("
    "'tr[data-cs=\"'+CSS.escape(cs)+'\"]');if(tr)tr.remove()}\n"
    "if(!window.EventSource)return;var es=new EventSource('/api/v1/live');\n"
    "es.addEventListener('snapshot',function(e){var d=JSON.parse(e.data);var seen=new Set();"
    "d.clients.forEach(function(c){seen.add(c.callsign);upsert(c)});"
    "Array.from(clients.keys()).forEach(function(cs){if(!seen.has(cs))remove(cs)});"
    "document.querySelectorAll('tr[data-cs]').forEach(function(tr){if(!seen.has(tr.dataset.cs))tr.remove()});"
    "count()});\n"
    "es.addEventListener('delta',function(e){var d=JSON.parse(e.data);d.upsert.forEach(upsert);"
    "d.remove.forEach(remove);count()});\n"
    "loadMap();})();\n";

int assets_route(http_req *r)
{
    slice p = http_path(r);
    const char *body, *type;
    size_t n;
    if (!slice_has_prefix(p, "/static/"))
        return 0;
    if (slice_eq_cstr(p, "/static/app.css")) {
        body = APP_CSS;
        n = sizeof APP_CSS - 1;
        type = "text/css; charset=utf-8";
    } else if (slice_eq_cstr(p, "/static/live.js")) {
        body = LIVE_JS;
        n = sizeof LIVE_JS - 1;
        type = "text/javascript; charset=utf-8";
    } else {
        return 0;
    }
    http_respond(r, 200, type, "Cache-Control: public, max-age=3600\r\n" NOSNIFF, body, n);
    return 1;
}
