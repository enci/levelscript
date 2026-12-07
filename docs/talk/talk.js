// LevelScript talk deck: slide navigation and live widgets running the real runtime
// (../wasm/ls_wasm.js, the build the site uses). Serve docs/ over http, e.g.
//   cd docs && python3 -m http.server   ->   http://localhost:8000/talk/
(function () {
  'use strict';

  // ---------- runtime ----------
  let runtime = null;
  function loadRuntime() {
    if (!runtime) runtime = typeof createLsModule === 'function'
      ? createLsModule()
      : Promise.reject(new Error('wasm/ls_wasm.js not found: build the site wasm first.'));
    return runtime;
  }
  const demoCache = {};
  function demo(file) {
    if (!demoCache[file]) {
      demoCache[file] = file.startsWith('sample:')
        ? Promise.resolve(((window.LVS_SAMPLES || []).find(s => s.file === file.slice(7)) || {}).source ||
            Promise.reject(new Error('sample ' + file.slice(7) + ' missing (js/samples-data.js)')))
        : fetch('demos/' + file).then(r => r.ok ? r.text() : Promise.reject(new Error(file + ': ' + r.status)));
    }
    return demoCache[file];
  }

  // ---------- source metadata: directives, layers, statements ----------
  function parseMeta(src) {
    const lines = src.split('\n');
    const meta = { tagsets: {}, layers: {}, seqs: {}, lines };
    let block = null, tagset = null, seq = null, depth = 0, cont = false;
    lines.forEach((raw, i) => {
      const code = raw.replace(/\/\/.*$/, '');
      const dir = (raw.match(/\/\/\s*(@.*)$/) || [])[1] || '';
      const d = k => (dir.match(new RegExp('@' + k + '=(\\S+)')) || [])[1];
      let m;
      if (!block) {
        if ((m = code.match(/^\s*tag\s+(\w+)\s*\{/))) {
          tagset = meta.tagsets[m[1]] = {};
          const body = code.slice(code.indexOf('{') + 1);
          body.replace(/}.*/, '').split(/[\s,]+/).filter(w => /^\w+$/.test(w)).forEach(w => tagset[w] = {});
          if (!code.includes('}')) block = 'tag';
          const vals = body.split(/[\s,]+/).filter(w => /^\w+$/.test(w));
          if (vals.length === 1) Object.assign(tagset[vals[0]], { name: d('name'), color: d('color') });
          return;
        }
        if (/^\s*layers\s*\{/.test(code)) { block = 'layers'; }
        else if ((m = code.match(/^\s*sequence\s+(\w+)/))) { block = 'seq'; seq = meta.seqs[m[1]] = []; depth = 0; cont = false; }
        else return;
      }
      if (block === 'tag') {
        if (/}/.test(code)) { block = null; }
        const w = (code.match(/^\s*(\w+)\s*(?:,|$)/) || [])[1];
        if (w) tagset[w] = { name: d('name'), color: d('color') };
        return;
      }
      if (block === 'layers') {
        if ((m = code.match(/(\w+)\s*:\s*(grid|graph)\s+of\s+(\w+)/)))
          meta.layers[m[1]] = { kind: m[2], of: m[3], view: d('view') };
        if (/}/.test(code)) block = null;
        return;
      }
      if (block === 'seq') {
        const opens = (code.match(/\{/g) || []).length, closes = (code.match(/\}/g) || []).length;
        const t = code.trim();
        if (/^\s*sequence\b/.test(code)) { depth += opens - closes; return; }
        if (depth === 1 && t && t !== '}' && !cont) seq.push(i);
        cont = /[,(]\s*$/.test(t) || (depth + opens - closes > 1 && depth === 1) || (cont && depth + opens - closes > 1);
        depth += opens - closes;
        if (depth <= 0) block = null;
      }
    });
    return meta;
  }

  // ---------- code highlighting ----------
  const KW = new Set('tag layers grid graph of number rule sequence params where when use any all ordered once scatter everywhere grow settle weight is'.split(' '));
  const FN = new Set('resize upscale trim mirror pad path bsp voronoi noise distance clear if min max abs clamp mod random neighbors adjacent reachable some count farthest nodes edges'.split(' '));
  function esc(s) { return s.replace(/&/g, '&amp;').replace(/</g, '&lt;').replace(/>/g, '&gt;'); }
  function hlLine(line) {
    const out = [];
    const re = /(\/\/.*$)|(\?\w+)|(\b\d+\b)|(\b[A-Za-z_]\w*\b)|(=>|--|[{}\[\]])|(\s+|.)/g;
    let m;
    while ((m = re.exec(line))) {
      if (m[1]) out.push('<span class="tk-cm">' + esc(m[1]) + '</span>');
      else if (m[2]) out.push('<span class="tk-var">' + esc(m[2]) + '</span>');
      else if (m[3]) out.push('<span class="tk-num">' + m[3] + '</span>');
      else if (m[4]) out.push(KW.has(m[4]) ? '<span class="tk-kw">' + m[4] + '</span>'
        : FN.has(m[4]) && /^\s*\(/.test(line.slice(re.lastIndex)) ? '<span class="tk-fn">' + m[4] + '</span>' : esc(m[4]));
      else if (m[5]) out.push('<span class="tk-op">' + esc(m[5]) + '</span>');
      else out.push(esc(m[6]));
    }
    return out.join('');
  }
  // Fill <pre class="code"> with the source. `ranges`: [[from, to], ...] (1-based, inclusive),
  // or a function of the source returning them; gaps between ranges show as a '⋯' line.
  function renderCode(pre, src, ranges) {
    const lines = src.replace(/\s+$/, '').split('\n');
    if (typeof ranges === 'function') ranges = ranges(lines);
    if (!ranges) ranges = [[1, lines.length]];
    if (typeof ranges[0] === 'number') ranges = [ranges];
    const out = [];
    ranges.forEach(([a, b], k) => {
      if (k) out.push('<span class="ln gap"><span class="tk-cm">  ⋯</span></span>');
      for (let i = a - 1; i < Math.min(b, lines.length); i++)
        out.push('<span class="ln" data-line="' + i + '">' + (hlLine(lines[i]) || ' ') + '</span>');
    });
    pre.innerHTML = out.join('');
  }
  // the lines from `sequence <name>` to its closing brace, as a range
  function seqRange(name) {
    return lines => {
      const a = lines.findIndex(l => new RegExp('^\\s*sequence\\s+' + name + '\\b').test(l));
      let b = a; while (b < lines.length && !/^}/.test(lines[b])) b++;
      return [[a + 1, b + 1]];
    };
  }

  // ---------- colours ----------
  const NAMED = {
    wall: '#26413a', rock: '#3b4a45', floor: '#cfdca4', open: '#cfdca4', door: '#c98a3c', head: '#ffd166',
    water: '#2f7fc2', grass: '#58b368', forest: '#2f7d47', hill: '#8a7a56', road: '#e0c27a',
    start: '#3fe0a5', exit: '#ff5c8a', boss: '#f25c54', reward: '#f5c542', hub: '#4aa3df', challenge: '#c77dff',
    spawn: '#3fe0a5', player: '#ffffff', enemy: '#f25c54', item: '#f5c542', decoration: '#b5835a',
    vegetation: '#58b368', grave: '#e8e8e8', site: '#ff5c8a', crit: '#7b2cff',
    W: '#26413a', F: '#cfdca4', D: '#c98a3c'
  };
  const PALETTE = ['#4e9fff', '#ff8c42', '#c77dff', '#ffd23f', '#ff5c8a', '#3fd0d0',
                   '#a3e048', '#b5835a', '#f25c54', '#8c9eff', '#ff9ff3', '#e8e8e8'];
  const paletteAt = i => PALETTE[((i % PALETTE.length) + PALETTE.length) % PALETTE.length];
  function strHash(s) { let h = 0; for (let i = 0; i < s.length; i++) h = (h * 31 + s.charCodeAt(i)) >>> 0; return h; }
  const VIRIDIS = [[68, 1, 84], [59, 82, 139], [33, 145, 140], [94, 201, 98], [253, 231, 37]];
  function ramp(stops, t) {
    const f = Math.max(0, Math.min(1, t)) * (stops.length - 1);
    const i = Math.min(stops.length - 2, Math.floor(f)), k = f - i;
    return 'rgb(' + stops[i].map((v, j) => Math.round(v + (stops[i + 1][j] - v) * k)).join(',') + ')';
  }
  // signed fields: blue inside (< 0), orange outside (> 0)
  const DIVERGE_NEG = [[16, 42, 38], [33, 110, 170], [120, 200, 255]];
  const DIVERGE_POS = [[16, 42, 38], [220, 120, 50], [255, 220, 120]];
  const EMPTY = '#15231f';

  // ---------- pixels and the cell inspector, shared with idea3d.js ----------
  // device pixels per CSS pixel of `el`: the stage's scale (fit()) times devicePixelRatio
  function stageScale(el) { return el.offsetWidth ? el.getBoundingClientRect().width / el.offsetWidth : 1; }
  function pixelScale(el) { return Math.min(4, (window.devicePixelRatio || 1) * stageScale(el)); }
  // a cell's value as the lab's inspector writes it (docs/js/main.js valueText)
  function cellText(layer, cell) {
    if (layer.isNumber) return cell === null ? '·' : String(cell);
    return cell.length ? cell.map(esc).join(' | ') : '·';
  }
  // the tip next to the pointer, on the side with room; `over` is the element the pointer is on
  function placeTip(tip, over, e) {
    const host = tip.offsetParent || over, r = host.getBoundingClientRect(), s = stageScale(host);
    const x = (e.clientX - r.left) / s, y = (e.clientY - r.top) / s, w = host.offsetWidth, h = host.offsetHeight;
    tip.style.left = x < w / 2 ? x + 18 + 'px' : '';
    tip.style.right = x < w / 2 ? '' : w - x + 18 + 'px';
    tip.style.top = y < h / 2 ? y + 18 + 'px' : '';
    tip.style.bottom = y < h / 2 ? '' : h - y + 18 + 'px';
  }

  // ---------- live widget ----------
  // opts: file, entry, seed, views {layer: view}, graph (graph layer to overlay), graphColor (layer),
  //       speed (applications per frame), hold (frames held after a statement), code (pre to follow),
  //       autoplay, loop, skip (statements to run before showing), caption, compact,
  //       bare (no background or grid lines: empty cells show the slide)
  class Live {
    constructor(host, opts) {
      this.host = host; this.o = Object.assign({ entry: 'main', seed: 1, speed: 1, hold: 8, views: {} }, opts);
      this.seed = this.o.seed; this.id = -1; this.state = null; this.timer = null; this.ranges = {};
      this.showGraph = !!this.o.graph;
      host.classList.add('lw');
      if (this.o.compact) host.classList.add('compact');
      host.innerHTML = '<canvas></canvas><div class="err hide"></div><div class="cell-tip hide"></div>' +
        '<div class="bar"><button data-a="play">▶ play</button><button data-a="step">step</button>' +
        '<button data-a="next">statement</button><button data-a="finish">finish</button>' +
        '<button data-a="reseed">reseed</button><button data-a="reset">reset</button>' +
        '<span class="status"></span></div>' +
        (this.o.caption ? '<div class="cap">' + this.o.caption + '</div>' : '') +
        (this.o.caption2 ? '<div class="cap2">' + this.o.caption2 + '</div>' : '');
      this.canvas = host.querySelector('canvas');
      this.err = host.querySelector('.err');
      this.statusEl = host.querySelector('.status');
      host.querySelector('.bar').addEventListener('click', e => {
        const a = e.target.dataset.a; if (a) this.act(a);
      });
      this.tip = host.querySelector('.cell-tip'); this.hoverAt = null; this.geom = null;
      this.canvas.addEventListener('mousemove', e => {
        this.hoverAt = this.cellAt(e);
        this.showTip();
        placeTip(this.tip, this.canvas, e);
      });
      this.canvas.addEventListener('mouseleave', () => { this.hoverAt = null; this.showTip(); });
      this.ready = this.init();
    }
    // the cell under the pointer, from where draw() put the cells
    cellAt(e) {
      const G = this.geom; if (!G) return null;
      const r = this.canvas.getBoundingClientRect();
      const px = (e.clientX - r.left) * this.canvas.width / r.width, py = (e.clientY - r.top) * this.canvas.height / r.height;
      const x = Math.floor((px - G.ox) / G.cs), y = Math.floor((py - G.oy) / G.cs);
      return x >= 0 && y >= 0 && x < G.w && y < G.h ? { x, y } : null;
    }
    // every layer's value at the hovered cell, as the lab shows it; plus the graph node there
    showTip() {
      const at = this.hoverAt, st = this.state;
      if (!at || !st || !st.level || at.x >= st.level.width || at.y >= st.level.height) { this.tip.classList.add('hide'); return; }
      const lvl = st.level, i = at.y * lvl.width + at.x;
      let html = '<b>' + at.x + ', ' + at.y + '</b>' + lvl.layers.map(l =>
        '<div' + (this.view(l) === 'hidden' ? ' class="off"' : '') + '><span>' + esc(l.name) + '</span>' + cellText(l, l.cells[i]) + '</div>').join('');
      if (this.o.graph && typeof this.mod.run_graph === 'function') {
        const gd = this.tipGraph || (this.tipGraph = JSON.parse(this.mod.run_graph(this.id, this.o.graph)));
        const n = gd.cells ? gd.cells[i] : -1;
        html += '<div><span>' + esc(this.o.graph) + '</span>' + (n < 0 ? '·' : 'node ' + n + ' <i>size ' + gd.size[n] + ', degree ' + gd.adj[n].length + '</i>') + '</div>';
      }
      this.tip.innerHTML = html;
      this.tip.classList.remove('hide');
    }
    async init() {
      try {
        this.mod = await loadRuntime();
        this.src = this.o.source || await demo(this.o.file);
        if (this.o.transform) this.src = this.o.transform(this.src);
        this.meta = parseMeta(this.src);
        if (this.o.code) renderCode(this.o.code, this.src, this.o.codeRange);
        this.begin();
      } catch (e) { this.fail(String(e.message || e)); }
    }
    fail(msg) { this.err.textContent = msg; this.err.classList.remove('hide'); }
    begin() {
      if (this.id >= 0) this.mod.run_end(this.id);
      this.ranges = {};
      this.id = this.mod.run_begin(this.src, this.o.name || 'talk.lvs', this.seed, this.o.entry, undefined, undefined);
      if (this.id < 0) { this.fail(this.mod.run_last_error()); return; }
      this.err.classList.add('hide');
      this.state = JSON.parse(this.mod.run_state(this.id));
      for (let k = 0; k < (this.o.skip || 0); k++) this.state = JSON.parse(this.mod.run_next_statement(this.id));
      this.draw();
      if (this.o.autoplay) this.play();
    }
    act(a) {
      if (!this.mod || this.id < 0) return;
      if (a === 'play') return this.timer ? this.pause() : this.play();
      this.pause();
      if (a === 'step') this.state = JSON.parse(this.mod.run_step(this.id));
      else if (a === 'next') this.state = JSON.parse(this.mod.run_next_statement(this.id));
      else if (a === 'finish') this.state = JSON.parse(this.mod.run_finish(this.id));
      else if (a === 'reseed') { this.seed = (this.seed * 1103515245 + 12345) % 100000 + 1; return this.begin(); }
      else if (a === 'reset') { this.seed = this.o.seed; return this.begin(); }
      this.draw();
    }
    play() {
      if (this.timer || !this.state) return;
      if (this.state.done) { if (this.o.loop) { this.act('reseed'); } return; }
      const btn = this.host.querySelector('[data-a=play]'); if (btn) btn.textContent = '❚❚ pause';
      let held = 0;
      const tick = () => {
        this.timer = requestAnimationFrame(tick);
        if (held > 0) { held--; return; }
        let s = null;
        for (let k = 0; k < this.o.speed; k++) {
          s = this.mod.run_step(this.id);
          const st = JSON.parse(s);
          this.state = st;
          if (st.done || st.atStatementBoundary) { held = this.o.hold; break; }
        }
        this.draw();
        if (this.state.done) {
          this.pause();
          if (this.o.loop) setTimeout(() => { if (this.visible()) { this.act('reseed'); } }, 2500);
        }
      };
      this.timer = requestAnimationFrame(tick);
    }
    pause() {
      if (this.timer) cancelAnimationFrame(this.timer);
      this.timer = null;
      const btn = this.host.querySelector('[data-a=play]'); if (btn) btn.textContent = '▶ play';
    }
    visible() { return this.host.closest('.slide').classList.contains('active'); }
    view(layer) {
      if (layer.name in this.o.views) return this.o.views[layer.name];
      const L = this.meta.layers[layer.name] || {};
      if (L.view) return L.view === 'tiles' ? 'fill' : L.view;
      return layer.isNumber ? 'ramp' : 'fill';
    }
    color(layer, name) {
      const ts = this.meta.tagsets[(this.meta.layers[layer.name] || {}).of] || {};
      const v = ts[name] || {};
      if (this.o.colors && this.o.colors[name]) return this.o.colors[name];
      if (v.color) return v.color;
      const n = v.name || name;
      return NAMED[n] || paletteAt(strHash(n));
    }
    range(layer) {
      const r = this.ranges[layer.name] || (this.ranges[layer.name] = { lo: Infinity, hi: -Infinity });
      layer.cells.forEach(c => { if (c !== null) { r.lo = Math.min(r.lo, c); r.hi = Math.max(r.hi, c); } });
      return r;
    }
    graphData() {
      if (!this.o.graph || !this.showGraph) return null;
      if (typeof this.mod.run_graph === 'function') return JSON.parse(this.mod.run_graph(this.id, this.o.graph));
      if (window.__lsGraphPolyfill) return window.__lsGraphPolyfill(this, this.state);
      if (!this.warned) { this.warned = true; this.fail('Graph overlay needs run_graph: rebuild the wasm (src/wasm_bind.cpp).'); }
      return null;
    }
    draw() {
      const st = this.state; if (!st || !st.level) return;
      // the canvas is drawn in device pixels: CSS size x the stage's scale x devicePixelRatio
      const c = this.canvas, k = pixelScale(c);
      const W = Math.round(c.clientWidth * k), H = Math.round(c.clientHeight * k);
      if (c.width !== W || c.height !== H) { c.width = W; c.height = H; }
      const g = c.getContext('2d');
      g.clearRect(0, 0, W, H);
      const lvl = st.level, w = lvl.width, h = lvl.height;
      this.tipGraph = null;
      this.followCode();
      this.status();
      if (!w || !h) { this.geom = null; this.showTip(); return; }
      const cs = Math.max(2, Math.floor(Math.min(W / w, H / h)));
      const ox = Math.floor((W - w * cs) / 2), oy = Math.floor((H - h * cs) / 2);
      this.geom = { cs, ox, oy, w, h, k };
      if (!this.o.bare) { g.fillStyle = EMPTY; g.fillRect(ox, oy, w * cs, h * cs); }
      const RANK = { fill: 0, ramp: 0, diverge: 0, corner: 1, shape: 1, text: 1, border: 2 };
      const order = lvl.layers.map((layer, li) => ({ layer, li, view: this.view(layer) }))
        .filter(e => e.view !== 'hidden').sort((a, b) => RANK[a.view] - RANK[b.view] || a.li - b.li);
      let corners = 0;
      order.forEach(({ layer, view }) => {
        const at = (x, y) => layer.cells[y * w + x];
        const empty = cell => layer.isNumber ? cell === null : cell.length === 0;
        if (view === 'border') {
          const key = cell => layer.isNumber ? String(cell) : cell.join('|');
          g.strokeStyle = 'rgba(245,250,240,0.85)'; g.lineWidth = Math.max(1, Math.round(cs / 7));
          g.beginPath();
          for (let y = 0; y < h; y++) for (let x = 0; x < w; x++) {
            const k = key(at(x, y));
            if (x + 1 < w && key(at(x + 1, y)) !== k) { g.moveTo(ox + (x + 1) * cs, oy + y * cs); g.lineTo(ox + (x + 1) * cs, oy + (y + 1) * cs); }
            if (y + 1 < h && key(at(x, y + 1)) !== k) { g.moveTo(ox + x * cs, oy + (y + 1) * cs); g.lineTo(ox + (x + 1) * cs, oy + (y + 1) * cs); }
          }
          g.stroke();
          return;
        }
        const r = view === 'ramp' || view === 'diverge' ? this.range(layer) : null;
        const slot = view === 'corner' ? corners++ % 4 : 0;
        for (let y = 0; y < h; y++) for (let x = 0; x < w; x++) {
          const cell = at(x, y); if (empty(cell)) continue;
          const x0 = ox + x * cs, y0 = oy + y * cs;
          if (view === 'ramp') { g.fillStyle = ramp(VIRIDIS, r.hi > r.lo ? (cell - r.lo) / (r.hi - r.lo) : 0.5); g.fillRect(x0, y0, cs, cs); continue; }
          if (view === 'diverge') {
            const m = Math.max(1, Math.max(-r.lo, r.hi));
            g.fillStyle = cell < 0 ? ramp(DIVERGE_NEG, -cell / m) : ramp(DIVERGE_POS, cell / m);
            g.fillRect(x0, y0, cs, cs);
            if (cs >= 18 && this.o.numbers) { g.fillStyle = 'rgba(0,0,0,0.55)'; g.font = '600 ' + Math.floor(cs * 0.45) + 'px ui-monospace,monospace'; g.textAlign = 'center'; g.textBaseline = 'middle'; g.fillText(cell, x0 + cs / 2, y0 + cs / 2 + 1); }
            continue;
          }
          if (view === 'text') {
            g.fillStyle = layer.isNumber ? '#e3ece8' : this.color(layer, cell[0]);
            g.font = '700 ' + Math.floor(cs * 0.55) + 'px ui-monospace,monospace'; g.textAlign = 'center'; g.textBaseline = 'middle';
            g.fillText(layer.isNumber ? cell : cell[0], x0 + cs / 2, y0 + cs / 2 + 1);
            continue;
          }
          g.fillStyle = layer.isNumber ? paletteAt(cell) : this.color(layer, cell[0]);
          if (view === 'faint') { g.globalAlpha = 0.28; g.fillRect(x0, y0, cs, cs); g.globalAlpha = 1; }
          else if (view === 'shape') { g.beginPath(); g.arc(x0 + cs / 2, y0 + cs / 2, cs * 0.34, 0, 7); g.fill(); g.strokeStyle = 'rgba(0,0,0,0.5)'; g.lineWidth = k; g.stroke(); }
          else if (view === 'corner') {
            const cx = slot === 1 || slot === 2 ? x0 + cs : x0, cy = slot >= 2 ? y0 + cs : y0, leg = cs * 0.6;
            g.beginPath(); g.moveTo(cx, cy); g.lineTo(cx + (cx === x0 ? leg : -leg), cy); g.lineTo(cx, cy + (cy === y0 ? leg : -leg)); g.closePath(); g.fill();
          } else if (view === 'inset') { const p = Math.max(1, cs * 0.22); g.fillRect(x0 + p, y0 + p, cs - 2 * p, cs - 2 * p); }
          else g.fillRect(x0, y0, cs, cs);
        }
      });
      if (cs >= 10 && !this.o.bare) {
        g.strokeStyle = 'rgba(0,0,0,0.14)'; g.lineWidth = 1; g.beginPath();
        for (let x = 0; x <= w; x++) { g.moveTo(ox + x * cs + 0.5, oy); g.lineTo(ox + x * cs + 0.5, oy + h * cs); }
        for (let y = 0; y <= h; y++) { g.moveTo(ox, oy + y * cs + 0.5); g.lineTo(ox + w * cs, oy + y * cs + 0.5); }
        g.stroke();
      }
      this.drawGraph(g, cs, ox, oy, w, h);
      if (!st.done) (st.highlights || []).forEach(hl => {
        const layer = lvl.layers[hl.layer];
        if (!layer || this.view(layer) === 'hidden') return;
        const x0 = ox + hl.x * cs + k, y0 = oy + hl.y * cs + k, lw = Math.max(2 * k, Math.min(4 * k, cs / 8));
        g.lineWidth = lw + 2 * k; g.strokeStyle = 'rgba(0,0,0,0.7)'; g.strokeRect(x0, y0, cs - 2 * k, cs - 2 * k);
        g.lineWidth = lw; g.strokeStyle = hl.what === 'write' ? '#ff3df2' : '#ffffff'; g.strokeRect(x0, y0, cs - 2 * k, cs - 2 * k);
      });
      this.showTip();
      if (this.o.onDraw) this.o.onDraw(this);
    }
    drawGraph(g, cs, ox, oy, w) {
      const k = this.geom.k;
      const gd = this.graphData(); if (!gd || !gd.nodes) return;
      const sx = new Array(gd.nodes).fill(0), sy = new Array(gd.nodes).fill(0), n = new Array(gd.nodes).fill(0), firstCell = [];
      gd.cells.forEach((id, i) => { if (id < 0) return; sx[id] += i % w; sy[id] += Math.floor(i / w); n[id]++; if (firstCell[id] === undefined) firstCell[id] = i; });
      const px = id => ox + (sx[id] / n[id] + 0.5) * cs, py = id => oy + (sy[id] / n[id] + 0.5) * cs;
      const colLayer = this.o.graphColor && this.state.level.layers.find(l => l.name === this.o.graphColor);
      g.lineCap = 'round';
      [[8, 'rgba(0,0,0,0.6)'], [4, '#f5dd7e']].forEach(([lw, col]) => {
        g.lineWidth = lw * k; g.strokeStyle = col; g.beginPath();
        gd.adj.forEach((nb, a) => nb.forEach(b => { if (b > a) { g.moveTo(px(a), py(a)); g.lineTo(px(b), py(b)); } }));
        g.stroke();
      });
      const R = Math.max(9 * k, Math.min(22 * k, cs * 0.75));
      for (let id = 0; id < gd.nodes; id++) {
        let fill = '#e3ece8';
        if (colLayer) {
          // the node's value in the colour layer: the first non-empty cell of its region
          for (let i = 0; i < gd.cells.length; i++) if (gd.cells[i] === id && colLayer.cells[i].length) { fill = this.color(colLayer, colLayer.cells[i][0]); break; }
        }
        g.beginPath(); g.arc(px(id), py(id), R, 0, 7); g.fillStyle = fill; g.fill();
        g.lineWidth = 3 * k; g.strokeStyle = '#0b1512'; g.stroke();
      }
    }
    followCode() {
      const pre = this.o.code; if (!pre || !this.meta) return;
      pre.querySelectorAll('.ln.cur').forEach(e => e.classList.remove('cur'));
      const st = this.state; if (!st || st.done) return;
      (st.stack || []).forEach(f => {
        const ln = (this.meta.seqs[f.sequence] || [])[f.index];
        const el = ln !== undefined && pre.querySelector('.ln[data-line="' + ln + '"]');
        if (el) el.classList.add('cur');
      });
    }
    status() {
      const st = this.state;
      const t = st.done ? 'done' : (st.stack && st.stack.length ? (this.meta.lines[this.meta.seqs[st.stack[st.stack.length - 1].sequence]?.[st.stack[st.stack.length - 1].index]] || '').trim() : 'ready');
      this.statusEl.textContent = 'seed ' + this.seed + ' · ' + t.replace(/\s*\/\/.*$/, '');
    }
  }

  // ---------- pattern pictures (slide 5) ----------
  // cells: array of rows of tokens; colours by name
  function patternEl(rows, colors) {
    const d = document.createElement('div');
    d.className = 'pat';
    d.style.gridTemplateColumns = 'repeat(' + rows[0].length + ', 38px)';
    rows.flat().forEach(t => {
      const c = document.createElement('div');
      if (t === '*') { c.style.background = 'transparent'; c.style.border = '2px dashed rgba(255,255,255,0.25)'; }
      else if (t === '.') c.style.background = EMPTY;
      else c.style.background = colors[t] || NAMED[t] || '#888';
      d.appendChild(c);
    });
    return d;
  }
  const rot = rows => rows[0].map((_, x) => rows.map(r => r[x]).reverse());   // 90° clockwise

  // ---------- slides ----------
  const widgets = {};   // slide index -> [Live]
  const SETUP = {
    title(el) {
      return [new Live(el.querySelector('.w'), { file: 'sample:games/roguelike/roguelike.lvs', seed: 42, speed: 6, hold: 6, autoplay: true, loop: true, compact: true })];
    },
    problem(el) {
      const opts = { file: 'rooms.lvs', seed: 3, compact: true, views: { zones: 'hidden', route: 'hidden', rooms: 'hidden' } };
      const a = new Live(el.querySelector('.wa'), opts);
      const b = new Live(el.querySelector('.wb'), Object.assign({}, opts, { graph: 'map', views: { zones: 'hidden', route: 'hidden', rooms: 'hidden', level: 'faint' } }));
      [a, b].forEach(w => w.ready.then(() => w.act('finish')));
      return [a, b];
    },
    anatomy(el) {
      const w = new Live(el.querySelector('.w'), { file: 'anatomy.lvs', seed: 4, speed: 1, hold: 20, skip: 1, code: el.querySelector('pre') });
      w.ready.then(() => {
        const parts = [['part-tags', 0, 0], ['part-layers', 2, 4], ['part-rules', 6, 16], ['part-seq', 18, 99]];
        el.querySelectorAll('pre .ln').forEach(ln => {
          const i = +ln.dataset.line, p = parts.find(([, a, b]) => i >= a && i <= b);
          if (p) ln.classList.add(p[0]);
        });
      });
      return [w];
    },
    apply(el) {
      const box = el.querySelector('.variants');
      const lhs = [['head', '*', '*']], rhs = [['floor', 'head', '*']];
      let a = lhs, b = rhs;
      for (let k = 0; k < 4; k++) {
        const p = document.createElement('div'); p.className = 'pair';
        p.append(patternEl(a, {}), Object.assign(document.createElement('span'), { className: 'arrow', textContent: '⇒' }), patternEl(b, {}));
        box.appendChild(p);
        a = rot(a); b = rot(b);
      }
      return [new Live(el.querySelector('.w'), { file: 'anatomy.lvs', seed: 4, hold: 0, skip: 2, transform: t => t.replace('resize(32, 20)', 'resize(16, 10)'), code: el.querySelector('pre'), codeRange: [11, 13] })];
    },
    modes(el) {
      const ws = [];
      el.querySelectorAll('[data-mode]').forEach(h => {
        const m = h.dataset.mode;
        ws.push(new Live(h, { file: 'modes.lvs', seed: 7, skip: 2, hold: 30, speed: 1, compact: true, caption: m + ' spread',
          transform: s => s.replace('{{MODE}}', m) }));
      });
      el.querySelector('.playall').addEventListener('click', () => ws.forEach(w => w.act('reset') || w.play()));
      return ws;
    },
    grids(el) {
      return [new Live(el.querySelector('.w'), { file: 'grids.lvs', seed: 3, hold: 25, speed: 1, skip: 2, code: el.querySelector('pre'),
        views: { zones: 'border' } })];
    },
    graph(el) {
      return [new Live(el.querySelector('.w'), { file: 'rooms.lvs', entry: 'layout', seed: 3, hold: 20, speed: 1, skip: 4, graph: 'map',
        code: el.querySelector('pre'), codeRange: [[5, 11], [17, 24], [46, 54]], views: { zones: 'hidden', rooms: 'hidden', route: 'hidden' } })];
    },
    graphrules(el) {
      return [new Live(el.querySelector('.w'), { file: 'rooms.lvs', entry: 'main', seed: 3, hold: 40, speed: 1, skip: 7, graph: 'map', graphColor: 'rooms',
        code: el.querySelector('pre'), codeRange: [[26, 40], [56, 61]], views: { zones: 'hidden', route: 'hidden', rooms: 'inset' } })];
    },
    ops(el) {
      const ws = [];
      el.querySelectorAll('[data-op]').forEach(h => {
        const o = JSON.parse(h.dataset.op);
        ws.push(new Live(h, Object.assign({ seed: 5, compact: true }, o)));
      });
      ws.forEach(w => w.ready.then(() => w.act('finish')));
      el.querySelector('.reseedall').addEventListener('click', () => {
        const s = ws[0].seed * 7 % 997 + 3;
        ws.forEach(w => { w.seed = s; w.begin(); w.act('finish'); });
      });
      return ws;
    },
    routing(el) {
      const a = new Live(el.querySelector('.wa'), { file: 'sample:tutorial/(new) paths.lvs', seed: 42, hold: 30, speed: 4, skip: 2,
        views: {} });
      const b = new Live(el.querySelector('.wb'), { file: 'rooms.lvs', seed: 3, hold: 30, skip: 11, graph: 'map', graphColor: 'rooms',
        views: { zones: 'hidden', rooms: 'inset', route: 'shape' } });
      return [a, b];
    },
    // slide 3: the 3D stack (idea3d.js, a module, loaded on first show)
    idea(el) {
      const host = el.querySelector('.i3host'), ideas = [...el.querySelectorAll('.idea')];
      // which of the three ideas each statement of demos/idea.lvs illustrates
      const LIT = { 0: ['stack'], 1: ['stack'], 2: ['stack', 'rule'], 3: ['stack'], 4: ['graph', 'rule'] };
      const proxy = { o: { autoplay: true }, w: null, queued: [],
        call(f, ...a) { if (this.w) return this.w[f](...a); this.queued.push([f, a]); },
        draw() { this.call('draw'); }, play() { this.call('play'); }, pause() { this.call('pause'); }, act(a) { this.call('act', a); } };
      import('./idea3d.js').then(({ Idea3D }) => {
        proxy.w = new Idea3D(host, {
          file: 'idea.lvs', seed: 3, code: el.querySelector('pre'), codeRange: [[10, 28]],
          pace: { 1: { dur: 1.4 }, 2: { dur: 0.05, fx: 0.5 }, 3: { batch: 10 }, 4: { dur: 2.2, writeAt: 1.15, graph: true } },
          onStatement: i => ideas.forEach(d => d.classList.toggle('on', i < 0 || (LIT[i] || []).includes(d.dataset.k)))
        }, { loadRuntime, demo, parseMeta, renderCode, hlLine, esc, cellText, placeTip, pixelScale });
        proxy.w.ready.then(() => { proxy.queued.forEach(([f, a]) => f !== 'play' && proxy.w[f](...a)); if (!proxy.w.visible()) proxy.w.pause(); });
      }).catch(e => { host.textContent = '3D view failed to load: ' + e.message; });
      return [proxy];
    },
    question(el) {
      return [new Live(el.querySelector('.w'), { file: 'question.lvs', seed: 11, speed: 3, hold: 10, autoplay: true, loop: true, compact: true, bare: true,
        views: { mask: 'hidden' }, colors: { W: '#1f4a3e', R: '#f5dd7e', F: '#3fc46e', G: '#ffffff' } })];
    },
    full(el) {
      return [new Live(el.querySelector('.w'), { file: 'sample:games/roguelike/roguelike.lvs', seed: 42, speed: 5, hold: 10, skip: 2, code: el.querySelector('pre'), codeRange: seqRange('main') })];
    }
  };

  // ---------- deck ----------
  const stage = document.getElementById('stage');
  const slides = [...document.querySelectorAll('.slide')];
  const notes = document.getElementById('notes');
  let cur = 0;
  function fit() {
    const s = Math.min(innerWidth / 1920, innerHeight / 1080);
    stage.style.transform = 'translate(-50%, -50%) scale(' + s + ')';
    Object.values(widgets).flat().forEach(w => w.draw());
  }
  function show(i) {
    i = Math.max(0, Math.min(slides.length - 1, i));
    (widgets[cur] || []).forEach(w => w.pause());
    slides[cur].classList.remove('active');
    cur = i;
    const el = slides[cur];
    el.classList.add('active');
    if (!widgets[cur] && SETUP[el.dataset.setup]) widgets[cur] = SETUP[el.dataset.setup](el);
    else (widgets[cur] || []).forEach(w => { w.draw(); if (w.o.autoplay) w.play(); });
    const n = el.querySelector('aside.notes');
    notes.textContent = (cur + 1) + ' / ' + slides.length + (n ? '\n' + n.textContent.trim() : '');
    document.getElementById('progress').style.width = ((cur + 1) / slides.length * 100) + '%';
    const pg = el.querySelector('.pg'); if (pg) pg.textContent = (cur + 1) + ' / ' + slides.length;
    history.replaceState(null, '', '#' + (cur + 1));
  }
  slides.forEach((s, k) => {
    if (!s.querySelector('.footer') && k > 0) s.insertAdjacentHTML('beforeend', '<div class="footer"><span class="brand">LevelScript</span>' +
      '<span class="right"><img src="../img/delft.svg" alt="TU Delft"><img src="../img/buas.svg" alt="BUas"><span class="pg"></span></span></div>');
  });
  document.addEventListener('keydown', e => {
    if (e.metaKey || e.ctrlKey || e.altKey) return;
    const w = (widgets[cur] || [])[0];
    switch (e.key) {
      case 'ArrowRight': case 'PageDown': show(cur + 1); break;
      case 'ArrowLeft': case 'PageUp': show(cur - 1); break;
      case 'Home': show(0); break;
      case 'End': show(slides.length - 1); break;
      case ' ': (widgets[cur] || []).forEach(x => x.act('play')); break;
      case '.': w && w.act('step'); break;
      case 'n': w && w.act('next'); break;
      case 'f': (widgets[cur] || []).forEach(x => x.act('finish')); break;
      case 'r': w && w.act('reseed'); break;
      case 'g': (widgets[cur] || []).forEach(x => { x.showGraph = !x.showGraph; x.draw(); }); break;
      case 'v': if (slides[cur].dataset.setup === 'idea') w.act('view'); break;
      case 'h': notes.classList.toggle('show'); break;
      default: return;
    }
    e.preventDefault();
  });
  addEventListener('resize', fit);
  fit();
  show(Math.max(0, (parseInt(location.hash.slice(1), 10) || 1) - 1));
  window.LsTalk = { Live, widgets, show };
})();
