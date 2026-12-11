// Slide 5: demos/idea.lvs on the real runtime, drawn by the site's 3D view (../js/ls-3d.js): the
// grid stack and the graph read out of it. This file is only the slide's pacing and captions:
// statement by statement, one application at a time, the `connect` rule shown read first (its
// beams up to the nodes it bound, ?a and ?b, from state.bindings) and its door written a beat later,
// when the graph is re-extracted and the new edge grows.
import { Stack3D } from '../js/ls-3d.js';

const LV = window.LsView;

export class Idea3D {
  // T: helpers from talk.js (loadRuntime, demo, parseMeta, codeEditor, hlLine)
  constructor(host, opts, T) {
    this.host = host; this.T = T;
    this.o = Object.assign({ file: 'idea.lvs', entry: 'main', seed: 3, hold: 0.7, endHold: 7, loop: true, autoplay: true, pace: {} }, opts);
    this.seed = this.o.seed; this.id = -1;
    this.playing = false; this.stepOnce = false; this.cur = null; this.wait = 0; this.reseedAt = 0;
    host.classList.add('i3');
    host.innerHTML = '<div class="cap"><div class="stmt"></div><div class="bind"></div></div>' +
      '<div class="state"></div><div class="err hide"></div><div class="cell-tip" hidden></div>';
    this.stmtEl = host.querySelector('.stmt'); this.bindEl = host.querySelector('.bind');
    this.stateEl = host.querySelector('.state'); this.errEl = host.querySelector('.err');
    // the site's look for this program: colours, views and the graph, from the compiler
    this.view = new LV.View({ canvas: document.createElement('canvas'), tip: host.querySelector('.cell-tip'),
      graphs: { rooms: { show: true, prisms: true } }, graphOf: n => this.id >= 0 ? JSON.parse(this.mod.run_graph(this.id, n)) : null });
    this.ready = this.init();
  }

  async init() {
    try {
      this.mod = await this.T.loadRuntime();
      this.src = await this.T.demo(this.o.file);
      this.meta = this.T.parseMeta(this.src);
      const insp = JSON.parse(this.mod.inspect_json(this.src, this.o.file));
      this.view.setInspection(insp);
      if (this.o.code) {
        this.ed = this.T.codeEditor(this.o.code, this.src, this.o.file, this.o.codeRange, v => this.edited(v));
        LV.editorPaint(this.ed, this.view, this.src, insp, this.o.file);
      }
      try {
        this.stack = new Stack3D(this.view, this.host, { sway: true, aside: 0.15, fit: 1.05, hint: 'drag to orbit · scroll to zoom · <b>v</b> reset view', onFrame: now => this.tick(now) });
      } catch (e) { throw new Error('This slide needs WebGL, which this browser has disabled.\n' + (e.message || e)); }
      this.begin();
      if (this.o.autoplay) this.play(); else this.draw();
    } catch (e) { this.fail(String(e.message || e)); }
  }
  fail(msg) { this.errEl.textContent = msg; this.errEl.classList.remove('hide'); }
  // the code was edited: paint the editor, and run it again from the start unless it has errors
  edited(src) {
    let insp = null;
    try { insp = JSON.parse(this.mod.inspect_json(src, this.o.file)); } catch (e) { insp = null; }
    this.view.setInspection(insp);
    LV.editorPaint(this.ed, this.view, src, insp, this.o.file);
    if (!insp || (insp.diagnostics || []).some(d => d.severity === 'error')) { this.pause(); this.bindEl.innerHTML = '<span class="tk-op">compile error</span> · hover the underline for the message'; return; }
    this.src = src; this.meta = this.T.parseMeta(src); this.lastStmt = null;
    this.begin(); this.play();
  }
  now() { return performance.now() / 1000; }

  // ---------- run ----------
  begin() {
    if (this.id >= 0) this.mod.run_end(this.id);
    this.id = this.mod.run_begin(this.src, this.o.file, this.seed, this.o.entry, undefined, undefined);
    if (this.id < 0) { this.fail(this.mod.run_last_error()); return; }
    this.errEl.classList.add('hide');
    this.cur = null; this.wait = 0; this.reseedAt = 0; this.apps = {};
    this.view.resetRun();
    this.state = JSON.parse(this.mod.run_state(this.id));
    // run up to the first statement that does something visible (resize)
    while (!this.state.done && !(this.state.level && this.state.level.width)) this.state = JSON.parse(this.mod.run_step(this.id));
    this.stack.key = '';   // a new run builds up from nothing
    this.stack.show(this.state);
    this.caption(this.state, '');
  }
  stmtIndex(st) { const s = st.stack || []; return s.length ? s[s.length - 1].index : -1; }

  // pull applications per the pace of their statement; returns after one animated application
  pull(now) {
    for (let k = 0; k < 400; k++) {
      const st = JSON.parse(this.mod.run_step(this.id));
      this.state = st;
      if (st.done) {
        this.stack.show(st); this.caption(st, ''); this.wait = now + 0.2;
        if (this.o.loop && this.playing) this.reseedAt = now + this.o.endHold;
        return;
      }
      if (st.atStatementBoundary && !(st.highlights || []).length) {
        this.stack.show(st); this.caption(st, ''); this.wait = now + this.o.hold; return;
      }
      const p = this.o.pace[this.stmtIndex(st)] || {};
      this.application(st, p, now);
      if (p.dur || k + 1 >= (p.batch || 1)) return;
    }
  }

  application(st, p, now) {
    const graph = p.graph;
    // p.decay: each application of the statement plays faster than the last, down to p.min seconds,
    // so the first ones can be explained and the rest don't drag
    const n = this.apps[this.stmtIndex(st)] = (this.apps[this.stmtIndex(st)] || 0) + 1;
    const f = p.decay && p.dur ? Math.max((p.min || 0) / p.dur, Math.pow(p.decay, n - 1)) : 1;
    this.stack.show(st, { life: p.fx || 0.45, writeDelay: (p.writeAt || 0) * f,
      onWrite: added => { if (graph && this.bound2) this.bindEl.innerHTML += '<br><span class="tk-op">=&gt;</span> level[* <b style="color:#ff3df2">D</b> *] · map re-extracted, +' + added + ' edge'; } });
    // the nodes the rule bound, as the runtime reports them
    const b = this.stack.bound || [];
    this.bound2 = graph && b.length === 2;
    this.caption(st, this.bound2 ? '<span class="tk-var">?' + b[0].name + '</span> = room ' + b[0].node + ' · <span class="tk-var">?' + b[1].name + '</span> = room ' + b[1].node +
      ' · <span class="tk-fn">reachable</span>(' + b[0].name + ', ' + b[1].name + ') = <span class="tk-num">false</span>' : '');
    this.cur = { end: now + (p.dur || 0) * f };
  }

  caption(st, bind) {
    const idx = this.stmtIndex(st);
    const ln = idx >= 0 ? (this.meta.seqs[this.o.entry] || [])[idx] : undefined;
    const text = st.done ? 'done' : ln !== undefined ? this.meta.lines[ln].trim() : '';
    if (text !== this.lastStmt) {
      this.lastStmt = text;
      this.stmtEl.innerHTML = st.done ? '<span class="muted">done · seed ' + this.seed + '</span>' : this.T.hlLine(text);
      if (this.ed) this.ed.runLines(ln !== undefined && !st.done ? [ln + 1] : []);
      if (this.o.onStatement) this.o.onStatement(st.done ? -1 : idx);
    }
    this.bindEl.innerHTML = bind;
  }

  // ---------- every frame (from the 3D view's loop, while the slide shows) ----------
  visible() { return this.host.closest('.slide').classList.contains('active'); }
  tick(now) {
    this.stateEl.textContent = (this.playing ? '▶' : '❚❚') + '  seed ' + this.seed;
    if (this.id < 0) return;
    if (this.reseedAt && now >= this.reseedAt) { this.reseedAt = 0; if (this.playing) { this.reseed(); return; } }
    if (this.cur && now < this.cur.end) return;
    this.cur = null;
    if (now < this.wait || this.state.done) return;
    if (this.playing || this.stepOnce) { this.stepOnce = false; this.pull(now); }
  }

  // ---------- deck interface (same verbs as Live) ----------
  draw() { if (this.stack) this.stack.kick(); }
  play() { this.playing = true; if (this.state && this.state.done) this.reseed(); this.draw(); }
  pause() { this.playing = false; }
  reseed() { this.seed = (this.seed * 1103515245 + 12345) % 100000 + 1; this.begin(); }
  act(a) {
    if (!this.mod || this.id < 0) return;
    if (a === 'play') return this.playing ? this.pause() : this.play();
    if (a === 'view') return this.stack.resetView();
    this.pause();
    if (a === 'step') { this.stack.flush(); this.cur = null; this.wait = 0; this.stepOnce = true; }
    else if (a === 'next' || a === 'finish') {
      this.stack.flush(); this.cur = null;
      while (!this.state.done) {
        this.state = JSON.parse(this.mod.run_step(this.id));
        if (a === 'next' && this.state.atStatementBoundary) break;
      }
      this.stack.clearFx(); this.stack.show(Object.assign({}, this.state, { highlights: [], bindings: [] }));
      this.caption(this.state, '');
    }
    else if (a === 'reseed') this.reseed();
    else if (a === 'reset') { this.seed = this.o.seed; this.begin(); }
    this.draw();
  }
}
