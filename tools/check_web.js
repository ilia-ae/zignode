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

const PAGE = path.join(__dirname, '..', 'components/zignode/src/web/index.html');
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
  /* Fixtures live IN THE REPO, not just /tmp. Before that, this check quietly did nothing
   * whenever no device was reachable and nobody had left a scratch file behind — which is most of
   * the time, and always in CI. A panel-breaking typo would have sailed through.
   *
   * test/host/fixtures/status.json is GENERATED FROM web_ui.c's own format string, so it carries
   * every field the firmware actually emits rather than the subset somebody remembered. */
  const FIX = path.join(__dirname, '..', 'test/host/fixtures');
  const grab = async (p, file, fixture) => {
    if (host) { const r = await fetch(host + p); return r.json(); }
    for (const f of [file, path.join(FIX, fixture)]) {
      try { return JSON.parse(fs.readFileSync(f, 'utf8')); } catch { /* try the next */ }
    }
    throw new Error(`no payload for ${p}: neither ${file} nor ${fixture}`);
  };
  const status = await grab('/api/status', '/tmp/zn_st.json', 'status.json');
  const rules  = await grab('/api/rules',  '/tmp/zn_rl.json', 'rules.json');
  const log    = await grab('/api/log',    '/tmp/zn_lg.json', 'log.json');

  const g = await renderWith(status, rules, log);
  const rows = id => (g[id].innerHTML.match(/<tr>/g) || []).length;
  for (const id of ['st', 'zb', 'wf', 'tm', 'rules', 'env', 'asr'])
    ok(rows(id) > 0, `panel #${id} rendered (${rows(id)} rows)`);

  /* The air-quality card is the one place the panel shows a DERIVED number, so check it renders the
   * derivation's own caveats and not just a figure: the gauge and the "these are estimates" note are
   * what stop an IAQ of 53 from reading as a calibrated measurement. */
  ok(/53/.test(g.env.innerHTML), 'air quality value rendered');
  ok(g.aqbar.style.display !== 'none', 'air-quality gauge shown when there is a reading');
  ok(g.envhint.style.display !== 'none', 'the "estimates, not calibrated" note is shown with it');

  /* The voice card carries the same burden as the air one: it must distinguish three states, because
   * "silent" and "bytes arriving but not framing" point at completely different faults. A card that
   * renders both as "not working" would undo the reason the driver tracks stray bytes at all. */
  ok(/listening/.test(g.asr.innerHTML), 'voice unit state rendered');
  ok(/ok/.test(g.asrlog.innerHTML), 'recognised-command log rendered');
  const gNoise = await renderWith({...status, asr: 2, asr_stray: 37}, rules, log);
  ok(/not framing/.test(gNoise.asr.innerHTML), 'stray bytes reported as a framing fault, not silence');
  const gQuiet = await renderWith({...status, asr: 2, asr_stray: 0}, rules, log);
  ok(/silent/.test(gQuiet.asr.innerHTML), 'a silent port reported as silent');
  const gNoAsr = await renderWith({...status, asr: 0}, rules, log);
  ok(gNoAsr.asrlogwrap.style.display === 'none', 'voice log hidden when no unit');

  /* No sensor must collapse the whole block, not render an empty gauge and a hint about nothing. */
  const g3 = await renderWith({...status, env: 0, iaq: undefined}, rules, log);
  ok(g3.aqbar.style.display === 'none',   'gauge hidden when no sensor');
  ok(g3.envhint.style.display === 'none', 'estimate note hidden when no sensor');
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
