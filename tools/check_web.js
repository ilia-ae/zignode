#!/usr/bin/env node
/*
 * check_web.js — render the device's web panel against a real status payload, in node.
 *
 * Exists because curl cannot catch the failure that actually happened: a duplicate `const`
 * inside tick() meant the whole <script> failed to parse, so the page served a perfect 200
 * with every table empty and every button dead. Fetching the page "worked" the entire time.
 *
 * Checks, in order of how badly each one bites:
 *   1. the script parses at all;
 *   2. every element the script writes to exists in the markup (a renamed id silently kills
 *      a panel);
 *   3. rendering against live JSON fills every table.
 *
 * Usage:  tools/check_web.js [http://device]      (falls back to fixtures in /tmp)
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Ilia Arestov
 */
const fs = require('fs'), vm = require('vm'), path = require('path');

const PAGE = path.join(__dirname, '..', 'components/plant_pump/src/web/index.html');
const host = process.argv[2];
const html = fs.readFileSync(PAGE, 'utf8');
const script = html.slice(html.indexOf('<script>') + 8, html.lastIndexOf('</script>'));

let fail = 0;
const ok = (cond, msg) => { console.log((cond ? '  ok   ' : '  FAIL ') + msg); if (!cond) fail++; };

try { new Function(script); ok(true, 'script parses'); }
catch (e) { ok(false, 'script parses — ' + e.message); process.exit(1); }

const ids = new Set([...html.matchAll(/id=([A-Za-z_][\w]*)/g)].map(m => m[1]));
const written = new Set([...script.matchAll(/\b([A-Za-z_][\w]*)\.innerHTML\s*=/g)].map(m => m[1]));
const missing = [...written].filter(w => !ids.has(w) && w !== 'this');
ok(missing.length === 0, 'every element the script writes to exists' +
   (missing.length ? ' — missing: ' + missing : ''));

// A faithful-enough element: classList is backed by a real Set (the page now toggles classes
// rather than assigning className), and add()/options model the <select> the rules editor fills.
const mk = () => {
  const cls = new Set();
  return {innerHTML:'', textContent:'', value:'00:00', className:'', checked:false,
          files:[], options:{length:0}, add(){this.options.length++}, style:{},
          addEventListener(){},
          classList:{add:c=>cls.add(c), remove:c=>cls.delete(c), contains:c=>cls.has(c),
                     toggle:(c,f)=>{const on = f===undefined ? !cls.has(c) : !!f;
                                    on ? cls.add(c) : cls.delete(c); return on;}}};
};

// Render the whole page against one status payload and return the element map. Timers are
// stubbed to no-ops (the page arms a 1 s repaint interval when the pump runs); Date is real so
// the elapsed/countdown math runs for real.
const renderWith = async (status, rules, log) => {
  const routes = {'/api/status': status, '/api/rules': rules, '/api/log': log};
  const g = {}; [...ids].forEach(i => g[i] = mk()); for (let i = 0; i < 7; i++) g['d'+i] = mk();
  const ctx = vm.createContext({...g,
    document:{getElementById:i => g[i] || (g[i] = mk()), createElement: mk},
    Option: function (a, b) { return {a, b}; },
    fetch: async u => ({ok:true, json: async () => routes[u], text: async () => 'ok'}),
    setTimeout: () => {}, clearTimeout: () => {}, setInterval: () => 0, clearInterval: () => {},
    Date, Math, JSON, String, Number,
    AbortController: class { constructor(){ this.signal = null; } abort(){} },
    console});
  vm.runInContext(script, ctx);
  await new Promise(r => setTimeout(r, 120));   // let the page's async tick()/loaders settle
  return g;
};

(async () => {
  const grab = async (p, file) => {
    if (host) { const r = await fetch(host + p); return r.json(); }
    return JSON.parse(fs.readFileSync(file, 'utf8'));
  };
  const status = await grab('/api/status', '/tmp/pp_st.json');
  const rules  = await grab('/api/rules',  '/tmp/pp_rl.json');
  const log    = await grab('/api/log',    '/tmp/pp_lg.json');

  const g = await renderWith(status, rules, log);
  const rows = id => (g[id].innerHTML.match(/<tr>/g) || []).length;
  for (const id of ['st', 'zb', 'wf', 'tm', 'rules']) ok(rows(id) > 0, `panel #${id} rendered (${rows(id)} rows)`);
  ok(g.log.textContent.length > 0, 'event log rendered');
  ok(g.pumpval.textContent !== '', 'pump block rendered');

  // The live device reports pump=0, so exercise the running-pump path — timer + animation —
  // against a synthetic payload instead of driving the physical pump.
  const g2 = await renderWith({...status, pump:1, pump_elapsed:7, pump_left:5}, rules, log);
  ok(g2.pumpval.textContent === 'RUNNING', 'pump card shows RUNNING when on');
  ok(g2.pumpcard.classList.contains('run'), 'pump card gets .run class (animation on)');
  ok(/elapsed/.test(g2.pumptime.textContent), `live timer painted ("${g2.pumptime.textContent}")`);

  console.log(fail ? `\n  ${fail} check(s) failed` : '\n  all checks passed');
  process.exit(fail ? 1 : 0);
})();
