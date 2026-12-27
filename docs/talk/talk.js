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
          meta.layers[m[1]] = { kind: m[2], of: m[3], view: d('view'), tileset: d('tileset') };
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
  const FN = new Set('resize upscale trim mirror pad path bsp voronoi noise distance clear if min max abs clamp mod random neighbors adjacent reachable contact some count farthest nodes edges'.split(' '));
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
      // tool directives (// @view=..., @speed, @hold) are for the tools, not the audience
      for (let i = a - 1; i < Math.min(b, lines.length); i++)
        out.push('<span class="ln" data-line="' + i + '">' + (hlLine(lines[i].replace(/\s*\/\/\s*@\w+=\S*(\s+@\w+=\S*)*\s*$/, '')) || ' ') + '</span>');
    });
    pre.innerHTML = out.join('');
  }
  // The site's editor (../js/cm-editor.js) in place of a slide's <pre class="code">: the whole
  // file, the lines outside `ranges` (as renderCode takes them) folded behind a placeholder.
  // onEdit(src) once typing settles. Without the editor bundle: renderCode, and null.
  const EDIT_SETTLE_MS = 450;
  function codeEditor(pre, src, fileName, ranges, onEdit) {
    if (!window.LVS_CM) { renderCode(pre, src, ranges); return null; }
    LV.editorCss();
    const host = document.createElement('div');
    host.className = pre.className + ' editor';
    host.style.cssText = pre.style.cssText;
    pre.replaceWith(host);
    let t = null;
    const ed = window.LVS_CM.create({ parent: host, doc: src, fileName, label: 'LevelScript source: ' + fileName,
      onChange: v => { clearTimeout(t); t = setTimeout(() => onEdit(v), EDIT_SETTLE_MS); } });
    ed.host = host; host.lsEditor = ed;   // for the console
    const lines = src.replace(/\s+$/, '').split('\n'), n = src.split('\n').length;
    if (typeof ranges === 'function') ranges = ranges(lines);
    if (ranges && typeof ranges[0] === 'number') ranges = [ranges];
    if (ranges) {
      const hide = [];
      let at = 1;
      ranges.slice().sort((a, b) => a[0] - b[0]).forEach(([a, b]) => { if (a > at) hide.push([at, a - 1]); at = Math.max(at, b + 1); });
      if (at <= n) hide.push([at, n]);
      // a range of blank lines only (the file's last newline) is not worth a placeholder
      ed.fold(hide.filter(([a, b]) => b >= a && lines.slice(a - 1, b).some(l => l.trim())));
    }
    return ed;
  }

  // the lines from `sequence <name>` to its closing brace, as a range
  function seqRange(name) {
    return lines => {
      const a = lines.findIndex(l => new RegExp('^\\s*sequence\\s+' + name + '\\b').test(l));
      let b = a; while (b < lines.length && !/^}/.test(lines[b])) b++;
      return [[a + 1, b + 1]];
    };
  }

  // ---------- drawing: ../js/ls-view.js, shared with the site ----------
  const LV = window.LsView;
  const EMPTY = '#15231f';

  // ---------- live widget ----------
  // A run on a slide, drawn by the shared view (chips, legend, inspector, status) and paced by
  // @speed and @hold like the site. opts: file ('sample:<path>' or a demos/ file), entry, seed,
  // views {layer: view} (over @view), colors {value: css}, graph (graph layer shown over the grid),
  // graphColor (tag layer its nodes take their colour from), graphAlpha, code (pre to follow),
  // codeRange, autoplay, loop, skip (statements to run before showing), transform (of the source),
  // compact (no bar), full (chips and legend; default with the bar), bare, declared,
  // params (a number field per input of the program's params block, as in the lab),
  // uses (demos/ files the program's `use`s may name, next to it)
  const PLAY_BTN = '<button data-a="play" class="play" title="Animate the generation"><i class="ph ph-film-strip"></i> Play</button>';
  class Live {
    constructor(host, opts) {
      this.host = host;
      this.o = Object.assign({ entry: 'main', seed: 1, views: {} }, opts);
      if (this.o.full === undefined) this.o.full = !this.o.compact;
      this.seed = this.o.seed; this.id = -1; this.state = null; this.player = null;
      // the site's widget parts and classes (../css/ls-view.css); the status goes under the
      // controls, so the running statement has a whole line
      host.classList.add('lw', 'lvs-widget');
      if (this.o.compact) host.classList.add('compact');
      if (this.o.bare) host.classList.add('bare');
      host.innerHTML = '<div class="canvas-wrap"><canvas></canvas><div class="cell-tip" hidden></div></div>' +
        '<pre class="error" hidden></pre>' +
        '<div class="controls">' + PLAY_BTN +
          '<button data-a="step" title="Apply one rule application"><i class="ph ph-skip-forward"></i> Step</button>' +
          '<button data-a="next" title="Run to the end of the current statement"><i class="ph ph-caret-double-right"></i> Statement</button>' +
          '<button data-a="finish" title="Run to the end"><i class="ph ph-fast-forward"></i> Finish</button>' +
          '<button data-a="reset" title="The slide\'s own seed, from the start"><i class="ph ph-arrow-counter-clockwise"></i> Reset</button>' +
          (this.o.params ? '<span class="params"></span>' : '') +
          '<span class="spacer"></span>' +
          '<span class="seed-group"><label>seed <input class="seed" type="number" min="0" step="1"></label>' +
          '<button data-a="dice" class="dice" title="Random seed"><i class="ph ph-dice-five"></i></button></span>' +
        '</div>' +
        '<div class="status line"></div>' +
        (this.o.full ? '<div class="layer-chips"></div><div class="legend"></div>' : '') +
        (this.o.caption ? '<div class="cap">' + this.o.caption + '</div>' : '') +
        (this.o.caption2 ? '<div class="cap2">' + this.o.caption2 + '</div>' : '');
      const $ = s => host.querySelector(s);
      this.canvas = $('canvas'); this.err = $('.error'); this.seedEl = $('.seed');
      this.seedEl.value = this.seed;
      this.seedEl.addEventListener('change', () => {
        const v = parseInt(this.seedEl.value, 10);
        if (!Number.isNaN(v) && v >= 0) { this.seed = v; this.restart(); }
      });
      $('.controls').addEventListener('click', e => { const b = e.target.closest('[data-a]'); if (b) this.act(b.dataset.a); });
      const g = this.o.graph;
      this.view = new LV.View({
        canvas: this.canvas, tip: $('.cell-tip'), chips: $('.layer-chips'), legend: $('.legend'), status: $('.status'),
        views: this.o.views, colors: this.o.colors || {}, bare: this.o.bare, declared: this.o.declared,
        graphs: g ? { [g]: { show: true, color: this.o.graphColor, alpha: this.o.graphAlpha } } : {},
        graphOf: n => this.id >= 0 ? JSON.parse(this.mod.run_graph(this.id, n)) : null
      });
      this.ready = this.init();
    }
    async init() {
      try {
        this.mod = await loadRuntime();
        this.src = this.o.source || await demo(this.o.file);
        if (this.o.transform) this.src = this.o.transform(this.src);
        // a sample runs under its own path, so its `use`s resolve next to it
        this.name = this.o.name || (this.o.file.startsWith('sample:') ? this.o.file.slice(7) : 'demos/' + this.o.file);
        // the site's samples, and the demos this one uses
        this.files = Object.assign({}, window.LVS_FILES);
        for (const f of this.o.uses || []) this.files['demos/' + f] = await demo(f);
        this.resolve = LV.resolver(this.name, this.files);
        // views, tilesets, colours and pacing from the compiler; the code panel from the source
        const insp = JSON.parse(this.mod.inspect_json(this.src, this.name, this.resolve));
        const files = this.files, sources = { [this.name]: this.src };
        ((insp.symbols && insp.symbols.modules) || []).forEach(n => { if (files[n]) sources[n] = files[n]; });
        this.view.setInspection(insp, sources);
        this.seqLines = LV.statementLines(this.src);
        this.buildParams();
        if (this.o.code && this.o.editor !== false) {
          this.ed = codeEditor(this.o.code, this.src, this.name, this.o.codeRange, v => this.edited(v));
          LV.editorPaint(this.ed, this.view, this.src, insp, this.name);
        } else if (this.o.code) renderCode(this.o.code, this.src, this.o.codeRange);
        this.begin();
        if (this.o.autoplay && this.visible()) this.play();
      } catch (e) { this.fail(String(e.message || e)); }
    }
    fail(msg) { this.err.textContent = msg; this.err.hidden = false; }
    // a field per input param (`name: number = default`), as the lab builds them; a value typed
    // in holds while the source is edited, unless the param goes away
    buildParams() {
      const box = this.host.querySelector('.controls .params');
      if (!box) return;
      const m = /\bparams\s*\{([\s\S]*?)\}/.exec(this.src);
      const list = m ? [...m[1].matchAll(/(\w+)\s*:\s*number\s*=\s*(-?\d+)/g)].map(p => ({ name: p[1], def: parseInt(p[2], 10) })) : [];
      const key = list.map(p => p.name + '=' + p.def).join(',');
      if (key === this.paramKey) return;
      this.paramKey = key;
      const old = this.paramValues || {};
      this.paramValues = {};
      box.innerHTML = '';
      list.forEach(p => {
        this.paramValues[p.name] = p.name in old ? old[p.name] : p.def;
        const lab = document.createElement('label');
        lab.innerHTML = esc(p.name) + ' <input type="number" step="1" value="' + this.paramValues[p.name] + '">';
        lab.querySelector('input').addEventListener('change', e => {
          const v = parseInt(e.target.value, 10);
          this.paramValues[p.name] = Number.isNaN(v) ? p.def : v;
          this.restart();
        });
        box.appendChild(lab);
      });
    }
    // the slide's code was edited: inspect it, paint the editor, and run it again unless it has errors
    edited(src) {
      this.src = src;
      let insp = null;
      try { insp = JSON.parse(this.mod.inspect_json(src, this.name, this.resolve)); } catch (e) { insp = null; }
      const files = this.files, sources = { [this.name]: src };
      ((insp && insp.symbols && insp.symbols.modules) || []).forEach(n => { if (files[n]) sources[n] = files[n]; });
      this.view.setInspection(insp, sources);
      this.seqLines = LV.statementLines(src);
      this.buildParams();
      LV.editorPaint(this.ed, this.view, src, insp, this.name);
      if (!insp || (insp.diagnostics || []).some(d => d.severity === 'error')) {
        this.pause(); this.view.setStatus('compile error · hover the underline for the message', true); return;
      }
      const was = this.playing() || this.o.autoplay;
      this.begin();
      if (was) this.play();
      else if (this.id >= 0) { this.state = JSON.parse(this.mod.run_finish(this.id)); this.draw(); }
    }
    begin() {
      this.pause();
      if (this.id >= 0) this.mod.run_end(this.id);
      this.ms = undefined;
      this.id = this.mod.run_begin(this.src, this.name, this.seed, this.o.entry, this.resolve, this.paramValues);
      if (this.id < 0) { this.fail(this.mod.run_last_error()); return; }
      this.err.hidden = true;
      this.seedEl.value = this.seed;
      this.view.resetRun();
      this.state = JSON.parse(this.mod.run_state(this.id));
      for (let k = 0; k < (this.o.skip || 0); k++) this.state = JSON.parse(this.mod.run_next_statement(this.id));
      this.draw();
    }
    // a new seed starts over, and keeps playing if it was
    restart() { const was = this.playing() || this.o.autoplay && this.visible(); this.begin(); if (was) this.play(); }
    playing() { return !!(this.player && this.player.playing); }
    act(a) {
      if (!this.mod || this.id < 0) return;
      if (a === 'play') return this.playing() ? this.pause() : this.play();
      if (a === 'dice' || a === 'reseed') { this.seed = Math.floor(Math.random() * 1e6); return this.restart(); }
      if (a === 'reset') { this.seed = this.o.seed; return this.begin(); }
      this.pause();
      if (a === 'step') this.state = JSON.parse(this.mod.run_step(this.id));
      else if (a === 'next') this.state = JSON.parse(this.mod.run_next_statement(this.id));
      else if (a === 'finish') this.state = JSON.parse(this.mod.run_finish(this.id));
      this.draw();
    }
    play() {
      if (this.playing() || !this.state) return;
      if (this.state.done) { if (this.o.loop) this.act('dice'); else this.begin(); }
      const btn = this.host.querySelector('[data-a=play]'); if (btn) btn.innerHTML = '<i class="ph ph-pause"></i> Pause';
      this.player = LV.player({
        step: () => JSON.parse(this.mod.run_play_step(this.id)),
        render: st => { this.state = st; this.draw(); },
        pace: st => this.view.paceOf(st), hold: st => this.view.holdOf(st),
        done: () => {
          this.pause();
          if (this.o.loop) setTimeout(() => { if (this.visible() && this.state.done) this.act('dice'); }, 5000);
        }
      });
      this.player.play(this.state);
    }
    pause() {
      if (this.player) this.player.stop();
      this.player = null;
      const btn = this.host.querySelector('[data-a=play]'); if (btn) btn.outerHTML = PLAY_BTN;
    }
    timeRun() {
      const id = this.mod.run_begin(this.src, this.name, this.seed, this.o.entry, this.resolve, this.paramValues);
      if (id < 0) return undefined;
      const t0 = performance.now();
      this.mod.run_finish(id);
      const ms = performance.now() - t0;
      this.mod.run_end(id);
      return ms;
    }
    visible() { return this.host.closest('.slide').classList.contains('active'); }
    toggleGraph() { this.view.toggleGraphs(); }
    draw() {
      if (!this.state || !this.state.level) return;
      // done: the time of the whole run, as the lab reports it. What is on screen was stepped or
      // animated, so a second run of the same program and seed is timed in one call
      if (this.state.done && this.ms === undefined) this.ms = this.timeRun();
      this.view.render(this.state, this.state.done ? this.ms : undefined);
      this.followCode();
    }
    // the running statements, highlighted in the slide's code panel
    followCode() {
      if (this.ed) {
        const st = this.state;
        this.ed.runLines(!st || st.done ? [] : (st.stack || []).map(f => (this.seqLines[f.sequence] || [])[f.index]).filter(l => l !== undefined).map(l => l + 1));
        return;
      }
      const pre = this.o.code; if (!pre || !this.seqLines) return;
      pre.querySelectorAll('.ln.cur').forEach(e => e.classList.remove('cur'));
      const st = this.state; if (!st || st.done) return;
      (st.stack || []).forEach(f => {
        const ln = (this.seqLines[f.sequence] || [])[f.index];
        const el = ln !== undefined && pre.querySelector('.ln[data-line="' + ln + '"]');
        if (el) el.classList.add('cur');
      });
    }
  }

  // ---------- pattern pictures (slide 9) ----------
  // cells: array of rows of tokens; colours by name
  // size: cell px; labels: write each cell's token in it
  function patternEl(rows, colors, size, labels) {
    const d = document.createElement('div');
    d.className = 'pat';
    size = size || 38;
    d.style.gridTemplateColumns = 'repeat(' + rows[0].length + ', ' + size + 'px)';
    rows.flat().forEach(t => {
      const c = document.createElement('div');
      c.style.width = c.style.height = size + 'px';
      if (labels) { c.textContent = t; c.style.fontSize = Math.round(size * 0.24) + 'px'; if (t === '*') c.style.color = 'rgba(255,255,255,0.55)'; }
      if (t === '*') { c.style.background = 'transparent'; c.style.border = '2px dashed rgba(255,255,255,0.25)'; }
      else if (t === '.') c.style.background = EMPTY;
      else c.style.background = colors[t] || LV.named(t) || '#888';
      d.appendChild(c);
    });
    return d;
  }
  const rot = rows => rows[0].map((_, x) => rows.map(r => r[x]).reverse());   // 90° clockwise

  // ---------- slides ----------
  const widgets = {};   // slide index -> [Live]
  const SETUP = {
    title(el) {
      // the decorated roguelike: the plain one, then painted into a tiles grid from the Micro sheet
      return [new Live(el.querySelector('.w'), { file: 'sample:games/roguelike/roguelike_decorated.lvs', entry: 'main_decorated', seed: 42,
        autoplay: true, loop: true, declared: true,   // every layer on, in declaration order: the tiles (declared last) on top
        graph: 'rooms', graphColor: 'roles', graphAlpha: 0.75 })];   // the room graph over the tiles, see-through
    },
    // three games' generators, finished; regenerate gives each a new seed
    motivation(el) {
      const ws = [
        new Live(el.querySelector('.wa'), { file: 'sample:games/spelunky.lvs', seed: 42, compact: true }),
        new Live(el.querySelector('.wb'), { file: 'sample:games/nuclear.lvs', seed: 42, compact: true }),
        new Live(el.querySelector('.wc'), { file: 'sample:games/isaac.lvs', seed: 1, compact: true, graph: 'rooms', graphColor: 'roles' })
      ];
      // they build as the slide opens (autoplay: again on each visit)
      ws.forEach(w => { w.o.autoplay = true; w.ready.then(() => { if (w.visible()) w.play(); }); });
      // regenerate plays the three builds, side by side, each at its own pace
      el.querySelector('.reseedall').addEventListener('click', () =>
        ws.forEach(w => { w.seed = Math.floor(Math.random() * 1e6); w.begin(); w.play(); }));
      return ws;
    },
    problem(el) {
      const opts = { file: 'rooms.lvs', seed: 3, compact: true, views: { zones: 'hidden', route: 'hidden', roles: 'hidden' } };
      const a = new Live(el.querySelector('.wa'), opts);
      const b = new Live(el.querySelector('.wb'), Object.assign({}, opts, { graph: 'rooms', graphColor: 'roles', views: { zones: 'hidden', route: 'hidden', roles: 'hidden', level: 'faint' } }));
      [a, b].forEach(w => w.ready.then(() => w.act('finish')));
      // one seed for both, so they stay the same level
      el.querySelector('.reseedall').addEventListener('click', () => {
        const s = Math.floor(Math.random() * 1e6);
        [a, b].forEach(w => { w.seed = s; w.begin(); w.act('finish'); });
      });
      return [a, b];
    },
    // the corner rule beside the rooms it lights: the rooms built at once, then every match shown
    pattern(el) {
      return [new Live(el.querySelector('.w'), { file: 'pattern.lvs', seed: 3, skip: 6, autoplay: true, loop: true,
        code: el.querySelector('pre'), codeRange: [[18, 28]], views: { zones: 'hidden' } })];
    },
    anatomy(el) {
      const w = new Live(el.querySelector('.w'), { file: 'anatomy.lvs', seed: 4, skip: 1, code: el.querySelector('pre'), editor: false });
      w.ready.then(() => {
        // each part of the program in one bubble of its colour
        const parts = [['part-tags', 0, 0], ['part-layers', 2, 4], ['part-params', 6, 6], ['part-rules', 8, 18], ['part-seq', 20, 99]];
        const lns = [...el.querySelectorAll('pre .ln')];
        parts.forEach(([cls, a, b]) => {
          const mine = lns.filter(ln => +ln.dataset.line >= a && +ln.dataset.line <= b);
          if (!mine.length) return;
          const box = document.createElement('span');
          box.className = 'part ' + cls;
          mine[0].before(box);
          mine.forEach(ln => box.appendChild(ln));
        });
      });
      return [w];
    },
    // the declarations: tags, layers and params folded open, the params as fields under the level
    declare(el) {
      return [new Live(el.querySelector('.w'), { file: 'types.lvs', seed: 3, skip: 6, params: true, code: el.querySelector('pre'), codeRange: [[2, 19]],
        views: { zones: 'hidden' } })];
    },
    // slide 9: the turn rule drawn as cells, and the eight variants rotation=all and symmetry=horizontal compile it to
    picture(el) {
      const lhs = [['head', '*'], ['*', '*']], rhs = [['floor', 'floor'], ['*', 'head']];
      const arrow = () => Object.assign(document.createElement('span'), { className: 'arrow', textContent: '⇒' });
      el.querySelector('.bigpair').append(patternEl(lhs, {}, 96, true), arrow(), patternEl(rhs, {}, 96, true));
      // the four turns, then the same four of the mirrored pattern
      const flip = rows => rows.map(r => r.slice().reverse());
      [[el.querySelector('.variants'), lhs, rhs], [el.querySelector('.mirrors'), flip(lhs), flip(rhs)]].forEach(([box, a, b]) => {
        for (let k = 0; k < 4; k++) {
          const p = document.createElement('div'); p.className = 'pair';
          p.append(patternEl(a, {}, 34), arrow(), patternEl(b, {}, 34));
          box.appendChild(p);
          a = rot(a); b = rot(b);
        }
      });
      return [];
    },
    apply(el) {
      return [new Live(el.querySelector('.w'), { file: 'anatomy.lvs', seed: 4, skip: 2, transform: t => t.replace('resize(32, 20)', 'resize(16, 10)'), code: el.querySelector('pre'), codeRange: [[7, 7], [13, 15], [21, 27]] })];
    },
    modes(el) {
      const ws = [];
      el.querySelectorAll('[data-mode]').forEach(h => {
        const m = h.dataset.mode;
        ws.push(new Live(h, { file: 'modes.lvs', seed: 7, skip: 2, compact: true,
          transform: s => s.replace('{{MODE}}', m) }));
      });
      el.querySelector('.playall').addEventListener('click', () => ws.forEach(w => w.act('reset') || w.play()));
      return ws;
    },
    grids(el) {
      return [new Live(el.querySelector('.w'), { file: 'grids.lvs', seed: 3, skip: 2, code: el.querySelector('pre'),
        views: { zones: 'border' } })];
    },
    // slide 14: doors placed with no graph query; the graph follows
    view(el) {
      return [new Live(el.querySelector('.w'), { file: 'view.lvs', seed: 3, skip: 4, graph: 'rooms',
        code: el.querySelector('pre'), codeRange: [[13, 14], [16, 22]], views: { zones: 'hidden' } })];
    },
    graph(el) {
      return [new Live(el.querySelector('.w'), { file: 'rooms.lvs', entry: 'layout', seed: 3, skip: 4, graph: 'rooms',
        code: el.querySelector('pre'), codeRange: [[17, 24], [46, 54]], views: { zones: 'hidden', roles: 'hidden', route: 'hidden' } })];
    },
    // slide 21: three mistakes, compiled for real; the errors are the compiler's own text
    typed(el) {
      // three mistakes, compiled for real as you type: the site's editor underlines them, the list
      // under it is the compiler's diagnostics (fix one and its error clears)
      const src = 'tag geo { wall, floor }\ntag loot { chest }\n\nlayers {\n    level: grid of geo\n    items: grid of loot\n}\n\n' +
        'rule fill  { level[.] => level[flor] }\nrule stock { level[floor] => level[chest] }\nrule edge  { level[floor .] => level[* wall *] }\n';
      const name = 'dungeon.lvs', list = el.querySelector('.typed-err');
      const view = new LV.View({ canvas: document.createElement('canvas') });
      loadRuntime().then(mod => {
        const check = text => {
          let insp = null;
          try { insp = JSON.parse(mod.inspect_json(text, name)); } catch (e) { insp = null; }
          view.setInspection(insp);
          const rows = LV.editorPaint(ed, view, text, insp, name);
          list.innerHTML = '';
          if (!rows.length) { list.innerHTML = '<div class="diag-row ok">' + name + ' · no errors</div>'; return; }
          rows.forEach(r => {
            const row = document.createElement(r.at === null ? 'div' : 'button');
            row.className = 'diag-row ' + r.severity;
            row.innerHTML = '<span class="tk-cm">' + esc((r.module ? r.module + ': ' : name + ':') + r.line + ':' + r.col) + '</span> <span class="tk-op">' + r.severity + ':</span> ' + esc(r.message);
            if (r.at !== null) { row.type = 'button'; row.onclick = () => ed.goTo(r.at); }
            list.appendChild(row);
          });
        };
        const ed = codeEditor(el.querySelector('.typed-src'), src, name, null, check);
        if (ed) check(src);
        else list.textContent = '(the editor bundle js/cm-editor.js is missing)';
      }).catch(e => { list.textContent = String(e.message || e); });
      return [];
    },
    // the same seed twice, then the next one; new seeds keeps the first two equal
    seeded(el) {
      const caps = [...el.querySelectorAll('.seedcap')];
      const ws = ['.wa', '.wb', '.wc'].map(s => new Live(el.querySelector(s), { file: 'sample:games/roguelike/roguelike.lvs', seed: 42, compact: true }));
      const set = s => {
        [s, s, s + 1].forEach((v, k) => { ws[k].seed = v; caps[k].textContent = 'seed ' + v + (k === 1 ? ', run again' : ''); });
        ws.forEach(w => w.ready.then(() => { w.begin(); w.act('finish'); }));
      };
      set(42);
      el.querySelector('.reseedall').addEventListener('click', () => set(ws[0].seed * 7 % 997 + 3));
      return ws;
    },
    // rule bodies: ordered, any and all, with weights, over a set of rooms
    bodies(el) {
      return [new Live(el.querySelector('.w'), { file: 'bodies.lvs', seed: 2, skip: 6, code: el.querySelector('pre'), codeRange: [[19, 41]],
        views: { zones: 'hidden' } })];
    },
    // expressions, where cells and variables, over one noise field
    exprs(el) {
      return [new Live(el.querySelector('.w'), { file: 'exprs.lvs', seed: 2, skip: 2, code: el.querySelector('pre'), codeRange: [[14, 27], [31, 31]] })];
    },
    // sequences applied by sequences, a guard on the ponds; the params as fields
    compose(el) {
      return [new Live(el.querySelector('.w'), { file: 'compose.lvs', seed: 2, params: true, code: el.querySelector('pre'), codeRange: [[11, 14], [21, 34]] })];
    },
    // a library module (shown as is) and the generator that uses it
    reuse(el) {
      demo('terrain_lib.lvs').then(src => renderCode(el.querySelector('pre.lib'), src)).catch(() => {});
      return [new Live(el.querySelector('.w'), { file: 'reuse.lvs', seed: 2, skip: 2, uses: ['terrain_lib.lvs'],
        code: el.querySelector('pre.main'), codeRange: [[2, 2], [16, 25]] })];
    },
    // generate and test: seed 2 takes five attempts
    reset(el) {
      return [new Live(el.querySelector('.w'), { file: 'reset.lvs', seed: 2, code: el.querySelector('pre'), codeRange: [[16, 27]] })];
    },
    graphrules(el) {
      return [new Live(el.querySelector('.w'), { file: 'rooms.lvs', entry: 'main', seed: 3, skip: 7, graph: 'rooms', graphColor: 'roles',
        code: el.querySelector('pre'), codeRange: [[26, 40], [56, 61]], views: { zones: 'hidden', route: 'hidden', roles: 'inset' } })];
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
      const a = new Live(el.querySelector('.wa'), { file: 'sample:tutorial/(new) paths.lvs', seed: 42, skip: 2,
        views: {} });
      const b = new Live(el.querySelector('.wb'), { file: 'rooms.lvs', seed: 3, skip: 11, graph: 'rooms', graphColor: 'roles',
        views: { zones: 'hidden', roles: 'inset', route: 'shape' } });
      return [a, b];
    },
    // slide 5: the 3D stack (idea3d.js, a module, loaded on first show)
    idea(el) {
      const host = el.querySelector('.i3host');
      // the three ideas stay lit; they do not follow the run
      el.querySelectorAll('.idea').forEach(d => d.classList.add('on'));
      const proxy = { o: { autoplay: true }, w: null, queued: [],
        call(f, ...a) { if (this.w) return this.w[f](...a); this.queued.push([f, a]); },
        draw() { this.call('draw'); }, play() { this.call('play'); }, pause() { this.call('pause'); }, act(a) { this.call('act', a); } };
      import('./idea3d.js').then(({ Idea3D }) => {
        proxy.w = new Idea3D(host, {
          file: 'idea.lvs', seed: 3, code: el.querySelector('pre'), codeRange: [[10, 28]],
          pace: { 1: { dur: 1.4 }, 2: { dur: 0.05, fx: 0.5 }, 3: { batch: 10 }, 4: { dur: 2.2, writeAt: 1.15, graph: true, decay: 0.75, min: 0.5 } }
        }, { loadRuntime, demo, parseMeta, codeEditor, hlLine });
        proxy.w.ready.then(() => { proxy.queued.forEach(([f, a]) => f !== 'play' && proxy.w[f](...a)); if (!proxy.w.visible()) proxy.w.pause(); });
      }).catch(e => { host.textContent = '3D view failed to load: ' + e.message; });
      return [proxy];
    },
    // slide 2: the logo, drawn by demos/logo.lvs
    nutshell(el) {
      return [new Live(el.querySelector('.w'), { file: 'logo.lvs', seed: 1, autoplay: true, compact: true })];
    },
    // a QR code to the lab: the code is in a hidden grid; the ink fills in, then the paper
    evaluation(el) {
      return [new Live(el.querySelector('.w'), { file: 'qr.lvs', seed: 1, skip: 3, autoplay: true, compact: true })];
    },
    question(el) {
      // the full widget, its tiles drawn with the site's platformer tilesets, the program beside it
      return [new Live(el.querySelector('.w'), { file: 'question.lvs', seed: 11, autoplay: true, code: el.querySelector('pre'), codeRange: seqRange('main') })];
    },
    full(el) {
      // with its room graph on top, nodes coloured by the role the graph rules give them ('g' toggles)
      return [new Live(el.querySelector('.w'), { file: 'sample:games/roguelike/roguelike.lvs', seed: 42, skip: 2, code: el.querySelector('pre'), codeRange: seqRange('main'),
        graph: 'rooms', graphColor: 'roles' })];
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
    if (/^(SELECT|INPUT|TEXTAREA)$/.test(e.target.tagName)) return;   // a chip's view menu keeps its keys
    if (e.target.closest && e.target.closest('.cm-editor')) { if (e.key === 'Escape') e.target.blur(); return; }   // typing in an editor; Esc leaves it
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
      case 'r': { const all = slides[cur].querySelector('.reseedall'); if (all) all.click(); else if (w) w.act('dice'); break; }
      case 'g': (widgets[cur] || []).forEach(x => x.toggleGraph && x.toggleGraph()); break;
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
