// Slide 3: the grid stack and the graph read out of it, in 3D, running demos/idea.lvs on the real
// runtime. Each rule application draws what it read (white) and wrote (magenta), with beams
// between layers; under `connect` the beams go up to the graph nodes the rule bound (?a, ?b), and
// the new edge grows once the door is written and the graph is re-extracted.
import * as THREE from 'three';
import { OrbitControls } from './vendor/three/OrbitControls.js';

const LAYER_Y = { zones: 0, level: 4.4 };
const GRAPH_Y = 9.6;
const TAG = {
  W: { color: '#41786a', h: 0.95 },
  F: { color: '#d9e4b0', h: 0.14 },
  D: { color: '#f0a24a', h: 0.45 }
};
const ZONE_H = 0.14;
const PALETTE = ['#4e9fff', '#ff8c42', '#c77dff', '#ffd23f', '#ff5c8a', '#3fd0d0',
                 '#a3e048', '#b5835a', '#f25c54', '#8c9eff', '#ff9ff3', '#e8e8e8'];
const BG = new THREE.Color('#0e1a17');
const C_MATCH = new THREE.Color('#ffffff'), C_WRITE = new THREE.Color('#ff3df2');
const C_NODE = new THREE.Color('#eef4ee'), C_EDGE = new THREE.Color('#f5dd7e');
const MAX_FX = 320;

const clamp01 = t => Math.max(0, Math.min(1, t));
const easeOut = t => 1 - Math.pow(1 - clamp01(t), 3);
const easeBack = t => { t = clamp01(t); const c = 1.9; return 1 + (c + 1) * Math.pow(t - 1, 3) + c * Math.pow(t - 1, 2); };
const zoneColor = id => new THREE.Color(PALETTE[((id % PALETTE.length) + PALETTE.length) % PALETTE.length]).lerp(BG, 0.5);

// a square ring lying on a cell, base at y = 0
function frameGeometry(t = 0.09, h = 0.06) {
  const pos = [], nor = [];
  [[0, -0.5 + t / 2, 1, t], [0, 0.5 - t / 2, 1, t], [-0.5 + t / 2, 0, t, 1 - 2 * t], [0.5 - t / 2, 0, t, 1 - 2 * t]].forEach(([cx, cz, sx, sz]) => {
    const g = new THREE.BoxGeometry(sx, h, sz).toNonIndexed();
    g.translate(cx, h / 2, cz);
    pos.push(...g.attributes.position.array); nor.push(...g.attributes.normal.array);
  });
  const g = new THREE.BufferGeometry();
  g.setAttribute('position', new THREE.Float32BufferAttribute(pos, 3));
  g.setAttribute('normal', new THREE.Float32BufferAttribute(nor, 3));
  return g;
}

const _m = new THREE.Matrix4(), _q = new THREE.Quaternion(), _s = new THREE.Vector3(), _p = new THREE.Vector3();
const _up = new THREE.Vector3(0, 1, 0), _d = new THREE.Vector3(), _c = new THREE.Color();
const ZERO = new THREE.Matrix4().makeScale(0, 0, 0);

// a unit cylinder (along y, centred) stretched from a to b
function setSegment(mesh, i, a, b, r) {
  _d.subVectors(b, a); const len = _d.length();
  if (len < 1e-4) { mesh.setMatrixAt(i, ZERO); return; }
  _q.setFromUnitVectors(_up, _d.divideScalar(len));
  _p.addVectors(a, b).multiplyScalar(0.5);
  _m.compose(_p, _q, _s.set(r, len, r)); mesh.setMatrixAt(i, _m);
}

export class Idea3D {
  // T: helpers from talk.js (loadRuntime, demo, parseMeta, renderCode, hlLine)
  constructor(host, opts, T) {
    this.host = host; this.T = T;
    this.o = Object.assign({ file: 'idea.lvs', entry: 'main', seed: 3, hold: 0.7, endHold: 7, loop: true, autoplay: true, pace: {} }, opts);
    this.seed = this.o.seed; this.id = -1;
    this.playing = false; this.stepOnce = false; this.cur = null; this.wait = 0; this.reseedAt = 0;
    this.fx = []; this.growing = null; this.userMoved = false; this.raf = null;
    host.classList.add('i3');
    host.innerHTML = '<canvas></canvas><div class="lbls"></div>' +
      '<div class="cap"><div class="stmt"></div><div class="bind"></div></div>' +
      '<div class="state"></div>' +
      '<div class="hint">drag to orbit · scroll to zoom · <b>v</b> reset view</div><div class="err hide"></div>' +
      '<div class="cell-tip hide"></div>';
    this.canvas = host.querySelector('canvas');
    this.lbls = host.querySelector('.lbls');
    this.stmtEl = host.querySelector('.stmt'); this.bindEl = host.querySelector('.bind');
    this.stateEl = host.querySelector('.state'); this.errEl = host.querySelector('.err');
    this.tip = host.querySelector('.cell-tip'); this.pointer = null; this.dragging = false;
    this.canvas.addEventListener('pointermove', e => {
      const r = this.canvas.getBoundingClientRect();
      this.pointer = new THREE.Vector2((e.clientX - r.left) / r.width * 2 - 1, -((e.clientY - r.top) / r.height) * 2 + 1);
      this.T.placeTip(this.tip, this.canvas, e);
    });
    this.canvas.addEventListener('pointerleave', () => { this.pointer = null; });
    this.canvas.addEventListener('pointerdown', () => { this.dragging = true; });
    addEventListener('pointerup', () => { this.dragging = false; });
    this.ready = this.init();
  }

  async init() {
    try {
      this.mod = await this.T.loadRuntime();
      this.src = await this.T.demo(this.o.file);
      this.meta = this.T.parseMeta(this.src);
      if (this.o.code) this.T.renderCode(this.o.code, this.src, this.o.codeRange);
      try { this.setupScene(); } catch (e) { throw new Error('This slide needs WebGL, which this browser has disabled.\n' + (e.message || e)); }
      this.begin();
      if (this.o.autoplay) this.play(); else this.draw();
    } catch (e) { this.fail(String(e.message || e)); }
  }
  fail(msg) { this.errEl.textContent = msg; this.errEl.classList.remove('hide'); }

  // ---------- scene ----------
  setupScene() {
    const r = this.renderer = new THREE.WebGLRenderer({ canvas: this.canvas, antialias: true, alpha: true });
    r.setClearColor(0x000000, 0);
    this.scene = new THREE.Scene();
    this.camera = new THREE.PerspectiveCamera(30, 1, 0.5, 400);
    // looking a little left of centre puts the stack right, leaving room for the layer labels
    this.target = new THREE.Vector3(-3.6, 4.4, 0);
    this.controls = new OrbitControls(this.camera, this.canvas);
    Object.assign(this.controls, { enableDamping: true, dampingFactor: 0.08, enablePan: false, minDistance: 18, maxDistance: 90, maxPolarAngle: Math.PI * 0.49 });
    this.controls.target.copy(this.target);
    this.controls.addEventListener('start', () => { this.userMoved = true; });
    this.resetView();

    this.scene.add(new THREE.HemisphereLight(0xe8fff4, 0x0b1512, 1.5));
    const sun = new THREE.DirectionalLight(0xffffff, 1.9); sun.position.set(9, 24, 14); this.scene.add(sun);
    const rim = new THREE.DirectionalLight(0x9fe8d0, 0.6); rim.position.set(-14, 8, -12); this.scene.add(rim);

    this.tileGeo = new THREE.BoxGeometry(0.94, 1, 0.94).translate(0, 0.5, 0);
    this.frameGeo = frameGeometry();
    this.unitCyl = new THREE.CylinderGeometry(1, 1, 1, 10, 1);
    const glow = () => new THREE.MeshBasicMaterial({ blending: THREE.AdditiveBlending, transparent: true, depthWrite: false, toneMapped: false });
    this.mats = { tile: new THREE.MeshStandardMaterial({ roughness: 0.75, metalness: 0.05 }), glow: glow(), glowFront: glow() };
    this.mats.glowFront.depthTest = false;

    this.frames = new THREE.InstancedMesh(this.frameGeo, this.mats.glow, MAX_FX);
    this.beams = new THREE.InstancedMesh(this.unitCyl, this.mats.glow, MAX_FX);
    this.sparks = new THREE.InstancedMesh(new THREE.SphereGeometry(1, 14, 10), this.mats.glowFront, MAX_FX);
    this.nodes = new THREE.InstancedMesh(new THREE.SphereGeometry(1, 28, 18),
      new THREE.MeshStandardMaterial({ roughness: 0.35, emissive: 0x2a3a33 }), 96);
    this.edges = new THREE.InstancedMesh(this.unitCyl, new THREE.MeshStandardMaterial({ color: C_EDGE, emissive: 0x6b5a18, roughness: 0.5 }), 192);
    this.halo = new THREE.InstancedMesh(new THREE.SphereGeometry(1, 20, 14), this.mats.glow, 4);
    [this.frames, this.beams, this.sparks, this.nodes, this.edges, this.halo].forEach(m => {
      m.frustumCulled = false; m.count = 0; this.scene.add(m);
      // instance colours must exist before the first render compiles the shader
      if (m !== this.edges) m.setColorAt(0, C_MATCH);
    });
    this.frames.renderOrder = this.beams.renderOrder = 2; this.sparks.renderOrder = 3;
    this.stalks = new THREE.LineSegments(new THREE.BufferGeometry(),
      new THREE.LineBasicMaterial({ color: C_EDGE, transparent: true, opacity: 0.22, depthWrite: false }));
    this.stalks.geometry.setAttribute('position', new THREE.BufferAttribute(new Float32Array(96 * 6), 3));
    this.stalks.frustumCulled = false;
    this.scene.add(this.stalks);
  }

  resetView() {
    this.userMoved = false;
    this.sway(0);
    this.controls.update();
  }
  // a slow side-to-side drift until someone grabs the view
  sway(t) {
    const az = 0.5 + 0.28 * Math.sin(t * 0.18), pol = 1.08 + 0.04 * Math.sin(t * 0.13), d = 62;
    this.camera.position.set(Math.sin(az) * Math.sin(pol) * d, Math.cos(pol) * d, Math.cos(az) * Math.sin(pol) * d).add(this.target);
    this.camera.lookAt(this.target);
  }

  // (re)build the per-layer meshes for a w x h stack
  build(w, h) {
    this.w = w; this.h = h; const n = w * h;
    (this.layerObjs || []).forEach(o => { this.scene.remove(o); o.geometry && o.geometry !== this.tileGeo && o.geometry.dispose(); });
    this.layerObjs = [];
    this.cells = {};
    Object.keys(LAYER_Y).forEach(name => {
      const mesh = new THREE.InstancedMesh(this.tileGeo, this.mats.tile, n);
      mesh.frustumCulled = false;
      for (let i = 0; i < n; i++) { mesh.setMatrixAt(i, ZERO); mesh.setColorAt(i, BG); }
      this.scene.add(mesh); this.layerObjs.push(mesh);
      this.cells[name] = { mesh, key: new Array(n).fill(''), val: new Array(n).fill(null), born: new Float64Array(n), h: new Float32Array(n) };
    });
    // a glass plate and an outline under every layer, the graph's included
    [LAYER_Y.zones, LAYER_Y.level, GRAPH_Y].forEach((y, k) => {
      const pw = w + 0.8, ph = h + 0.8;
      const plate = new THREE.Mesh(new THREE.PlaneGeometry(pw, ph).rotateX(-Math.PI / 2),
        new THREE.MeshBasicMaterial({ color: k === 2 ? 0xf5dd7e : 0xcff5e6, transparent: true, opacity: k === 2 ? 0.035 : 0.05, depthWrite: false, side: THREE.DoubleSide }));
      plate.position.y = y - 0.03;
      const edge = new THREE.LineSegments(new THREE.EdgesGeometry(new THREE.PlaneGeometry(pw, ph).rotateX(-Math.PI / 2)),
        new THREE.LineBasicMaterial({ color: k === 2 ? 0xf5dd7e : 0xbfe9d9, transparent: true, opacity: 0.35 }));
      edge.position.y = y - 0.03;
      this.scene.add(plate, edge); this.layerObjs.push(plate, edge);
    });
    this.anchors = {
      zones: new THREE.Vector3(-w / 2 - 0.4, LAYER_Y.zones, h / 2 + 0.4),
      level: new THREE.Vector3(-w / 2 - 0.4, LAYER_Y.level, h / 2 + 0.4),
      map: new THREE.Vector3(-w / 2 - 0.4, GRAPH_Y, h / 2 + 0.4)
    };
    this.lbls.innerHTML =
      '<div class="lbl" data-k="map"><div><b>map</b><span>graph of level</span></div></div>' +
      '<div class="lbl" data-k="level"><div><b>level</b><span>grid of geo</span></div></div>' +
      '<div class="lbl" data-k="zones"><div><b>zones</b><span>grid of number</span></div></div>' +
      '<div class="tagA tag hide">?a</div><div class="tagB tag hide">?b</div>';
    this.lblEls = [...this.lbls.querySelectorAll('.lbl')];
    this.tagEls = [this.lbls.querySelector('.tagA'), this.lbls.querySelector('.tagB')];
    this.node = { n: 0, pos: [], target: [], born: [], size: [], edges: [], keys: new Set() };
  }
  cellPos(x, y, out = new THREE.Vector3()) { return out.set(x - this.w / 2 + 0.5, 0, y - this.h / 2 + 0.5); }
  topOf(layer, i) {
    const c = this.cells[layer];
    return LAYER_Y[layer] + (c ? c.h[i] : 0);
  }

  // ---------- run ----------
  begin() {
    if (this.id >= 0) this.mod.run_end(this.id);
    this.id = this.mod.run_begin(this.src, 'idea.lvs', this.seed, this.o.entry, undefined, undefined);
    if (this.id < 0) { this.fail(this.mod.run_last_error()); return; }
    this.errEl.classList.add('hide');
    this.fx = []; this.cur = null; this.growing = null; this.wait = 0; this.reseedAt = 0;
    this.graph = null;
    this.state = JSON.parse(this.mod.run_state(this.id));
    // run up to the first statement that does something visible (resize)
    while (!this.state.done && !(this.state.level && this.state.level.width)) this.state = JSON.parse(this.mod.run_step(this.id));
    const L = this.state.level;
    if (!this.cells || L.width !== this.w || L.height !== this.h) this.build(L.width, L.height);
    else Object.values(this.cells).forEach(c => { c.key.fill(''); c.val.fill(null); });
    this.node.n = 0; this.node.edges = []; this.node.keys = new Set();
    this.applyLevel(this.state.level, this.now());
    this.applyGraph(this.fetchGraph(), this.now());
    this.caption(this.state, '');
  }
  now() { return performance.now() / 1000; }
  fetchGraph() { return JSON.parse(this.mod.run_graph(this.id, 'map')); }
  stmtIndex(st) { const s = st.stack || []; return s.length ? s[s.length - 1].index : -1; }

  applyLevel(level, now) {
    const n = this.w * this.h;
    level.layers.forEach(layer => {
      const c = this.cells[layer.name]; if (!c) return;
      for (let i = 0; i < n; i++) {
        const v = layer.cells[i];
        const val = layer.isNumber ? v : (v.length ? v[0] : null);
        const key = val === null ? '' : String(val);
        if (key === c.key[i]) continue;
        c.key[i] = key; c.val[i] = val;
        // zones rise zone by zone; everything else pops in place
        c.born[i] = now + (layer.isNumber && val !== null ? (Math.abs(val) % 24) * 0.045 : 0);
        if (val !== null) c.mesh.setColorAt(i, layer.isNumber ? zoneColor(val) : _c.set((TAG[val] || TAG.F).color));
      }
      c.mesh.instanceColor.needsUpdate = true;
    });
  }

  applyGraph(gd, now) {
    this.graph = gd;
    const N = this.node, w = this.w;
    if (!gd || !gd.nodes) { N.n = 0; N.edges = []; N.keys = new Set(); return; }
    const sx = new Array(gd.nodes).fill(0), sz = new Array(gd.nodes).fill(0), cnt = new Array(gd.nodes).fill(0);
    gd.cells.forEach((id, i) => { if (id < 0) return; sx[id] += i % w; sz[id] += Math.floor(i / w); cnt[id]++; });
    for (let id = 0; id < gd.nodes; id++) {
      const t = this.cellPos(sx[id] / cnt[id], sz[id] / cnt[id]); t.y = GRAPH_Y + 0.55;
      if (!N.target[id]) { N.target[id] = new THREE.Vector3(); N.pos[id] = t.clone(); N.born[id] = now; }
      else if (id >= N.n) { N.pos[id].copy(t); N.born[id] = now; }
      N.target[id].copy(t); N.size[id] = cnt[id];
    }
    N.n = gd.nodes;
    N.edges = []; N.keys = new Set();
    gd.adj.forEach((nb, a) => nb.forEach(b => { if (b > a) { N.edges.push([a, b]); N.keys.add(a + '-' + b); } }));
  }

  // pull applications per the pace of their statement; returns after one animated application
  pull(now) {
    for (let k = 0; k < 400; k++) {
      const st = JSON.parse(this.mod.run_step(this.id));
      this.state = st;
      if (st.done) {
        this.applyLevel(st.level, now); this.applyGraph(this.fetchGraph(), now);
        this.caption(st, ''); this.wait = now + 0.2;
        if (this.o.loop && this.playing) this.reseedAt = now + this.o.endHold;
        return;
      }
      if (st.atStatementBoundary && !(st.highlights || []).length) {
        this.applyLevel(st.level, now); this.applyGraph(this.fetchGraph(), now);
        this.caption(st, ''); this.wait = now + this.o.hold; return;
      }
      const p = this.o.pace[this.stmtIndex(st)] || {};
      this.application(st, p, now);
      if (p.dur || k + 1 >= (p.batch || 1)) return;
    }
  }

  application(st, p, now) {
    const hl = st.highlights || [], names = st.level.layers.map(l => l.name);
    const prevGraph = this.graph;
    const gd = this.fetchGraph();
    const a = { st, gd, t0: now, end: now + (p.dur || 0), writeAt: p.writeAt ? now + p.writeAt : 0, wrote: false };
    const seen = new Set(), match = [], write = [];
    hl.forEach(h => {
      const k = h.what + h.layer + ',' + h.x + ',' + h.y; if (seen.has(k)) return; seen.add(k);
      (h.what === 'write' ? write : match).push({ layer: names[h.layer], x: h.x, y: h.y, i: h.y * this.w + h.x });
    });
    const life = p.fx || 0.45;
    match.forEach(m => this.fx.push({ kind: 'frame', color: C_MATCH, layer: m.layer, i: m.i, x: m.x, y: m.y, t0: now, life: a.writeAt ? p.writeAt + 0.5 : life }));
    a.write = write; a.life = life;
    // a grid read on one layer feeding a write on another: a beam up the stack
    write.forEach(wc => {
      const m = match.find(m => m.layer !== wc.layer && m.x === wc.x && m.y === wc.y);
      if (!m) return;
      const from = this.cellPos(m.x, m.y); from.y = this.topOf(m.layer, m.i) + 0.05;
      const to = this.cellPos(wc.x, wc.y); to.y = LAYER_Y[wc.layer] + 0.1;
      this.fx.push({ kind: 'beam', a: from, b: to, color: C_MATCH, t0: now, life: life + 0.15, travel: Math.min(0.3, life * 0.6) });
    });
    // a graph read: beams from the pattern's end cells up to the nodes bound to ?a and ?b
    a.bound = [];
    if (p.graph && prevGraph && prevGraph.cells) {
      const ends = match.filter(m => m.layer === 'level' && prevGraph.cells[m.i] >= 0);
      [ends[0], ends[ends.length - 1]].forEach((m, k) => {
        if (!m) return;
        const id = prevGraph.cells[m.i];
        const from = this.cellPos(m.x, m.y); from.y = this.topOf('level', m.i) + 0.05;
        const to = this.node.pos[id] ? this.node.pos[id].clone() : from.clone().setY(GRAPH_Y);
        this.fx.push({ kind: 'beam', a: from, b: to, color: C_MATCH, t0: now + 0.15 + k * 0.12, life: p.writeAt + 0.4, travel: 0.4 });
        this.fx.push({ kind: 'tag', which: k, node: id, t0: now + 0.35 + k * 0.12, life: p.writeAt + 0.3 });
        this.fx.push({ kind: 'halo', node: id, t0: now + 0.35 + k * 0.12, life: p.writeAt + 0.3 });
        a.bound.push(id);
      });
    }
    if (p.graph && a.bound.length === 2) {
      this.caption(st, '<span class="tk-var">?a</span> = room ' + a.bound[0] + ' · <span class="tk-var">?b</span> = room ' + a.bound[1] +
        ' · <span class="tk-fn">reachable</span>(a, b) = <span class="tk-num">false</span>');
    } else this.caption(st, '');
    this.cur = a;
    if (!a.writeAt) this.doWrite(now);
  }

  doWrite(now) {
    const a = this.cur; if (!a || a.wrote) return;
    a.wrote = true;
    const before = new Set(this.node.keys);
    this.applyLevel(a.st.level, now);
    this.applyGraph(a.gd, now);
    a.write.forEach(wc => this.fx.push({ kind: 'frame', color: C_WRITE, layer: wc.layer, i: wc.i, x: wc.x, y: wc.y, t0: now, life: a.writeAt ? 1.0 : a.life }));
    if (a.writeAt) {
      const added = [...this.node.keys].filter(k => !before.has(k));
      if (added.length) this.growing = { keys: new Set(added), t0: now, dur: 0.55 };
      if (a.bound.length === 2) this.bindEl.innerHTML += '<br><span class="tk-op">=&gt;</span> level[* <b style="color:#ff3df2">D</b> *] · map re-extracted, +' + added.length + ' edge';
    }
  }

  caption(st, bind) {
    const idx = this.stmtIndex(st);
    const ln = idx >= 0 ? (this.meta.seqs[this.o.entry] || [])[idx] : undefined;
    const text = st.done ? 'done' : ln !== undefined ? this.meta.lines[ln].trim() : '';
    if (text !== this.lastStmt) {
      this.lastStmt = text;
      this.stmtEl.innerHTML = st.done ? '<span class="muted">done · seed ' + this.seed + '</span>' : this.T.hlLine(text);
      const pre = this.o.code;
      if (pre) {
        pre.querySelectorAll('.ln.cur').forEach(e => e.classList.remove('cur'));
        const el = ln !== undefined && !st.done && pre.querySelector('.ln[data-line="' + ln + '"]');
        if (el) el.classList.add('cur');
      }
      if (this.o.onStatement) this.o.onStatement(st.done ? -1 : idx);
    }
    this.bindEl.innerHTML = bind;
  }

  // ---------- frame loop ----------
  visible() { return this.host.closest('.slide').classList.contains('active'); }
  loop() {
    if (this.raf || !this.renderer) return;
    const frame = () => {
      if (!this.visible()) { this.raf = null; return; }
      this.raf = requestAnimationFrame(frame);
      this.tick(this.now());
      this.render(this.now());
    };
    this.raf = requestAnimationFrame(frame);
  }
  tick(now) {
    if (this.id < 0) return;
    if (this.reseedAt && now >= this.reseedAt) { this.reseedAt = 0; if (this.playing) { this.reseed(); return; } }
    if (this.cur && now < this.cur.end) {
      if (this.cur.writeAt && now >= this.cur.writeAt) this.doWrite(now);
      return;
    }
    if (this.cur) { this.doWrite(now); this.cur = null; }
    if (now < this.wait || this.state.done) return;
    if (this.playing || this.stepOnce) { this.stepOnce = false; this.pull(now); }
  }

  render(now) {
    const r = this.renderer, cw = this.canvas.clientWidth, ch = this.canvas.clientHeight;
    if (!cw || !ch) return;
    const pr = this.T.pixelScale(this.canvas);
    if (cw !== this.cw || ch !== this.ch || pr !== this.pr) {
      this.cw = cw; this.ch = ch; this.pr = pr;
      r.setPixelRatio(pr); r.setSize(cw, ch, false);
      this.camera.aspect = cw / ch; this.camera.updateProjectionMatrix();
    }
    if (!this.userMoved) this.sway(now);
    this.controls.update();
    if (!this.cells) { r.render(this.scene, this.camera); return; }

    // cells: height eases in from the cell's birth
    Object.entries(this.cells).forEach(([name, c]) => {
      const n = this.w * this.h, base = LAYER_Y[name];
      for (let i = 0; i < n; i++) {
        const v = c.val[i];
        if (v === null) { c.h[i] = 0; c.mesh.setMatrixAt(i, ZERO); continue; }
        const full = name === 'zones' ? ZONE_H : (TAG[v] || TAG.F).h;
        const t = (now - c.born[i]) / 0.32;
        if (t <= 0) { c.h[i] = 0; c.mesh.setMatrixAt(i, ZERO); continue; }
        const hh = full * easeBack(t), xz = 0.6 + 0.4 * easeOut(t);
        c.h[i] = hh;
        this.cellPos(i % this.w, Math.floor(i / this.w), _p).y = base;
        _m.compose(_p, _q.identity(), _s.set(xz, Math.max(0.001, hh), xz));
        c.mesh.setMatrixAt(i, _m);
      }
      c.mesh.instanceMatrix.needsUpdate = true;
    });

    // graph: nodes ease to their region's centroid, new edges grow
    const N = this.node;
    for (let id = 0; id < N.n; id++) N.pos[id].lerp(N.target[id], 0.2);
    for (let id = 0; id < N.n; id++) {
      const s = 0.42 * easeBack((now - N.born[id]) / 0.35) * (0.85 + 0.06 * Math.sqrt(N.size[id] || 1));
      _m.compose(N.pos[id], _q.identity(), _s.set(s, s, s)); this.nodes.setMatrixAt(id, _m);
      this.nodes.setColorAt(id, C_NODE);
    }
    this.nodes.count = N.n; this.nodes.instanceMatrix.needsUpdate = true;
    if (this.nodes.instanceColor) this.nodes.instanceColor.needsUpdate = true;
    const g = this.growing && now - this.growing.t0 < this.growing.dur ? this.growing : null;
    N.edges.forEach(([a, b], k) => {
      let to = N.pos[b];
      if (g && g.keys.has(a + '-' + b)) to = _d.copy(N.pos[a]).lerp(N.pos[b], easeOut((now - g.t0) / g.dur)).clone();
      setSegment(this.edges, k, N.pos[a], to, 0.11);
    });
    this.edges.count = N.edges.length; this.edges.instanceMatrix.needsUpdate = true;
    const sp = this.stalks.geometry.attributes.position;
    for (let id = 0; id < N.n; id++) {
      const p = N.pos[id];
      sp.setXYZ(id * 2, p.x, p.y, p.z); sp.setXYZ(id * 2 + 1, N.target[id].x, LAYER_Y.level + 0.2, N.target[id].z);
    }
    sp.needsUpdate = true; this.stalks.geometry.setDrawRange(0, N.n * 2);

    // effects
    this.fx = this.fx.filter(f => now - f.t0 < f.life);
    let nf = 0, nb = 0, ns = 0, nh = 0;
    const tags = [null, null];
    this.fx.forEach(f => {
      const age = now - f.t0; if (age < 0) return;
      const fade = Math.min(1, age / 0.08) * (1 - clamp01((age - (f.life - 0.25)) / 0.25));
      if (f.kind === 'frame' && nf < MAX_FX) {
        this.cellPos(f.x, f.y, _p).y = this.topOf(f.layer, f.i) + 0.02;
        const s = 1.08 + 0.12 * (1 - easeOut(age / 0.2));
        _m.compose(_p, _q.identity(), _s.set(s, 1, s));
        this.frames.setMatrixAt(nf, _m); this.frames.setColorAt(nf, _c.copy(f.color).multiplyScalar(fade)); nf++;
      } else if (f.kind === 'beam' && nb < MAX_FX) {
        const t = easeOut(age / f.travel);
        const tip = _p.copy(f.a).lerp(f.b, t).clone();
        setSegment(this.beams, nb, f.a, tip, 0.045);
        this.beams.setColorAt(nb, _c.copy(f.color).multiplyScalar(0.7 * fade)); nb++;
        if (t < 1 && ns < MAX_FX) {
          _m.compose(tip, _q.identity(), _s.set(0.16, 0.16, 0.16));
          this.sparks.setMatrixAt(ns, _m); this.sparks.setColorAt(ns, _c.copy(f.color).multiplyScalar(fade)); ns++;
        }
      } else if (f.kind === 'halo' && nh < 4 && N.pos[f.node]) {
        const s = 0.7 + 0.06 * Math.sin(age * 9);
        _m.compose(N.pos[f.node], _q.identity(), _s.set(s, s, s));
        this.halo.setMatrixAt(nh, _m); this.halo.setColorAt(nh, _c.set('#c9a7ff').multiplyScalar(0.22 * fade)); nh++;
      } else if (f.kind === 'tag') tags[f.which] = { node: f.node, fade };
    });
    [[this.frames, nf], [this.beams, nb], [this.sparks, ns], [this.halo, nh]].forEach(([m, n]) => {
      m.count = n; m.instanceMatrix.needsUpdate = true; if (m.instanceColor) m.instanceColor.needsUpdate = true;
    });

    r.render(this.scene, this.camera);

    // HTML labels follow their anchors
    const proj = v => { _p.copy(v).project(this.camera); return [(_p.x + 1) / 2 * cw, (1 - _p.y) / 2 * ch]; };
    this.lblEls.forEach(el => {
      const [x, y] = proj(this.anchors[el.dataset.k]);
      el.style.transform = 'translate(' + x.toFixed(1) + 'px,' + y.toFixed(1) + 'px)';
    });
    this.tagEls.forEach((el, k) => {
      const t = tags[k];
      if (!t || !N.pos[t.node]) { el.classList.add('hide'); return; }
      const [x, y] = proj(_d.copy(N.pos[t.node]).add(_up));
      el.classList.remove('hide'); el.style.opacity = t.fade.toFixed(2);
      el.style.transform = 'translate(' + x.toFixed(1) + 'px,' + y.toFixed(1) + 'px)';
    });
    this.stateEl.textContent = (this.playing ? '▶' : '❚❚') + '  seed ' + this.seed;
    this.inspect();
  }

  // the inspector: what is under the pointer, a node of the graph or a cell of the stack
  inspect() {
    const tip = this.tip;
    if (!this.pointer || this.dragging || !this.cells || !this.state || !this.state.level) { tip.classList.add('hide'); return; }
    this.ray = this.ray || new THREE.Raycaster();
    this.ray.setFromCamera(this.pointer, this.camera);
    const targets = [this.nodes, this.cells.level.mesh, this.cells.zones.mesh];
    // instances grow and move: drop the cached bounds so the raycast sees where they are now
    targets.forEach(m => { m.boundingSphere = null; m.boundingBox = null; });
    const hit = this.ray.intersectObjects(targets, false)[0];
    if (!hit || hit.instanceId === undefined) { tip.classList.add('hide'); return; }
    const gd = this.graph, esc = this.T.esc;
    let html;
    if (hit.object === this.nodes) {
      const n = hit.instanceId;
      html = '<b>map · node ' + n + '</b><div><span>size</span>' + gd.size[n] + ' cells</div>' +
        '<div><span>degree</span>' + gd.adj[n].length + '</div><div><span>neighbours</span>' + (gd.adj[n].join(', ') || '·') + '</div>';
    } else {
      const i = hit.instanceId, x = i % this.w, y = Math.floor(i / this.w), lvl = this.state.level;
      const layer = hit.object === this.cells.level.mesh ? 'level' : 'zones';
      // the level as drawn: during a connect application that is the state before its write
      const shown = name => { const c = this.cells[name]; return c && c.val[i] !== null ? [c.val[i]] : []; };
      html = '<b>' + x + ', ' + y + '</b>' + lvl.layers.map(l =>
        '<div' + (l.name === layer ? ' class="on"' : '') + '><span>' + esc(l.name) + '</span>' +
        this.T.cellText(l, l.isNumber ? (this.cells[l.name] ? this.cells[l.name].val[i] : l.cells[i]) : shown(l.name)) + '</div>').join('');
      const n = gd && gd.cells ? gd.cells[i] : -1;
      html += '<div><span>map</span>' + (n < 0 ? '·' : 'node ' + n + ' <i>degree ' + gd.adj[n].length + '</i>') + '</div>';
    }
    tip.innerHTML = html;
    tip.classList.remove('hide');
  }

  // ---------- deck interface (same verbs as Live) ----------
  draw() { if (this.renderer) { this.render(this.now()); if (this.visible()) this.loop(); } }
  play() { this.playing = true; if (this.state && this.state.done) this.reseed(); this.loop(); }
  pause() { this.playing = false; }
  reseed() { this.seed = (this.seed * 1103515245 + 12345) % 100000 + 1; this.begin(); }
  act(a) {
    if (!this.mod || this.id < 0) return;
    if (a === 'play') return this.playing ? this.pause() : this.play();
    if (a === 'view') return this.resetView();
    this.pause();
    const now = this.now();
    if (a === 'step') { if (this.cur) { this.doWrite(now); this.cur = null; } this.wait = 0; this.stepOnce = true; }
    else if (a === 'next' || a === 'finish') {
      if (this.cur) { this.doWrite(now); this.cur = null; }
      while (!this.state.done) {
        this.state = JSON.parse(this.mod.run_step(this.id));
        if (a === 'next' && this.state.atStatementBoundary) break;
      }
      this.applyLevel(this.state.level, now); this.applyGraph(this.fetchGraph(), now);
      this.fx = []; this.caption(this.state, '');
    }
    else if (a === 'reseed') this.reseed();
    else if (a === 'reset') { this.seed = this.o.seed; this.begin(); }
    this.loop();
  }
}
