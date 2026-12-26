// LevelScript run views, shared by the site's widgets (js/main.js) and the talk deck (talk/talk.js):
// colours, the views of spec B.8 (and three tool extras), tiles, the graph overlay, layer chips,
// the legend, the cell inspector, the status line, and @speed/@hold playback. A host makes a View
// for its canvas, hands it the compiler's inspection of the program, and renders run states into it;
// the host keeps its own controls. window.LsView.
// The 3D view (js/ls-3d.js, three.js) is a module of its own, imported the first time a widget's
// 3D chip is switched on, so pages that never use it load none of it.
(function () {
  'use strict';

  const esc = s => String(s).replace(/&/g, '&amp;').replace(/</g, '&lt;').replace(/>/g, '&gt;');
  const lightTheme = () => document.documentElement.dataset.theme === 'light';

  // ---------- colours ----------
  // Tag values are coloured by name (their @name if they have one), so a name looks the same in
  // every file; values without a colour here get a palette slot, never one another value of
  // their tagset has.
  const NAMED = {
    wall: '#26413a', rock: '#3b4a45', floor: '#cfdca4', sentinel: '#f5dd7e', seed: '#ffb86b',
    ocean: '#1d4f7c', coast: '#e8d9a0', land: '#58b368', highland: '#8a7a56', peak: '#f2f4f5',
    water: '#2f7fc2', grass: '#58b368', lava: '#f0622d', open: '#cfdca4',
    player: '#ffffff', chest: '#f5b83d', heart: '#ef476f', potion: '#7b5cff', sword: '#c9d1d6',
    shield: '#4aa3df', skeleton_knife: '#e8e4d0', skeleton_axe: '#d8cfa8', skull: '#e0e0e0',
    necromancer: '#b44bd1', door: '#c98a3c', exit: '#4e9fff', road: '#b8a37a', start: '#3fe0a5',
    dead_end: '#ef476f', guard: '#f5b83d', hub: '#4aa3df', room: '#7fb8a6', hall: '#cfdca4',
    head: '#ffd166', trail: '#3fc46e', gold: '#f5c542', plain: '#9db88c',
    goblin: '#6ab04c', troll: '#8e6e53', dragon: '#e55039',
    // from the talk deck
    forest: '#2f7d47', hill: '#8a7a56', boss: '#f25c54', reward: '#f5c542', challenge: '#c77dff',
    shop: '#3fd0d0', secret: '#c77dff',
    spawn: '#3fe0a5', enemy: '#f25c54', item: '#f5c542', decoration: '#b5835a', vegetation: '#58b368',
    grave: '#e8e8e8', site: '#ff5c8a', crit: '#7b2cff', W: '#26413a', F: '#cfdca4', D: '#c98a3c'
  };
  // Light theme: the dark terrain (walls, rock, empty cells) is lifted so the map does not sit
  // as a dark slab on a light page. Everything else keeps its colour.
  const NAMED_LIGHT = { wall: '#8aa298', rock: '#97a39e', W: '#8aa298' };
  const named = n => (lightTheme() && NAMED_LIGHT[n]) || NAMED[n];
  const EMPTY = { dark: '#15231f', light: '#dfe7e2' };
  // Picked to stay apart from each other and from the greens of the named terrain; only one is green.
  const PALETTE = ['#4e9fff', '#ff8c42', '#c77dff', '#ffd23f', '#ff5c8a', '#3fd0d0',
                   '#a3e048', '#b5835a', '#f25c54', '#8c9eff', '#ff9ff3', '#e8e8e8'];
  const paletteAt = i => PALETTE[((i % PALETTE.length) + PALETTE.length) % PALETTE.length];
  function strHash(s) { let h = 0; for (let i = 0; i < s.length; i++) h = (h * 31 + s.charCodeAt(i)) >>> 0; return h; }
  const hashColor = s => paletteAt(strHash(s));
  // a number's colour, as a tag value has one: consecutive ids never share a colour
  const numberColor = n => paletteAt(n);
  function ramp(stops, t) {
    const f = Math.max(0, Math.min(1, t)) * (stops.length - 1);
    const i = Math.min(stops.length - 2, Math.floor(f)), k = f - i;
    return 'rgb(' + stops[i].map((v, j) => Math.round(v + (stops[i + 1][j] - v) * k)).join(',') + ')';
  }
  // the gradients a grid of number is coloured on (spec B.8 @ramp), as the debugger has them;
  // without @ramp the site's default, viridis
  const RAMPS = {
    heat: [[0, 0, 220], [0, 210, 210], [220, 210, 0], [220, 0, 0]],
    grey: [[32, 32, 32], [240, 240, 240]],
    viridis: [[68, 1, 84], [59, 82, 139], [33, 145, 140], [94, 201, 98], [253, 231, 37]],
  };
  const DEFAULT_RAMP = 'viridis';
  // diverge (a tool extra): signed numbers, blue below zero, orange above
  const DIVERGE_NEG = [[16, 42, 38], [33, 110, 170], [120, 200, 255]];
  const DIVERGE_POS = [[16, 42, 38], [220, 120, 50], [255, 220, 120]];
  function toHsl(color) {
    let m = /^hsl\((\d+(?:\.\d+)?)\s+(\d+(?:\.\d+)?)%\s+(\d+(?:\.\d+)?)%\)$/.exec(color);
    if (m) return [+m[1], +m[2], +m[3]];
    m = /^rgb\((\d+),\s*(\d+),\s*(\d+)\)$/.exec(color) || /^#([0-9a-f]{2})([0-9a-f]{2})([0-9a-f]{2})$/i.exec(color);
    if (!m) return null;
    const [r, g, b] = (color[0] === '#' ? m.slice(1).map(x => parseInt(x, 16)) : m.slice(1).map(Number)).map(x => x / 255);
    const max = Math.max(r, g, b), min = Math.min(r, g, b), l = (max + min) / 2, d = max - min;
    if (!d) return [0, 0, l * 100];
    const sat = d / (1 - Math.abs(2 * l - 1));
    const h = max === r ? ((g - b) / d) % 6 : max === g ? (b - r) / d + 2 : (r - g) / d + 4;
    return [(h * 60 + 360) % 360, sat * 100, l * 100];
  }

  // ---------- views ----------
  // spec B.8, then the tool extras: inset (a smaller square), faint (a pale fill), diverge (signed numbers)
  const VIEWS = ['fill', 'shape', 'corner', 'text', 'border', 'tiles', 'hidden'];
  const EXTRA_VIEWS = ['inset', 'faint', 'diverge'];
  const TEXT_MIN_CELL = 12;   // CSS px: below this a text view is left out (spec B.8)
  const SHAPES = ['circle', 'square', 'diamond', 'triangle', 'ring', 'cross'];
  // squares first, then the marks, then the border lines (spec B.8)
  const RANK = { fill: 0, tiles: 0, inset: 0, faint: 0, diverge: 0, corner: 1, shape: 1, text: 1, border: 2 };
  const isEmpty = (layer, cell) => layer.isNumber ? cell === null : cell.length === 0;

  // A marker of radius r at (cx, cy), filled with the current fillStyle; k: device px per CSS px
  function drawShape(g, shape, cx, cy, r, k) {
    g.beginPath();
    if (shape === 'square') g.rect(cx - r * 0.85, cy - r * 0.85, r * 1.7, r * 1.7);
    else if (shape === 'diamond') { g.moveTo(cx, cy - r); g.lineTo(cx + r, cy); g.lineTo(cx, cy + r); g.lineTo(cx - r, cy); }
    else if (shape === 'triangle') { g.moveTo(cx, cy - r); g.lineTo(cx + r, cy + r * 0.8); g.lineTo(cx - r, cy + r * 0.8); }
    else if (shape === 'cross') {
      const t = r * 0.38;
      [[-t, -r], [t, -r], [t, -t], [r, -t], [r, t], [t, t], [t, r], [-t, r], [-t, t], [-r, t], [-r, -t], [-t, -t]]
        .forEach(([dx, dy], i) => (i ? g.lineTo : g.moveTo).call(g, cx + dx, cy + dy));
    } else g.arc(cx, cy, shape === 'ring' ? r * 0.75 : r, 0, Math.PI * 2);
    g.closePath();
    if (shape === 'ring') {
      const fill = g.fillStyle;
      g.lineWidth = Math.max(1.5 * k, r * 0.45); g.strokeStyle = 'rgba(0,0,0,0.55)'; g.stroke();
      g.lineWidth = Math.max(k, r * 0.3); g.strokeStyle = fill; g.stroke();
      return;
    }
    g.fill();
    g.lineWidth = k; g.strokeStyle = 'rgba(0,0,0,0.55)'; g.stroke();
  }

  // ---------- pixels ----------
  // device pixels per CSS pixel of `el`: any CSS scale on the way up (the deck's stage) times devicePixelRatio
  const cssScale = el => el.offsetWidth ? el.getBoundingClientRect().width / el.offsetWidth : 1;
  const pixelScale = el => Math.min(4, (window.devicePixelRatio || 1) * cssScale(el));
  // the tip next to the pointer, on the side with room, inside the tip's positioned parent
  function placeTip(tip, e) {
    const host = tip.offsetParent; if (!host) return;
    const r = host.getBoundingClientRect(), s = cssScale(host);
    const x = (e.clientX - r.left) / s, y = (e.clientY - r.top) / s, w = host.offsetWidth, h = host.offsetHeight;
    tip.style.left = x < w / 2 ? x + 14 + 'px' : '';
    tip.style.right = x < w / 2 ? '' : w - x + 14 + 'px';
    tip.style.top = y < h / 2 ? y + 14 + 'px' : '';
    tip.style.bottom = y < h / 2 ? '' : h - y + 14 + 'px';
  }

  // ---------- modules ----------
  // `use` resolves against the site's sample files: relative to the importing file, else a unique suffix match
  function resolver(from, files) {
    files = files || window.LVS_FILES || {};
    return (path, importer) => {
      const parts = (importer || from).split('/').slice(0, -1).concat(path.split('/'));
      const out = [];
      parts.forEach(p => { if (p === '..') out.pop(); else if (p && p !== '.') out.push(p); });
      const name = out.join('/');
      if (name in files) return { name, source: files[name] };
      // a sample opened in the lab (lab.lvs) still finds the files next to it
      const near = Object.keys(files).filter(k => k.endsWith('/' + name));
      return near.length === 1 ? { name: near[0], source: files[near[0]] } : null;
    };
  }
  // sequence name -> the 0-based source line of each of its top-level statements. The compiler's
  // outline has no statements, so this reads the text: a statement starts a line at depth 1 that
  // does not continue the one before.
  function statementLines(src) {
    const seqs = {};
    let seq = null, depth = 0, cont = false;
    src.split('\n').forEach((raw, i) => {
      const code = raw.replace(/\/\/.*$/, ''), t = code.trim();
      const opens = (code.match(/\{/g) || []).length, closes = (code.match(/\}/g) || []).length;
      if (!seq) {
        const m = code.match(/^\s*sequence\s+(\w+)/);
        if (!m) return;
        seq = seqs[m[1]] = []; depth = opens - closes; cont = false;
        if (depth <= 0) seq = null;
        return;
      }
      if (depth === 1 && t && t !== '}' && !cont) seq.push(i);
      cont = /[,(]\s*$/.test(t) || (depth + opens - closes > 1 && depth === 1) || (cont && depth + opens - closes > 1);
      depth += opens - closes;
      if (depth <= 0) seq = null;
    });
    return seqs;
  }

  // ---------- tilesets (spec B.8) ----------
  // The site's tilesets (window.LVS_TILESETS, from tools/build_site_data.py). A program only names
  // one, with @tileset; which image draws under that name is the viewer's pick, kept in this
  // browser, else the site's tileset of the same name (any case).
  const TILESETS = window.LVS_TILESETS || [];
  const TILE_BASE = (() => {   // docs/, where the tile paths start: the folder above this script's
    try { return new URL('../', document.currentScript.src); } catch (e) { return new URL('./', location.href); }
  })();
  const TILE_PICKS = 'lvs.tilesets.v1';
  // js/ls-3d.js, next to this script; imported once, on demand
  const LS3D_URL = (() => { try { return new URL('ls-3d.js', document.currentScript.src).href; } catch (e) { return new URL('js/ls-3d.js', location.href).href; } })();
  let ls3d = null;
  const load3D = () => ls3d || (ls3d = import(LS3D_URL).catch(e => { ls3d = null; throw e; }));
  const hasWebGL = () => { try { const c = document.createElement('canvas'); return !!(window.WebGLRenderingContext && (c.getContext('webgl2') || c.getContext('webgl'))); } catch (e) { return false; } };
  const tilePicks = (() => { try { return JSON.parse(window.localStorage.getItem(TILE_PICKS)) || {}; } catch (e) { return {}; } })();
  function tilesetFor(name) {
    if (!name) return null;
    const want = (tilePicks[name] || name).toLowerCase();
    return TILESETS.find(t => t.name.toLowerCase() === want) || null;
  }
  function pickTileset(name, site) {
    tilePicks[name] = site;
    try { window.localStorage.setItem(TILE_PICKS, JSON.stringify(tilePicks)); } catch (e) { /* kept for this page */ }
  }
  // tileset -> its image once loaded, else null (and starts loading it; the views redraw then)
  const sheets = {};
  function sheetOf(t) {
    let img = sheets[t.file];
    if (!img) {
      img = sheets[t.file] = new Image();
      img.onload = () => document.dispatchEvent(new Event('ls-tilesload'));
      img.src = new URL(t.file, TILE_BASE).href;
    }
    return img.complete && img.naturalWidth ? img : null;
  }

  // ---------- playback (spec B.5, B.6) ----------
  // The playback clock that @hold counts in: ticks per second.
  const PLAY_FPS = 30;
  // Plays a run: o.step() -> the next state (run_play_step), o.render(state), o.pace(state) and
  // o.hold(state) from the view, o.done() at the end. Steps per tick accelerate so long runs still
  // finish in a few seconds, unless the statement's @speed sets the pace (0: all of it at once;
  // -N: one step every N ticks). A finished statement's @hold keeps its result for that many
  // ticks first; neither wait counts toward the speed-up.
  function player(o) {
    let timer = null;
    const p = {
      get playing() { return !!timer; },
      play(last) {
        if (timer) return;
        // Steps are counted in ticks of the PLAY_FPS clock, not in rendered frames, so playback runs
        // at the same pace on a 60 Hz projector and a 120 Hz laptop. budget: the steps owed so far.
        let t0 = performance.now(), tPrev = t0, budget = 1, holdUntil = 0, cur = last;
        const frame = () => {
          const now = performance.now();
          if (now < holdUntil) { tPrev = now; timer = requestAnimationFrame(frame); return; }
          const dt = Math.min((now - tPrev) * PLAY_FPS / 1000, 4);   // capped, so a stalled tab doesn't burst
          tPrev = now;
          let hold = 0;
          const pace = cur ? o.pace(cur) : undefined;
          const perTick = pace !== undefined ? (pace < 0 ? 0 : pace || Infinity)
            : 1 + Math.floor(Math.pow(Math.max(0, now - t0) / 700, 2.2));
          let n;
          if (pace < 0) n = 1;                   // one step, then the wait below
          else if (perTick === Infinity) n = Infinity;
          else { budget += perTick * dt; n = Math.floor(budget); budget -= n; }
          if (n < 1) { timer = requestAnimationFrame(frame); return; }
          const at = JSON.stringify(cur && cur.stack), f0 = performance.now();
          let state, i = 0;
          for (; i < n; i++) {
            state = o.step();
            if (state.atStatementBegin && (hold = o.hold(state)) > 0) break;
            if (state.done || performance.now() - f0 > 50) break;   // keep the page live
            if (pace !== undefined && JSON.stringify(state.stack) !== at) break;   // a new statement may set its own pace
          }
          if (i < n) budget = 0;   // stopped early: the rest isn't owed to the next statement
          cur = state;
          o.render(state);
          if (state.done) { timer = null; o.done && o.done(); return; }
          // the wait after this step: its statement's hold, then a slow @speed's ticks (a begin shows nothing new)
          const slow = state.atStatementBegin ? undefined : o.pace(state);
          const ticks = hold + (slow < 0 ? -slow : 0);
          if (ticks > 0) {
            // from the end of the last wait, if this frame is that wait's first, so waits don't drift by a frame each
            const ms = ticks * 1000 / PLAY_FPS, tNow = performance.now();
            holdUntil = (tNow - holdUntil < 1000 / PLAY_FPS ? holdUntil : tNow) + ms; t0 += ms;
          }
          timer = requestAnimationFrame(frame);
        };
        timer = requestAnimationFrame(frame);
      },
      stop() { if (timer) cancelAnimationFrame(timer); timer = null; }
    };
    return p;
  }

  // ---------- the view ----------
  // o: canvas, and optionally tip, chips, legend, status (elements the view fills);
  //    views {layer: view}  the host's starting views, over @view (the deck's slides)
  //    colors {value: css}  colours over every default (the deck's last slide)
  //    graphs {name: {show, color, alpha, prisms}}  the overlay per graph layer: shown, the tag
  //                         layer its nodes take their colour from, its opacity, its regions marked
  //                         (a chip toggles `show`); a graph the host leaves out starts from its @view
  //    preview 'flat'|'stack'  the host's starting view, over @preview (spec B.11)
  //    graphOf(name)        the graph layer's extraction at the current state (run_graph)
  //    bare                 no background, no grid lines: empty cells show what is behind
  //    declared             draw strictly in declaration order, not squares-marks-borders
  //    extras (default true) offer inset, faint and diverge in the chip menus
  class View {
    constructor(o) {
      this.o = Object.assign({ views: {}, colors: {}, graphs: {}, extras: true }, o);
      this.canvas = o.canvas;
      this.userViews = {};   // what the chips switched: layer -> view, until the layer's @view changes
      this.hostGraphs = new Set(Object.keys(this.o.graphs));   // graphs the host set, over @view
      this.rampRange = {};   // number layer -> { lo, hi } seen so far in this run
      this.last = null; this.ms = undefined; this.geom = null; this.hoverAt = null;
      this.setInspection(null);
      const redraw = () => { if (this.last) this.render(this.last, this.ms); };
      document.addEventListener('ls-themechange', redraw);
      document.addEventListener('ls-tilesload', redraw);
      // the box changes when a page or slide first lays out, the legend wraps, or the window
      // resizes: redraw then, or the old bitmap is stretched to the new box
      if (window.ResizeObserver) new ResizeObserver(() => {
        const c = this.canvas, k = pixelScale(c);
        if (c.clientWidth && (c.width !== Math.round(c.clientWidth * k) || c.height !== Math.round(c.clientHeight * k))) redraw();
      }).observe(this.canvas);
      this.canvas.addEventListener('mousemove', e => {
        this.hoverAt = this.cellAt(e);
        this.showTip();
        if (this.o.tip) placeTip(this.o.tip, e);
      });
      this.canvas.addEventListener('mouseleave', () => { this.hoverAt = null; this.showTip(); });
    }

    // insp: the compiler's inspect_json for the program, or null. sources: {module name: text}
    // for the status line's statement code (the root and the modules it uses)
    setInspection(insp, sources) {
      this.insp = insp;
      const dirs = (insp && insp.directives) || [];
      const prevViews = this.dirViews || {}, prevPreview = this.dirPreview;
      this.speeds = {}; this.holds = {}; this.dirColors = {}; this.colorKey = {};
      this.dirViews = {}; this.tilesets = {}; this.dirRamps = {}; this.dirPreview = '';
      dirs.forEach(d => {
        const t = d.target;
        // a value's @name, per tagset: two tagsets may both have a D, one a door, one a decoration
        if (d.key === 'name') (this.colorKey[t.owner] || (this.colorKey[t.owner] = {}))[t.name] = d.value;
        if (d.key === 'color') (this.dirColors[t.owner] || (this.dirColors[t.owner] = {}))[t.name] = d.value;
        if (d.key === 'speed') this.speeds[t.owner + '#' + t.index] = +d.value;
        if (d.key === 'hold') this.holds[t.owner + '#' + t.index] = +d.value;
        if (d.key === 'view') this.dirViews[t.name] = d.value;
        if (d.key === 'tileset') this.tilesets[t.name] = d.value;
        if (d.key === 'ramp') this.dirRamps[t.name] = d.value;
        if (d.key === 'preview') this.dirPreview = d.value;
      });
      Object.keys(this.userViews).forEach(n => { if (this.dirViews[n] !== prevViews[n]) delete this.userViews[n]; });
      this.valueIndex = {}; this.layerTag = {}; this.slots = {}; this.tagValues = {};
      const sym = (insp && insp.symbols) || {};
      (sym.tags || []).forEach(t => {
        this.tagValues[t.name] = t.values.map(v => v.name);
        const taken = new Set();
        this.slots[t.name] = {};
        t.values.forEach(v => {
          const key = (this.colorKey[t.name] || {})[v.name] || v.name;
          if (NAMED[key]) return;
          let slot = strHash(key) % PALETTE.length;
          for (let i = 0; i < PALETTE.length && taken.has(slot); i++) slot = (slot + 1) % PALETTE.length;
          taken.add(slot);
          this.slots[t.name][v.name] = slot;
        });
      });
      (sym.layers || []).forEach(l => {
        if (!this.tagValues[l.type]) return;
        this.layerTag[l.name] = l.type;
        this.valueIndex[l.name] = {};
        this.tagValues[l.type].forEach((v, i) => { this.valueIndex[l.name][v] = i; });
      });
      this.graphNames = (sym.graphs || []).map(g => g.name);
      // a graph starts from its @view (spec B.10): hidden unless it asks; the chips' choice holds
      // until the @view changes
      this.graphNames.forEach(n => {
        if (this.hostGraphs.has(n) || (this.o.graphs[n] && this.dirViews[n] === prevViews[n])) return;
        const v = this.dirViews[n];
        this.o.graphs[n] = { show: v === 'nodes' || v === 'regions', prisms: v === 'regions', wanted: v !== 'hidden' };
      });
      // the starting view (spec B.11): the host's, else @preview; the 3D chip's choice holds until
      // @preview changes
      if (insp && this.dirPreview !== prevPreview) {
        const stack = (this.o.preview || this.dirPreview) === 'stack';
        if (stack !== !!this.want3D && (!stack || (this.o.allow3d !== false && hasWebGL()))) this.set3D(stack);
      }
      this.stmts = {};
      Object.values(sources || {}).forEach(src => {
        const lines = src.split('\n');
        Object.entries(statementLines(src)).forEach(([seq, at]) => { this.stmts[seq] = at.map(i => lines[i].trim().replace(/\s*\/\/.*$/, '')); });
      });
      this.chipsKey = '';
    }
    // a new run: number ramps start over
    resetRun() { this.rampRange = {}; }

    // ---- looks ----
    canTile(layer) { return layer.isNumber && !!this.tilesets[layer.name]; }
    // the starting view: the host's, else @view, else fill for the first layer and shape for the rest
    baseView(layer, i) {
      let v = this.o.views[layer.name] || this.dirViews[layer.name] || (layer.isNumber || i === 0 ? 'fill' : 'shape');
      if (v === 'ramp') v = 'fill';   // the view before @ramp: a number grid is on its gradient in every view
      if (v === 'diverge' && !layer.isNumber) v = 'fill';
      if (v === 'tiles' && !this.canTile(layer)) v = 'fill';
      return v;
    }
    view(layer, i) { return this.userViews[layer.name] || this.baseView(layer, i); }
    // @color, else the NAMED colour of its @name or name, else its palette slot
    tagColor(tagset, name) {
      if (this.o.colors[name]) return this.o.colors[name];
      const given = (this.dirColors[tagset] || {})[name];
      if (given) return given;
      const key = (this.colorKey[tagset] || {})[name] || name;
      const slot = (this.slots[tagset] || {})[name];
      return named(key) || (slot !== undefined ? paletteAt(slot) : hashColor(key));
    }
    // a number grid's gradient (spec B.8): its @ramp, else the default; null for @ramp=none or a
    // name the site does not know, a colour per value
    rampOf(layer) {
      if (!layer.isNumber) return null;
      const name = (this.o.ramps || {})[layer.name] || this.dirRamps[layer.name] || DEFAULT_RAMP;
      return RAMPS[name.toLowerCase()] || null;
    }
    // where a value sits on its gradient: from the lowest value the grid has held in this run to the highest
    rampT(layer, cell) {
      const r = this.rampRange[layer.name] || { lo: 0, hi: 0 };
      return r.hi > r.lo ? (cell - r.lo) / (r.hi - r.lo) : 0.5;
    }
    color(layer, cell) {
      if (!layer.isNumber) return this.tagColor(this.layerTag[layer.name], cell[0]);
      const stops = this.rampOf(layer);
      return stops ? ramp(stops, this.rampT(layer, cell)) : numberColor(cell);
    }
    // a cell's colour as its view draws it: diverge by the run's range, everything else color()
    viewColor(layer, view, cell) {
      const r = this.rampRange[layer.name] || { lo: 0, hi: 0 };
      if (view === 'diverge' && layer.isNumber) {
        const m = Math.max(1, Math.max(-r.lo, r.hi));
        return cell < 0 ? ramp(DIVERGE_NEG, -cell / m) : ramp(DIVERGE_POS, cell / m);
      }
      return this.color(layer, cell);
    }
    shape(layer, cell) {
      const at = layer.isNumber ? cell : (this.valueIndex[layer.name] || {})[cell[0]] ?? strHash(cell[0]);
      return SHAPES[((at % SHAPES.length) + SHAPES.length) % SHAPES.length];
    }
    tiles(layer) {
      const t = tilesetFor(this.tilesets[layer.name]), img = t && sheetOf(t);
      return img ? { img, w: t.tile_w, h: t.tile_h, cell: t.cell || 0, x: t.x || 0, y: t.y || 0 } : null;
    }
    widenRanges(lvl) {
      lvl.layers.forEach(l => {
        if (!l.isNumber) return;
        const r = this.rampRange[l.name] || (this.rampRange[l.name] = { lo: Infinity, hi: -Infinity });
        l.cells.forEach(c => { if (c !== null) { if (c < r.lo) r.lo = c; if (c > r.hi) r.hi = c; } });
      });
    }

    // ---- pacing ----
    // the @speed at a state: the innermost statement on its stack with one. undefined: none
    paceOf(state) {
      let pace;
      (state.stack || []).forEach(f => { const p = this.speeds[f.sequence + '#' + f.index]; if (p !== undefined) pace = p; });
      return pace;
    }
    // the @hold at a statement's begin: the largest of the statements that finished since the last begin
    holdOf(state) { return (state.finished || []).reduce((h, f) => Math.max(h, this.holds[f.sequence + '#' + f.index] || 0), 0); }

    // ---- status: "statement 3 / 8 · bsp(into=zones) · 24×16", and the run time once done ----
    statusText(state, ms) {
      const lvl = state.level || {}, stack = state.stack || [];
      const top = stack[stack.length - 1], code = top && !state.done ? (this.stmts[top.sequence] || [])[top.index] : '';
      return (state.done ? 'done' : 'statement ' + Math.min(state.statementIndex + 1, state.statementCount) + ' / ' + state.statementCount) +
        (code ? ' · ' + code : '') + (lvl.width ? ' · ' + lvl.width + '×' + lvl.height : '') +
        (state.done && ms !== undefined ? ' · ' + (ms < 1 ? '< 1 ms' : Math.round(ms) + ' ms') : '');
    }
    setStatus(text, bad) {
      const s = this.o.status; if (!s) return;
      s.textContent = text; s.title = text; s.classList.toggle('bad', !!bad);
    }

    // ---- render a run state: chips and legend first (they take room), then the canvas ----
    render(state, ms) {
      this.last = state; this.ms = ms; this.graphCache = {};
      if (!state || !state.level) return;
      const lvl = state.level;
      this.widenRanges(lvl);
      this.buildChips(lvl);
      this.drawLegend(lvl);
      if (this.s3) this.s3.show(state, this.o.show3d);
      else { this.draw(state); this.buildChips(lvl); }   // the text-too-small hint depends on the cell size just drawn
      this.showTip();
      this.setStatus(this.statusText(state, ms));
    }
    graph(name) {
      if (!this.o.graphOf) return null;
      if (!(name in this.graphCache)) { try { this.graphCache[name] = this.o.graphOf(name); } catch (e) { this.graphCache[name] = null; } }
      return this.graphCache[name];
    }

    draw(state) {
      const c = this.canvas, k = pixelScale(c);
      const W = Math.round(c.clientWidth * k), H = Math.round(c.clientHeight * k);
      if (W && H && (c.width !== W || c.height !== H)) { c.width = W; c.height = H; }
      const g = c.getContext('2d');
      g.clearRect(0, 0, c.width, c.height);
      const lvl = state.level, w = lvl.width, h = lvl.height;
      if (!w || !h) { this.geom = null; return; }
      const cs = Math.max(2, Math.floor(Math.min(c.width / w, c.height / h)));
      const ox = Math.floor((c.width - w * cs) / 2), oy = Math.floor((c.height - h * cs) / 2);
      this.geom = { cs, ox, oy, w, h, k };
      if (!this.o.bare) { g.fillStyle = lightTheme() ? EMPTY.light : EMPTY.dark; g.fillRect(ox, oy, w * cs, h * cs); }
      const order = lvl.layers.map((layer, li) => ({ layer, view: this.view(layer, li), li }))
        .filter(e => e.view !== 'hidden')
        .sort((a, b) => (this.o.declared ? 0 : RANK[a.view] - RANK[b.view]) || a.li - b.li);
      let corners = 0;
      order.forEach(({ layer, view }) => {
        const at = (x, y) => layer.cells[y * w + x];
        if (view === 'border') {
          const key = cell => layer.isNumber ? String(cell) : cell.join('|');
          g.strokeStyle = lightTheme() ? 'rgba(10,30,22,0.85)' : 'rgba(245,250,240,0.9)';
          g.lineWidth = Math.max(k, Math.round(cs / 6));
          g.beginPath();
          for (let y = 0; y < h; y++) for (let x = 0; x < w; x++) {
            const kk = key(at(x, y));
            if (x + 1 < w && key(at(x + 1, y)) !== kk) { g.moveTo(ox + (x + 1) * cs, oy + y * cs); g.lineTo(ox + (x + 1) * cs, oy + (y + 1) * cs); }
            if (y + 1 < h && key(at(x, y + 1)) !== kk) { g.moveTo(ox + x * cs, oy + (y + 1) * cs); g.lineTo(ox + (x + 1) * cs, oy + (y + 1) * cs); }
          }
          g.stroke();
          return;
        }
        if (view === 'text') {
          if (cs / k < TEXT_MIN_CELL) return;
          // as large as fits: up to 3/4 of the cell, smaller for longer text down to MIN_PX, and
          // cut to what fits at MIN_PX. A monospace character is about 0.6 of the font size wide.
          const MIN_PX = 9 * k, room = cs * 0.92, maxChars = Math.max(1, Math.floor(room / (MIN_PX * 0.6)));
          g.textAlign = 'center'; g.textBaseline = 'middle'; g.lineJoin = 'round';
          for (let y = 0; y < h; y++) for (let x = 0; x < w; x++) {
            const cell = at(x, y); if (isEmpty(layer, cell)) continue;
            const t = (layer.isNumber ? String(cell) : cell[0]).slice(0, maxChars);
            const px = Math.max(MIN_PX, Math.floor(Math.min(cs * 0.75, room / (t.length * 0.6))));
            const color = this.color(layer, cell), hsl = toHsl(color);
            g.font = '700 ' + px + 'px ui-monospace, monospace';
            g.lineWidth = Math.max(2 * k, px / 5);
            // the value's colour, outlined in black, or in white for the dark colours
            g.strokeStyle = hsl && hsl[2] < 40 ? 'rgba(255,255,255,0.85)' : 'rgba(0,0,0,0.8)';
            g.strokeText(t, ox + x * cs + cs / 2, oy + y * cs + cs / 2 + 0.5 * k);
            g.fillStyle = color;
            g.fillText(t, ox + x * cs + cs / 2, oy + y * cs + cs / 2 + 0.5 * k);
          }
          return;
        }
        const slot = view === 'corner' ? corners++ % 4 : 0;   // TL, TR, BR, BL
        const r = Math.max(1.5 * k, cs * 0.36), leg = cs * 0.5;
        // tiles: the value is the tile's index, row by row from the top left, as in the debugger;
        // a negative value or one past the sheet draws nothing; fill until the image is in
        const ts = view === 'tiles' ? this.tiles(layer) : null;
        // counted from the tileset's origin (x, y), the top-left of tile 0 in the image
        const perRow = ts ? Math.floor((ts.img.naturalWidth - ts.x) / ts.w) : 0, count = ts ? perRow * Math.floor((ts.img.naturalHeight - ts.y) / ts.h) : 0;
        // a tile larger than the cell (the tileset's `cell`, in sheet pixels) keeps the sheet's
        // scale, bottom-centred on its cell, over the cells above and beside it; clipped to the grid
        const dw = ts && ts.cell ? cs * ts.w / ts.cell : cs, dh = ts && ts.cell ? cs * ts.h / ts.cell : cs;
        g.imageSmoothingEnabled = !ts;
        if (ts && ts.cell) { g.save(); g.beginPath(); g.rect(ox, oy, w * cs, h * cs); g.clip(); }
        for (let y = 0; y < h; y++) for (let x = 0; x < w; x++) {
          const cell = at(x, y); if (isEmpty(layer, cell)) continue;
          const x0 = ox + x * cs, y0 = oy + y * cs;
          if (ts) { if (cell >= 0 && cell < count) g.drawImage(ts.img, ts.x + (cell % perRow) * ts.w, ts.y + Math.floor(cell / perRow) * ts.h, ts.w, ts.h, x0 + (cs - dw) / 2, y0 + cs - dh, dw, dh); continue; }
          if (view === 'diverge') { g.fillStyle = this.viewColor(layer, view, cell); g.fillRect(x0, y0, cs, cs); continue; }
          g.fillStyle = this.color(layer, cell);
          if (view === 'shape') drawShape(g, this.shape(layer, cell), x0 + cs / 2, y0 + cs / 2, r, k);
          else if (view === 'corner') {
            const cx = slot === 1 || slot === 2 ? x0 + cs : x0, cy = slot >= 2 ? y0 + cs : y0;
            g.beginPath(); g.moveTo(cx, cy); g.lineTo(cx + (cx === x0 ? leg : -leg), cy); g.lineTo(cx, cy + (cy === y0 ? leg : -leg)); g.closePath(); g.fill();
          } else if (view === 'faint') { g.globalAlpha = 0.28; g.fillRect(x0, y0, cs, cs); g.globalAlpha = 1; }
          else if (view === 'inset') { const p = Math.max(k, cs * 0.22); g.fillRect(x0 + p, y0 + p, cs - 2 * p, cs - 2 * p); }
          else g.fillRect(x0, y0, cs, cs);   // fill, and tiles whose image is not in
        }
        if (ts && ts.cell) g.restore();
        g.imageSmoothingEnabled = true;
      });
      if (cs / k >= 8 && !this.o.bare) {
        g.strokeStyle = 'rgba(0,0,0,0.12)'; g.lineWidth = 1; g.beginPath();
        for (let x = 0; x <= w; x++) { g.moveTo(ox + x * cs + 0.5, oy); g.lineTo(ox + x * cs + 0.5, oy + h * cs); }
        for (let y = 0; y <= h; y++) { g.moveTo(ox, oy + y * cs + 0.5); g.lineTo(ox + w * cs, oy + y * cs + 0.5); }
        g.stroke();
      }
      (this.graphNames || []).forEach(n => { const o = this.o.graphs[n]; if (o && o.show) this.drawGraph(g, n, o); });
      // the cells the last rule application matched / wrote, in colours no tag value uses, over a
      // dark outline so they show on any cell; a finished run shows just the level
      (state.done ? [] : state.highlights || []).forEach(hl => {
        const layer = lvl.layers[hl.layer];
        if (!layer || this.view(layer, hl.layer) === 'hidden') return;
        const x0 = ox + hl.x * cs + k, y0 = oy + hl.y * cs + k, lw = Math.max(2 * k, Math.min(4 * k, cs / 8));
        g.lineWidth = lw + 2 * k; g.strokeStyle = 'rgba(0,0,0,0.7)'; g.strokeRect(x0, y0, cs - 2 * k, cs - 2 * k);
        g.lineWidth = lw; g.strokeStyle = hl.what === 'write' ? '#ff3df2' : '#ffffff'; g.strokeRect(x0, y0, cs - 2 * k, cs - 2 * k);
      });
    }
    // a graph layer over the grid: a node at each region's centre, an edge per adjacency
    drawGraph(g, name, o) {
      const gd = this.graph(name); if (!gd || !gd.nodes) return;
      const { cs, ox, oy, w, k } = this.geom, lvl = this.last.level;
      const sx = new Array(gd.nodes).fill(0), sy = new Array(gd.nodes).fill(0), n = new Array(gd.nodes).fill(0);
      gd.cells.forEach((id, i) => { if (id < 0) return; sx[id] += i % w; sy[id] += Math.floor(i / w); n[id]++; });
      const px = id => ox + (sx[id] / n[id] + 0.5) * cs, py = id => oy + (sy[id] / n[id] + 0.5) * cs;
      const colLayer = o.color && lvl.layers.find(l => l.name === o.color);
      g.save(); g.globalAlpha = o.alpha || 1; g.lineCap = 'round';
      // @view=regions (spec B.10): each node's region tinted under it
      if (o.prisms) {
        g.save(); g.globalAlpha = (o.alpha || 1) * 0.28;
        gd.cells.forEach((id, i) => {
          if (id < 0) return;
          g.fillStyle = paletteAt(id); g.fillRect(ox + (i % w) * cs, oy + Math.floor(i / w) * cs, cs, cs);
        });
        g.restore();
      }
      [[8, 'rgba(0,0,0,0.6)'], [4, '#f5dd7e']].forEach(([lw, col]) => {
        g.lineWidth = lw * k; g.strokeStyle = col; g.beginPath();
        gd.adj.forEach((nb, a) => nb.forEach(b => { if (b > a) { g.moveTo(px(a), py(a)); g.lineTo(px(b), py(b)); } }));
        g.stroke();
      });
      const R = Math.max(9 * k, Math.min(22 * k, cs * 0.75));
      for (let id = 0; id < gd.nodes; id++) {
        let fill = '#e3ece8';
        // the node's value in the colour layer: the first non-empty cell of its region
        if (colLayer) for (let i = 0; i < gd.cells.length; i++) if (gd.cells[i] === id && colLayer.cells[i].length) { fill = this.color(colLayer, colLayer.cells[i]); break; }
        g.beginPath(); g.arc(px(id), py(id), R, 0, 7); g.fillStyle = fill; g.fill();
        g.lineWidth = 3 * k; g.strokeStyle = '#0b1512'; g.stroke();
      }
      g.restore();
    }

    // ---- chips: one per layer (its name shows or hides it, its menu switches the view), one per graph ----
    buildChips(lvl) {
      const box = this.o.chips; if (!box) return;
      const small = this.geom && this.geom.cs / this.geom.k < TEXT_MIN_CELL;
      const key = lvl.layers.map((l, i) => l.name + ':' + l.isNumber + ':' + this.view(l, i) + ':' + ((tilesetFor(this.tilesets[l.name]) || {}).name || '')).join(',') +
        '|' + (this.graphNames || []).map(n => n + ':' + this.o.graphs[n].show + ':' + !!this.o.graphs[n].prisms).join(',') + ':' + small + ':' + !!this.want3D + !!this.s3;
      if (key === this.chipsKey) return;
      this.chipsKey = key;
      box.innerHTML = '';
      const redraw = () => this.render(this.last, this.ms);
      lvl.layers.forEach((layer, i) => {
        const view = this.view(layer, i), c = document.createElement('span');
        c.className = 'chip' + (view === 'hidden' ? '' : ' on');
        if (view === 'text' && small) c.title = 'The cells are too small for text here; hover a cell to read its values';
        else if (view === 'tiles' && !tilesetFor(this.tilesets[layer.name]))
          c.title = 'This site has no tileset named ' + this.tilesets[layer.name] + ': drawn as fill until you pick one';
        const name = document.createElement('span');
        name.textContent = layer.name; name.title = 'Show or hide the layer';
        name.onclick = () => {
          const base = this.baseView(layer, i);
          this.userViews[layer.name] = view !== 'hidden' ? 'hidden' : base !== 'hidden' ? base : layer.isNumber || i === 0 ? 'fill' : 'shape';
          redraw();
        };
        const menu = document.createElement('select');
        menu.className = 'chip-view'; menu.title = 'How the layer is drawn';
        menu.setAttribute('aria-label', 'View of ' + layer.name);
        VIEWS.concat(this.o.extras ? EXTRA_VIEWS : [])
          .filter(v => (v !== 'diverge' || layer.isNumber) && (v !== 'tiles' || this.canTile(layer)))
          .forEach(v => menu.add(new Option(v, v)));
        menu.value = view;
        menu.onchange = () => { this.userViews[layer.name] = menu.value; menu.blur(); redraw(); };
        c.append(name, menu);
        // the site's tileset drawn for this @tileset name; the pick holds for every grid and program that names it
        if (view === 'tiles' && TILESETS.length) {
          const ts = this.tilesets[layer.name], pick = document.createElement('select'), now = tilesetFor(ts);
          pick.className = 'chip-view'; pick.title = 'The tileset drawn for @tileset=' + ts;
          pick.setAttribute('aria-label', 'Tileset for ' + ts);
          if (!now) pick.add(new Option(ts + '?', ''));
          TILESETS.forEach(t => pick.add(new Option(t.name, t.name)));
          pick.value = now ? now.name : '';
          pick.onchange = () => { if (pick.value) { pickTileset(ts, pick.value); pick.blur(); redraw(); } };
          c.appendChild(pick);
        }
        box.appendChild(c);
      });
      (this.graphNames || []).forEach(n => {
        const o = this.o.graphs[n], c = document.createElement('span'), name = document.createElement('span');
        c.className = 'chip graph' + (o.show ? ' on' : '');
        name.textContent = n + ' ⬡'; name.title = 'Show or hide the graph ' + n + ' over the grid';
        name.onclick = () => { o.show = !o.show; redraw(); };
        c.appendChild(name);
        // the graph's nodes alone, or each over its region: tinted flat, a prism in 3D (spec B.10)
        {
          const menu = document.createElement('select');
          menu.className = 'chip-view'; menu.title = 'How the graph is drawn';
          menu.setAttribute('aria-label', 'Graph view of ' + n);
          ['nodes', 'regions'].forEach(v => menu.add(new Option(v, v)));
          menu.value = o.prisms ? 'regions' : 'nodes';
          menu.onchange = () => { o.prisms = menu.value === 'regions'; menu.blur(); redraw(); };
          c.appendChild(menu);
        }
        box.appendChild(c);
      });
      if (this.o.allow3d !== false && hasWebGL()) {
        const c = document.createElement('span'), name = document.createElement('span');
        c.className = 'chip mode3d' + (this.want3D ? ' on' : '');
        name.innerHTML = '<i class="ph ph-cube"></i> ' + (this.want3D && !this.s3 ? '3D…' : '3D');
        name.title = this.want3D ? 'Back to the flat view' : 'The layers as a stack in 3D: drag to orbit, scroll to zoom';
        name.onclick = () => this.set3D(!this.want3D);
        c.appendChild(name);
        box.appendChild(c);
      }
    }

    // ---- 3D: the stack of layers and its graphs (js/ls-3d.js), over the canvas while on ----
    set3D(on) {
      this.want3D = on;
      this.chipsKey = '';
      const redraw = () => { if (this.last) this.render(this.last, this.ms); };
      if (!on) {
        if (this.s3) { this.s3.dispose(); this.s3 = null; }
        this.canvas.style.visibility = '';
        redraw();
        return Promise.resolve(null);
      }
      if (this.s3) return Promise.resolve(this.s3);
      redraw();   // the chip shows it is loading
      return load3D().then(m => {
        if (!this.want3D || this.s3) return this.s3;
        try { this.s3 = new m.Stack3D(this, this.canvas.parentElement, this.o.opts3d || {}); }
        catch (e) { this.want3D = false; this.setStatus('3D needs WebGL, which this browser has turned off', true); return null; }
        // a graph is a plate of its own in 3D: show them all but those @view=hidden keeps
        // hidden (spec B.10), the chips still hide them
        (this.graphNames || []).forEach(n => { if (this.o.graphs[n].wanted !== false) this.o.graphs[n].show = true; });
        this.canvas.style.visibility = 'hidden';
        this.chipsKey = '';
        redraw();
        return this.s3;
      }, e => { this.want3D = false; this.chipsKey = ''; this.setStatus('the 3D view failed to load', true); redraw(); return null; });
    }
    toggleGraphs() {
      const any = (this.graphNames || []).some(n => this.o.graphs[n].show);
      (this.graphNames || []).forEach(n => { this.o.graphs[n].show = !any && (this.o.graphs[n].wanted !== false); });
      if (this.last) this.render(this.last, this.ms);
    }

    // ---- legend: every value on a drawn tag layer, one frame per tagset, @name beside the value ----
    drawLegend(lvl) {
      const box = this.o.legend; if (!box) return;
      const groups = new Map();   // tagset -> Map(value -> colour)
      lvl.layers.forEach((l, i) => {
        const v = this.view(l, i);
        if (l.isNumber || v === 'hidden' || v === 'border') return;
        const ts = this.layerTag[l.name] || l.name;
        const seen = groups.get(ts) || groups.set(ts, new Map()).get(ts);
        l.cells.forEach(c => c.forEach(n => { if (!seen.has(n)) seen.set(n, this.color(l, [n])); }));
      });
      const html = [...groups].filter(([, seen]) => seen.size).map(([ts, seen]) => {
        const decl = this.tagValues[ts] || [], pos = n => (decl.indexOf(n) + 1) || 999;
        return '<span class="lg"><b>' + esc(ts) + '</b>' + [...seen].sort((a, b) => pos(a[0]) - pos(b[0])).map(([n, col]) =>
          '<span><i style="background:' + col + '"></i>' + esc(n) + (this.displayName(ts, n) ? ' <em>' + esc(this.displayName(ts, n)) + '</em>' : '') + '</span>').join('') + '</span>';
      }).join('');
      if (html !== this.legendHtml) { this.legendHtml = html; box.innerHTML = html; }
    }

    // ---- the cell inspector: every layer's value at the cell under the pointer, and each graph's node there ----
    cellAt(e) {
      const G = this.geom; if (!G) return null;
      const r = this.canvas.getBoundingClientRect();
      const px = (e.clientX - r.left) * this.canvas.width / r.width, py = (e.clientY - r.top) * this.canvas.height / r.height;
      const x = Math.floor((px - G.ox) / G.cs), y = Math.floor((py - G.oy) / G.cs);
      return x >= 0 && y >= 0 && x < G.w && y < G.h ? { x, y } : null;
    }
    // a value's @name in its tagset, or undefined
    displayName(tagset, n) { return (this.colorKey[tagset] || {})[n]; }
    valueText(layer, cell) {
      if (layer.isNumber) return cell === null ? '·' : String(cell);
      if (!cell.length) return '·';
      const ts = this.layerTag[layer.name];
      return cell.map(n => this.displayName(ts, n) ? esc(this.displayName(ts, n)) + ' <i>' + esc(n) + '</i>' : esc(n)).join(' | ');
    }
    showTip() {
      const tip = this.o.tip; if (!tip) return;
      const at = this.hoverAt, st = this.last;
      if (!at || !st || !st.level || at.x >= st.level.width || at.y >= st.level.height) { tip.hidden = true; return; }
      const lvl = st.level, i = at.y * lvl.width + at.x;
      tip.innerHTML = '<b>' + at.x + ', ' + at.y + '</b>' + lvl.layers.map((l, li) =>
        '<div' + (this.view(l, li) === 'hidden' ? ' class="off"' : '') + '><span>' + esc(l.name) + '</span>' + this.valueText(l, l.cells[i]) + '</div>').join('') +
        (this.graphNames || []).map(n => {
          const gd = this.graph(n), id = gd && gd.cells ? gd.cells[i] : -1;
          return gd ? '<div' + (this.o.graphs[n].show ? '' : ' class="off"') + '><span>' + esc(n) + '</span>' +
            (id < 0 ? '·' : 'node ' + id + ' <i>size ' + gd.size[id] + ', degree ' + gd.adj[id].length + '</i>') + '</div>' : '';
        }).join('');
      tip.hidden = false;
    }
  }

  // ---------- the editor (js/cm-editor.js): its colours and diagnostics from an inspection ----------
  // Tag-value colours are shared by the map and the editor, and the map leads: the editor tints
  // each value with its map colour (editorTint below).
  // A map colour as an editor background. Hue and saturation are kept; lightness is
  // pulled into a band per theme, so near-black walls still show on the dark editor, white
  // pieces still show on the light one, and the text on top stays readable.
  const TINT_BAND = { dark: [26, 36], light: [76, 86] };
  function editorTint(color) {
    const hsl = toHsl(color);
    if (!hsl) return color;
    const [lo, hi] = TINT_BAND[lightTheme() ? 'light' : 'dark'];
    const l = lo + (hi - lo) * (hsl[2] / 100);          // keep the order of light and dark values
    const sat = Math.min(hsl[1], lightTheme() ? 75 : 45); // vivid colours are toned down behind text
    return 'hsl(' + hsl[0].toFixed(0) + ' ' + sat.toFixed(0) + '% ' + l.toFixed(1) + '%)';
  }

  // Paint an editor from an inspection of its text: tag-value backgrounds in the map's colours (view's),
  // and the file's diagnostics as underlines. Returns the diagnostics' rows (editor-model.js) for a list.
  function editorPaint(ed, view, src, insp, fileName) {
    const model = window.LVS_model;
    if (!ed || !model) return [];
    const color = info => info.number !== undefined ? editorTint(numberColor(info.number)) : editorTint(view.tagColor(info.tag, info.name));
    const bgs = insp ? model.cellRanges(src, insp, window.LVS_EDITOR, fileName, color) : [];
    const rows = insp ? model.diagnosticRanges(src, insp, fileName).rows : [];
    const lint = rows.filter(r => r.at !== null && r.from !== null)
      .map(r => ({ from: r.from, to: r.to, severity: r.severity === 'error' ? 'error' : 'warning', message: r.message }));
    ed.paint(insp, bgs, lint);
    return rows;
  }
  // the pattern-cell colours of both themes, as CSS variables, once per page
  function editorCss() {
    if (editorCss.done || !window.LVS_model || !window.LVS_EDITOR) return;
    editorCss.done = true;
    const st = document.createElement('style');
    st.textContent = window.LVS_model.cellVarsCss(window.LVS_EDITOR);
    document.head.appendChild(st);
  }

  window.LsView = {
    View, player, resolver, statementLines, esc, toHsl, pixelScale, cssScale, placeTip, load3D, editorTint, editorPaint, editorCss,
    named, numberColor, paletteAt, NAMED, PALETTE, VIEWS, EXTRA_VIEWS, TILESETS, PLAY_FPS
  };
})();
