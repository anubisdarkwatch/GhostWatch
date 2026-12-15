#include "web_ui.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ble_scanner.h"
#include "board_config.h"
#include "cam_foxhunt.h"
#include "csi_radar.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "geo_export.h"
#include "led_status.h"
#include "rf_scanner.h"
#include "rf_zones.h"
#include "sd_logger.h"
#include "ghostwatch_app.h"

static const char *TAG = "web_ui";
static httpd_handle_t s_httpd = NULL;

static const char INDEX_HTML[] =
"<!DOCTYPE html><html lang='en'><head><meta charset='utf-8'>"
"<meta name='viewport' content='width=device-width,initial-scale=1'>"
"<title>GhostWatch v3.0 Tactical Sentinel</title>"
"<style>"
":root{--bg:#0b0f17;--card:#121926;--bd:#1f2a3d;--tx:#e5edf7;--mut:#7f92ad;"
"--ok:#10b981;--adv:#38bdf8;--warn:#f59e0b;--crit:#ef4444;--purp:#a78bfa;}"
"*{box-sizing:border-box}body{margin:0;background:var(--bg);color:var(--tx);"
"font:14px/1.45 system-ui,-apple-system,Segoe UI,Roboto,sans-serif;padding:12px}"
"h1{margin:0;font-size:18px;letter-spacing:.5px}h2{margin:0 0 8px;font-size:12px;"
"text-transform:uppercase;color:var(--mut);letter-spacing:.8px}"
".top{display:flex;justify-content:space-between;align-items:center;flex-wrap:wrap;gap:8px;margin-bottom:10px}"
".tabs{display:flex;flex-wrap:wrap;gap:6px;margin-bottom:12px}"
".tab{background:#121926;color:var(--mut);border:1px solid var(--bd);border-radius:8px;"
"padding:7px 12px;font-size:12px;font-weight:600;cursor:pointer}"
".tab.act{background:#0284c7;color:#fff;border-color:#38bdf8}"
".pane{display:none}.pane.act{display:block}"
".banner{padding:11px 14px;border-radius:10px;border:1px solid var(--bd);background:var(--card);"
"margin-bottom:12px;display:flex;justify-content:space-between;align-items:center;flex-wrap:wrap;gap:8px}"
".b-NOMINAL{border-color:var(--ok)}.b-ADVISORY{border-color:var(--adv)}"
".b-WARNING{border-color:var(--warn)}.b-CRITICAL{border-color:var(--crit);box-shadow:0 0 22px #ef444455}"
".pill{display:inline-block;padding:2px 8px;border-radius:99px;font-weight:700;font-size:11px}"
".p-NOMINAL{background:#10b98122;color:var(--ok)}.p-ADVISORY{background:#38bdf822;color:var(--adv)}"
".p-WARNING{background:#f59e0b22;color:var(--warn)}.p-CRITICAL{background:#ef444433;color:var(--crit)}"
".grid{display:grid;grid-template-columns:repeat(auto-fit,minmax(290px,1fr));gap:12px}"
".card{background:var(--card);border:1px solid var(--bd);border-radius:10px;padding:12px;margin-bottom:12px}"
".kv{display:grid;grid-template-columns:1fr auto;gap:4px 10px;font-size:12.5px}"
".kv span:nth-child(odd){color:var(--mut)}.mono{font-family:ui-monospace,Consolas,monospace}"
".bar-row{margin:5px 0}.bar-hd{display:flex;justify-content:space-between;font-size:12px}"
".bar-bg{height:7px;background:#1e293b;border-radius:4px;overflow:hidden;margin-top:2px}"
".bar-fg{height:100%;transition:width .25s}"
".btns{display:flex;flex-wrap:wrap;gap:6px;margin-top:6px}"
"button,a.btn{background:#1a2436;color:var(--tx);border:1px solid var(--bd);border-radius:7px;"
"padding:6px 10px;font-size:12px;cursor:pointer;text-decoration:none;display:inline-block}"
"button:hover,a.btn:hover{border-color:#38bdf8}"
"button.act{background:#0284c7;border-color:#38bdf8;color:#fff;font-weight:600}"
"svg{width:100%;height:auto;display:block}"
"table{width:100%;border-collapse:collapse;font-size:12px}"
"th,td{text-align:left;padding:5px 6px;border-bottom:1px solid #1e293b}"
"th{color:var(--mut);font-weight:600}"
"</style></head><body>"
"<div class='top'><div><h1>GHOSTWATCH <span style='color:var(--adv);font-size:12px'>v3.0</span></h1>"
"<div style='color:var(--mut);font-size:12px'>GNSS Sentinel &bull; CSI Sentry &bull; RF Zones &bull; Cam Foxhunt</div></div>"
"<div id='meta' class='mono' style='font-size:12px;color:var(--mut)'>connecting...</div></div>"
"<div id='banner' class='banner b-NOMINAL'><div>"
"<span id='lvl' class='pill p-NOMINAL'>NOMINAL</span> "
"<span id='zn_pill' class='pill p-ADVISORY' style='display:none;margin-left:4px'></span>"
"<strong id='summary' style='margin-left:8px'>Initializing...</strong></div>"
"<div class='mono'>SCORE: <strong id='score' style='font-size:17px'>0</strong>/100</div></div>"
"<div class='tabs'>"
"<button class='tab act' data-t='p1'>Sentinel</button>"
"<button class='tab' data-t='p2'>RF &amp; Drones <span id='b_drn'></span></button>"
"<button class='tab' data-t='p3'>CSI Sentry <span id='b_csi'></span></button>"
"<button class='tab' data-t='p4'>Shadow &amp; Cams <span id='b_sh'></span></button>"
"<button class='tab' data-t='p5'>Zones &amp; Maps</button>"
"</div>"

"<div id='p1' class='pane act'><div class='grid'>"
"<div class='card'><h2>GNSS Skyplot &amp; Drone Radar</h2>"
"<svg id='sky' viewBox='0 0 240 240'></svg>"
"<div class='kv mono' id='gnss_kv' style='margin-top:8px'></div></div>"
"<div class='card'><h2>2.4 GHz 802.15.4 ED Spectrum (Ch 11-26)</h2>"
"<svg id='ed' viewBox='0 0 320 150'></svg>"
"<div class='kv mono' id='rf_kv' style='margin-top:8px'></div></div>"
"<div class='card'><h2>6-Sensor Fusion Detectors</h2><div id='detectors'></div>"
"<h2 style='margin-top:12px'>Simulator (Indoor Testing)</h2>"
"<div class='btns' id='sim_btns'>"
"<button data-sim='off'>Live GPS</button><button data-sim='walk'>Walk</button>"
"<button data-sim='teleport'>Teleport Spoof</button><button data-sim='snr'>Uniform-SNR</button>"
"<button data-sim='jam'>2.4G+L1 Jam</button><button data-sim='drone'>Drone RID</button></div>"
"<h2 style='margin-top:12px'>RGB LEDs &amp; Baseline</h2><div class='btns'>"
"<button onclick=\"cmd('led','stealth')\">Stealth</button>"
"<button onclick=\"cmd('led','normal')\">Normal</button>"
"<button onclick=\"cmd('led','bright')\">Bright</button>"
"<button onclick=\"cmd('rebaseline','')\">Reset Anchor Lock</button></div></div>"
"</div>"
"<div class='card'><h2>Recent Forensic Alerts</h2><div style='overflow-x:auto'><table><thead><tr>"
"<th>Up(s)</th><th>Level</th><th>Score</th><th>Jaccard</th><th>ED &Delta;dB</th><th>Summary</th>"
"</tr></thead><tbody id='logs' class='mono'></tbody></table></div></div></div>"

"<div id='p2' class='pane'>"
"<div class='card'><h2>ASTM F3411 Drone Remote ID Tracks (BLE 5 + Wi-Fi)</h2>"
"<div style='overflow-x:auto'><table><thead><tr>"
"<th>UAS ID</th><th>Type</th><th>Src</th><th>Dist</th><th>Alt AGL</th><th>Speed</th><th>RSSI</th><th>Coords</th>"
"</tr></thead><tbody id='drone_tbl' class='mono'></tbody></table></div></div>"
"<div class='card'><h2>Live Ambient RF Emitters (Wi-Fi 6 / 802.15.4 / BLE 5)</h2>"
"<div class='btns' style='margin-bottom:8px'><button onclick='loadEmitters()'>Refresh Table</button></div>"
"<div style='overflow-x:auto'><table><thead><tr>"
"<th>Proto</th><th>Identifier</th><th>Ch</th><th>RSSI</th><th>Seen</th><th>Flags</th>"
"</tr></thead><tbody id='emit_tbl' class='mono'></tbody></table></div></div></div>"

"<div id='p3' class='pane'><div class='grid'>"
"<div class='card'><h2>Wi-Fi 6 CSI Perimeter Tripwire &amp; Motion</h2>"
"<div id='csi_badge' style='margin-bottom:8px'></div>"
"<svg id='csi_spark' viewBox='0 0 320 120'></svg>"
"<div class='kv mono' id='csi_kv' style='margin-top:8px'></div>"
"<div class='btns'>"
"<button id='btn_sentry' onclick=\"cmd('sentry','toggle')\">Arm Sentry</button>"
"<button onclick=\"cmd('sentry','clear')\">Clear Breaches</button>"
"<button onclick=\"cmd('csi_recal','')\">Recalibrate Room</button>"
"<button onclick=\"cmd('csi_thr','30')\">Sens 30</button>"
"<button onclick=\"cmd('csi_thr','45')\">45</button>"
"<button onclick=\"cmd('csi_thr','65')\">65</button></div></div>"
"<div class='card'><h2>Subcarrier Amplitude Profile (32 Bins)</h2>"
"<svg id='csi_bins' viewBox='0 0 320 140'></svg>"
"<h2 style='margin-top:12px'>Sentry Breach Timeline (Logged to SD)</h2>"
"<div style='overflow-x:auto'><table><thead><tr><th>#</th><th>Uptime (s)</th><th>Peak Motion</th></tr></thead>"
"<tbody id='br_tbl' class='mono'></tbody></table></div></div>"
"</div></div>"

"<div id='p4' class='pane'>"
"<div class='card'><h2>RSSI Geiger Counter Foxhunt</h2>"
"<div id='fox_box' class='mono' style='margin-bottom:6px'>Idle — click Hunt on any camera or tracker below, or Cycle Target.</div>"
"<div class='bar-bg' style='height:11px;margin-bottom:8px'><div id='fox_bar' class='bar-fg' style='width:0%;background:#38bdf8'></div></div>"
"<div class='btns'><button onclick=\"cmd('fox_next','')\">Cycle Top Target</button>"
"<button onclick=\"cmd('fox_off','')\">Stop Foxhunt</button></div></div>"
"<div class='card'><h2>Hidden Streaming Camera Detector (Wi-Fi Data Cadence + OUI)</h2>"
"<div style='overflow-x:auto'><table><thead><tr>"
"<th>MAC</th><th>Vendor</th><th>Score</th><th>Ch</th><th>RSSI</th><th>Pkts/s</th><th>KB/s</th><th>Steady</th><th>Action</th>"
"</tr></thead><tbody id='cam_tbl' class='mono'></tbody></table></div></div>"
"<div class='card'><h2>Kinematic RF Shadow, Covert TSCM &amp; Trackers</h2>"
"<div id='sh_banner' style='color:var(--mut);font-size:12px;margin-bottom:8px'>Detects AirTags/SmartTags/Tiles/FMDN (WITH OWNER vs AWAY!), Meta glasses, PLAUD recorders, skimmers, Flock/Raven BLE, &amp; GPS-free RF-stop stalkers.</div>"
"<div style='overflow-x:auto'><table><thead><tr>"
"<th>Kind / Tag</th><th>MAC</th><th>Conf / Owner</th><th>Score</th><th>Stops</th><th>Span</th><th>RSSI</th><th>Action</th>"
"</tr></thead><tbody id='sh_tbl' class='mono'></tbody></table></div></div></div>"

"<div id='p5' class='pane'><div class='grid'>"
"<div class='card'><h2>Saved RF Fingerprint Zones (GPS-Free Indoor ID)</h2>"
"<div style='display:flex;gap:6px;margin-bottom:8px'>"
"<input id='zn_in' placeholder='Zone name (e.g. HOME)' maxlength='15' style='flex:1;background:#0b0f17;color:var(--tx);border:1px solid var(--bd);border-radius:7px;padding:6px 8px'>"
"<button onclick=\"cmd('zone_save',document.getElementById('zn_in').value);document.getElementById('zn_in').value='';\">Save Zone</button></div>"
"<div style='overflow-x:auto'><table><thead><tr><th>Zone</th><th>Live Match</th><th></th></tr></thead>"
"<tbody id='zn_tbl' class='mono'></tbody></table></div></div>"
"<div class='card'><h2>3D Map &amp; Forensic Exports</h2>"
"<div class='kv mono' id='map_kv' style='margin-bottom:10px'></div>"
"<div class='btns'>"
"<a class='btn' href='/api/export.kml' download='ghostwatch_map.kml'>Download 3D Google Earth KML</a>"
"<a class='btn' href='/api/export.geojson' download='ghostwatch_map.geojson'>Download GeoJSON</a>"
"<a class='btn' href='/api/export.wigle' download='ghostwatch_wigle.csv'>Download WiGLE CSV</a>"
"<a class='btn' href='/api/emitters' target='_blank'>Raw Emitters JSON</a></div></div>"
"<div class='card'><h2>Detector Threshold Tuning</h2>"
"<div class='btns'>"
"<button onclick=\"cmd('thr_move','120')\">Anchor Move 120m</button>"
"<button onclick=\"cmd('thr_move','180')\">180m (Default)</button>"
"<button onclick=\"cmd('thr_move','300')\">300m</button>"
"<button onclick=\"cmd('thr_jam','10')\">Jam +10dB</button>"
"<button onclick=\"cmd('thr_jam','14')\">+14dB (Default)</button>"
"<button onclick=\"cmd('thr_jam','20')\">+20dB</button>"
"<button onclick=\"cmd('save','')\">Save to NVS</button></div></div>"
"</div></div>"

"<script>"
"let curTab='p1';"
"document.querySelectorAll('.tab').forEach(b=>b.onclick=()=>{curTab=b.dataset.t;"
"document.querySelectorAll('.tab').forEach(x=>x.classList.toggle('act',x===b));"
"document.querySelectorAll('.pane').forEach(p=>p.classList.toggle('act',p.id===curTab));"
"if(curTab==='p2')loadEmitters();});"
"async function cmd(a,v){await fetch('/api/cmd?a='+encodeURIComponent(a)+'&v='+encodeURIComponent(v),{method:'POST'});poll();}"
"document.querySelectorAll('#sim_btns button').forEach(b=>b.onclick=()=>cmd('sim',b.dataset.sim));"
"function col(s){return s>=75?'#ef4444':s>=50?'#f59e0b':s>=25?'#38bdf8':'#10b981';}"
"function drawSky(sats,drones){"
"const cx=120,cy=120,R=98;let h='';"
"[1,.66,.33].forEach(r=>h+=`<circle cx='${cx}' cy='${cy}' r='${R*r}' fill='none' stroke='#233147'/>`);"
"h+=`<line x1='${cx-R}' y1='${cy}' x2='${cx+R}' y2='${cy}' stroke='#1e293b'/>`"
"+`<line x1='${cx}' y1='${cy-R}' x2='${cx}' y2='${cy+R}' stroke='#1e293b'/>`"
"+`<text x='${cx}' y='14' fill='#7f92ad' font-size='10' text-anchor='middle'>N</text>`"
"+`<text x='${cx}' y='236' fill='#7f92ad' font-size='10' text-anchor='middle'>S</text>`"
"+`<text x='10' y='${cy+4}' fill='#7f92ad' font-size='10'>W</text>`"
"+`<text x='224' y='${cy+4}' fill='#7f92ad' font-size='10'>E</text>`;"
"const cc={GPS:'#38bdf8',GLO:'#f59e0b',BDS:'#a78bfa',GAL:'#10b981'};"
"(sats||[]).forEach(s=>{if(s.el<0)return;const r=R*(90-s.el)/90;const a=(s.az-90)*Math.PI/180;"
"const x=cx+r*Math.cos(a),y=cy+r*Math.sin(a);const c=cc[s.c]||'#94a3b8';"
"const rad=s.snr>0?Math.max(5,Math.min(10,s.snr/5)):4;"
"h+=`<circle cx='${x.toFixed(1)}' cy='${y.toFixed(1)}' r='${rad.toFixed(1)}' fill='${c}' fill-opacity='0.85'/>`"
"+`<text x='${x.toFixed(1)}' y='${(y+3).toFixed(1)}' fill='#0b0f17' font-size='8' font-weight='700' text-anchor='middle'>${s.prn}</text>`;});"
"(drones||[]).forEach(d=>{if(d.dist<0)return;const r=Math.min(R,Math.max(14,d.dist/8));const a=(d.brg-90)*Math.PI/180;"
"const x=cx+r*Math.cos(a),y=cy+r*Math.sin(a);"
"h+=`<polygon points='${x},${y-7} ${x-6},${y+5} ${x+6},${y+5}' fill='#ef4444' stroke='#fff' stroke-width='1'/>`;});"
"document.getElementById('sky').innerHTML=h;}"
"function drawED(ed,base){"
"let h='';const w=18,gap=2,H=128;for(let i=0;i<16;i++){"
"const v=ed[i]||-95,b=base[i]||-95;const y=Math.max(4,Math.min(H,(-v-20)*1.55));"
"const by=Math.max(4,Math.min(H,(-b-20)*1.55));const x=6+i*(w+gap);"
"const d=v-b;const c=d>=14?'#ef4444':d>=7?'#f59e0b':'#10b981';"
"h+=`<rect x='${x}' y='${y.toFixed(1)}' width='${w}' height='${(H-y).toFixed(1)}' rx='2' fill='${c}' opacity='.85'/>`"
"+`<line x1='${x}' y1='${by.toFixed(1)}' x2='${x+w}' y2='${by.toFixed(1)}' stroke='#38bdf8' stroke-width='2'/>`"
"+`<text x='${x+w/2}' y='144' fill='#7f92ad' font-size='8' text-anchor='middle'>${11+i}</text>`;}"
"document.getElementById('ed').innerHTML=h;}"
"function drawCSI(csi){"
"const hist=csi.hist||[];const thr=csi.thr||45;const H=110,W=312;let pts='';"
"for(let i=0;i<hist.length;i++){const x=4+(i*(W/(Math.max(1,hist.length-1))));const y=H-(hist[i]*1.0);pts+=`${x.toFixed(1)},${y.toFixed(1)} `;}"
"const ty=H-thr;document.getElementById('csi_spark').innerHTML="
"`<line x1='4' y1='${ty}' x2='316' y2='${ty}' stroke='#f59e0b' stroke-dasharray='4 3' stroke-width='1'/>`"
"+(pts?`<polyline fill='none' stroke='${csi.alrt?'#ef4444':'#38bdf8'}' stroke-width='2.2' points='${pts}'/>`:'');"
"let bh='';const bins=csi.bins||[];for(let i=0;i<bins.length;i++){const v=bins[i]||0;const y=130-(v*1.2);const x=4+i*9.8;"
"bh+=`<rect x='${x.toFixed(1)}' y='${y.toFixed(1)}' width='7.5' height='${(130-y).toFixed(1)}' rx='1.5' fill='#38bdf8' opacity='.85'/>`;}"
"document.getElementById('csi_bins').innerHTML=bh;}"
"async function loadEmitters(){try{const r=await fetch('/api/emitters');const arr=await r.json();"
"document.getElementById('emit_tbl').innerHTML=arr.map(e=>`<tr><td>${e.t}</td><td>${e.id}</td><td>${e.ch||'-'}</td><td>${e.rssi}</td><td>${e.n}</td><td>${e.f}</td></tr>`).join('')||'<tr><td colspan=6>Scanning...</td></tr>';"
"}catch(e){}}"
"async function poll(){try{const r=await fetch('/api/status');const d=await r.json();"
"document.getElementById('meta').textContent=`UP ${d.up}s | SIM:${d.sim.toUpperCase()} | SD:${d.sd?'OK':'RAM'} | BLE:${d.ble_ok?'ON':'OFF'}`;"
"const bn=document.getElementById('banner');bn.className='banner b-'+d.rep.lvl;"
"const lv=document.getElementById('lvl');lv.className='pill p-'+d.rep.lvl;lv.textContent=d.rep.lvl;"
"document.getElementById('summary').textContent=d.rep.sum;document.getElementById('score').textContent=d.rep.sc;"
"document.getElementById('b_drn').textContent=d.drones.length?`(${d.drones.length})`:'';"
"document.getElementById('b_csi').textContent=d.csi.br_act?'(BREACH)':d.csi.arm?`(${d.csi.br_n})`:d.csi.alrt?'(!)':'';"
"const shc=(d.sh.sus||0)+(d.cams||[]).filter(c=>c.sc>=50).length;"
"document.getElementById('b_sh').textContent=shc?`(${shc})`:'';"
"const zp=document.getElementById('zn_pill');"
"if(d.zn&&d.zn.m){zp.style.display='inline-block';zp.className='pill '+(d.zn.conf?'p-CRITICAL':'p-ADVISORY');zp.textContent='ZONE: '+d.zn.name+' '+d.zn.pct+'%'+(d.zn.conf?' SPOOF!':'');}else{zp.style.display='none';}"
"drawSky(d.gnss.sats,d.drones);drawED(d.rf.ed,d.rf.ed_base);drawCSI(d.csi);"
"document.getElementById('gnss_kv').innerHTML="
"`<span>Fix / SVs</span><span>${d.gnss.fix?'3D FIX':'NO FIX'} (${d.gnss.trk} trk / ${d.gnss.used} used)</span>`"
"+`<span>Coords</span><span>${d.gnss.lat.toFixed(5)}, ${d.gnss.lon.toFixed(5)}</span>`"
"+`<span>SNR Mean / SD</span><span>${d.gnss.snr.toFixed(1)} dB-Hz (&sigma;=${d.gnss.snr_sd.toFixed(2)})</span>`"
"+`<span>Constellations</span><span>GPS:${d.gnss.gps} GLO:${d.gnss.glo} BDS:${d.gnss.bds} GAL:${d.gnss.gal}</span>`;"
"document.getElementById('rf_kv').innerHTML="
"`<span>RF Anchors</span><span>${d.rf.wifi} Wi-Fi(${d.rf.w6} HE) | ${d.rf.i154} 15.4 | ${d.rf.ble} BLE</span>`"
"+`<span>Anchor Overlap</span><span>${d.rep.ref_lk?(d.rep.jacc*100).toFixed(0)+'% ('+d.rep.sh+'/'+d.rep.ref_n+')':'Learning...'}</span>`"
"+`<span>GPS Disp / ED</span><span>${d.rep.disp.toFixed(0)} m | Peak ${d.rf.ed_pk}dBm (+${d.rf.ed_d.toFixed(1)}dB)</span>`;"
"const det=[['RF-Anchor Disagreement',d.rep.s_rf],['Kinematic Jump',d.rep.s_kin],"
"['Uniform-SNR SDR Spoof',d.rep.s_snr],['UTC Clock Drift',d.rep.s_clk],"
"['Constellation / SNR Drop',d.rep.s_con],['2.4 GHz Broadband Jam',d.rep.s_jam]];"
"document.getElementById('detectors').innerHTML=det.map(([n,v])=>"
"`<div class='bar-row'><div class='bar-hd'><span>${n}</span><span class='mono'>${v}</span></div>`"
"+`<div class='bar-bg'><div class='bar-fg' style='width:${v}%;background:${col(v)}'></div></div></div>`).join('');"
"document.querySelectorAll('#sim_btns button').forEach(b=>b.classList.toggle('act',b.dataset.sim===d.sim));"
"document.getElementById('logs').innerHTML=(d.logs||[]).slice().reverse().map(l=>"
"`<tr><td>${l.t}</td><td><span class='pill p-${l.lvl}'>${l.lvl}</span></td><td>${l.sc}</td>`"
"+`<td>${(l.jacc*100).toFixed(0)}%</td><td>+${l.ed_d.toFixed(1)}</td><td>${l.sum}</td></tr>`).join('')||'<tr><td colspan=6 style=color:var(--mut)>No alerts recorded</td></tr>';"
"document.getElementById('drone_tbl').innerHTML=(d.drones||[]).map(x=>"
"`<tr><td>${x.id}</td><td>${x.tp}</td><td>${x.tr===1?'BLE5':x.tr===2?'WiFi':'SIM'}</td>`"
"+`<td>${x.dist>=0?x.dist.toFixed(0)+'m':'?'}</td><td>${x.agl.toFixed(0)}m</td><td>${x.spd.toFixed(1)}m/s</td>`"
"+`<td>${x.rssi}</td><td>${x.lat.toFixed(5)},${x.lon.toFixed(5)}</td></tr>`).join('')||'<tr><td colspan=8 style=color:var(--mut)>No Drone Remote ID broadcasts detected (try Drone RID simulator!)</td></tr>';"
"const csN=['CAL','LOW DATA','STILL','MAYBE','MOTION'][d.csi.st||0]||'CAL';"
"const csC=(d.csi.st===4)?'p-CRITICAL':(d.csi.st===3||d.csi.st===0)?'p-WARNING':'p-NOMINAL';"
"const prP=d.csi.pres?` <span class='pill p-CRITICAL'>PRESENCE</span>`:'';"
"const sb=d.csi.br_act?`<span class='pill p-CRITICAL'>SENTRY BREACH! (${d.csi.br_n} total)</span>`:d.csi.arm?(d.csi.arms>0?`<span class='pill p-WARNING'>ARMING IN ${d.csi.arms}s...</span>`:`<span class='pill p-ADVISORY'>SENTRY ARMED (${d.csi.br_n} breaches)</span>`):`<span class='pill p-NOMINAL'>SENTRY DISARMED</span>`;"
"document.getElementById('csi_badge').innerHTML=sb+` <span class='pill ${csC}'>${d.csi.st===0?'CAL '+d.csi.cal+'%':csN+' '+d.csi.mot+'/100'}</span>`+prP;"
"document.getElementById('btn_sentry').textContent=d.csi.arm?'Disarm Sentry':'Arm Sentry (5s)';"
"document.getElementById('csi_kv').innerHTML=`<span>Multi-Path Lock</span><span>${d.csi.tgt||0}/4 TX (${d.csi.lk?d.csi.mac+' '+d.csi.rssi+'dBm':'Scanning...'})</span>`"
"+`<span>Quality / Rate</span><span>Rel ${d.csi.rel||0}% &bull; ${d.csi.sps||0} Hz (${d.csi.rx} rx)</span>`"
"+`<span>4-Feature DSP</span><span>Amp ${d.csi.amp||0} &bull; Phase ${d.csi.phs||0} &bull; Corr ${d.csi.cor||0} (Thr ${d.csi.thr})</span>`"
"+(d.csi.paths&&d.csi.paths.length?`<span>SCOPE Paths</span><span>${d.csi.paths.map(p=>p.id+':'+p.sc+'%').join(' | ')}</span>`:'');"
"document.getElementById('br_tbl').innerHTML=(d.csi.br_log||[]).slice().reverse().map((b,i)=>`<tr><td>#${d.csi.br_log.length-i}</td><td>${b.t}s</td><td>${b.sc}/100</td></tr>`).join('')||'<tr><td colspan=3 style=color:var(--mut)>No sentry breaches logged</td></tr>';"
"if(d.fox&&d.fox.on){const p=Math.max(0,Math.min(100,(d.fox.rssi+100)*1.6));"
"document.getElementById('fox_box').innerHTML=`LOCKED: <strong>${d.fox.lbl}</strong> ${d.fox.mac} &bull; RSSI <strong>${d.fox.rssi} dBm</strong> (Peak ${d.fox.pk} dBm, ${d.fox.pps} pkt/s)`;"
"const fb=document.getElementById('fox_bar');fb.style.width=p+'%';fb.style.background=col(p);}else{"
"document.getElementById('fox_box').textContent='Idle — click Hunt on any camera or tracker below, or Cycle Target.';document.getElementById('fox_bar').style.width='0%';}"
"document.getElementById('cam_tbl').innerHTML=(d.cams||[]).map(c=>"
"`<tr><td>${c.mac}</td><td>${c.v}${c.hid?' (HID)':''}</td><td><span class='pill p-${c.sc>=70?'CRITICAL':c.sc>=50?'WARNING':'NOMINAL'}'>${c.sc}</span></td>`"
"+`<td>${c.ch}</td><td>${c.rssi}</td><td>${c.pps}</td><td>${c.kbps}</td><td>${c.st}s</td>`"
"+`<td><button onclick=\"cmd('fox_mac','${c.mac}')\">Hunt</button></td></tr>`).join('')||'<tr><td colspan=9 style=color:var(--mut)>Scanning Wi-Fi data streams &amp; camera OUIs...</td></tr>';"
"const sbEl=document.getElementById('sh_banner');"
"if(d.sh.spam){sbEl.innerHTML=`<span class='pill p-CRITICAL'>BLE SPAM FLOOD (${d.sh.spam_n}/5s)</span> Suppressing fake BLE tag flood while preserving real detections.`;}else{"
"sbEl.innerHTML=`RF Stops: <strong>${d.sh.cell}</strong> &bull; Trackers: <strong>${d.sh.trk}</strong> (AWAY: <strong style='color:var(--crit)'>${d.sh.away||0}</strong>) &bull; Covert TSCM: <strong style='color:var(--warn)'>${d.sh.tscm||0}</strong>`;}"
"document.getElementById('sh_tbl').innerHTML=(d.sh.list||[]).map(s=>{"
"const ow=s.ow&&s.ow!=='-'?` <span class='pill p-${s.ow==='AWAY!'?'CRITICAL':'ADVISORY'}'>${s.ow}</span>`:'';"
"const cf=`<span class='pill p-${s.cf==='HIGH'?'CRITICAL':s.cf==='MED'?'WARNING':'NOMINAL'}'>${s.cf||'MED'}</span>`;"
"return `<tr><td>${s.k}${s.det?' ('+s.det+')':''}</td><td>${s.mac}</td><td>${cf}${ow}</td>`"
"+`<td><span class='pill p-${s.sc>=70?'CRITICAL':s.sc>=45?'WARNING':'NOMINAL'}'>${s.sc}</span></td>`"
"+`<td>${s.c}</td><td>${s.sp.toFixed(0)}m</td><td>${s.rssi}</td>`"
"+`<td><button onclick=\"cmd('fox_mac','${s.mac}')\">Hunt</button></td></tr>`;}).join('')||'<tr><td colspan=8 style=color:var(--mut)>Monitoring BLE trackers, covert TSCM gear &amp; Wi-Fi probes...</td></tr>';"
"document.getElementById('zn_tbl').innerHTML=((d.zn&&d.zn.list)||[]).map(z=>"
"`<tr><td>${z.n}</td><td>${z.p}%</td><td><button onclick=\"cmd('zone_del','${z.n}')\">Del</button></td></tr>`).join('')||'<tr><td colspan=3 style=color:var(--mut)>No saved RF zones yet (save one indoors!)</td></tr>';"
"document.getElementById('map_kv').innerHTML=`<span>Recorded GPS Points</span><span>${d.geo_n}</span>`+`<span>Geo Cells Visited</span><span>${d.sh.cell}</span>`+`<span>Anchor / Jam Thresh</span><span>${d.cfg.mv}m / +${d.cfg.jm}dB</span>`;"
"}catch(e){}}"
"poll();setInterval(poll,1000);"
"</script></body></html>";

static void json_append_escaped(char *buf, size_t cap, size_t *pos, const char *s)
{
    if (*pos + 2 >= cap) return;
    buf[(*pos)++] = '"';
    for (; s && *s && *pos + 3 < cap; s++) {
        if (*s == '"' || *s == '\\') {
            buf[(*pos)++] = '\\';
            buf[(*pos)++] = *s;
        } else if ((unsigned char)*s >= 32) {
            buf[(*pos)++] = *s;
        }
    }
    buf[(*pos)++] = '"';
    buf[*pos] = '\0';
}

static esp_err_t handle_index(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    return httpd_resp_send(req, INDEX_HTML, HTTPD_RESP_USE_STRLEN);
}

static esp_err_t handle_api_status(httpd_req_t *req)
{
    ghostwatch_telemetry_t *t = (ghostwatch_telemetry_t *)malloc(sizeof(*t));
    if (!t) {
        httpd_resp_send_500(req);
        return ESP_FAIL;
    }
    ghostwatch_get_telemetry(t);
    const ghostwatch_config_t *cfg = board_config_get();

    const size_t cap = 12288;
    char *buf = (char *)malloc(cap);
    if (!buf) {
        free(t);
        httpd_resp_send_500(req);
        return ESP_FAIL;
    }

    size_t pos = 0;
    pos += (size_t)snprintf(buf + pos, cap - pos,
        "{\"up\":%lu,\"sim\":\"%s\",\"sd\":%s,\"ble_ok\":%s,\"geo_n\":%u,"
        "\"cfg\":{\"mv\":%u,\"jm\":%u},"
        "\"rep\":{\"lvl\":\"%s\",\"sc\":%u,\"flg\":%lu,\"sum\":",
        (unsigned long)(t->uptime_ms / 1000ULL),
        spoof_sim_mode_name(t->sim_mode),
        sd_logger_is_mounted() ? "true" : "false",
        ble_scanner_is_active() ? "true" : "false",
        geo_export_point_count(),
        cfg->anchor_move_m, cfg->jam_delta_db,
        fusion_level_name(t->report.level),
        t->report.fused_score,
        (unsigned long)t->report.alert_flags);
    json_append_escaped(buf, cap, &pos, t->report.summary);

    pos += (size_t)snprintf(buf + pos, cap - pos,
        ",\"s_rf\":%u,\"s_kin\":%u,\"s_snr\":%u,\"s_clk\":%u,\"s_con\":%u,\"s_jam\":%u,"
        "\"jacc\":%.3f,\"disp\":%.1f,\"sh\":%u,\"ref_n\":%u,\"ref_lk\":%s},"
        "\"gnss\":{\"fix\":%s,\"lat\":%.6f,\"lon\":%.6f,\"alt\":%.1f,\"spd\":%.2f,"
        "\"trk\":%u,\"used\":%u,\"snr\":%.2f,\"snr_sd\":%.2f,"
        "\"gps\":%u,\"glo\":%u,\"bds\":%u,\"gal\":%u,\"sats\":[",
        t->report.rf_disagree_score, t->report.kinematic_score, t->report.snr_uniformity_score,
        t->report.clock_score, t->report.constellation_score, t->report.rf_jam_score,
        t->report.rf_jaccard, t->report.gps_disp_from_ref_m,
        t->report.rf_shared_anchors, t->report.rf_ref_anchors,
        t->report.rf_ref_locked ? "true" : "false",
        t->gnss.has_fix ? "true" : "false",
        t->gnss.lat_deg, t->gnss.lon_deg, t->gnss.alt_m, t->gnss.speed_mps,
        t->gnss.tracked_with_snr, t->gnss.sats_used, t->gnss.snr_mean, t->gnss.snr_stddev,
        t->gnss.gps_tracked, t->gnss.glonass_tracked, t->gnss.beidou_tracked, t->gnss.galileo_tracked);

    for (uint8_t i = 0; i < t->gnss.sat_count && i < 20 && pos + 80 < cap; i++) {
        const gnss_sat_t *s = &t->gnss.sats[i];
        pos += (size_t)snprintf(buf + pos, cap - pos,
            "%s{\"c\":\"%s\",\"prn\":%u,\"el\":%d,\"az\":%u,\"snr\":%d}",
            i ? "," : "", gnss_const_name(s->constellation),
            s->prn, s->elevation_deg, s->azimuth_deg, s->snr_dbhz);
    }

    pos += (size_t)snprintf(buf + pos, cap - pos,
        "]},\"rf\":{\"wifi\":%u,\"w6\":%u,\"i154\":%u,\"ble\":%u,\"ed_pk\":%d,\"ed_d\":%.2f,\"ed_hi\":%u,\"ed\":[",
        t->rf.wifi_count, t->rf.wifi6_count, t->rf.ieee154_count, t->rf.ble_count,
        t->rf.ed_peak_dbm, t->rf.ed_mean_delta_db, t->rf.ed_elevated_channels);
    for (int i = 0; i < RF_ED_CHANNELS && pos + 10 < cap; i++) {
        pos += (size_t)snprintf(buf + pos, cap - pos, "%s%d", i ? "," : "", t->rf.ed_dbm[i]);
    }
    pos += (size_t)snprintf(buf + pos, cap - pos, "],\"ed_base\":[");
    for (int i = 0; i < RF_ED_CHANNELS && pos + 10 < cap; i++) {
        pos += (size_t)snprintf(buf + pos, cap - pos, "%s%d", i ? "," : "", (int)t->rf.ed_baseline_dbm[i]);
    }

    /* Drones */
    pos += (size_t)snprintf(buf + pos, cap - pos, "]},\"drones\":[");
    for (uint8_t i = 0; i < t->drones.count && pos + 180 < cap; i++) {
        const drone_track_t *d = &t->drones.tracks[i];
        pos += (size_t)snprintf(buf + pos, cap - pos, "%s{\"id\":", i ? "," : "");
        json_append_escaped(buf, cap, &pos, d->uas_id);
        pos += (size_t)snprintf(buf + pos, cap - pos,
            ",\"tp\":\"%s\",\"tr\":%u,\"dist\":%.1f,\"brg\":%.1f,\"agl\":%.1f,"
            "\"spd\":%.1f,\"rssi\":%d,\"lat\":%.6f,\"lon\":%.6f}",
            drone_ua_type_name(d->ua_type), d->transport, d->dist_m, d->bearing_deg,
            d->height_agl_m, d->speed_mps, d->rssi_dbm, d->lat_deg, d->lon_deg);
    }

    /* Wi-Fi 6 CSI Motion Radar & Perimeter Sentry */
    pos += (size_t)snprintf(buf + pos, cap - pos,
        "],\"csi\":{\"en\":%s,\"lk\":%s,\"mac\":\"%02X:%02X:%02X:%02X:%02X:%02X\","
        "\"rssi\":%d,\"mot\":%u,\"alrt\":%s,\"thr\":%u,\"rx\":%lu,"
        "\"st\":%u,\"cal\":%u,\"rel\":%u,\"pres\":%s,\"tgt\":%u,\"sps\":%u,"
        "\"amp\":%u,\"phs\":%u,\"cor\":%u,"
        "\"arm\":%s,\"arms\":%u,\"br_act\":%s,\"br_n\":%u,\"br_log\":[",
        t->csi.enabled ? "true" : "false", t->csi.locked ? "true" : "false",
        t->csi.target_mac[0], t->csi.target_mac[1], t->csi.target_mac[2],
        t->csi.target_mac[3], t->csi.target_mac[4], t->csi.target_mac[5],
        t->csi.target_rssi, t->csi.motion_score, t->csi.motion_alert ? "true" : "false",
        t->csi.tripwire_thresh, (unsigned long)t->csi.frames_rx,
        (unsigned)t->csi.state, (unsigned)t->csi.cal_pct, (unsigned)t->csi.reliability,
        t->csi.presence ? "true" : "false", (unsigned)t->csi.target_count,
        (unsigned)t->csi.samples_per_sec, (unsigned)t->csi.amp_score,
        (unsigned)t->csi.phase_score, (unsigned)t->csi.corr_score,
        t->csi.sentry_armed ? "true" : "false", (unsigned)t->csi.sentry_arming_s,
        t->csi.sentry_breach_active ? "true" : "false", (unsigned)t->csi.breach_count);
    for (uint8_t i = 0; i < t->csi.breach_log_count && pos + 32 < cap; i++) {
        pos += (size_t)snprintf(buf + pos, cap - pos, "%s{\"t\":%lu,\"sc\":%u}",
            i ? "," : "", (unsigned long)t->csi.breaches[i].uptime_s,
            (unsigned)t->csi.breaches[i].peak_score);
    }
    pos += (size_t)snprintf(buf + pos, cap - pos, "],\"hist\":[");
    for (uint8_t i = 0; i < t->csi.history_count && pos + 6 < cap; i++) {
        pos += (size_t)snprintf(buf + pos, cap - pos, "%s%u", i ? "," : "", t->csi.history[i]);
    }
    pos += (size_t)snprintf(buf + pos, cap - pos, "],\"bins\":[");
    for (int i = 0; i < CSI_SUBCARRIERS_VIS && pos + 6 < cap; i++) {
        pos += (size_t)snprintf(buf + pos, cap - pos, "%s%u", i ? "," : "", t->csi.subcarrier_amp[i]);
    }
    pos += (size_t)snprintf(buf + pos, cap - pos, "],\"paths\":[");
    bool first_p = true;
    for (int i = 0; i < CSI_MAX_TARGETS && pos + 64 < cap; i++) {
        if (t->csi.path_id[i] == 0) continue;
        pos += (size_t)snprintf(buf + pos, cap - pos, "%s{\"id\":\"%04X\",\"sc\":%u,\"rssi\":%d,\"rel\":%u}",
            first_p ? "" : ",", (unsigned)t->csi.path_id[i], (unsigned)t->csi.path_score[i],
            (int)t->csi.path_rssi[i], (unsigned)t->csi.path_rel[i]);
        first_p = false;
    }

    /* RF Shadow, Covert TSCM & Tracker Detector */
    pos += (size_t)snprintf(buf + pos, cap - pos,
        "]},\"sh\":{\"sus\":%u,\"trk\":%u,\"away\":%u,\"tscm\":%u,\"spam\":%s,\"spam_n\":%u,\"cell\":%u,\"list\":[",
        t->shadows.suspect_count, t->shadows.tracker_count, t->shadows.away_tracker_count,
        t->shadows.tscm_count, t->shadows.ble_spam_flood ? "true" : "false",
        (unsigned)t->shadows.ble_spam_5s, t->shadows.current_cell_id);
    for (uint8_t i = 0; i < t->shadows.count && i < 16 && pos + 180 < cap; i++) {
        const shadow_device_t *sd = &t->shadows.devices[i];
        pos += (size_t)snprintf(buf + pos, cap - pos,
            "%s{\"k\":\"%s\",\"cf\":\"%s\",\"ow\":\"%s\",\"det\":\"%s\",\"mac\":\"%02X:%02X:%02X:%02X:%02X:%02X\","
            "\"sc\":%u,\"c\":%u,\"sp\":%.0f,\"rssi\":%d,\"n\":%lu}",
            i ? "," : "", shadow_kind_name(sd->kind),
            shadow_conf_name(sd->confidence), shadow_owner_name(sd->owner_state),
            sd->detail[0] ? sd->detail : "",
            sd->last_mac[0], sd->last_mac[1], sd->last_mac[2],
            sd->last_mac[3], sd->last_mac[4], sd->last_mac[5],
            sd->suspicion_score, sd->distinct_cells, sd->max_span_m,
            sd->rssi_dbm, (unsigned long)sd->seen_count);
    }

    /* Hidden Streaming Cameras & RSSI Foxhunt */
    pos += (size_t)snprintf(buf + pos, cap - pos, "]},\"cams\":[");
    for (uint8_t i = 0; i < t->camfox.count && i < 12 && pos + 140 < cap; i++) {
        const cam_candidate_t *c = &t->camfox.cams[i];
        pos += (size_t)snprintf(buf + pos, cap - pos,
            "%s{\"mac\":\"%02X:%02X:%02X:%02X:%02X:%02X\",\"v\":\"%s\","
            "\"ch\":%u,\"rssi\":%d,\"pps\":%u,\"kbps\":%u,\"st\":%u,\"sc\":%u,\"hid\":%s}",
            i ? "," : "",
            c->mac[0], c->mac[1], c->mac[2], c->mac[3], c->mac[4], c->mac[5],
            c->vendor, (unsigned)c->channel, (int)c->rssi_dbm,
            (unsigned)c->last_pps, (unsigned)c->last_kbps,
            (unsigned)c->steady_secs, (unsigned)c->cam_score,
            c->hidden_ssid ? "true" : "false");
    }
    const foxhunt_state_t *fx = &t->camfox.fox;
    pos += (size_t)snprintf(buf + pos, cap - pos,
        "],\"fox\":{\"on\":%s,\"mac\":\"%02X:%02X:%02X:%02X:%02X:%02X\","
        "\"lbl\":\"%s\",\"rssi\":%d,\"pk\":%d,\"pps\":%u,\"age\":%lu},"
        "\"zn\":{\"n\":%u,\"m\":%s,\"name\":\"%s\",\"pct\":%u,\"conf\":%s,\"list\":[",
        fx->active ? "true" : "false",
        fx->target_mac[0], fx->target_mac[1], fx->target_mac[2],
        fx->target_mac[3], fx->target_mac[4], fx->target_mac[5],
        fx->label, (int)fx->rssi_dbm, (int)fx->peak_rssi_dbm,
        (unsigned)fx->pps, (unsigned long)fx->age_ms,
        (unsigned)t->zones.zone_count,
        t->zones.matched ? "true" : "false",
        t->zones.matched ? t->zones.matched_name : "",
        (unsigned)t->zones.match_pct,
        t->zones.gps_conflict ? "true" : "false");
    for (uint8_t i = 0; i < t->zones.zone_count && pos + 48 < cap; i++) {
        pos += (size_t)snprintf(buf + pos, cap - pos, "%s{\"n\":\"%s\",\"p\":%u}",
            i ? "," : "", t->zones.names[i], (unsigned)t->zones.scores[i]);
    }
    free(t);

    /* Recent Alerts */
    pos += (size_t)snprintf(buf + pos, cap - pos, "]},\"logs\":[");
    ghostwatch_log_entry_t *entries = (ghostwatch_log_entry_t *)malloc(10 * sizeof(*entries));
    size_t nlog = entries ? sd_logger_get_recent_alerts(entries, 10) : 0;
    for (size_t i = 0; i < nlog && pos + 180 < cap; i++) {
        pos += (size_t)snprintf(buf + pos, cap - pos,
            "%s{\"t\":%lu,\"lvl\":\"%s\",\"sc\":%u,\"jacc\":%.2f,\"ed_d\":%.1f,\"sum\":",
            i ? "," : "",
            (unsigned long)entries[i].uptime_s,
            fusion_level_name((ghostwatch_threat_level_t)entries[i].level),
            entries[i].score, entries[i].rf_jaccard, entries[i].ed_delta_db);
        json_append_escaped(buf, cap, &pos, entries[i].summary);
        if (pos + 2 < cap) {
            buf[pos++] = '}';
            buf[pos] = '\0';
        }
    }
    free(entries);
    if (pos + 3 < cap) {
        buf[pos++] = ']';
        buf[pos++] = '}';
        buf[pos] = '\0';
    }

    httpd_resp_set_type(req, "application/json");
    esp_err_t res = httpd_resp_send(req, buf, (ssize_t)pos);
    free(buf);
    return res;
}

static esp_err_t handle_api_emitters(httpd_req_t *req)
{
    ghostwatch_telemetry_t *t = (ghostwatch_telemetry_t *)malloc(sizeof(*t));
    if (!t) {
        httpd_resp_send_500(req);
        return ESP_FAIL;
    }
    ghostwatch_get_telemetry(t);

    httpd_resp_set_type(req, "application/json");
    httpd_resp_sendstr_chunk(req, "[");
    char line[160];
    for (uint8_t i = 0; i < t->rf.anchor_count; i++) {
        const rf_anchor_t *a = &t->rf.anchors[i];
        char id_s[32];
        const char *proto = "WiFi";
        const char *flg = "";
        if (a->type == RF_ANCHOR_WIFI_BSSID) {
            snprintf(id_s, sizeof(id_s), "%02X:%02X:%02X:%02X:%02X:%02X",
                     (unsigned)((a->id >> 40) & 0xFF), (unsigned)((a->id >> 32) & 0xFF),
                     (unsigned)((a->id >> 24) & 0xFF), (unsigned)((a->id >> 16) & 0xFF),
                     (unsigned)((a->id >> 8) & 0xFF),  (unsigned)(a->id & 0xFF));
            flg = a->is_wifi6_he ? "WiFi6-HE" : "802.11";
        } else if (a->type == RF_ANCHOR_IEEE154_PAN) {
            proto = "802.15.4";
            snprintf(id_s, sizeof(id_s), "PAN:0x%04X/%04X",
                     (unsigned)((a->id >> 16) & 0xFFFF), (unsigned)(a->id & 0xFFFF));
            flg = "Zigbee/Thread";
        } else {
            proto = "BLE5";
            snprintf(id_s, sizeof(id_s), "%02X:%02X:%02X:%02X:%02X:%02X",
                     (unsigned)((a->id >> 40) & 0xFF), (unsigned)((a->id >> 32) & 0xFF),
                     (unsigned)((a->id >> 24) & 0xFF), (unsigned)((a->id >> 16) & 0xFF),
                     (unsigned)((a->id >> 8) & 0xFF),  (unsigned)(a->id & 0xFF));
            flg = "Static-Adv";
        }
        snprintf(line, sizeof(line),
                 "%s{\"t\":\"%s\",\"id\":\"%s\",\"ch\":%u,\"rssi\":%d,\"n\":%lu,\"f\":\"%s\"}",
                 i ? "," : "", proto, id_s, a->channel, a->rssi_dbm, (unsigned long)a->seen_count, flg);
        httpd_resp_sendstr_chunk(req, line);
    }
    free(t);
    httpd_resp_sendstr_chunk(req, "]");
    httpd_resp_sendstr_chunk(req, NULL);
    return ESP_OK;
}

static esp_err_t handle_export_kml(httpd_req_t *req)
{
    ghostwatch_telemetry_t *t = (ghostwatch_telemetry_t *)malloc(sizeof(*t));
    if (!t) {
        httpd_resp_send_500(req);
        return ESP_FAIL;
    }
    ghostwatch_get_telemetry(t);
    esp_err_t res = geo_export_send_kml(req, &t->drones, &t->rf);
    free(t);
    return res;
}

static esp_err_t handle_export_geojson(httpd_req_t *req)
{
    ghostwatch_telemetry_t *t = (ghostwatch_telemetry_t *)malloc(sizeof(*t));
    if (!t) {
        httpd_resp_send_500(req);
        return ESP_FAIL;
    }
    ghostwatch_get_telemetry(t);
    esp_err_t res = geo_export_send_geojson(req, &t->drones, &t->rf);
    free(t);
    return res;
}

static esp_err_t handle_export_wigle(httpd_req_t *req)
{
    ghostwatch_telemetry_t *t = (ghostwatch_telemetry_t *)malloc(sizeof(*t));
    if (!t) {
        httpd_resp_send_500(req);
        return ESP_FAIL;
    }
    ghostwatch_get_telemetry(t);
    esp_err_t res = geo_export_send_wigle(req, &t->gnss, &t->rf);
    free(t);
    return res;
}

static esp_err_t handle_api_cmd(httpd_req_t *req)
{
    char query[128] = {0};
    char act[24] = {0};
    char val[32] = {0};

    if (httpd_req_get_url_query_str(req, query, sizeof(query)) == ESP_OK) {
        httpd_query_key_value(query, "a", act, sizeof(act));
        httpd_query_key_value(query, "v", val, sizeof(val));
    }

    if (strcmp(act, "sim") == 0) {
        if (strcmp(val, "off") == 0)           ghostwatch_set_sim_mode(SIM_MODE_OFF);
        else if (strcmp(val, "walk") == 0)     ghostwatch_set_sim_mode(SIM_MODE_NORMAL_WALK);
        else if (strcmp(val, "teleport") == 0) ghostwatch_set_sim_mode(SIM_MODE_TELEPORT_SPOOF);
        else if (strcmp(val, "snr") == 0)      ghostwatch_set_sim_mode(SIM_MODE_MEACONING_SNR);
        else if (strcmp(val, "jam") == 0)      ghostwatch_set_sim_mode(SIM_MODE_JAMMING_24G);
        else if (strcmp(val, "drone") == 0)    ghostwatch_set_sim_mode(SIM_MODE_DRONE_DEMO);
    } else if (strcmp(act, "led") == 0) {
        ghostwatch_led_mode_t m = LED_MODE_NORMAL;
        if (strcmp(val, "stealth") == 0) m = LED_MODE_STEALTH;
        else if (strcmp(val, "bright") == 0) m = LED_MODE_BRIGHT;
        board_config_get_mut()->led_mode = (uint8_t)m;
        led_status_set_mode(m);
    } else if (strcmp(act, "rebaseline") == 0) {
        ghostwatch_reset_baseline();
    } else if (strcmp(act, "csi_recal") == 0) {
        csi_radar_recalibrate();
    } else if (strcmp(act, "csi_thr") == 0) {
        csi_radar_set_threshold((uint8_t)atoi(val));
    } else if (strcmp(act, "sentry") == 0) {
        if (strcmp(val, "on") == 0) csi_radar_set_sentry(true);
        else if (strcmp(val, "off") == 0) csi_radar_set_sentry(false);
        else if (strcmp(val, "clear") == 0) csi_radar_clear_breaches();
        else csi_radar_toggle_sentry();
    } else if (strcmp(act, "zone_save") == 0) {
        ghostwatch_save_rf_zone(val);
    } else if (strcmp(act, "zone_del") == 0) {
        rf_zones_delete(val);
    } else if (strcmp(act, "fox_next") == 0) {
        cam_foxhunt_cycle_target();
    } else if (strcmp(act, "fox_off") == 0) {
        cam_foxhunt_stop();
    } else if (strcmp(act, "fox_mac") == 0) {
        unsigned int b[6];
        if (sscanf(val, "%2x:%2x:%2x:%2x:%2x:%2x", &b[0], &b[1], &b[2], &b[3], &b[4], &b[5]) == 6) {
            uint8_t mac[6] = {(uint8_t)b[0], (uint8_t)b[1], (uint8_t)b[2], (uint8_t)b[3], (uint8_t)b[4], (uint8_t)b[5]};
            cam_foxhunt_set_target(mac, "WEB-LOCK");
        }
    } else if (strcmp(act, "thr_move") == 0) {
        board_config_set_by_name("anchor_move_m", atoi(val));
    } else if (strcmp(act, "thr_jam") == 0) {
        board_config_set_by_name("jam_delta_db", atoi(val));
    } else if (strcmp(act, "save") == 0) {
        board_config_save();
    }

    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, "{\"ok\":true}");
}

esp_err_t web_ui_init(void)
{
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.stack_size = 6144;
    cfg.max_uri_handlers = 10;
    cfg.lru_purge_enable = true;

    esp_err_t err = httpd_start(&s_httpd, &cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "HTTP server start failed: %s", esp_err_to_name(err));
        return err;
    }

    static const httpd_uri_t uri_root     = { .uri = "/",                   .method = HTTP_GET,  .handler = handle_index };
    static const httpd_uri_t uri_status   = { .uri = "/api/status",         .method = HTTP_GET,  .handler = handle_api_status };
    static const httpd_uri_t uri_emitters = { .uri = "/api/emitters",       .method = HTTP_GET,  .handler = handle_api_emitters };
    static const httpd_uri_t uri_kml      = { .uri = "/api/export.kml",     .method = HTTP_GET,  .handler = handle_export_kml };
    static const httpd_uri_t uri_geojson  = { .uri = "/api/export.geojson", .method = HTTP_GET,  .handler = handle_export_geojson };
    static const httpd_uri_t uri_wigle    = { .uri = "/api/export.wigle",   .method = HTTP_GET,  .handler = handle_export_wigle };
    static const httpd_uri_t uri_cmd      = { .uri = "/api/cmd",            .method = HTTP_POST, .handler = handle_api_cmd };

    httpd_register_uri_handler(s_httpd, &uri_root);
    httpd_register_uri_handler(s_httpd, &uri_status);
    httpd_register_uri_handler(s_httpd, &uri_emitters);
    httpd_register_uri_handler(s_httpd, &uri_kml);
    httpd_register_uri_handler(s_httpd, &uri_geojson);
    httpd_register_uri_handler(s_httpd, &uri_wigle);
    httpd_register_uri_handler(s_httpd, &uri_cmd);

    ESP_LOGI(TAG, "Tactical Web UI v2 ready at http://192.168.4.1");
    return ESP_OK;
}
