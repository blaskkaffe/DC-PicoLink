/*
 * Web page on http://192.168.4.1 (setup network) or the address on the home network.
 *   GET  /                      the page
 *   GET  /api/status?log=N&ser=M  link, cable, Wi-Fi, status lines >= N, serial bytes >= M
 *   POST /api/wifi              ssid=...&pass=...   (form encoded)
 *   POST /api/dc1               a dc1 message for the cable (text); answer shows in status
 *   POST /api/serial            raw bytes to send to the Dreamcast's serial port (testing)
 *   GET  /api/wifiscan          networks in range (JSON; a few seconds; refused while a Dreamcast session is active)
 *   POST /api/net               pf=0|1 (port forwarding), ppp=0|1 (Internet over serial on/off), dcnow=0|1 (DCNow! reports), vpn=0|1,
 *                               net=dcnow|dcnet (the network switch, from the next call),
 *                               dcnet=0|2 (older: off, every call; 1, the *69 prefix, is off now)
 */
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <ctype.h>
#include "esp_http_server.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "link_model.h"
#include "esp_ota_ops.h"
#include "freertos/idf_additions.h"
#include "freertos/queue.h"
#include "lwip/sockets.h"
#include "httpclose_model.h"
#include "app.h"

/* what the page calls the two boards (the owner's choice, 2026-12-23): change them here only. Logs, file names and the
   API keep "cable" and "esp32" */
#define N_PICO "Trident"                     /* the RP2040 in the Dreamcast's serial port: cable, W5500 and SD card in one */
#define N_ESP  "Poseidon"                    /* the ESP32: Wi-Fi, modem, servers, saves, this page */
#define N_NAME "Project Atlantis"                       /* the page's title; files, logs and the network name keep dc-picolink */
/* the page. Not compiled: the build reads this string, gzips it and puts it in (tools/page_gz.py) */
#if 0
static const char PAGE[] =
"<!DOCTYPE html><html><head><meta charset=utf-8><meta name=viewport content='width=device-width,initial-scale=1'>"
"<title>" N_NAME "</title><meta name=theme-color content=#0c0e11>"
/* theme as DC99's theme.js: System/Light/Dark and NTSC orange/PAL blue, set before the first paint */
"<script>(function(){const r=document.documentElement,q=matchMedia('(prefers-color-scheme: dark)');function g(k,d){try{return localStorage.getItem('dcpl.'+k)||d}catch(e){return d}}"
"const p={theme:g('theme','system'),region:g('region','orange')};function ap(){const t=p.theme=='system'?(q.matches?'dark':'light'):p.theme;r.dataset.theme=t;r.dataset.region=p.region;const m=document.querySelector('meta[name=theme-color]');if(m)m.content=t=='dark'?'#0c0e11':'#f6f3ee'}"
"ap();q.addEventListener('change',ap);window.Look={pref:p,set(k,v){p[k]=v;try{localStorage.setItem('dcpl.'+k,v)}catch(e){}ap()}}})()</script><style>"
/* the look follows DC99 (dc99.net/app, theme.css, shared by its author enfilade): its colours, shapes and its three
   typefaces (the owner likes them): Unbounded for titles, Source Serif for what is read, JetBrains Mono for buttons,
   states and small print. Few sizes, so it stays tidy: 14 titles, 16 text and inputs, 13 buttons and states, 12 small
   print and logs. The fonts (SIL OFL) come from jsDelivr when the phone has Internet; without it the system's stand in
   (the program slot has no room for them). Buttons in a row share its width; every switch is at the right. */
"@font-face{font-family:'Unbounded';src:url(https://cdn.jsdelivr.net/npm/@fontsource-variable/unbounded@5.3.1/files/unbounded-latin-wght-normal.woff2) format('woff2');font-weight:200 900;font-display:swap}"
"@font-face{font-family:'Source Serif 4';src:url(https://cdn.jsdelivr.net/npm/@fontsource-variable/source-serif-4@5.3.2/files/source-serif-4-latin-wght-normal.woff2) format('woff2');font-weight:200 900;font-display:swap}"
"@font-face{font-family:'JetBrains Mono';src:url(https://cdn.jsdelivr.net/npm/@fontsource-variable/jetbrains-mono@5.3.1/files/jetbrains-mono-latin-wght-normal.woff2) format('woff2');font-weight:100 800;font-display:swap}"
":root{color-scheme:dark;--display:'Unbounded',system-ui,sans-serif;--serif:'Source Serif 4',Georgia,serif;--mono:'JetBrains Mono',ui-monospace,monospace;"
"--bg:#0c0e11;--surface:#14171c;--surface-2:#1a1e24;--surface-hover:#1d222b;--border:#262b33;--ink:#ece8e1;--ink-dim:#8d94a0;"
"--online:#35d68a;--idle:#f2c94c;--offline:#626a76;--bad:#ff6b5e;--accent:#ff7b00;--accent-ink:#0c0e11;--accent-text:#ff7b00;--shadow:none}"
":root[data-theme=light]{color-scheme:light;--bg:#f6f3ee;--surface:#ffffff;--surface-2:#efebe4;--surface-hover:#e9e4db;--border:#ddd6cb;--ink:#1c1a17;--ink-dim:#5a616c;"
"--online:#0f7a47;--idle:#8a5d00;--offline:#656d79;--bad:#c0392b;--accent-text:#b34f00;--shadow:0 1px 2px #1c1a170f,0 4px 14px #1c1a170a}"
":root[data-region=blue]{--accent:#2f88ff;--accent-ink:#ffffff;--accent-text:#2f88ff}"
":root[data-region=blue][data-theme=light]{--accent:#1f6fe0;--accent-text:#1559c7}"
"html{-webkit-text-size-adjust:100%;text-size-adjust:100%}*{box-sizing:border-box}[hidden]{display:none!important}"
"body{margin:0;font:16px/1.4 var(--serif);background:var(--bg);color:var(--ink);-webkit-font-smoothing:antialiased}"
/* the top bar stays as it was (the owner's choice), in the new colours */
"header{padding:10px 16px;background:var(--surface);border-bottom:3px solid var(--accent);display:flex;gap:4px 12px;align-items:center;flex-wrap:wrap;font-family:system-ui,sans-serif}"
"h1{font:700 18px system-ui,sans-serif;margin:0}"
"#lk{display:inline-flex}#lk .dot{margin:0}.hr{margin-left:auto;display:flex;gap:6px}"
"main{padding:12px 12px 24px;display:grid;grid-template-columns:minmax(0,1fr);gap:12px;max-width:640px;margin:auto}"
".c{background:var(--surface);border:1px solid var(--border);border-radius:14px;padding:14px;box-shadow:var(--shadow);min-width:0}"
"h2{font:700 14px/1.3 var(--display);margin:0 0 10px}h3{font:600 13px var(--mono);color:var(--accent-text);margin:18px 0 0}"
"p{margin:0 0 10px}.m,.hint{color:var(--ink-dim);font:12px/1.45 var(--mono)}.hint{display:block}.dc,a{color:var(--accent-text)}"
".dot{display:inline-block;width:8px;height:8px;border-radius:50%;background:var(--bad);margin-right:6px}.up .dot{background:var(--online)}"
"pre{margin:0;white-space:pre-wrap;word-break:break-word;font:12px/1.45 var(--mono)}pre.t{font:12px/1.45 var(--mono);color:var(--ink-dim)}pre.t:empty{display:none}"
".box{background:var(--bg);border:1px solid var(--border);border-radius:10px;padding:10px 12px;margin:10px 0 0}.box:empty{display:none}h2+.box{margin-top:0}"
"#log,#ser,#tll{max-height:320px;overflow:auto}"
"input,select{font:16px var(--serif);color:var(--ink);border:1px solid var(--border);border-radius:10px;height:42px;padding:0 12px;background:var(--surface-2);width:100%;min-width:0}"
"input:focus,select:focus{outline:2px solid var(--accent);outline-offset:-1px}"
"input[type=file]{border:0;background:none;padding:0;font:12px/42px var(--mono);color:var(--ink-dim)}::file-selector-button{height:42px;border:1px solid var(--border);border-radius:10px;padding:0 14px;margin-right:10px;background:var(--surface-2);color:var(--ink);font:600 13px var(--mono)}"
"button,.btn{height:42px;border:1px solid transparent;border-radius:10px;padding:0 14px;background:var(--accent);color:var(--accent-ink);font:600 13px var(--mono);cursor:pointer;display:inline-flex;align-items:center;justify-content:center;gap:6px;text-decoration:none;white-space:nowrap;min-width:0}"
"button.sec,.btn{background:var(--surface-2);color:var(--ink);border-color:var(--border)}"
"button:active,.btn:active{filter:brightness(1.08)}button:disabled{opacity:.6;cursor:default}button.sm,.fr .btn{height:34px;padding:0 10px;font-size:12px}header button.sec{height:36px;font:500 14px system-ui,sans-serif}"
"form{margin:0}.act{display:grid;grid-template-columns:repeat(auto-fit,minmax(140px,1fr));gap:8px;margin-top:12px}.act.io{grid-template-columns:minmax(0,1fr) auto}.act.io button{min-width:92px}h2+.act{margin-top:0}"
/* a switch: its text left, the switch right, a line between two of them */
".ck{display:grid;grid-template-columns:minmax(0,1fr) 46px;gap:0 12px;align-items:center;padding:11px 0;cursor:pointer;border-top:1px solid var(--border)}h2+.ck,h3+.ck,p+.ck,form>.ck:first-child{border-top:0;padding-top:4px}.ck>span{grid-area:1/1}"
".ck input{grid-area:1/2;appearance:none;-webkit-appearance:none;width:46px;height:28px;border-radius:14px;padding:0;margin:0;position:relative;background:var(--border);border:0;cursor:pointer}"
".ck input:before{content:'';position:absolute;top:3px;left:3px;width:22px;height:22px;border-radius:50%;background:#fff;transition:left .15s}.ck input:checked{background:var(--accent)}.ck input:checked:before{left:21px}.ck input:disabled{opacity:.5}"
".fld{display:grid;gap:4px;margin:12px 0 0}.fld>span{font:12px var(--mono);color:var(--ink-dim)}"
".sw{display:flex;background:var(--surface-2);border:1px solid var(--border);border-radius:10px;padding:3px}.sw+.sw{margin-top:8px}.sw button{flex:1;height:36px;background:0;border-radius:8px;color:var(--ink-dim)}.sw button.on{background:var(--accent);color:var(--accent-ink)}"
".hb{position:relative}.bd{position:absolute;top:-4px;right:-4px;width:9px;height:9px;border-radius:50%;background:var(--accent);display:none}"
"dialog{color:var(--ink);background:var(--surface);border:1px solid var(--border);border-bottom:0;border-radius:18px 18px 0 0;width:100%;max-width:640px;margin:auto auto 0;padding:16px 14px calc(18px + env(safe-area-inset-bottom));max-height:90dvh}dialog::backdrop{background:#0007}"
".dh{display:flex;align-items:center;gap:8px;margin-bottom:10px}.dh h2{flex:1;margin:0}.dh button:focus{outline:0}.dh button:focus-visible{outline:2px solid var(--accent)}"
".ap{display:flex;gap:12px;align-items:center;min-height:44px;border-top:1px solid var(--border);cursor:pointer}.ap span:first-child{flex:1}.ap span+span{font:12px var(--mono);color:var(--ink-dim)}"
/* a list row: the name, what there is to say about it under it, its buttons right */
/* the way from the Dreamcast to the Internet: green as far as it stands */
"#lkt:empty,#dv:empty,#df0:empty,#prun:empty{display:none}#prun{margin:-4px 0 10px;font:11.5px var(--mono);color:var(--accent-text)}#pt svg{display:block;width:100%;max-width:440px;margin:auto}#pt path,#pt circle,#pt rect{fill:none;stroke-width:1.6;stroke-linecap:round;stroke-linejoin:round}#pt text{font:11.5px var(--mono);text-anchor:middle}#pt .nm{fill:var(--ink)}"
"#pt .bg{fill:var(--surface)}#pt circle{fill:var(--surface)}#pt .w0{stroke:var(--border);stroke-dasharray:3 4}#pt .w1{stroke:var(--ink-dim)}#pt .w2{stroke:var(--accent);stroke-width:2.6}#pt circle.w2,#pt circle.w3{stroke-width:2}#pt .w3{stroke:var(--bad);stroke-width:2.6}#pt text.w3{stroke:none;fill:var(--bad);font-weight:700}#pt circle.bb{fill:var(--bad);stroke:var(--surface);stroke-width:1.5}#ptw{position:relative}#pt .hit{cursor:pointer;outline:none}#pt .hit circle{pointer-events:all}#pt .hit .ht{stroke:transparent;stroke-width:15;stroke-dasharray:none;fill:none;pointer-events:stroke}#pt .hit:focus-visible text,#pt .hit:hover text:not(.bt){text-decoration:underline}#tip{position:absolute;z-index:3;max-width:240px;background:var(--ink);color:var(--surface);border-radius:8px;padding:8px 10px;font-size:12px;line-height:1.5;pointer-events:none;white-space:pre-line}#tip b{display:block}.c.fl{outline:2px solid var(--accent);outline-offset:2px}#pt text.sp{fill:var(--ink-dim);stroke:none;font-size:11px}#pt text.sp.on{fill:var(--accent-text)}#pt text.sp.er{fill:var(--bad)}#pt text.bt{fill:var(--surface);stroke:none;font-weight:700;font-size:10px}#pt text.w0,#pt text.w1,#pt text.w2{stroke:none}#pt text.w0{fill:var(--offline);opacity:.55}#pt text.w1{fill:var(--ink)}#pt text.w2{fill:var(--accent-text);font-weight:700}"
"#pt .ic *{stroke:inherit;stroke-dasharray:none;stroke-width:1.6}#pt .ic.w0{stroke:var(--offline);opacity:.55}#pt .ic.w1{stroke:var(--ink)}"
".kv div{display:grid;grid-template-columns:auto minmax(0,1fr);gap:12px;align-items:baseline;padding:9px 0;border-top:1px solid var(--border)}.kv div:first-child{border-top:0;padding-top:0}.kv span{text-align:right;font:600 13px/1.4 var(--mono);color:var(--ink-dim);overflow-wrap:anywhere}.kv .g{color:var(--online)}.kv .y{color:var(--idle)}"
".fr{display:grid;grid-template-columns:minmax(0,1fr);grid-auto-columns:auto;gap:0 8px;align-items:center;padding:9px 0;border-top:1px solid var(--border)}.fr>:first-child{grid-area:1/1;overflow:hidden;text-overflow:ellipsis;white-space:nowrap}.fr>.m{grid-area:2/1}.fr>button,.fr>.btn{grid-row:1/3}"
".ban{border-color:var(--accent)}"
".upr{display:grid;grid-template-columns:minmax(0,1fr) 92px;gap:2px 8px;align-items:center;margin-top:12px}.upr b,.upr span{grid-column:1/3;font:12px var(--mono);color:var(--ink-dim)}"
/* a folded card: the title opens it. main[data-tab=all] (Copy whole page) shows all of it */
".cl>h2,.nl .r{cursor:pointer}.cl>h2{display:flex;justify-content:space-between}.cl>h2:after{content:'+';color:var(--ink-dim);font-weight:400}.cl.op>h2:after{content:'\\2013'}main:not([data-tab=all]) .cl:not(.op)>:not(h2),dialog .cl:not(.op)>:not(h2){display:none!important}.cl:not(.op)>h2{margin:0}"
/* bottom tabs as DC99's nav: each card belongs to one (data-t); main[data-tab=all] shows every card (Copy whole page) */
"main[data-tab=home] [data-t]:not([data-t=home]),main[data-tab=saves] [data-t]:not([data-t=saves]),main[data-tab=debug] [data-t]:not([data-t=debug]),main[data-tab=settings] [data-t]:not([data-t=settings]){display:none!important}"
"nav{position:fixed;left:0;right:0;bottom:0;z-index:6;display:flex;justify-content:center;background:var(--surface);border-top:1px solid var(--border);padding-bottom:env(safe-area-inset-bottom)}"
"nav a{flex:1;max-width:160px;text-align:center;padding:10px 0 11px;font:500 12px var(--mono);color:var(--ink-dim);text-decoration:none}nav a.on{color:var(--accent-text)}"
"nav svg{display:block;margin:0 auto 4px;width:23px;height:23px;fill:none;stroke:currentColor;stroke-width:1.8;stroke-linecap:round;stroke-linejoin:round}body{padding-bottom:calc(72px + env(safe-area-inset-bottom))}"
"details summary{cursor:pointer;margin-top:12px;font:12px var(--mono)}"
".nl .r{display:grid;grid-template-columns:auto minmax(0,1fr);gap:2px 12px;padding:10px 0;border-top:1px solid var(--border)}.nl .r:first-child{border-top:0;padding-top:0}.nl .r:last-child{padding-bottom:0}.nl b{font-weight:400}"
".nl .s{text-align:right;font:600 13px/22px var(--mono);overflow:hidden;text-overflow:ellipsis;white-space:nowrap}.nl .s.g{color:var(--online)}.nl .s.y{color:var(--idle)}.nl .s.x{color:var(--offline)}.nl .s.b{color:var(--bad)}.nl small{display:none;grid-column:1/3;color:var(--ink-dim);font:12px/1.45 var(--mono)}.nl .op small,main[data-tab=all] .nl small{display:block}</style></head><body>"
"<header><h1>" N_NAME "</h1><span id=lk title='link to " N_PICO "'><span class=dot></span></span>"
"<span class=hr><button type=button id=hub class='hb sec' title='Firmware update'>Update<i id=hubd class=bd></i></button><button type=button id=hwf class='hb sec' title='Wi-Fi' aria-label='Wi-Fi'><svg viewBox='0 0 24 24' width=22 height=22 fill=none stroke=currentColor stroke-width=2.4 stroke-linecap=round><g id=b1><circle cx=12 cy=19 r=1 /><path d='M8.5 15.5a5 5 0 0 1 7 0'/></g><path id=b2 d='M5.3 12.3a9.5 9.5 0 0 1 13.4 0'/><path id=b3 d='M2.1 9.1a14 14 0 0 1 19.8 0'/><line id=wx x1=3 y1=3 x2=21 y2=21 stroke=var(--bad) /></svg></button></span></header><main>"
"<div class=c data-t=home><h2>Your connection</h2><p id=prun></p><div id=ptw><div id=pt></div><div id=tip role=tooltip hidden></div></div><p id=dv class=m style='margin:10px 0 0;text-align:center;white-space:pre-line'></p><p id=df0 class=m style='margin:10px 0 0;text-align:center;white-space:pre-line;color:var(--bad)'></p><p id=lkt class=m style='margin:4px 0 0;text-align:center'></p></div>"
"<div class='c ban' data-t=home id=unb style=display:none><h2>New version</h2><p class=m style=margin:0 id=unv></p><div class=act><button type=button id=unu>Show</button><button type=button id=unx class=sec>Not now</button></div></div>"
"<div class=c data-t=debug id=cpb><h2>Report</h2><div class=act><button type=button id=sesdl>Download log</button><button type=button id=atr>Automatic test</button><button type=button id=cpl class=sec>Copy log</button><button type=button id=cpp class=sec>Copy page</button><button type=button id=scl class=sec>New session</button><button type=button id=dcrb class=sec style=display:none>Copy test results</button></div><p class=hint id=cpm style='margin:8px 0 0'></p><p class=hint id=atrs style='margin:8px 0'></p><label class=ck><input type=checkbox id=prvc checked><span>Hide personal data<span class=hint>In what is copied or downloaded: Wi-Fi name, public address, IDs, half of each MAC.</span></span></label>"
"<textarea id=cpx rows=8 readonly style='display:none;width:100%;font:12px ui-monospace,monospace'></textarea></div>"
"<div class=c data-t=home><h2>Network</h2><div class=sw><button type=button id=sn0>DCNow!</button><button type=button id=sn1>DCNet</button></div><p class=m id=snt style='margin:8px 0 0'></p></div>"
"<div class='c cl' data-t=debug><h2>" N_PICO "</h2><pre id=cab class='box m'>waiting for " N_PICO "...</pre><pre id=st class='box m'></pre></div>"
"<div class='c cl' data-t=debug id=dcrc style='display:none'><h2>Dreamcast test results</h2><pre id=dcr class=box></pre></div>"
"<div class=c data-t=debug><h2>Log</h2><pre id=log class=box></pre></div>"
"<div class='c cl' data-t=debug><h2>Serial port</h2><label class=ck><input type=checkbox id=smo><span>Record the serial bytes<span class=hint>DC&gt; from the Dreamcast, &gt;DC from " N_ESP ".</span></span></label><label class=ck><input type=checkbox id=smk><span>Keep recording after a restart</span></label><pre id=ser class=box></pre>"
"<form id=sf class='act io'><input id=sv placeholder='Text to the Dreamcast'><button>Send</button></form></div>"
"<div class='c cl' data-t=debug><h2>Traffic log</h2><p class=m>Every packet between the Dreamcast and " N_ESP ". The file opens in Wireshark.</p>"
"<label class=ck><input type=checkbox id=tlo><span>On<span class=hint>Stays on after a restart.</span></span></label>"
"<label class=ck><input type=checkbox id=tlr><span>Every serial byte too<span class=hint>For line faults; fills the log faster.</span></span></label>"
"<label class=ck><input type=checkbox id=tls><span>Save to the SD card<span class=hint>Folder DCPLINK, every minute and after each call, when the Dreamcast leaves the card alone.</span></span></label>"
"<label class=ck><input type=checkbox id=tlp checked><span>Show the lines here</span></label>"
"<div class=act><a id=tld class=btn href=/api/tlog.pcapng download>Download</a><button type=button id=tlv class=sec>Save to SD card</button><button type=button id=tlc class=sec>Clear</button></div><pre id=tlst class='t' style=margin-top:8px></pre><pre id=tll class=box></pre></div>"
"<div class='c cl' data-t=debug><h2>Commands to " N_PICO "</h2><form id=df class='act io' style=margin-top:0><input id=dcv value='get link.*'><button>Send</button></form><pre id=ans class='box m'></pre></div>"
"<div class=c data-t=home><h2>Connections</h2><div id=net class=nl></div><p class=hint style='margin:10px 0 0'>Tap a line for its details.</p></div><div class=c data-t=settings><h2>Internet</h2><form id=nf>"
"<label class=ck><input type=checkbox id=np><span>Internet over serial (PPP)</span></label>"
"<label class=ck><input type=checkbox id=ndr><span>Answer all DNS here<span class=hint>Whatever DNS the Dreamcast has saved, as DreamPi does.</span></span></label>"
"<label class=ck><input type=checkbox id=npf><span>Port forwarding (UPnP)</span></label>"
"<label class=ck><input type=checkbox id=nd><span>Report to DCNow!</span></label>"
"<h3>VPN (Dreamcast Live)</h3>"
"<label class=ck><input type=checkbox id=nv><span>VPN</span></label>"
"<label class=ck><input type=checkbox id=nva><span>Everything through the VPN<span class=hint>Slower. Off: only Dreamcast Live's game networks, as DreamPi.</span></span></label>"
"<label class=fld><span>VPN server</span><select id=nvp><option value=auto>auto (fastest ping)</select></label>"
"<h3>Experiments</h3><p class=hint style=margin:0>Used from the next call.</p>"
"<label class=ck><input type=checkbox id=nms><span>Smaller TCP packets<span class=hint>536 bytes, serial and modem: game packets wait less behind downloads. May break a game that expects big messages in one piece.</span></span></label>"
"<label class=ck><input type=checkbox id=nvj><span>TCP header compression (VJ)<span class=hint>Faster lobbies and web pages; DreamPi has it off.</span></span></label>"
"<label class=ck><input type=checkbox id=nw40><span>Wired W5500 module at 40 MHz<span class=hint>Instead of 20: faster downloads, needs short wires. After a restart.</span></span></label>"
"<div class=act><button>Save</button></div></form>"
"</div>"
"<div class=c data-t=saves><h2>SD card</h2><pre id=sds class=t>...</pre>"
"<div class=act id=sda><button type=button id=sdt>Take the card</button><button type=button id=sdg style=display:none>Give it back</button></div>"
"<div id=sdb style=display:none><pre id=sdp class=t style='margin:12px 0 6px'></pre><div id=sdl></div>"
"<form id=sdu><div class='act io'><input type=file id=sdfile multiple><button>Upload</button></div><div class='act io'><input id=sdn placeholder='New folder'><button type=button id=sdm class=sec>Make</button></div></form></div><pre id=sdr class=t style=margin-top:8px></pre></div>"
"<div class=c data-t=saves><h2>Serial VMU (testing)</h2><label class=ck><input type=checkbox id=vco><span>Virtual SD card<span class=hint>For openMenu's Serial VMU, with no card in the slot. The images are kept in " N_ESP ", and in the cloud when Save backups has one.</span></span></label><pre id=vcs class=t></pre><div id=vcl style=margin-top:8px></div></div>"
"<div class=c data-t=saves id=svc><h2>Save backups (testing)</h2><label class=ck><input type=checkbox id=svo><span>Keep VMU saves<span class=hint>In " N_ESP ", with a copy in a cloud folder of yours.</span></span></label>"
"<div id=svb style=display:none><pre id=svs class=t style='margin:0 0 8px'></pre><div id=svl></div>"
"<div class='act io'><input type=file id=svf multiple accept='.dci,.vms,.vmi'><button type=button id=svu class=sec>Add</button></div><p class=hint style='margin:6px 0 0'>A .DCI file, or a .VMS with its .VMI.</p>"
"<h3>Cloud</h3><label class=fld><span>Service</span><select id=svk><option value=0>none<option value=1>WebDAV (Nextcloud, a NAS, ...)<option value=2>Google Drive</select></label>"
"<div id=svd style=display:none><label class=fld><span>WebDAV address</span><input id=sdu1 placeholder='https://cloud.example.com/remote.php/dav/files/me/'></label><label class=fld><span>User name</span><input id=sdu2 autocomplete=off></label><label class=fld><span>Password</span><input id=sdu3 type=password placeholder='(kept)' autocomplete=new-password></label></div>"
"<div id=svg style=display:none><details id=sgd><summary>Google sign-in client (made once)</summary><p class=hint style=margin-top:8px>Google asks every app for a sign-in client of its own. Make one once in the Google Cloud console, free, about 5 minutes:</p>"
"<ol class=hint style='margin:4px 0 8px;padding-left:20px'><li><a href=https://console.cloud.google.com/projectcreate target=_blank rel=noopener>Create a project</a> (any name).</li><li><a href=https://console.cloud.google.com/apis/library/drive.googleapis.com target=_blank rel=noopener>Turn on the Google Drive API</a>.</li><li><a href=https://console.cloud.google.com/auth/overview target=_blank rel=noopener>Google Auth Platform</a>: Get started, External, your e-mail; under Audience, add yourself as a test user.</li><li><a href=https://console.cloud.google.com/auth/clients target=_blank rel=noopener>Clients</a>: Create client, type TVs and Limited Input devices. Copy its ID and secret here.</li></ol>"
"<label class=fld><span>Client ID</span><input id=sgi autocomplete=off></label><label class=fld><span>Client secret</span><input id=sgs type=password placeholder='(kept)' autocomplete=new-password></label></details>"
"<div class=act><button type=button id=sgo>Sign in with Google</button><button type=button id=sgx class=sec>Sign out</button></div>"
"<div id=sgw class=box style=display:none><div class=m>On your phone or computer, open the Google page and type in this code:</div><div id=sgcode style='font:600 28px var(--mono);letter-spacing:.08em;margin:8px 0'></div>"
"<div class=act style=margin-top:0><a id=sgu class=btn target=_blank rel=noopener href=https://www.google.com/device>Open google.com/device</a><button type=button id=sgcp class=sec>Copy code</button></div><p class=hint style='margin:8px 0 0'>Then allow DC-PicoLink to see the files it makes. This page notices by itself.</p></div><pre id=sgc class=t style=margin-top:8px></pre></div>"
"<div class=act><button type=button id=svv>Save</button><button type=button id=svn class=sec>Sync now</button></div><pre id=svm class=t style=margin-top:8px></pre></div></div>"
"<div class=c data-t=settings><h2>Appearance</h2><div class=sw data-k=theme><button type=button data-v=system>System</button><button type=button data-v=light>Light</button><button type=button data-v=dark>Dark</button></div>"
"<div class=sw data-k=region><button type=button data-v=orange>NTSC orange</button><button type=button data-v=blue>PAL blue</button></div><label class=ck><input type=checkbox id=det><span>Details in the diagram<span class=hint>Speeds, the game, saves and free space. Off: point at a part with the mouse to see them.</span></span></label><p class=hint style='margin:8px 0 0'>Kept in this browser.</p></div>"
"</main><nav id=tabs><a href=#home data-tab=home><svg viewBox='0 0 24 24'><path d='M4 11l8-7 8 7v9h-5v-6H9v6H4z'/></svg>Home</a><a href=#saves data-tab=saves><svg viewBox='0 0 24 24'><path d='M5 4h11l3 3v13H5z'/><path d='M8 4v5h7V4M8 20v-6h8v6'/></svg>Saves</a><a href=#debug data-tab=debug><svg viewBox='0 0 24 24'><rect x='3' y='5' width='18' height='14' rx='2'/><path d='M7 10l3 2-3 2M12 15h5'/></svg>Debug</a><a href=#settings data-tab=settings><svg viewBox='0 0 24 24'><path d='M4 7h10M18 7h2M4 17h4M12 17h8'/><circle cx='16' cy='7' r='2'/><circle cx='10' cy='17' r='2'/></svg>Settings</a></nav>"
"<dialog id=dwf><div class=dh><h2>Wi-Fi</h2><button type=button class=sec data-x=dwf>Close</button></div><div id=wf class=kv></div><form id=wfm><label class=fld><span>Network name</span><input id=ws autocapitalize=off autocorrect=off></label>"
"<label class=fld><span>Password</span><input id=wp type=password></label><div class=act><button>Save</button><button type=button id=wsb class=sec>Search</button></div></form>"
"<input id=wq placeholder='Filter the list' style='display:none;margin:10px 0'><div id=wl></div></dialog>"
"<dialog id=dup><div class=dh><h2>Update</h2><button type=button class=sec data-x=dup>Close</button></div><div id=uin class=kv></div><div class=act><button type=button id=ugo style=display:none>Update</button><button type=button id=uck class=sec>Check now</button></div><pre id=ust class=box></pre>"
"<label class=fld><span>Look for</span><select id=uch><option value=release>releases (stable)<option value=test>test builds (newest, untried)</select></label><label class=ck style='border:0;margin-top:4px'><input type=checkbox id=unt><span>Tell me about new versions<span class=hint>Checks every 6 hours.</span></span></label><p class=hint style=margin:0>" N_ESP " goes first and restarts, then " N_PICO ". Settings stay. Keep the power on.</p>"
"<div class=cl style='margin-top:14px;border-top:1px solid var(--border);padding-top:14px'><h2>Update from a file</h2><div class=upr><b>" N_ESP " (ESP32)</b><input type=file id=uf accept=.bin><button type=button id=ub class=sec>Update</button><span id=us></span></div><div class=upr><b>" N_PICO " (RP2040)</b><input type=file id=cf accept=.uf2><button type=button id=cb class=sec>Update</button><span id=cs>A .uf2 file; no button to press.</span></div><div class=act><button type=button id=zb class=sec>" N_PICO ": USB update mode</button></div><p class=hint style='margin:6px 0 0'>Then copy the .uf2 to the RPI-RP2 drive on a computer.</p></div></dialog>"
"<script>"
"/* downloads that keep the page: a web app saved to the iPhone's home screen has no back button, and a link to a file replaced the page (2026-12-17). There the file goes to the share sheet (Save to Files); elsewhere a plain download. */"
"const SA=navigator.standalone===true||matchMedia('(display-mode: standalone)').matches;"
"/* iOS opens the share sheet only straight from a tap: after fetching a big file (the session log) the tap has expired and share() is refused (2026-12-17: nothing happened). Then the file waits behind a button; its tap opens the sheet. */"
"function shb(f){let d=document.getElementById('shb');if(!d){d=document.createElement('div');d.id='shb';d.style.cssText='position:fixed;left:12px;right:12px;bottom:12px;z-index:99;display:flex;gap:8px';document.body.appendChild(d)}"
"d.innerHTML='';const b=document.createElement('button');b.type='button';b.className='btn';b.style.flex='1';b.textContent='Save '+f.name;b.onclick=()=>{navigator.share({files:[f]}).catch(()=>{});d.remove()};"
"const x=document.createElement('button');x.type='button';x.className='sec';x.textContent='Close';x.onclick=()=>d.remove();d.append(b,x)}"
"async function dlf(u,n){if(!SA){const a=document.createElement('a');a.href=u;a.download=n;document.body.appendChild(a);a.click();a.remove();return}"
"try{const b=await(await fetch(u)).blob(),f=new File([b],n,{type:b.type||'application/octet-stream'});"
"if(navigator.canShare&&navigator.canShare({files:[f]})){try{await navigator.share({files:[f]})}catch(e){if(e&&e.name==='NotAllowedError')shb(f)}return}"
"const o=URL.createObjectURL(f),a=document.createElement('a');a.href=o;a.download=n;document.body.appendChild(a);a.click();a.remove();setTimeout(()=>URL.revokeObjectURL(o),60000)}catch(e){alert('download failed')}}"
"document.addEventListener('click',e=>{const a=e.target.closest&&e.target.closest('a[download]');if(!a||!SA)return;e.preventDefault();dlf(a.href,a.getAttribute('download')||a.href.split('/').pop().split('?')[0])});"
"function tab(){const t=location.hash.slice(1),v=['home','saves','debug','settings'].includes(t)?t:'home';document.querySelector('main').dataset.tab=v;for(const a of document.querySelectorAll('#tabs a'))a.classList.toggle('on',a.dataset.tab==v)}addEventListener('hashchange',()=>{tab();scrollTo(0,0)});tab();"
"function look(){for(const b of document.querySelectorAll('[data-k] button'))b.classList.toggle('on',Look.pref[b.parentNode.dataset.k]==b.dataset.v)}"
"for(const b of document.querySelectorAll('[data-k] button'))b.onclick=()=>{Look.set(b.parentNode.dataset.k,b.dataset.v);look()};look();"
"const nop=new Set();let ln=0,sn=0,asq=-1,nfx=false,wlist=[],lkm=0;const $=i=>document.getElementById(i);"
"function hexs(h){let s='';for(let i=0;i<h.length;i+=2){const c=parseInt(h.substr(i,2),16);s+=c==13?'':c==10?'\\n':(c>=32&&c<127)?String.fromCharCode(c):'\\u00b7'}return s}"
"const sp={dc:'',esp:''},spt={dc:0,esp:0};function serLine(d,t){if(!t.trim())return;const e=document.createElement('div');if(d=='dc')e.className='dc';e.textContent=(d=='dc'?'DC> ':'>DC ')+t;$('ser').appendChild(e)}function serAdd(d,h){for(let i=0;i<h.length;i+=2){const c=parseInt(h.substr(i,2),16);if(c==13||c==10){serLine(d,sp[d]);sp[d]='';continue}sp[d]+=(c>=32&&c<127)?String.fromCharCode(c):'\\u00b7';if(sp[d].length>=120){serLine(d,sp[d]);sp[d]=''}}spt[d]=Date.now()}function serFlush(){for(const d of ['dc','esp'])if(sp[d]&&Date.now()-spt[d]>1500){serLine(d,sp[d]);sp[d]=''}}"
/* The console's icon: "spiral" from Tabler Icons, MIT licence, (c) Pawel Kuna, mirrored. */
"const IC={con:'<path transform=\"matrix(1 0 0 -1 0 24)\" d=\"M10 12.057a1.9 1.9 0 0 0 .614 .743c1.06 .713 2.472 .112 3.043 -.919c.839 -1.513 -.022 -3.368 -1.525 -4.08c-2 -.95 -4.371 .154 -5.24 2.086c-1.095 2.432 .29 5.248 2.71 6.246c2.931 1.208 6.283 -.418 7.438 -3.255c1.36 -3.343 -.557 -7.134 -3.896 -8.41c-3.855 -1.474 -8.2 .68 -9.636 4.422c-1.63 4.253 .823 9.024 5.082 10.576c4.778 1.74 10.118 -.941 11.833 -5.59a9.354 9.354 0 0 0 .577 -2.813\"/>',tri:'<path d=\"M12 2v20M5 4v5a7 5 0 0 0 14 0V4M3 6l2-3 2 3M10 5l2-3 2 3M17 6l2-3 2 3\"/>',sea:'<path d=\"M2 8c2.500-3 4.500-3 6.700 0s4.200 3 6.600 0 4.200-3 6.700 0M2 13.500c2.500-3 4.500-3 6.700 0s4.200 3 6.600 0 4.200-3 6.700 0M2 19c2.500-3 4.500-3 6.700 0s4.200 3 6.600 0 4.200-3 6.700 0\"/>',net:'<path d=\"M21 12a9 9 0 1 1-18 0 9 9 0 0 1 18 0zM12 3c-5 5-5 13 0 18M12 3c5 5 5 13 0 18M3 12h18\"/>',tel:'<path d=\"M3 10.500C3 5 21 5 21 10.500v1h-5V9H8v2.500H3zM8 11.500 5.500 20h13L16 11.500\"/><circle cx=12 cy=15 r=2.6 />',wifi:'<path d=\"M8.5 15.5a5 5 0 0 1 7 0M5.3 12.3a9.5 9.5 0 0 1 13.4 0M2.1 9.1a14 14 0 0 1 19.8 0M12.7 19a.7 .7 0 1 1-1.4 0 .7 .7 0 0 1 1.4 0z\"/>',sd:'<path d=\"M7 3h8l4 4v12a2 2 0 0 1-2 2H7a2 2 0 0 1-2-2V5a2 2 0 0 1 2-2zM9 7v3M12 7v3M15 8v2\"/>',chip:'<path d=\"M8 6h8a2 2 0 0 1 2 2v8a2 2 0 0 1-2 2H8a2 2 0 0 1-2-2V8a2 2 0 0 1 2-2zM9 3v3M12 3v3M15 3v3M9 18v3M12 18v3M15 18v3M3 9h3M3 12h3M3 15h3M18 9h3M18 12h3M18 15h3\"/>',cloud:'<path d=\"M7 18a4.5 4.5 0 0 1-.5-9 6 6 0 0 1 11.500 1.500A3.800 3.800 0 0 1 17.500 18z\"/>',eth:'<rect x=3 y=4 width=18 height=16 rx=2 /><path d=\"M8 20v-5h8v5M8 8v3M12 8v3M16 8v3\"/>'};"
"/* a counter that moved in the last 10 s: that way is in use */const mvs={};const mv=(k,v)=>{const t=Date.now(),o=mvs[k];if(!o){mvs[k]={v:v,t:0};return false}if(o.v!=v){o.v=v;o.t=t}return t-o.t<10000};/* a counter of faults that rose by n or more within 10 s */const rs={};const rise=(k,v,n)=>{const t=Date.now(),a=rs[k]=(rs[k]||[]).filter(x=>t-x[0]<10000&&x[1]<=v);a.push([t,v]);return v-a[0][1]>=n};"
"/* bytes a second over the last 3 s, as text */const fs=[];const flow=v=>{const t=Date.now();while(fs.length&&(t-fs[0][0]>3500||fs[0][1]>v))fs.shift();fs.push([t,v]);const d=t-fs[0][0],b=d>800?(v-fs[0][1])/d:0;return b<.1?'':b<10?b.toFixed(1)+' kB/s':b<1000?Math.round(b)+' kB/s':(b/1000).toFixed(1)+' MB/s'};/* every way of the Dreamcast to the Internet: three through the RP2040 board, below them the modem or a network port straight to the ESP32; 0 not there, 1 ready, 2 in use */"
"let W={},WX={},tipK='';"
/* a part's details: shown by the mouse or the keyboard */
"function tipT(k){const w=W,x=WX,u=c=>c==2?'In use':c==3?'Fault: see below':c?'Ready':'Not available',c1=w.svc==2?'Google Drive':w.svc==1?'WebDAV':'';return({con:['Console',w.run||'No game recognised'],ser:['Serial',u(w.ser),w.ser&&w.bd?w.bd+' baud':''],w5:['W5500 network adapter',u(w.w5),w.w5==2?w.fr:''],mdm:['Modem',w.md==3?w.mt:u(w.md),w.rt?w.rt+' bit/s':''],lan:['Ethernet',u(w.nt),w.mb?w.mb+' Mbit/s':''],tri:['" N_PICO "',w.on?'Connected':'Does not answer',x.cable?'Version '+x.cable:''],sea:['" N_ESP "',x.esp?'Version '+x.esp:''],"
"way:w.out=='eth'?['Ethernet',w.io?'Connected':'Not connected']:['Wi-Fi',w.io?x.ssid:'Not connected',w.io?x.rssi+' dBm':''],net:['Internet',w.io?'':'Not connected',w.nw,w.vs?'VPN '+(w.vs==1?'connected'+(x.srv?': '+x.srv:''):w.vs==2?'connecting':'fault: '+w.ve):'VPN off'],sd:['SD card',w.slot=='fault'?'Cannot be read properly':w.src=='card'&&w.sd?(w.sd==2?'The Dreamcast uses it':w.use?'" N_ESP " uses it':'Not in use'):w.src=='pi'&&w.sd?'Comes from the Pi':w.sd?'No card: flash stands in':'No card',w.sd1,w.sd2],"
"fl:['Flash in " N_ESP "',w.fl==3?w.er:w.sd==2&&w.src=='esp32'?'The Dreamcast uses it':'',w.fl1,w.fl2],cl:['Cloud',!w.cl?'Copy is off':c1,w.cl==3?w.er:w.cl==2?'Copying now':'',w.cl1]})[k]}"
"function tipD(){const t=$('tip'),g=tipK&&document.querySelector(`#pt [data-n=${tipK}]`+(tipK=='sd'&&tipS?'~[data-n=sd]':'')),l=g&&tipT(tipK);t.hidden=!l;if(!l)return;t.textContent='';const b=document.createElement('b');b.textContent=l[0];t.append(b,l.slice(1).filter(x=>x).join('\\n'));const p=$('ptw').getBoundingClientRect(),r=g.getBoundingClientRect(),wd=t.offsetWidth;t.style.left=Math.max(0,Math.min(p.width-wd,r.left-p.left+r.width/2-wd/2))+'px';t.style.top=r.bottom-p.top+6+'px'}let tipS=0;"
"const tipOn=g=>{tipK=g?g.dataset.n:'';tipS=g&&tipK=='sd'&&g!=document.querySelector('#pt [data-n=sd]');tipD()},hit=e=>e.target.closest&&e.target.closest('.hit');"
/* a part's settings: the tab, the card by its title, a line of it; or a dialog */
"function goTo(k){const m={con:['home','Connections'],ser:['debug','Serial port'],w5:['home','Connections','W5500 adapter'],mdm:['home','Connections','USB modem'],lan:['home','Connections'],tri:['debug','" N_PICO "'],net:['settings','Internet'],sd:['saves','SD card'],fl:['saves','Serial VMU'],cl:['saves','Save backups']}[k];tipOn(null);if(k=='way')return dlg('dwf');if(k=='sea')return dlg('dup');location.hash=m[0];setTimeout(()=>{const h=[...document.querySelectorAll(`[data-t=${m[0]}] h2`)].find(h=>h.textContent.startsWith(m[1]));if(!h)return;const c=h.parentNode;if(c.classList.contains('cl'))c.classList.add('op');if(m[2]){nop.add(m[2]);const l=c.querySelector(`[data-n='${m[2]}']`);if(l)l.classList.add('op')}c.scrollIntoView({block:'start'});scrollBy(0,-12);c.classList.add('fl');setTimeout(()=>c.classList.remove('fl'),1500)},80)}"
"{const q=$('pt');q.addEventListener('pointerover',e=>{if(e.pointerType=='mouse')tipOn(hit(e))});q.addEventListener('pointerleave',()=>tipOn(null));q.addEventListener('focusin',e=>{const g=hit(e);if(g&&g.matches(':focus-visible'))tipOn(g)});q.addEventListener('focusout',()=>tipOn(null));q.onclick=e=>{const g=hit(e);if(g)goTo(g.dataset.n)};q.onkeydown=e=>{const g=hit(e);if(g&&(e.key=='Enter'||e.key==' ')){e.preventDefault();goTo(g.dataset.n)}}}"
"let det=false;try{det=localStorage.getItem('dcpl.det')=='1'}catch(e){}$('det').checked=det;$('det').onchange=e=>{det=e.target.checked;try{localStorage.setItem('dcpl.det',det?'1':'0')}catch(x){}if(W.ok!=null)wayDraw({...W,det:det})};"
"function wayDraw(w){W=w;const k=JSON.stringify(w);if($('pt').dataset.k==k)return;$('pt').dataset.k=k;$('prun').textContent=w.det&&w.run||'';if(!w.det)w={...w,run:'',nw:'',vp:'',sd1:'',sd2:'',fl1:'',fl2:'',cl1:'',bd:0,fr:'',rt:0,mb:0};const H=(k,h,d)=>`<g class=hit data-n=${k} tabindex=0 role=link>${d?`<path d='${d}' class=ht />`:''}${h}</g>`,C=['w0','w1','w2','w3'],md=w.md>=0,nt=w.nt>=0,low=md||nt,Y=low?76:44,S=Y+(w.nw||w.vp?96:82),mx=(...a)=>Math.max(...a),lo=mx(w.md,w.nt),ln=md&&nt?(w.nt==lo&&w.md!=lo?'Ethernet':w.md==lo&&w.nt!=lo?'Modem':'Modem + LAN'):md?'Modem':'Ethernet';"
"const net=[w.ser,w.w5,w.md,w.nt].includes(2),vs=w.src=='esp32',cp=w.sd&&w.src=='card',bad=w.slot=='fault',sn=w.slot!='none'||cp,cs=bad?3:cp?(w.sd==2||w.use?2:1):0,dv=w.sd==2&&vs,cy=w.cl==2,tr=[w.ser,w.w5,w.sd].includes(2)||cs==2;"
"const tp=!w.on?3:w.lk?3:w.ser==2||w.w5==2||dv||cp&&w.use?2:1,fs=w.fl==3?3:dv||cy?2:1,pi=w.nf?3:!w.io?0:net||cy?2:1,out=w.out||'wifi';"
"const B=(x,y)=>`<circle cx=${x} cy=${y} r=6.5 class=bb /><text x=${x} y=${y+4} class=bt>!</text>`,L=(d,c)=>`<path d='${d}' class='${C[c]}'/>`,I=(x,y,i,c,s)=>`<g transform='translate(${x-12*s} ${y-12*s}) scale(${s})' class='ic ${C[c]}'>${IC[i]}</g>`,T=(x,y,t,c)=>{const q=t.length*7.2+10;return `<rect x=${x-q/2} y=${y-8} width=${q} height=16 class=bg /><text x=${x} y=${y+4} class='${C[c]}'>${t}</text>`};"
"const N=(x,i,t,c)=>`<circle cx=${x} cy=${Y} r=22 class='${C[c]}'/>`+I(x,Y,i,c,1)+`<text x=${x} y=${Y+46} class=nm>${t}</text>`+(c==3?B(x+16,Y-16):''),M=(x,i,t,c)=>`<circle cx=${x} cy=${S} r=17 class='${C[c]}'/>`+I(x,S,i,c,.8)+`<text x=${x} y=${S+31} class='${C[c]}'>${t}</text>`+(c==3?B(x+13,S-12):''),X=s=>s.replace(/[&<>]/g,c=>({'&':'&amp;','<':'&lt;','>':'&gt;'})[c]),Q=(x,y,t,c,a)=>t?`<text x=${x} y=${y} class='sp ${c||''}' ${a?`style='text-anchor:start'`:''}>${X(t)}</text>`:'';"
/* the storage floats below, by itself; only flash and cloud copy to each other: grey while the copy is on, an arrow the way a save goes */
"const f=w.fl?1:0,sx=f?82:170,fx=sn?170:126,cx=fx+88,cc=w.cl==3?3:!w.cl?0:cy?2:1,ar=(x,d,c)=>L(`M${x} ${S-5}l${5*d} 5l${-5*d} 5`,c);"
"const sync=!f||!w.cl||w.fl==3?'':L(`M${fx+23} ${S}H${cx-23}`,cc)+(cy&&w.way?ar(w.way==1?cx-28:fx+28,w.way==1?1:-1,2):'');"
"const U=(y,t)=>t?`<text x=95 y=${y+15} class=sp>${t}</text>`:'',cv=(s)=>`M48 ${Y+17*s}C54 ${Y+28*s} 60 ${Y+31*s} 68 ${Y+31*s}H122C130 ${Y+31*s} 136 ${Y+28*s} 142 ${Y+17*s}`;"
"const wd=`M34 ${Y-22}V29Q34 14 49 14H206Q221 14 221 29V${Y-22}`,wh=`M56 ${Y}H134`,wy=`M243 ${Y}H286`;"
"$('pt').innerHTML=`<svg viewBox='0 0 340 ${sn||f?S+36+(w.sd1||w.fl1||w.cl1?14:0)+(w.sd2||w.fl2?13:0):Y+52+(w.vp&&w.nw?27:w.nw||w.vp?14:0)}'>`+(low?H(ln=='Ethernet'?'lan':'mdm',L(wd,lo)+T(95,14,ln,lo)+`<rect x=143 y=4 width=26 height=20 class=bg />`+I(156,14,ln[0]=='M'?'tel':'eth',lo,.83)+(lo==3?B(190,14):'')+U(14,ln=='Ethernet'?(w.mb?w.mb+' Mbit/s':''):w.rt?w.rt+' bit/s':''),wd):'')"
"+H('ser',L(cv(-1),w.ser)+T(95,Y-31,'Serial',w.ser)+(w.ser==3?B(131,Y-31):'')+U(Y-31,w.ser&&w.bd?w.bd+(w.bd<1e6?' baud':''):''),cv(-1))+H('w5',L(wh,w.w5)+T(95,Y,'W5500',w.w5)+U(Y,w.w5==2?w.fr:''),wh)+H('sd',L(cv(1),w.sd)+T(95,Y+31,'SD card',w.sd),cv(1))+L(`M178 ${Y}H199`,tp)"
"+H('con',N(34,'con','Console',net||w.sd==2?2:1))+H('tri',N(156,'tri','" N_PICO "',!w.on?3:tr?2:1))+H('sea',N(221,'sea','" N_ESP "',!w.ok?3:tp==2||pi==2||lo==2||fs==2?2:1))+H('net',N(308,'net','Internet',pi)+Q(308,Y+60,w.nw,w.na?'on':'')+Q(308,Y+(w.nw?73:60),w.vp,w.vs==3?'er':''))+(tp==3&&w.on?B(188.5,Y):'')"
"+H('way',L(wy,pi)+`<rect x=253 y=${Y-8} width=23 height=16 class=bg />`+I(264.5,Y-.5,out,pi,.83)+`<text x=264.5 y=${Y+30} class='${C[pi]}'>${out=='eth'?'Ethernet':'Wi-Fi'}</text>`,wy)+sync+(sn?H('sd',M(sx,'sd','SD card',cs)+Q(sx,S+45,w.sd1)+Q(sx,S+58,w.sd2)):'')+(f?H('fl',M(fx,'chip','Flash',fs)+Q(fx,S+45,w.fl1)+Q(fx,S+58,w.fl2))+H('cl',M(cx,'cloud','Cloud',cc)+Q(cx,S+45,w.cl1)):'')+'</svg>';tipD();"
/* who uses which storage, the cloud; then the faults, one a line */
"const P='" N_ESP "',D='The Dreamcast',cn=w.svc==2?'Google Drive':'the cloud';let t='';if(w.ok&&w.on&&!bad)t=cp&&w.sd==2&&w.use?D+' and '+P+' are both using the SD card.':dv?D+' is using the flash.':w.src=='pi'&&w.sd?'The SD card comes from the Pi.':cp&&w.sd==2?D+' is using the SD card.':cp&&w.use?P+' is using the SD card.':cp?'SD card in the slot, not in use.':w.sd?'No SD card: flash is used.':w.slot!='none'?'No card in the SD card reader.':'';"
"if(w.ok&&f&&w.fl!=3&&w.cl!=3)t+=(t?'\\n':'')+(!w.cl?'Cloud copy is off.':cy?(w.way==1?'Copying saves to '+cn+'.':w.way==2?'Getting saves from '+cn+'.':'Comparing saves with '+cn+'.'):cp?'Flash saves are copied to '+cn+', those on the card are not.':'Saves are copied to '+cn+'.');$('dv').textContent=t;"
"const e=[];if(w.ok){if(!w.on)e.push('" N_PICO " does not answer '+P+'.');else if(w.lk)e.push('Damaged data between " N_PICO " and '+P+': check the wires.');if(w.ser==3)e.push('Damaged data on the serial line.');if(w.md==3)e.push('Modem: '+w.mt+'.');if(w.nf)e.push(w.nf);if(w.vs==3)e.push('VPN: '+w.ve+'.');if(bad)e.push('The SD card cannot be read properly.');if(w.fl==3)e.push('Flash: '+w.er+'.');else if(w.cl==3)e.push('Cloud: '+w.er+'.')}$('df0').textContent=e.join('\\n')}const KV=(e,l)=>{e=$(e);e.textContent='';for(const [k,v,c] of l){const d=document.createElement('div'),b=document.createElement('span'),n=document.createTextNode(k);b.textContent=v;b.className=c||'';d.append(n,b);e.appendChild(d)}};let uchx=false;const pv=v=>(v||'').replace(/^(\\d+\\.\\d+\\.\\d+\\.\\d+)-(\\w+)/,'$1 \\u00b7 $2');function updDraw(u){if(!u)return;const vs=v=>(v||'').split('-')[0];KV('uin',[['" N_ESP "',vs(u.esp),u.need&1?'y':'g'],['" N_PICO "',vs(u.cable)||'not answering',!u.cable||u.need&2?'y':'g'],[u.ch=='test'?'Newest test build':'Newest release',u.latest?vs(u.latest):u.checked<0?'not checked yet':'nothing found'],['Checked',u.checked<0?'never':u.checked<90?u.checked+' s ago':Math.round(u.checked/60)+' min ago']]);$('ust').textContent=(u.busy||'')+(u.err?(u.busy?'\\n':'')+u.err:'');const go=$('ugo');go.style.display=u.latest&&u.need?'':'none';go.textContent='Update '+(u.need==3?'both':u.need==1?'" N_ESP "':'" N_PICO "');go.disabled=u.running;$('uck').disabled=u.running;if(!uchx)$('uch').value=u.ch;$('unt').checked=u.notify;const nw=!!(u.need&&u.latest);$('hubd').style.display=nw?'block':'none';$('unb').style.display=nw&&u.notify&&u.latest!=u.seen?'':'none';$('unv').textContent=pv(u.latest)+(u.date?', '+u.date:'');$('unv').dataset.v=u.latest||''}function wfDraw(w){if(!w)return;const lv=!w.up?0:w.rssi>-60?3:w.rssi>-72?2:1;for(let i=1;i<=3;i++)$('b'+i).style.opacity=i<=lv?1:.25;$('wx').style.display=w.up?'none':'';$('hwf').title=w.up?`Wi-Fi: ${w.ssid}, ${w.rssi} dBm`:'Wi-Fi: not connected'}const up=o=>fetch('/api/upd',{method:'POST',body:new URLSearchParams(o)});const dlg=i=>{$(i).showModal();document.activeElement.blur()};$('hwf').onclick=()=>dlg('dwf');$('hub').onclick=()=>dlg('dup');$('unu').onclick=()=>dlg('dup');for(const b of document.querySelectorAll('[data-x]'))b.onclick=()=>$(b.dataset.x).close();$('ugo').onclick=()=>{if(confirm($('ugo').textContent+' to '+$('unv').textContent+'? " N_ESP " restarts during it; keep the power on.'))up({go:1})};$('uck').onclick=()=>up({check:1});$('uch').onchange=async e=>{uchx=true;await up({ch:e.target.value});uchx=false};$('unt').onchange=e=>up({notify:e.target.checked?1:0});$('unx').onclick=()=>{up({seen:$('unv').dataset.v});$('unb').style.display='none'};"
"async function tick(){try{const r=await fetch('/api/status?log='+ln+'&ser='+sn,{signal:(()=>{const c=new AbortController();setTimeout(()=>c.abort(),6000);return c.signal})()});const j=await r.json();"
"$('lk').className=j.link.up?'up':'';$('lkt').textContent='';"
"{const wd=j.wired||{},ps=wd.ports||[],md=j.modem||{},n=j.net||{},on=j.link.up,ci=j.cable||'',call=n.mode&&n.mode!='command'&&n.mode!='cmd',viaM=/modem/.test(n.via||''),bba=ps.find(w=>w.role=='bba'),ms=/link\\.sd (\\w+) ?(\\w*)/.exec(ci),st=j.store||{},sds=ms?ms[1]:sdcard?'ready':'none',src=ms?ms[2]:'card';"
"const ser=mv('s',j.link.ser_in),prt=mv('p',bba?bba.frames_in:0);const up=ps.some(w=>w.role=='uplink'),wf=j.wifi,mt=md.state||'',mb=/does not answer|no voice|failed to start/.test(mt),fc=rise('f',n.fcs_bad||0,3),io=wf.up||up,sx=j.sdi||{},vp=j.vpn||{},dn=j.dcnet||{},vs=!vp.on||!vp.profiles||!io?0:vp.up?1:vp.error?3:2,cut=(s,k)=>s.length>k?s.slice(0,k-1)+'\\u2026':s,sv=c=>c<0?'':c+(c==1?' save':' saves'),mbs=m=>m<0?'':m<1024?m+' MB free':(m/1024).toFixed(m<10240?1:0)+' GB free',cd=/link\\.slot card/.test(ci)&&on;WX={esp:((j.upd||{}).esp||'').split('-')[0],cable:((j.upd||{}).cable||'').split('-')[0],ssid:wf.ssid,rssi:wf.rssi,srv:vp.server};wayDraw({det:det,cl1:st.cloud&&st.cn>=0?(st.cn>=200?'200+ saves':sv(st.cn)):'',run:sx.run?cut(sx.run,sx.slot?28:36)+(sx.slot?', slot '+sx.slot:''):'',nw:!io?'':dn.active||dn.selected=='dcnet'?'DCNet':n.dcnow&&n.dcnow.on?'DCNow!':'',na:dn.active,vs:vs,vp:!vs?'':vs==2?'VPN...':'VPN',ve:(vp.error||'').replace(/\\.$/,''),sd1:cd?sv(sx.sd==null?-1:sx.sd):'',sd2:cd?mbs(sx.sdmb==null?-1:sx.sdmb):'',fl1:st.flash&&st.flash!=3?sv(sx.fl||0):'',fl2:st.flash&&st.flash!=3&&sx.flkb>=0?(sx.flkb<1024?sx.flkb+' KB':(sx.flkb/1024).toFixed(1)+' MB')+' free':'',ser:!on?0:fc&&!viaM?3:call&&!viaM||ser?2:1,w5:!on?0:(j.eth||{}).active?2:1,sd:!on||sds=='none'?0:sds=='active'?2:1,md:mb||fc&&viaM?3:!md.present?-1:call&&viaM?2:1,bd:+(/link\\.serial\\.wire (\\d+)/.exec(ci)||[])[1]||0,fr:flow((j.eth||{}).bytes||0),rt:md.rate||0,mb:bba?bba.mbit:0,mt:mb?mt:'damaged data in the call',nt:!bba?-1:prt?2:1,src:src,slot:!on?'none':/link\\.slot (\\w+)/.test(ci)?RegExp.$1:src=='card'&&sds!='none'?'card':'none',use:on&&st.use,fl:st.flash,cl:st.cloud||0,way:st.way||0,er:(st.err||'').replace(/\\.$/,''),svc:st.svc,on:on,lk:rise('l',j.link.crc_bad+j.link.broken+j.link.lost,3),out:j.out,io:wf.up||up,nf:up?'':wf.up?(wf.out==1?'The router does not answer.':wf.out==2?'The router answers, but the Internet does not.':''):!wf.ssid?'Wi-Fi is not set up yet: tap the Wi-Fi button.':wf.state=='failed'?'Wi-Fi: '+(wf.err||'not connected')+'.':'',ok:1})}"
""
"wfDraw(j.wifi);updDraw(j.upd);$('cab').textContent=j.cable||'waiting for " N_PICO "...';"
"const s=j.link;$('st').textContent=`packets ${s.good} good, ${s.crc_bad} bad checksum, ${s.broken} broken, ${s.lost} lost; sent ${s.sent} (${s.send_full} queue full); serial in ${s.ser_in} B, out ${s.ser_out} B; network frames in ${s.eth_in}`;"
"const L=$('log'),at=L.scrollTop+L.clientHeight>=L.scrollHeight-8;for(const e of j.log){const d=document.createElement('div');"
"d.textContent=(e.t/1000).toFixed(1).padStart(8)+'  '+(e.src=='esp32'?'[" N_ESP "] ':'')+e.text;if(e.src=='esp32')d.className='m';L.appendChild(d)}"
"while(L.childNodes.length>400)L.removeChild(L.firstChild);if(at)L.scrollTop=L.scrollHeight;ln=j.lognext;"
"for(const e of j.ser)serAdd(e.d,e.hex);serFlush(false);const S=$('ser');"
"while(S.childNodes.length>600)S.removeChild(S.firstChild);S.scrollTop=S.scrollHeight;sn=j.sernext;$('smo').checked=j.sermon;$('smk').checked=j.sermonkeep;$('ser').style.display=j.sermon?'':'none';"
"if(j.answer.seq!=asq){asq=j.answer.seq;$('ans').textContent=j.answer.text}"
"const n=j.net,e=j.eth,v=j.vpn,um=j.modem,dn=j.dcnet,pf=j.portfwd,nl=j.netlink;const E=t=>String(t).replace(/[&<>]/g,c=>({'&':'&amp;','<':'&lt;','>':'&gt;'})[c]),R=(name,st,c,d)=>`<div class='r${nop.has(name)?' op':''}' data-n='${name}'><b>${name}</b><span class='s ${c}'>${E(st)}</span>${d?`<small>${E(d)}</small>`:''}</div>`,h=j.home;$('net').innerHTML=R('Serial (PPP)',!n.on?'off':n.mode!='ppp'?'waiting for a call':n.up?'online via '+n.via:'connecting',!n.on?'x':n.up?'g':'y',n.on?`calls ${n.calls} · frames ${n.frames} · bad checksum ${n.fcs_bad} · TTL set ${n.ttl_fixed} · double SYN dropped ${n.syn_dropped}`:'serial bytes go to the monitor only')+R('W5500 adapter',e.active?'Dreamcast active':'quiet',e.active?'g':'x',`${e.dc_ip?e.dc_ip+' · ':''}frames in ${e.frames_in}, out ${e.frames_out}${e.out_dropped?' ('+e.out_dropped+' dropped)':''} · DHCP leases ${e.leases} · TTL set ${e.ttl_fixed}`)+(um.built?R('USB modem',um.present?(/^dial tone/.test(um.state)?'ready':um.state):'not plugged in',um.present?(/connect|call|answer/i.test(um.state)?'g':'y'):'x',`${um.present?um.id+' · '+um.state+' · ':''}calls ${um.calls}, answered ${um.answered}, failed ${um.failed} · last number ${um.dialled||'-'}`):'')+R('VPN',!v.profiles?'no profiles':!v.on?'off':v.up?'up':'connecting',!v.on||!v.profiles?'x':v.up?'g':'y',!v.profiles?'upload profiles in Settings':v.up?`${v.server} · ${v.ping_ms>=0?v.ping_ms+' ms':'no answer yet'} · ${v.up_s} s · carries ${v.routes||'-'} (${(v.dc_in/1024).toFixed(0)} KB in, ${(v.dc_out/1024).toFixed(0)} KB out)${v.dc_ip?' · Dreamcast '+v.dc_ip:''}`:`${v.server||'-'}${v.error?': '+v.error:''} · ${v.profiles} ${v.source} profiles, ${v.connects} connected, ${v.fails} failed`)+R('DCNow!',n.dcnow.on?'on':'off',n.dcnow.on?'g':'x',n.dcnow.on?`${n.dcnow.ok} sent, ${n.dcnow.failed} failed`:'')+R('DCNet',dn.mode=='off'?'off':dn.active?'in a call':'every call',dn.active?'g':dn.mode=='off'?'x':'y',`${dn.active?'via '+dn.ap+' · ':''}calls ${dn.calls}, connected ${dn.connected}, failed ${dn.failed}`)+R('Netlink',nl.servers?nl.servers+' game servers':'no servers',nl.servers?'g':'x',`calls ${nl.calls}, connected ${nl.connected}, failed ${nl.failed}${nl.peer?' · last with '+nl.peer:''}${nl.ping_ms>=0?' · '+nl.ping_ms+' ms':''}${nl.xband_listening?' · taking XBAND calls':''}`)+R('DNS',n.dns.queries+' questions','g',`${n.dns.forwarded} sent on, ${n.dns.cached||0} cached, ${n.dns.overridden} answered here, ${n.dns.refused} refused · ${n.dns.servers} servers${n.dns.redirected?' · '+n.dns.redirected+' redirected':''}${n.dns.tcp?' · over TCP (the router intercepts DNS)':''}${n.fixed_arp?' · '+n.fixed_arp+' fixed-address ARP answers':''} · last ${n.dns.last||'-'}`)+R('Home network',h.dc?(h.conflict?'address taken':'own address'):'NAT',h.conflict?'b':h.dc?'g':'y',h.dc?`Dreamcast ${h.dc} · " N_ESP " ${h.this}${h.connected_as?(h.connected_as==h.dc?' · connected':' · connected as '+h.connected_as):''}${h.conflict?' · ANOTHER DEVICE ANSWERS FOR IT':''}`:'no own address ('+h.none+')')+R('Port forwarding',!pf.on?'off':pf.shared?'not possible':pf.router?'on':'looking',!pf.on?'x':pf.shared?'b':pf.router?(pf.upnp_failed?'y':'g'):'y',!pf.on?'':pf.shared==1?'your IPv4 is shared by your provider: peer-to-peer games need the VPN':pf.shared==2?'another NAT in front of the router: peer-to-peer games need the VPN':pf.router?`router ${pf.router} forwards ${pf.upnp_ok} ports to ${h.dc&&pf.dc==h.dc?'the Dreamcast ('+pf.dc+')':'" N_ESP "'}${pf.upnp_failed?' · refused '+pf.upnp_failed+' ('+pf.error+')':''}${pf.maps?' · passes '+pf.maps+' game ports on (NAT)':''}`:(pf.error||''));"
"if(!nfx){$('np').checked=n.on;$('nd').checked=n.dcnow.on;$('ndr').checked=n.dns.redirect!==false;$('nv').checked=v.on;$('nv').disabled=!v.profiles;$('nva').checked=!!v.all;$('nva').disabled=!v.profiles;$('nms').checked=!!n.mss;$('nvj').checked=!!n.vj;$('nvj').disabled=!n.vj_built;$('nw40').checked=!!(j.wired&&j.wired.fast);if(v.hosts&&$('nvp').options.length<2)for(const h of v.hosts.split(','))$('nvp').add(new Option(h,h));$('nvp').value=v.pick;$('npf').checked=j.portfwd.on}"
"$('sn0').className=dn.selected=='dcnow'?'on':'';$('sn1').className=dn.selected=='dcnet'?'on':'';$('snt').textContent=(dn.selected=='dcnet'?'DCNet: calls go to the DCNet access point.':'DCNow!: " N_ESP " reports to DCNow!.')+(dn.active?' A call is in progress: the choice applies from the next call.':'');const w=j.wifi;KV('wf',[['Home network',w.ssid?(w.ssid+(w.up?'':', not connected')):'none saved',w.up?'g':'y'],...(w.up?[['Address',w.ip]]:[]),['Setup network',w.ap+', 192.168.4.1']]);"
"lkm=0}catch(e){if(++lkm>=3){$('lkt').textContent='No contact with " N_ESP "';wayDraw({ser:0,w5:0,sd:0,md:-1,nt:-1,on:1,io:0,ok:0,slot:'none'});$('lk').className=''}else $('lkt').textContent='reconnecting...'}setTimeout(tick,lkm?2000:1000)}"
"$('sf').onsubmit=e=>{e.preventDefault();fetch('/api/serial',{method:'POST',body:$('sv').value+'\\r'})};"
"$('df').onsubmit=e=>{e.preventDefault();fetch('/api/dc1',{method:'POST',body:'dc1\\n'+$('dcv').value.replace(/;\\s*/g,'\\n')+'\\n'})};"
"$('nf').onchange=e=>{nfx=true};$('sesdl').onclick=()=>dlf('/api/session.txt','dc-picolink-session.txt');$('scl').onclick=()=>{if(confirm('Start a new session log? The one so far is cleared.'))fetch('/api/session',{method:'POST'})};$('atr').onclick=async()=>{if(!confirm('Arm the automatic test run? The next time dccheck starts it runs the whole test plan on its own (a new session log; no buttons needed).'))return;try{$('atrs').textContent=await(await fetch('/api/testplan?arm=1',{method:'POST'})).text()}catch(e){}};let prv=null;const prq=async(on)=>{try{prv=await(await fetch('/api/privacy'+(on===undefined?'':'?on='+(on?1:0)),{method:on===undefined?'GET':'POST'})).json();$('prvc').checked=prv.on}catch(e){}};prq();$('prvc').onchange=()=>prq($('prvc').checked);const atq=async()=>{try{$('atrs').textContent=await(await fetch('/api/testplan?state=1')).text()}catch(e){}};atq();setInterval(atq,10000);$('smk').onchange=e=>fetch('/api/net',{method:'POST',body:new URLSearchParams({sermonkeep:e.target.checked?1:0})});$('smo').onchange=e=>{fetch('/api/net',{method:'POST',body:new URLSearchParams({sermon:e.target.checked?1:0})});if(!e.target.checked)$('ser').textContent=''};$('ub').onclick=async()=>{const f=$('uf').files[0];if(!f){$('us').textContent='choose the .bin first';return}$('us').textContent='uploading '+(f.size>>10)+' KB...';try{const r=await fetch('/api/update',{method:'POST',body:f});$('us').textContent=await r.text()}catch(e){$('us').textContent='upload failed'}};$('cb').onclick=async()=>{const f=$('cf').files[0];if(!f){$('cs').textContent='choose the .uf2 first';return}$('cs').textContent='writing '+(f.size>>10)+' KB to " N_PICO " (up to a minute; keep the power on)...';try{const r=await fetch('/api/update',{method:'POST',body:f});$('cs').textContent=await r.text()}catch(e){$('cs').textContent='upload failed'}};$('zb').onclick=()=>{if(confirm('Restart the Zero into its USB update mode? The Dreamcast link stops until it is flashed and restarts.'))fetch('/api/dc1',{method:'POST',body:'dc1\\ncall link.update\\n'})};$('nf').onsubmit=e=>{e.preventDefault();nfx=false;fetch('/api/net',{method:'POST',body:new URLSearchParams({ppp:$('np').checked?1:0,dcnow:$('nd').checked?1:0,dnsredir:$('ndr').checked?1:0,vpn:$('nv').checked?1:0,vpnall:$('nva').checked?1:0,pppmss:$('nms').checked?1:0,pppvj:$('nvj').checked?1:0,w540:$('nw40').checked?1:0,vpnpick:$('nvp').value,pf:$('npf').checked?1:0})})};"
"$('net').onclick=e=>{const r=e.target.closest('.r');if(!r)return;const n=r.dataset.n;nop.has(n)?nop.delete(n):nop.add(n);r.classList.toggle('op')};for(const h of document.querySelectorAll('.cl>h2'))h.onclick=()=>h.parentNode.classList.toggle('op');"
"const pn=(k,v)=>fetch('/api/net',{method:'POST',body:new URLSearchParams({[k]:v})});$('sn0').onclick=()=>pn('net','dcnow');$('sn1').onclick=()=>pn('net','dcnet');function wdraw(){const q=$('wq').value.toLowerCase(),L=$('wl');L.innerHTML='';for(const a of wlist){if(q&&a.s.toLowerCase().indexOf(q)<0)continue;const d=document.createElement('div');d.className='ap';const n=document.createElement('span');n.textContent=a.s;const g=document.createElement('span');g.className='m';g.textContent=(a.o?'open ':'locked ')+a.r+' dBm';d.append(n,g);d.onclick=()=>{$('ws').value=a.s;$('wp').value='';$('wp').focus()};L.appendChild(d)}}$('wq').oninput=wdraw;$('wsb').onclick=async()=>{const b=$('wsb');b.disabled=true;b.textContent='Searching...';let j;try{j=await (await fetch('/api/wifiscan')).json()}catch(e){j={ok:false,err:'" N_ESP " did not answer'}}b.disabled=false;b.textContent='Search';if(!j.ok){$('wl').textContent=j.err;return}wlist=j.aps;$('wq').style.display=wlist.length>6?'':'none';wdraw();if(!wlist.length)$('wl').textContent='no networks found'};$('wfm').onsubmit=e=>{e.preventDefault();fetch('/api/wifi',{method:'POST',body:new URLSearchParams({ssid:$('ws').value,pass:$('wp').value})});$('wp').value=''};"
"let tn=0,tg=-1;async function tlt(){let w=1000;try{const j=await (await fetch('/api/tlog?since='+tn+'&gen='+tg)).json();if(j.gen!=tg){tg=j.gen;$('tll').textContent='';if(tn){tn=0;setTimeout(tlt,50);return}}$('tlo').checked=j.on;$('tlr').checked=j.raw;$('tls').checked=j.sd;$('tlst').textContent=!j.on?'off':`${j.n} records, ${j.kb} of ${j.cap} KB${j.gone?`, ${j.gone} oldest gone to make room`:''}; PPP frames ${j.frames}${j.fcs_bad?`, ${j.fcs_bad} with a bad FCS`:''}`+(j.sd?'\\nSD card: '+(j.file?`${j.file}, ${j.saved} records saved${j.sd_lost?`, ${j.sd_lost} went before they were saved`:''}`:'no file yet')+(j.sd_err?` (last try: ${j.sd_err})`:''):'');const L=$('tll');L.style.display=j.on&&$('tlp').checked?'':'none';if($('tlp').checked&&j.lines.length){const at=L.scrollTop+L.clientHeight>=L.scrollHeight-8;L.textContent+=j.lines.join('\\n')+'\\n';if(L.textContent.length>200000)L.textContent=L.textContent.slice(-150000);if(at)L.scrollTop=L.scrollHeight}tn=j.upto;if(j.lines.length>=80)w=200}catch(e){w=2000}setTimeout(tlt,w)}tlt();const tp=o=>fetch('/api/tlog',{method:'POST',body:new URLSearchParams(o)});$('tlo').onchange=e=>tp({on:e.target.checked?1:0});$('tlr').onchange=e=>tp({raw:e.target.checked?1:0});$('tls').onchange=e=>tp({sd:e.target.checked?1:0});$('tlv').onclick=()=>tp({save:1});$('tlc').onclick=()=>{if(confirm('Clear the traffic log? What is not on the SD card yet is lost.'))tp({clear:1})};"
"let sdp='/',sdon=false,sdcard=false;"
"async function sdpost(o,b){try{const r=await fetch('/api/sd?'+new URLSearchParams(o),{method:'POST',body:b||''});const j=await r.json();$('sdr').textContent=j.ok?'':j.err;return j}catch(e){$('sdr').textContent='" N_ESP " did not answer';return{ok:false}}}"
"async function sdls(){let j;try{j=await (await fetch('/api/sd?op=ls&p='+encodeURIComponent(sdp))).json()}catch(e){return}$('sdp').textContent='folder: '+sdp;const L=$('sdl');L.innerHTML='';if(!j.ok){$('sdr').textContent=j.err;return}"
"if(sdp!='/'){const a=document.createElement('a');a.href='#';a.textContent='.. (up)';a.onclick=e=>{e.preventDefault();sdp=sdp.replace(/[^\\/]+\\/$/,'');sdls()};const d=document.createElement('div');d.className='fr';d.appendChild(a);L.appendChild(d)}"
"j.e.sort((a,b)=>b.d-a.d||a.n.localeCompare(b.n));for(const f of j.e){const r=document.createElement('div'),a=document.createElement('a');a.textContent=f.n+(f.d?'/':'');"
"if(f.d){a.href='#';a.onclick=e=>{e.preventDefault();sdp+=f.n+'/';sdls()}}else{a.href='/api/sd?op=get&p='+encodeURIComponent(sdp+f.n);a.download=f.n}"
"r.className='fr';r.appendChild(a);const z=document.createElement('span');z.className='m';z.textContent=f.d?'folder':f.s>=1048576?(f.s/1048576).toFixed(1)+' MB':f.s>=1024?Math.round(f.s/1024)+' KB':f.s+' bytes';r.appendChild(z);const x=document.createElement('button');x.className='sec sm';x.textContent='Delete';x.onclick=async()=>{if(!confirm('Delete '+f.n+'?'))return;await sdpost({op:'rm',p:sdp+f.n});sdls()};r.appendChild(x);L.appendChild(r)}}"
"async function sdst(){try{const j=await (await fetch('/api/sd?op=state')).json();"
"$('sds').textContent=!j.cable?'" N_PICO " does not answer about the SD card (firmware too old?)':j.pi?'the Pi (dcsd) serves the Dreamcast SD card; the slot is not in use':!j.card?'no card in the slot':j.shared?`card in the slot (${j.mb} MB), shared: the Dreamcast first; the page reads between its requests`+(j.writing?' - the page is writing'+(j.dc_waits?', the Dreamcast waits for it to finish':', the Dreamcast waits if it asks'):j.dc_busy?' - the Dreamcast is using it now: writes from the page wait for it':''):j.mounted?`the page has the card (${j.mb} MB); the Dreamcast sees no card until you give it back`:`card in the slot (${j.mb} MB); the Dreamcast has it`+(j.dc_busy?' and is using it right now':'')+(j.why?' - '+j.why:'');"
"sdcard=!!(j.cable&&!j.pi&&j.card);const sh=j.shared&&sdcard;$('sdb').style.display=(j.mounted&&sdcard)||sh?'':'none';$('sdt').style.display=sh||j.mounted||!sdcard?'none':'';$('sdg').style.display=sh?(j.writing?'':'none'):j.mounted?'':'none';$('sda').style.display=$('sdt').style.display&&$('sdg').style.display?'none':'';if((j.mounted||sh)&&!sdon)sdls();sdon=j.mounted||sh}catch(e){}setTimeout(sdst,5000)}"
"$('sdt').onclick=async()=>{$('sdr').textContent='taking the card...';const j=await sdpost({op:'take',on:1});if(j.ok){sdp='/';sdon=false}sdst()};"
"$('sdg').onclick=async()=>{await sdpost({op:'take',on:0});sdst()};"
"$('sdu').onsubmit=async e=>{e.preventDefault();for(const f of $('sdfile').files){$('sdr').textContent='uploading '+f.name+' (waits while the Dreamcast uses the card)...';const j=await sdpost({op:'put',p:sdp+f.name},f);if(!j.ok)break}if($('sdr').textContent.startsWith('uploading'))$('sdr').textContent='uploaded';sdls()};"
"$('sdm').onclick=async()=>{const n=$('sdn').value.trim();if(!n)return;await sdpost({op:'mkdir',p:sdp+n});$('sdn').value='';sdls()};"
"let cpt=0;"
"async function cpy(t){try{if(navigator.clipboard&&window.isSecureContext){await navigator.clipboard.writeText(t);return true}}catch(e){}"
"const a=document.createElement('textarea');a.value=t;a.readOnly=true;a.style.cssText='position:fixed;top:0;left:0;width:2em;height:2em;opacity:0';document.body.appendChild(a);a.focus();a.select();a.setSelectionRange(0,t.length);let ok=false;try{ok=document.execCommand('copy')}catch(e){}document.body.removeChild(a);return ok}"
"async function cpgo(t){if(prv&&prv.on){for(const[f,w]of prv.words)t=t.split(f).join(w);t=t.replace(/\\b([0-9a-fA-F]{2}[:-][0-9a-fA-F]{2}[:-][0-9a-fA-F]{2})[:-][0-9a-fA-F]{2}[:-][0-9a-fA-F]{2}[:-][0-9a-fA-F]{2}\\b/g,'$1:xx:xx:xx')}const ok=await cpy(t),x=$('cpx');clearTimeout(cpt);if(ok){x.style.display='none';$('cpm').textContent='copied '+t.length+' characters, paste them into the chat';cpt=setTimeout(()=>{$('cpm').textContent=''},4000)}"
"else{x.value=t;x.style.display='';x.focus();x.select();$('cpm').textContent='the browser would not copy by itself: the text is selected below, touch and hold it and choose Copy'}}"
"$('cpl').onclick=()=>cpgo(['CABLE',$('cab').innerText,$('st').innerText,'STATUS LINES',$('log').innerText].join('\\n')+(dcrt?'\\nDREAMCAST TEST REPORTS\\n'+dcrt:'')+($('smo').checked?'\\nSERIAL PORT (FROM THE DREAMCAST)\\n'+$('ser').innerText:''));"
"$('cpp').onclick=()=>{const b=$('cpb'),m=document.querySelector('main'),n=$('tabs'),v=m.dataset.tab;b.style.display=n.style.display='none';m.dataset.tab='all';const t=document.body.innerText.trim();m.dataset.tab=v;b.style.display=n.style.display='';cpgo(t)};"
"let dcrt='';async function dcrl(){try{const t=await (await fetch('/api/dclog')).text();dcrt=t;$('dcr').textContent=t;$('dcrc').style.display=$('dcrb').style.display=t?'':'none'}catch(e){}setTimeout(dcrl,10000)}"
"$('dcrb').onclick=()=>cpgo(dcrt);"
"let svS=null,svE=false;"
"function svF(){fetch('/api/saves').then(r=>r.json()).then(j=>{svS=j;svD()}).catch(()=>{})}"
"function svD(){const j=svS;if(!j)return;$('svo').checked=j.on;$('svb').style.display=j.on?'':'none';"
"if(!svE){$('svk').value=j.svc;$('sdu1').value=j.url;$('sdu2').value=j.user;$('sgi').value=j.gid}"
"$('svd').style.display=$('svk').value=='1'?'':'none';$('svg').style.display=$('svk').value=='2'?'':'none';"
"const s=j.stats;let t=s?s.games+' games, '+s.saves+' saves: '+Math.round(s.raw/1024)+' KB kept in '+Math.round(s.live/1024)+' of '+Math.round(s.cap/1024)+' KB':'the store is not open yet';"
"t+='\\n'+(j.svc?'cloud: '+(j.state||'not synced yet')+(j.ago>=0?', last sync '+j.ago+' s ago':'')+'; up '+j.up+', down '+j.down+(j.conflicts?', changed on both sides '+j.conflicts:''):'cloud: none');"
"if(j.busy)t+='\\nwaiting: the Dreamcast is online';if(j.err)t+='\\n'+j.err;$('svs').textContent=t;"
"$('sgw').style.display=j.gcode?'':'none';if(j.gcode){$('sgcode').textContent=j.gcode;$('sgu').href=j.gurl||'https://www.google.com/device'}"
"$('sgc').textContent=j.gsigned&&!j.gcode?'Signed in to Google Drive.':'';if(!svE&&!$('sgd').dataset.t){$('sgd').open=!j.gid;$('sgd').dataset.t=1}"
"const L=$('svl');L.textContent='';(j.list||[]).forEach(v=>{const r=document.createElement('div');r.className='fr';"
"const n=document.createElement('span');n.textContent=v.desc||v.key;"
"const m=document.createElement('span');m.className='m';m.textContent=(v.desc?v.key+' · ':'')+'version '+v.ver+(v.synced?' · in the cloud':'');"
"const a=document.createElement('a');a.className='btn';a.textContent='.DCI';a.href='/api/save?key='+encodeURIComponent(v.key)+'&fmt=dci';a.download=String(v.name||v.key).replace(/[^A-Za-z0-9._ -]/g,'_')+'.dci';"
"const x=document.createElement('button');x.className='sec sm';x.textContent='Delete';x.onclick=()=>{if(confirm('Delete '+v.key+' on " N_ESP "?'))svP('op=del&key='+encodeURIComponent(v.key))};"
"r.append(n,m,a,x);L.appendChild(r)})}"
"function svP(q,b){return fetch('/api/saves?'+q,{method:'POST',body:b||''}).then(r=>r.text()).then(t=>{$('svm').textContent=t;svF()})}"
"$('svo').onchange=()=>svP('op=cfg','on='+($('svo').checked?1:0));"
"$('svk').onchange=()=>{svE=true;svD()};['sdu1','sdu2','sdu3','sgi','sgs'].forEach(i=>$(i).oninput=()=>{svE=true});"
"$('svv').onclick=()=>{const e=encodeURIComponent;svE=false;svP('op=cfg','svc='+$('svk').value+'&url='+e($('sdu1').value)+'&user='+e($('sdu2').value)+'&pass='+e($('sdu3').value)+'&gid='+e($('sgi').value)+'&gsec='+e($('sgs').value));$('sdu3').value='';$('sgs').value=''};"
"$('svn').onclick=()=>svP('op=sync');$('sgo').onclick=()=>{const e=encodeURIComponent;svE=false;$('svk').value='2';svP('op=cfg','svc=2&gid='+e($('sgi').value)+'&gsec='+e($('sgs').value)).then(()=>{$('sgs').value='';return svP('op=gsignin')})};$('sgx').onclick=()=>svP('op=gsignout');"
"$('svu').onclick=async()=>{const fs=[...$('svf').files],vm={};for(const f of fs)if(/\\.vmi$/i.test(f.name)){const b=new Uint8Array(await f.arrayBuffer());vm[f.name.slice(0,-4).toUpperCase()]=[...b].map(x=>x.toString(16).padStart(2,'0')).join('')}"
"for(const f of fs){if(/\\.vmi$/i.test(f.name))continue;let q='op=put&name='+encodeURIComponent(f.name);const h=vm[f.name.replace(/\\.[^.]*$/,'').toUpperCase()];if(h)q+='&vmi='+h;await svP(q,f)}};"
"$('sgcp').onclick=()=>{const c=$('sgcode').textContent;const done=()=>{$('sgcp').textContent='Copied'};if(navigator.clipboard&&window.isSecureContext)navigator.clipboard.writeText(c).then(done);else{const t=document.createElement('textarea');t.value=c;document.body.appendChild(t);t.select();try{document.execCommand('copy');done()}catch(x){}t.remove()}};"
"async function vcF(){try{const j=await(await fetch('/api/vcard')).json();$('vco').checked=j.on;$('vcs').textContent=j.err||(!j.on?'':!j.up?'starting (waits while the Dreamcast is online)':j.unsaved?'the Dreamcast wrote; kept in a moment':j.files.some(f=>f.c>=0)?'':'no images yet');const L=$('vcl');L.textContent='';for(const f of j.files){if(f.c<0)continue;const q=f.p.split('/');const r=document.createElement('div');r.className='fr';const n=document.createElement('span');n.textContent=f.t||q[2];const m=document.createElement('span');m.className='m';m.textContent='slot '+q[3][4]+(f.t?' \u00b7 '+q[2]:'')+(f.c?' \u00b7 in the cloud':'');const a=document.createElement('a');a.className='btn';a.textContent='Download';a.href='/api/vcard?get='+encodeURIComponent(f.p);a.download=q[2]+'_'+q[3];r.append(n,m,a);L.appendChild(r)}}catch(e){}}"
"$('vco').onchange=e=>fetch('/api/vcard?on='+(e.target.checked?1:0),{method:'POST'}).then(()=>setTimeout(vcF,1500));vcF();setInterval(()=>{if(location.hash=='#saves')vcF()},5000);"
"let svT=0;svF();setInterval(()=>{svT++;if(svS&&svS.on&&(svS.gcode||svT%3==0))svF()},2000);"
"tick();sdst();dcrl();</script></body></html>";
#endif
extern const uint8_t page_gz[] asm("_binary_page_gz_start"), page_gz_end[] asm("_binary_page_gz_end");

/* ---- the Dreamcast's requests off the server's one task (owner, 2026-12-13: "the page lost the
   ESP32" every time dccheck fetched a new version or the page itself over the serial line: the web
   server has one task, and it sat for seconds, up to a minute, sending to the Dreamcast; with 2
   sockets the Dreamcast's also pushed the phone's out). Such a request goes to a worker of its own
   (stack in PSRAM); the server answers the phone meanwhile. */
typedef struct { httpd_req_t *r; esp_err_t (*fn)(httpd_req_t *); bool close; int fd; httpd_handle_t h; } aj_t;
static QueueHandle_t aq;

/* closing after the answer (httpclose_model.h): IDF's server ignores "Connection: close", and the
   Dreamcast's HTTP/1.0 programs read until the box closes (dccheck's page over serial got its FIN
   26 s late, 2026-12-13). Every handler runs through wrap(); a request handed to the worker is
   closed there, after its answer, never by wrap() (closing it under the worker would cut it). */
static bool wants_close(httpd_req_t *r) {
    char v[48];
    bool has = httpd_req_get_hdr_value_str(r, "Connection", v, sizeof v) == ESP_OK;
    return http_close_after(has ? v : NULL, web_from_dc(r));
}
/* one slot per server task (http and https): did the handler it is running go to the worker? */
static struct { TaskHandle_t t; bool async; } slot[4];
static portMUX_TYPE slot_mux = portMUX_INITIALIZER_UNLOCKED;
static bool *my_async(void) {
    TaskHandle_t me = xTaskGetCurrentTaskHandle();
    bool *a = NULL;
    taskENTER_CRITICAL(&slot_mux);
    for (int i = 0; i < 4 && !a; i++) if (slot[i].t == me) a = &slot[i].async;
    for (int i = 0; i < 4 && !a; i++) if (!slot[i].t) { slot[i].t = me; a = &slot[i].async; }
    taskEXIT_CRITICAL(&slot_mux);
    return a;
}
typedef struct { esp_err_t (*fn)(httpd_req_t *); void *ctx; } wrap_t;
static esp_err_t wrap(httpd_req_t *r) {
    const wrap_t *w = r->user_ctx;
    r->user_ctx = w->ctx;
    bool close = wants_close(r), *a = my_async();
    int fd = httpd_req_to_sockfd(r);
    if (a) *a = false;
    esp_err_t e = w->fn(r);
    if (e == ESP_OK && close && a && !*a && fd >= 0) httpd_sess_trigger_close(r->handle, fd);   /* ESP_FAIL: the server closes it anyway */
    return e;
}
esp_err_t web_reg(httpd_handle_t h, const httpd_uri_t *u) {
    static wrap_t pool[64];
    static int used;
    if (used >= 64) return httpd_register_uri_handler(h, u);
    wrap_t *w = &pool[used++];
    w->fn = u->handler; w->ctx = u->user_ctx;
    httpd_uri_t c = *u;
    c.handler = wrap; c.user_ctx = w;
    return httpd_register_uri_handler(h, &c);
}

static void async_task(void *a) {
    (void)a;
    for (;;) {
        aj_t j;
        if (xQueueReceive(aq, &j, portMAX_DELAY) != pdTRUE) continue;
        j.fn(j.r);
        if (j.close) httpd_sess_trigger_close(j.h, j.fd);     /* queued: the server closes it after this */
        httpd_req_async_handler_complete(j.r);
    }
}
esp_err_t web_async(httpd_req_t *r, esp_err_t (*fn)(httpd_req_t *)) {
    httpd_req_t *c = NULL;
    bool close = wants_close(r);
    if (!aq || httpd_req_async_handler_begin(r, &c) != ESP_OK) return fn(r);
    aj_t j = { c, fn, close, httpd_req_to_sockfd(r), r->handle };
    if (xQueueSend(aq, &j, 0) != pdTRUE) { httpd_req_async_handler_complete(c); return fn(r); }
    bool *as = my_async();                                   /* wrap() must not close it now */
    if (as) *as = true;
    return ESP_OK;
}
/* a request from the Dreamcast: its addresses, or anything on the Dreamcast network (192.168.98.0/24) */
bool web_from_dc(httpd_req_t *r) {
    struct sockaddr_in a; socklen_t l = sizeof a;
    int fd = httpd_req_to_sockfd(r);
    if (fd < 0 || getpeername(fd, (struct sockaddr *)&a, &l) != 0) return false;
    uint32_t ip = 0;
    if (a.sin_family == AF_INET) ip = a.sin_addr.s_addr;
    if (!ip) return false;
    if ((lwip_ntohl(ip) & 0xFFFFFF00u) == 0xC0A86200u) return true;            /* 192.168.98.x */
    return ip == ppp_dc_ip() || ip == dc_eth_dc_ip() || ip == wired_dc_ip();
}

static esp_err_t page_send(httpd_req_t *r) {
    httpd_resp_set_type(r, "text/html");
    char ae[64] = ""; size_t n = (size_t)(page_gz_end - page_gz);
    esp_err_t h = httpd_req_get_hdr_value_str(r, "Accept-Encoding", ae, sizeof ae);
    if ((h == ESP_OK || h == ESP_ERR_HTTPD_RESULT_TRUNC) && strstr(ae, "gzip")) {
        httpd_resp_set_hdr(r, "Content-Encoding", "gzip");
        return httpd_resp_send(r, (const char *)page_gz, (ssize_t)n);
    }
    size_t len; char *p = gz_open(page_gz, n, &len);         /* the Dreamcast's programs and curl ask without */
    if (!p) return httpd_resp_send_err(r, HTTPD_500_INTERNAL_SERVER_ERROR, "no memory for the page");
    h = httpd_resp_send(r, p, (ssize_t)len);
    free(p);
    return h;
}
static esp_err_t page(httpd_req_t *r) {
    return web_from_dc(r) ? web_async(r, page_send) : page_send(r);
}

static uint32_t query_u32(httpd_req_t *r, const char *key) {
    char q[96], v[16];
    if (httpd_req_get_url_query_str(r, q, sizeof q) != ESP_OK) return 0;
    if (httpd_query_key_value(q, key, v, sizeof v) != ESP_OK) return 0;
    return (uint32_t)strtoul(v, NULL, 10);
}

/* The status goes out in chunks from one fixed buffer: no heap at all. (It used to malloc 16 KB
   once a second while the page was open, and that big block was what the VPN and DCNow!
   needed for TLS: their "out of memory" during calls.) The page catches up on log lines over
   several polls when there are many. */
#define SB_SIZE 4096u
static char *sb;                                 /* SB_SIZE bytes, ext_alloc (PSRAM when there is some) */
static size_t sn;
static void sflush(httpd_req_t *r) { if (sn) httpd_resp_send_chunk(r, sb, (ssize_t)sn); sn = 0; }
static void sroom(httpd_req_t *r, size_t need) { if (SB_SIZE - sn < need) sflush(r); }
#define SPUT(...) (sn += (size_t)snprintf(sb + sn, SB_SIZE - sn, __VA_ARGS__))
#define SPART(r, key, fn) do { sroom(r, 1400); SPUT(",\"" key "\":"); sn += fn(sb + sn, SB_SIZE - sn); } while (0)

static esp_err_t status_u(httpd_req_t *r);
static SemaphoreHandle_t st_lk;             /* the page over http and https at once: one status at a time (sb) */
static esp_err_t status(httpd_req_t *r) {
    xSemaphoreTake(st_lk, portMAX_DELAY);
    esp_err_t e = status_u(r);
    xSemaphoreGive(st_lk);
    return e;
}
static esp_err_t status_u(httpd_req_t *r) {
    httpd_resp_set_type(r, "application/json");
    httpd_resp_set_hdr(r, "Cache-Control", "no-store");
    sn = 0;
    link_stats_t s; link_get_stats(&s);
    SPUT("{\"link\":{\"up\":%s,\"via\":\"%s\",\"good\":%lu,\"crc_bad\":%lu,\"broken\":%lu,\"lost\":%lu,\"sent\":%lu,\"send_full\":%lu,"
        "\"ser_in\":%lu,\"ser_out\":%lu,\"eth_in\":%lu},\"cable\":\"",
        link_is_up() ? "true" : "false", link_via(), (unsigned long)s.good, (unsigned long)s.crc_bad, (unsigned long)s.broken,
        (unsigned long)s.lost, (unsigned long)s.sent, (unsigned long)s.send_full,
        (unsigned long)s.ser_in, (unsigned long)s.ser_out, (unsigned long)s.eth_in);
    static char t[1024];
    size_t k = link_cable_info(t, sizeof t);
    sroom(r, k * 6 + 8);
    sn += json_escape(sb + sn, SB_SIZE - sn, t, k);
    SPUT("\"");
    SPART(r, "wifi", wifi_info_json);
    SPART(r, "upd", update_info_json);
    SPART(r, "net", net_info_json);
    SPART(r, "eth", eth_info_json);
    SPART(r, "wired", wired_info_json);
    SPUT(",\"out\":\"%s\"", uplink_kind());
    SPART(r, "home", dclan_info_json);
    SPART(r, "portfwd", portfwd_info_json);
    SPART(r, "netlink", netlink_info_json);
    SPART(r, "dcnet", dcnet_info_json);
    SPART(r, "modem", usbmodem_info_json);
    SPART(r, "store", store_info_json);
    SPART(r, "sdi", sdfs_info_json);
    sroom(r, 120);
    SPUT(",\"heap\":{\"free\":%u,\"largest\":%u,\"min\":%u}",
        (unsigned)esp_get_free_heap_size(), (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT),
        (unsigned)esp_get_minimum_free_heap_size());
    SPART(r, "vpn", vpn_info_json);
    uint32_t aseq;
    k = link_last_answer(t, sizeof t, &aseq);
    sroom(r, k * 6 + 64);
    SPUT(",\"answer\":{\"seq\":%lu,\"text\":\"", (unsigned long)aseq);
    sn += json_escape(sb + sn, SB_SIZE - sn, t, k);
    uint32_t next;
    SPUT("\"},\"ser\":");
    sflush(r);
    sn += ser_mon_since(query_u32(r, "ser"), sb, SB_SIZE - 64, &next);
    SPUT(",\"sernext\":%lu,\"sermon\":%s,\"sermonkeep\":%s,\"log\":", (unsigned long)next, ser_mon_on() ? "true" : "false", ser_mon_keep() ? "true" : "false");
    sflush(r);
    sn += log_since(query_u32(r, "log"), sb, SB_SIZE - 32, &next);
    SPUT(",\"lognext\":%lu}", (unsigned long)next);
    sflush(r);
    return httpd_resp_send_chunk(r, NULL, 0);
}

static int body(httpd_req_t *r, char *buf, size_t cap) {
    if (r->content_len >= cap) return -1;
    size_t got = 0;
    while (got < r->content_len) {
        int k = httpd_req_recv(r, buf + got, r->content_len - got);
        if (k <= 0) return -1;
        got += (size_t)k;
    }
    buf[got] = 0;
    return (int)got;
}

static void url_decode(char *s) {
    char *o = s;
    for (; *s; s++) {
        if (*s == '+') *o++ = ' ';
        else if (*s == '%' && isxdigit((unsigned char)s[1]) && isxdigit((unsigned char)s[2])) {
            char h[3] = { s[1], s[2], 0 };
            *o++ = (char)strtol(h, NULL, 16);
            s += 2;
        } else *o++ = *s;
    }
    *o = 0;
}

static esp_err_t post_wifi(httpd_req_t *r) {
    char b[256], ssid[100] = "", pass[100] = "";
    if (body(r, b, sizeof b) < 0) return httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "too long");
    httpd_query_key_value(b, "ssid", ssid, sizeof ssid);
    httpd_query_key_value(b, "pass", pass, sizeof pass);
    url_decode(ssid); url_decode(pass);
    if (!ssid[0] || strlen(ssid) > 32 || strlen(pass) > 64) return httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "bad name");
    wifi_set_sta(ssid, pass);
    return httpd_resp_sendstr(r, "ok");
}

static esp_err_t post_dc1(httpd_req_t *r) {
    char b[600];
    int n = body(r, b, sizeof b);
    if (n < 0) return httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "too long");
    return httpd_resp_sendstr(r, link_dc1(b, (size_t)n) ? "sent" : "link busy");
}

static esp_err_t post_serial(httpd_req_t *r) {
    char b[512];
    int n = body(r, b, sizeof b);
    if (n < 0) return httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "too long");
    if (!link_send(LINK_CH_SER, b, (size_t)n)) return httpd_resp_sendstr(r, "link busy");
    ser_mon_add(false, (const uint8_t *)b, (size_t)n);
    link_note_ser_out((size_t)n);
    return httpd_resp_sendstr(r, "sent");
}

static esp_err_t get_wifiscan(httpd_req_t *r) {
    char *o = malloc(2200);
    if (!o) return httpd_resp_send_err(r, HTTPD_500_INTERNAL_SERVER_ERROR, "no memory");
    size_t n = wifi_scan_json(o, 2200);
    httpd_resp_set_type(r, "application/json");
    esp_err_t e = httpd_resp_send(r, o, (ssize_t)n);
    free(o);
    return e;
}

/* POST /api/upd: the online update's switches and buttons (update.c) */
static esp_err_t post_upd(httpd_req_t *r) {
    char b[160] = "";
    int n = httpd_req_recv(r, b, sizeof b - 1);
    if (n > 0) b[n] = 0;
    update_post(b);
    return httpd_resp_sendstr(r, "ok");
}

static esp_err_t post_net(httpd_req_t *r) {
    char b[320], v[8];
    if (body(r, b, sizeof b) < 0) return httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "too long");
    if (httpd_query_key_value(b, "ppp", v, sizeof v) == ESP_OK) ppp_srv_set_enabled(v[0] == '1');
    if (httpd_query_key_value(b, "dcnow", v, sizeof v) == ESP_OK) dcnow_set_enabled(v[0] == '1');
    /* only a real change counts as a choice (Save also sends the boxes that were not touched) */
    if (httpd_query_key_value(b, "vpn", v, sizeof v) == ESP_OK && (v[0] == '1') != vpn_enabled() && vpn_profiles_n()) vpn_set_enabled(v[0] == '1');
    { char h[64]; if (httpd_query_key_value(b, "vpnpick", h, sizeof h) == ESP_OK) { url_decode(h); vpn_set_pick(h); } }
    if (httpd_query_key_value(b, "vpnall", v, sizeof v) == ESP_OK && (v[0] == '1') != vpn_all()) vpn_set_all(v[0] == '1');
    if (httpd_query_key_value(b, "dnsredir", v, sizeof v) == ESP_OK && (v[0] == '1') != dnsd_redirect_on()) dnsd_set_redirect(v[0] == '1');
    {   char m1[4] = "", m2[4] = "", m3[4] = "";
        bool h1 = httpd_query_key_value(b, "pppmss", m1, sizeof m1) == ESP_OK, h2 = httpd_query_key_value(b, "pppvj", m2, sizeof m2) == ESP_OK;
        if (h1 || h2) ppp_set_exp(h1 ? m1[0] == '1' : ppp_exp_mss(), h2 ? m2[0] == '1' : ppp_exp_vj());
        if (httpd_query_key_value(b, "w540", m3, sizeof m3) == ESP_OK) wired_set_fast(m3[0] == '1');
    }
    if (httpd_query_key_value(b, "net", v, sizeof v) == ESP_OK && (!strcmp(v, "dcnow") || !strcmp(v, "dcnet"))) dcnet_select(!strcmp(v, "dcnet"), "web page");

    if (httpd_query_key_value(b, "dcnet", v, sizeof v) == ESP_OK) dcnet_set_mode(v[0] - '0');
    if (httpd_query_key_value(b, "sermon", v, sizeof v) == ESP_OK) { ser_mon_enable(v[0] == '1'); if (v[0] != '1' && ser_mon_keep()) ser_mon_set_keep(false); }
    if (httpd_query_key_value(b, "sermonkeep", v, sizeof v) == ESP_OK) ser_mon_set_keep(v[0] == '1');
    if (httpd_query_key_value(b, "pf", v, sizeof v) == ESP_OK) portfwd_set_enabled(v[0] == '1');
    return httpd_resp_sendstr(r, "ok");
}

static void restart_soon(void *arg) { (void)arg; vTaskDelay(pdMS_TO_TICKS(1500)); esp_restart(); }

/* Firmware update for the ESP32: the app image (dc_picolink_esp32.bin) or the merged image
   (...-merged.bin, the app part is taken from 0x20000) goes into the other app slot; the box
   restarts into it, and the bootloader goes back to this one if the new one does not come up
   (main.c marks it good). */
static esp_err_t post_update_esp(httpd_req_t *r, uint8_t *b, int first_k);
/* a .uf2 is the cable's firmware: over the link when the cable can take it that way (cablefw.c:
   the stack's pins too, no button), else over the USB port (cableflash.c) */
static esp_err_t post_cable_update(httpd_req_t *r, uint8_t *b, int k) {
    size_t total = r->content_len, got = (size_t)k;
    if (update_busy()) return httpd_resp_sendstr(r, "cable update: an online update is running; try again when it is done");
    bool via_link = cablefw_link_ok();
    bool (*feed)(const uint8_t *, size_t, bool) = via_link ? cablefw_feed : cableflash_feed;
    if (via_link) cablefw_size_hint(total);
    bool ok = feed(b, (size_t)k, true);
    while (ok && got < total) {
        int n = httpd_req_recv(r, (char *)b, total - got < 2048 ? total - got : 2048);
        leds_update_mark();                 /* the LEDs: white slow blink, don't unplug */
        if (n <= 0) break;
        got += (size_t)n;
        ok = feed(b, (size_t)n, false);
    }
    while (!ok && got < total) {            /* refused early: take the rest, so the page gets the answer */
        int n = httpd_req_recv(r, (char *)b, total - got < 2048 ? total - got : 2048);
        if (n <= 0) break;
        got += (size_t)n;
    }
    const char *m = via_link ? cablefw_end(got == total) : cableflash_end(got == total);
    return httpd_resp_sendstr(r, m);
}

static esp_err_t post_update(httpd_req_t *r) {
    if (update_busy()) return httpd_resp_sendstr(r, "update: an online update is running; try again when it is done");
    static uint8_t *b;                      /* 2 KB, only once an update has been sent (PSRAM when there is some) */
    if (!b && !(b = ext_alloc(2048))) return httpd_resp_send_err(r, HTTPD_500_INTERNAL_SERVER_ERROR, "no memory");
    {   /* the first piece says which: a .uf2 (the cable) or an ESP32 image */
        int k = httpd_req_recv(r, (char *)b, r->content_len < 512 ? r->content_len : 512);
        while (k > 0 && k < 512 && (size_t)k < r->content_len) {
            int m = httpd_req_recv(r, (char *)b + k, 512 - (size_t)k);
            if (m <= 0) break;
            k += m;
        }
        if (k <= 0) return httpd_resp_sendstr(r, "update: nothing arrived");
        if (k >= 8 && b[0] == 'U' && b[1] == 'F' && b[2] == '2' && b[3] == '\n') return post_cable_update(r, b, k);
        return post_update_esp(r, b, k);
    }
}

static esp_err_t post_update_esp(httpd_req_t *r, uint8_t *b, int first_k) {
    const esp_partition_t *to = esp_ota_get_next_update_partition(NULL);
    if (!to) return httpd_resp_sendstr(r, "this flash layout has no second app slot: flash the merged image over USB once");
    size_t total = r->content_len, got = 0, skip = 0;
    esp_ota_handle_t h = 0; bool begun = false; const char *err = NULL;
    while (got < total) {
        int k = first_k ? first_k : httpd_req_recv(r, (char *)b, total - got < 2048 ? total - got : 2048);
        leds_update_mark();
        first_k = 0;
        if (k <= 0) { err = "upload interrupted"; break; }
        size_t off = got; got += (size_t)k;
        if (off == 0) {                                   /* app image: its description (magic ABCD5432) at byte 32 */
            uint32_t m = k >= 36 ? (uint32_t)b[32] | b[33] << 8 | b[34] << 16 | (uint32_t)b[35] << 24 : 0;
            if (b[0] != 0xE9) { err = "not an ESP32 image"; break; }
            skip = m == 0xABCD5432u ? 0 : 0x20000;        /* else: the merged image, app at 0x20000 (ota_0) */
        }
        if (off + (size_t)k <= skip) continue;
        size_t from = off < skip ? skip - off : 0;
        if (!begun) {
            if (b[from] != 0xE9) { err = "no app in this file"; break; }
            if (esp_ota_begin(to, OTA_WITH_SEQUENTIAL_WRITES, &h) != ESP_OK) { err = "could not start writing"; break; }
            begun = true;
        }
        if (esp_ota_write(h, b + from, (size_t)k - from) != ESP_OK) { err = "write failed (file too big?)"; break; }
    }
    if (!err && !begun) err = "no app in this file";
    if (begun && err) esp_ota_abort(h);
    if (!err && esp_ota_end(h) != ESP_OK) err = "the image did not check out (damaged or not for this board)";
    if (!err && esp_ota_set_boot_partition(to) != ESP_OK) err = "could not switch to it";
    char m[140];
    int n = snprintf(m, sizeof m, err ? "ESP32 update: %s; still on the old firmware" : "ESP32 update: written to %s; restarting into it", err ? err : to->label);
    log_add("esp32", m, (size_t)n);
    httpd_resp_sendstr(r, m);
    if (!err) xTaskCreate(restart_soon, "restart", 2048, NULL, 5, NULL);
    return ESP_OK;
}

esp_err_t sdfs_get(httpd_req_t *r);
esp_err_t sdfs_post(httpd_req_t *r);
esp_err_t dclog_post(httpd_req_t *r);
esp_err_t dclog_get(httpd_req_t *r);

#define WEB_HANDLERS 28                /* + privacy's 2 (session.c); the speed test (speedtest.c) + these 13 + the traffic log's 3 (tracelog.c) + save backups' 3 (cloudsave.c) + dccheck's 4 (dcprog.c: program, test plan) + the session file's 2 (session.c) */
/* the page lost the box during dccheck's runs (2026-12-17): the server keeps 4 connections and closes the
   least recently used for a new one, and the Dreamcast's many short requests (KallistiOS's TCP lingers)
   can push the phone's out. Said when all are in use, with whose they are, at most once a minute. */
static bool fd_is_dc(int fd) {
    struct sockaddr_in a; socklen_t l = sizeof a;
    if (fd < 0 || getpeername(fd, (struct sockaddr *)&a, &l) != 0) return false;
    uint32_t ip = 0;
    if (a.sin_family == AF_INET) ip = a.sin_addr.s_addr;
    if (!ip) return false;
    return (lwip_ntohl(ip) & 0xFFFFFF00u) == 0xC0A86200u || ip == ppp_dc_ip() || ip == dc_eth_dc_ip() || ip == wired_dc_ip();
}
static uint32_t web_full_n;
static int64_t web_full_said;
static esp_err_t web_open(httpd_handle_t hd, int fd) {
    (void)fd;
    int fds[8]; size_t n = 8;
    if (httpd_get_client_list(hd, &n, fds) != ESP_OK || n < 4) return ESP_OK;
    web_full_n++;
    int64_t t = esp_timer_get_time();
    if (t - web_full_said > 60000000 || !web_full_said) {
        web_full_said = t;
        unsigned dc = 0;
        for (size_t i = 0; i < n; i++) dc += fd_is_dc(fds[i]);
        say_line("web: all %u connections in use (%u the Dreamcast's): the next one closes the oldest (%lu times so far); "
                 "a page that loses the box now and then is this", (unsigned)n, dc, (unsigned long)web_full_n);
    }
    return ESP_OK;
}

static void register_all(httpd_handle_t h);
void web_start(void) {
    httpd_handle_t h = NULL;
    sb = ext_alloc(SB_SIZE);
    st_lk = xSemaphoreCreateMutex();
    httpd_config_t c = HTTPD_DEFAULT_CONFIG();
    c.stack_size = 8192;
    c.max_open_sockets = 4;                 /* browsers keep connections open; the Dreamcast's must not push the phone's out (2 did) */
    c.lru_purge_enable = true;
    c.open_fn = web_open;
    c.max_uri_handlers = WEB_HANDLERS;
    if (httpd_start(&h, &c) != ESP_OK) return;
    aq = xQueueCreate(4, sizeof(aj_t));
    if (aq && !task_ext(async_task, "web_dc", 8192, NULL, 5, NULL)) { vQueueDelete(aq); aq = NULL; }
    register_all(h);
    https_start(WEB_HANDLERS, register_all);   /* the same page on https:// (https.c) */
}

static void register_all(httpd_handle_t h) {
    static const httpd_uri_t u[] = {
        { .uri = "/", .method = HTTP_GET, .handler = page },
        { .uri = "/api/status", .method = HTTP_GET, .handler = status },
        { .uri = "/api/wifi", .method = HTTP_POST, .handler = post_wifi },
        { .uri = "/api/wifiscan", .method = HTTP_GET, .handler = get_wifiscan },
        { .uri = "/api/dc1", .method = HTTP_POST, .handler = post_dc1 },
        { .uri = "/api/serial", .method = HTTP_POST, .handler = post_serial },
        { .uri = "/api/net", .method = HTTP_POST, .handler = post_net },
        { .uri = "/api/update", .method = HTTP_POST, .handler = post_update },
        { .uri = "/api/upd", .method = HTTP_POST, .handler = post_upd },
        { .uri = "/api/sd", .method = HTTP_GET, .handler = sdfs_get },
        { .uri = "/api/sd", .method = HTTP_POST, .handler = sdfs_post },
        { .uri = "/api/dclog", .method = HTTP_GET, .handler = dclog_get },
        { .uri = "/api/dclog", .method = HTTP_POST, .handler = dclog_post },
    };
    for (size_t i = 0; i < sizeof u / sizeof u[0]; i++) web_reg(h, &u[i]);
    tracelog_register(h);
    cloudsave_register(h);
    vcard_register(h);
    dcprog_register(h);
    session_register(h);
    speedtest_register(h);
}
