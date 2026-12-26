// The 3D view of a LevelScript run, shared by the site's widgets and the talk deck. js/ls-view.js
// imports it the first time a widget's 3D chip is switched on; it draws whatever that View draws,
// in its colours and views, from the same run states.
//
// Every drawn grid layer is a plate of the stack, in declaration order from the bottom; each shown
// graph is a plate above it, a node over each region, a faint stalk down to the layer it is read
// from. A rule application lights what it read (white) and wrote (magenta), with a beam where a
// read on one layer feeds a write on another; a node variable (state.bindings) gets a beam from
// its site up to the node it bound, a halo and its ?name. New edges grow once the write is in.
// Tag values stand as tall as their name says (walls full height, doors half, the rest flat
// tiles); a layer drawn as shapes stands as small blocks; a grid of number filled on its gradient
// (its @ramp) is a height map.
import * as THREE from '../vendor/three/three.module.min.js';
import { OrbitControls } from '../vendor/three/OrbitControls.js';

const LV = window.LsView;

// between grid plates (more for a large board, so the stack keeps its proportions); from the top
// grid to the first graph a little more
const GAP = 4.4, GAP_PER_CELL = 0.18, GRAPH_GAP = 1.18;
const FLAT = 0.14, MARK = 0.5, MARK_XZ = 0.55;
// how tall a tag value stands, by its name or @name
const TALL = /^(w|wall|walls|rock|rocks|stone|mountain|mountains|cliff|tree|trees|forest|pillar|block|solid|building|house)$/i;
const HALF = /^(d|door|doors|gate|hill|hills|bush|bushes|crate|chest|fence|table|statue)$/i;
const C_MATCH = new THREE.Color('#ffffff'), C_WRITE = new THREE.Color('#ff3df2');
const C_NODE = new THREE.Color('#eef4ee'), C_EDGE = new THREE.Color('#f5dd7e'), C_HALO = new THREE.Color('#c9a7ff');
const MAX_FX = 400, MAX_NODES = 256, MAX_EDGES = 768, MAX_HALO = 8, MAX_TAGS = 8;

const clamp01 = t => Math.max(0, Math.min(1, t));
const easeOut = t => 1 - Math.pow(1 - clamp01(t), 3);
const easeBack = t => { t = clamp01(t); const c = 1.9; return 1 + (c + 1) * Math.pow(t - 1, 3) + c * Math.pow(t - 1, 2); };
const light = () => document.documentElement.dataset.theme === 'light';
const backdrop = () => new THREE.Color(light() ? '#dfe7e2' : '#0e1a17');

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
const _up = new THREE.Vector3(0, 1, 0), _d = new THREE.Vector3(), _c = new THREE.Color(), _hsl = {};
const ZERO = new THREE.Matrix4().makeScale(0, 0, 0);

// a unit cylinder (along y, centred) stretched from a to b
function setSegment(mesh, i, a, b, r) {
  _d.subVectors(b, a); const len = _d.length();
  if (len < 1e-4) { mesh.setMatrixAt(i, ZERO); return; }
  _q.setFromUnitVectors(_up, _d.divideScalar(len));
  _p.addVectors(a, b).multiplyScalar(0.5);
  _m.compose(_p, _q, _s.set(r, len, r)); mesh.setMatrixAt(i, _m);
}

// the map's near-black values would vanish in shade: lift them to where the light shows them
function lifted(css) {
  const c = new THREE.Color(css);
  if (light()) return c;
  c.getHSL(_hsl);
  if (_hsl.l < 0.3) c.setHSL(_hsl.h, _hsl.s, 0.3);
  return c;
}

export class Stack3D {
  // view: the LsView.View whose run this draws; wrap: the element it covers (the canvas' box).
  // o.sway: drift side to side until someone grabs the view (the deck); o.aside: how far left of
  // the stack the camera looks, leaving room for the labels, as a fraction of the width;
  // o.fit: the camera's distance as a multiple of what keeps the stack's bounding sphere in view;
  // o.hint: false for none; o.onFrame(now): called every frame (a host's own pacing)
  constructor(view, wrap, o) {
    this.view = view; this.wrap = wrap;
    this.o = Object.assign({ sway: false, aside: 0.18, fit: 0.9, life: 0.45, hint: true }, o);
    this.fx = []; this.pending = null; this.key = ''; this.cells = null; this.gs = {};
    this.raf = null; this.busy = 0; this.userMoved = false; this.pointer = null; this.dragging = false;
    const el = this.el = document.createElement('div');
    el.className = 'ls3d';
    el.innerHTML = '<canvas></canvas><div class="lbls"></div>' +
      (this.o.hint ? '<div class="hint">' + (this.o.hint === true ? 'drag to orbit · scroll to zoom · double-click to reset' : this.o.hint) + '</div>' : '');
    wrap.prepend(el);
    this.canvas = el.querySelector('canvas'); this.lbls = el.querySelector('.lbls');
    try { this.setup(); } catch (e) { el.remove(); throw e; }
    this.frame = () => this.onFrame();
    this.canvas.addEventListener('pointermove', e => {
      const r = this.canvas.getBoundingClientRect();
      this.pointer = new THREE.Vector2((e.clientX - r.left) / r.width * 2 - 1, -((e.clientY - r.top) / r.height) * 2 + 1);
      this.lastEvent = e; this.kick();
    });
    this.canvas.addEventListener('pointerleave', () => { this.pointer = null; this.hover(null); });
    this.canvas.addEventListener('pointerdown', () => { this.dragging = true; this.hover(null); });
    this.canvas.addEventListener('dblclick', () => this.resetView());
    this.up = () => { this.dragging = false; };
    addEventListener('pointerup', this.up);
    // the box grows when the chips and legend wrap: draw again at the new size, even when idle
    if (window.ResizeObserver) { this.ro = new ResizeObserver(() => this.kick()); this.ro.observe(this.canvas); }
    this.theme = () => { this.key = ''; if (this.state) this.show(this.state); };
    document.addEventListener('ls-themechange', this.theme);
  }

  // ---------- scene ----------
  setup() {
    const r = this.renderer = new THREE.WebGLRenderer({ canvas: this.canvas, antialias: true, alpha: true });
    r.setClearColor(0x000000, 0);
    this.scene = new THREE.Scene();
    this.camera = new THREE.PerspectiveCamera(30, 1, 0.5, 2000);
    this.target = new THREE.Vector3(); this.dist = 60;
    this.controls = new OrbitControls(this.camera, this.canvas);
    Object.assign(this.controls, { enableDamping: true, dampingFactor: 0.08, enablePan: false, maxPolarAngle: Math.PI * 0.49 });
    this.controls.addEventListener('start', () => { this.userMoved = true; });
    this.controls.addEventListener('change', () => this.kick());

    this.scene.add(new THREE.HemisphereLight(0xe8fff4, 0x0b1512, 1.5));
    const sun = new THREE.DirectionalLight(0xffffff, 1.9); sun.position.set(9, 24, 14); this.scene.add(sun);
    const rim = new THREE.DirectionalLight(0x9fe8d0, 0.6); rim.position.set(-14, 8, -12); this.scene.add(rim);

    this.tileGeo = new THREE.BoxGeometry(0.94, 1, 0.94).translate(0, 0.5, 0);
    this.unitCyl = new THREE.CylinderGeometry(1, 1, 1, 10, 1);
    const glow = () => new THREE.MeshBasicMaterial({ blending: THREE.AdditiveBlending, transparent: true, depthWrite: false, toneMapped: false });
    this.mats = { tile: new THREE.MeshStandardMaterial({ roughness: 0.75, metalness: 0.05 }), glow: glow(), glowFront: glow() };
    this.mats.glowFront.depthTest = false;

    this.frames = new THREE.InstancedMesh(frameGeometry(), this.mats.glow, MAX_FX);
    this.beams = new THREE.InstancedMesh(this.unitCyl, this.mats.glow, MAX_FX);
    this.sparks = new THREE.InstancedMesh(new THREE.SphereGeometry(1, 14, 10), this.mats.glowFront, MAX_FX);
    this.nodes = new THREE.InstancedMesh(new THREE.SphereGeometry(1, 28, 18),
      new THREE.MeshStandardMaterial({ roughness: 0.35, emissive: 0x2a3a33 }), MAX_NODES);
    this.edges = new THREE.InstancedMesh(this.unitCyl, new THREE.MeshStandardMaterial({ color: C_EDGE, emissive: 0x6b5a18, roughness: 0.5 }), MAX_EDGES);
    this.halo = new THREE.InstancedMesh(new THREE.SphereGeometry(1, 20, 14), this.mats.glow, MAX_HALO);
    [this.frames, this.beams, this.sparks, this.nodes, this.edges, this.halo].forEach(m => {
      m.frustumCulled = false; m.count = 0; this.scene.add(m);
      // instance colours must exist before the first render compiles the shader
      if (m !== this.edges) m.setColorAt(0, C_MATCH);
    });
    this.frames.renderOrder = this.beams.renderOrder = 2; this.sparks.renderOrder = 3;
    this.stalks = new THREE.LineSegments(new THREE.BufferGeometry(),
      new THREE.LineBasicMaterial({ color: C_EDGE, transparent: true, opacity: 0.22, depthWrite: false }));
    this.stalks.geometry.setAttribute('position', new THREE.BufferAttribute(new Float32Array(MAX_NODES * 6), 3));
    this.stalks.frustumCulled = false;
    this.scene.add(this.stalks);
    this.ray = new THREE.Raycaster();
  }

  resetView() { this.userMoved = false; this.place(this.now()); this.controls.update(); this.kick(); }
  // the camera's resting place, and the deck's slow side-to-side drift around it
  place(t) {
    const s = this.o.sway ? 1 : 0;
    const az = 0.5 + s * 0.28 * Math.sin(t * 0.18), pol = 1.08 + s * 0.04 * Math.sin(t * 0.13), d = this.dist;
    this.camera.position.set(Math.sin(az) * Math.sin(pol) * d, Math.cos(pol) * d, Math.cos(az) * Math.sin(pol) * d).add(this.target);
    this.camera.lookAt(this.target);
  }

  // what is drawn, and where: the shown grid layers bottom up, then the shown graphs
  layout(lvl) {
    const V = this.view;
    const layers = lvl.layers.map((l, li) => ({ name: l.name, li, isNumber: l.isNumber, view: V.view(l, li) })).filter(e => e.view !== 'hidden');
    const byName = {};
    ((V.insp && V.insp.symbols && V.insp.symbols.graphs) || []).forEach(g => { byName[g.name] = g; });
    const graphs = (V.graphNames || []).filter(n => (V.o.graphs[n] || {}).show).map(n => ({ name: n, source: (byName[n] || {}).source }));
    const key = lvl.width + 'x' + lvl.height + '|' + layers.map(e => e.name + ':' + e.view).join(',') + '|' + graphs.map(g => g.name).join(',') + '|' + light();
    // prisms come and go without a rebuild (setGraphs draws them)
    graphs.forEach(g => { g.prisms = !!(V.o.graphs[g.name] || {}).prisms; });
    return { layers, graphs, key };
  }

  // (re)build the plates and meshes for a layout
  build(lvl, L) {
    const w = this.w = lvl.width, h = this.h = lvl.height, n = w * h;
    (this.layerObjs || []).forEach(o => { this.scene.remove(o); if (o.geometry !== this.tileGeo) o.geometry.dispose(); if (o.material !== this.mats.tile) o.material.dispose(); });
    Object.values(this.gs || {}).forEach(G => { G.gd = null; this.prisms(G); });
    this.layerObjs = []; this.cells = {}; this.gs = {}; this.fx = []; this.pending = null;
    this.key = L.key;
    const gap = Math.max(GAP, GAP_PER_CELL * Math.max(w, h));
    const top = Math.max(0, L.layers.length - 1) * gap;
    const plate = (y, graph) => {
      const pw = w + 0.8, ph = h + 0.8, lt = light();
      const col = graph ? 0xd9b23a : lt ? 0x2c5a4c : 0xcff5e6;
      const p = new THREE.Mesh(new THREE.PlaneGeometry(pw, ph).rotateX(-Math.PI / 2),
        new THREE.MeshBasicMaterial({ color: col, transparent: true, opacity: graph ? 0.035 : lt ? 0.07 : 0.05, depthWrite: false, side: THREE.DoubleSide }));
      p.position.y = y - 0.03;
      const e = new THREE.LineSegments(new THREE.EdgesGeometry(new THREE.PlaneGeometry(pw, ph).rotateX(-Math.PI / 2)),
        new THREE.LineBasicMaterial({ color: graph ? 0xd9b23a : lt ? 0x2c5a4c : 0xbfe9d9, transparent: true, opacity: 0.35 }));
      e.position.y = y - 0.03;
      this.scene.add(p, e); this.layerObjs.push(p, e);
    };
    const anchor = y => new THREE.Vector3(-w / 2 - 0.4, y, h / 2 + 0.4);
    const types = {};
    ((this.view.insp && this.view.insp.symbols && this.view.insp.symbols.layers) || []).forEach(l => { types[l.name] = l.type; });
    const labels = [];
    L.layers.forEach((e, k) => {
      const mesh = new THREE.InstancedMesh(this.tileGeo, this.mats.tile, n), bg = backdrop();
      mesh.frustumCulled = false;
      for (let i = 0; i < n; i++) { mesh.setMatrixAt(i, ZERO); mesh.setColorAt(i, bg); }
      this.scene.add(mesh); this.layerObjs.push(mesh);
      const y = k * gap;
      this.cells[e.name] = { e, y, mesh, key: new Array(n).fill(''), look: new Array(n).fill(null), born: new Float64Array(n), h: new Float32Array(n) };
      plate(y, false);
      labels.push({ k: e.name, at: anchor(y), html: '<b>' + LV.esc(e.name) + '</b><span>grid of ' + LV.esc(types[e.name] || (e.isNumber ? 'number' : '?')) + '</span>' });
    });
    L.graphs.forEach((g, k) => {
      const y = top + gap * GRAPH_GAP + k * gap;
      this.gs[g.name] = { name: g.name, y, source: g.source, prism: null, n: 0, pos: [], target: [], born: [], size: [], color: [], edges: [], keys: new Set(), grow: null, gd: null };
      plate(y, true);
      labels.push({ k: g.name, graph: true, at: anchor(y), html: '<b>' + LV.esc(g.name) + '</b><span>graph of ' + LV.esc(g.source || '?') + '</span>' });
    });
    this.labels = labels;
    this.lbls.innerHTML = labels.map(l => '<div class="lbl' + (l.graph ? ' graph' : '') + '"><div>' + l.html + '</div></div>').join('') +
      Array.from({ length: MAX_TAGS }, () => '<div class="tag hide"></div>').join('');
    this.lblEls = [...this.lbls.querySelectorAll('.lbl')];
    this.tagEls = [...this.lbls.querySelectorAll('.tag')];
    // frame the stack: its bounding sphere fills the view
    const H = (L.graphs.length ? top + gap * GRAPH_GAP + (L.graphs.length - 1) * gap : top) + 1;
    this.target.set(-this.o.aside * w, H * (this.o.sway ? 0.45 : 0.38), 0);
    const R = 0.5 * Math.sqrt(w * w + h * h + H * H);
    this.dist = R / Math.sin(this.camera.fov / 2 * Math.PI / 180) * this.o.fit;
    Object.assign(this.controls, { minDistance: this.dist * 0.3, maxDistance: this.dist * 1.8 });
    this.controls.target.copy(this.target);
    if (!this.userMoved) this.place(this.now());
  }
  cellPos(x, y, out = new THREE.Vector3()) { return out.set(x - this.w / 2 + 0.5, 0, y - this.h / 2 + 0.5); }
  topOf(layer, i) { const c = this.cells[layer]; return c ? c.y + (i >= 0 ? c.h[i] : 0) : 0; }

  // how one cell stands: colour, height, footprint; null when empty
  look(e, layer, cell) {
    const V = this.view, v = e.view;
    if (layer.isNumber ? cell === null : !cell.length) return null;
    if (layer.isNumber) {
      if (v === 'diverge') {
        const r = V.rampRange[layer.name] || { lo: 0, hi: 0 };
        const t = Math.abs(cell) / Math.max(1, Math.max(-r.lo, r.hi));
        return { col: new THREE.Color(V.viewColor(layer, v, cell)), h: 0.12 + 1.3 * t, xz: 1 };
      }
      if (v === 'fill' && V.rampOf(layer))
        return { col: new THREE.Color(V.color(layer, cell)), h: 0.12 + 1.3 * V.rampT(layer, cell), xz: 1 };
      return { col: new THREE.Color(V.color(layer, cell)).lerp(backdrop(), v === 'faint' ? 0.75 : 0.5), h: FLAT, xz: 1 };
    }
    const name = cell[0], shown = V.displayName(V.layerTag[layer.name], name) || '';
    const col = lifted(V.color(layer, cell));
    if (v === 'faint') col.lerp(backdrop(), 0.7);
    if (v === 'border') col.lerp(backdrop(), 0.5);
    if (v === 'shape' || v === 'corner' || v === 'text') return { col, h: MARK, xz: MARK_XZ };
    const h = TALL.test(name) || TALL.test(shown) ? 0.95 : HALF.test(name) || HALF.test(shown) ? 0.45 : FLAT;
    return { col, h, xz: 1 };
  }

  setLevel(lvl, now, animate) {
    this.level = lvl;
    const n = this.w * this.h;
    Object.values(this.cells).forEach(c => {
      const layer = lvl.layers[c.e.li]; if (!layer) return;
      const changed = [];
      for (let i = 0; i < n; i++) {
        const look = this.look(c.e, layer, layer.cells[i]);
        const key = look ? look.col.getHexString() + look.h.toFixed(2) + look.xz : '';
        if (key === c.key[i]) continue;
        c.key[i] = key; c.look[i] = look; changed.push(i);
        if (look) c.mesh.setColorAt(i, look.col);
      }
      // a whole layer at once (an operation, a first frame) rises value by value; a few cells pop
      const wave = animate && changed.length > n / 4;
      changed.forEach(i => {
        const v = layer.cells[i], val = layer.isNumber ? v : null;
        c.born[i] = !animate ? now - 1 : now + (wave ? (val !== null ? Math.abs(val) % 24 : (i % this.w + Math.floor(i / this.w)) % 24) * 0.035 : 0);
      });
      c.mesh.instanceColor.needsUpdate = true;
    });
  }

  graphOf(name) { try { return this.view.o.graphOf ? this.view.o.graphOf(name) : null; } catch (e) { return null; } }

  // each shown graph as the run has it now; edges new since the last call grow
  setGraphs(now, grow) {
    const w = this.w;
    Object.entries(this.gs).forEach(([name, G]) => {
      const gd = G.gd = this.graphOf(name);
      if (!gd || !gd.nodes) { G.n = 0; G.edges = []; G.keys = new Set(); return; }
      const sx = new Array(gd.nodes).fill(0), sz = new Array(gd.nodes).fill(0), cnt = new Array(gd.nodes).fill(0);
      gd.cells.forEach((id, i) => { if (id < 0) return; sx[id] += i % w; sz[id] += Math.floor(i / w); cnt[id]++; });
      // nodes take the colour of the layer the host names for this graph (its first value in the region)
      const colName = (this.view.o.graphs[name] || {}).color;
      const colLayer = colName && this.level ? this.level.layers.find(l => l.name === colName) : null;
      for (let id = 0; id < gd.nodes && id < MAX_NODES; id++) {
        const t = this.cellPos(sx[id] / cnt[id], sz[id] / cnt[id]); t.y = G.y + 0.55;
        if (!G.target[id]) { G.target[id] = new THREE.Vector3(); G.pos[id] = t.clone(); G.born[id] = now; }
        else if (id >= G.n) { G.pos[id].copy(t); G.born[id] = now; }
        G.target[id].copy(t); G.size[id] = cnt[id];
        let col = C_NODE;
        if (colLayer) for (let i = 0; i < gd.cells.length; i++) if (gd.cells[i] === id && !(colLayer.isNumber ? colLayer.cells[i] === null : !colLayer.cells[i].length)) { col = new THREE.Color(this.view.color(colLayer, colLayer.cells[i])); break; }
        G.color[id] = col;
      }
      G.n = Math.min(gd.nodes, MAX_NODES);
      const before = G.keys;
      G.edges = []; G.keys = new Set();
      gd.adj.forEach((nb, a) => nb.forEach(b => { if (b > a && a < G.n && b < G.n) { G.edges.push([a, b]); G.keys.add(a + '-' + b); } }));
      const added = grow && before.size ? [...G.keys].filter(k => !before.has(k)) : [];
      G.grow = added.length ? { keys: new Set(added), t0: now, dur: 0.55 } : G.grow;
      G.added = added.length;
      this.prisms(G, now);
    });
  }

  // A node's region as a prism: its outline walls from the layer the graph is read from up to the
  // graph's plate, see-through in the node's colour, rimmed at both ends. Rebuilt with the graph.
  prisms(G, now) {
    if (G.prism) { G.prism.forEach(o => { this.scene.remove(o); o.geometry.dispose(); o.material.dispose(); }); G.prism = null; }
    const gd = G.gd;
    if (!(this.view.o.graphs[G.name] || {}).prisms || !gd || !gd.nodes) return;
    const w = this.w, h = this.h, src = this.cells[G.source];
    const y0 = (src ? src.y : 0) + FLAT + 0.01, y1 = G.y - 0.03;
    const wall = [], wcol = [], rim = [], rcol = [];
    const node = (x, z) => x < 0 || z < 0 || x >= w || z >= h ? -1 : gd.cells[z * w + x];
    for (let z = 0; z < h; z++) for (let x = 0; x < w; x++) {
      const id = gd.cells[z * w + x];
      if (id < 0 || id >= G.n) continue;
      const c = G.color[id] || C_NODE, X = x - w / 2, Z = z - h / 2;
      // each side of the cell on the region's outline: [x0, z0, x1, z1]
      [[0, -1, X, Z, X + 1, Z], [0, 1, X + 1, Z + 1, X, Z + 1], [-1, 0, X, Z + 1, X, Z], [1, 0, X + 1, Z, X + 1, Z + 1]].forEach(([dx, dz, ax, az, bx, bz]) => {
        if (node(x + dx, z + dz) === id) return;
        wall.push(ax, y0, az, bx, y0, bz, bx, y1, bz, ax, y0, az, bx, y1, bz, ax, y1, az);
        for (let k = 0; k < 6; k++) wcol.push(c.r, c.g, c.b);
        rim.push(ax, y0, az, bx, y0, bz, ax, y1, az, bx, y1, bz);
        for (let k = 0; k < 4; k++) rcol.push(c.r, c.g, c.b);
      });
    }
    const geo = (pos, col) => {
      const g = new THREE.BufferGeometry();
      g.setAttribute('position', new THREE.Float32BufferAttribute(pos, 3));
      g.setAttribute('color', new THREE.Float32BufferAttribute(col, 3));
      return g;
    };
    const walls = new THREE.Mesh(geo(wall, wcol), new THREE.MeshBasicMaterial({ vertexColors: true, transparent: true, opacity: light() ? 0.16 : 0.1,
      side: THREE.DoubleSide, depthWrite: false }));
    const rims = new THREE.LineSegments(geo(rim, rcol), new THREE.LineBasicMaterial({ vertexColors: true, transparent: true, opacity: 0.55, depthWrite: false }));
    walls.renderOrder = rims.renderOrder = 1;
    walls.frustumCulled = rims.frustumCulled = false;
    this.scene.add(walls, rims);
    G.prism = [walls, rims];
  }

  // ---------- a run state ----------
  // p.life: how long an application's light stays (s); p.writeDelay: show the read first and the
  // write this much later (a host pacing one application at a time); p.onWrite(addedEdges)
  show(state, p) {
    p = p || {};
    const now = this.now(), V = this.view;
    this.flush(now);
    if (!state || !state.level || !state.level.width) return;
    // the inspector reads the View's state (the site's render set it already)
    if (V.last !== state) { V.last = state; V.graphCache = {}; }
    const lvl = state.level;
    V.widenRanges(lvl);
    const L = this.layout(lvl), fresh = L.key !== this.key;
    const prismKey = L.graphs.map(g => g.prisms).join(',');
    if (!fresh && prismKey !== this.prismKey) { this.prismKey = prismKey; Object.values(this.gs).forEach(G => this.prisms(G, now)); this.kick(); }
    this.prismKey = prismKey;
    if (fresh) this.build(lvl, L);
    this.state = state;
    if (fresh) { this.setLevel(lvl, now, true); this.setGraphs(now, false); this.kick(now + 2); return; }
    const life = p.life || this.o.life, names = lvl.layers.map(l => l.name);
    const seen = new Set(), match = [], write = [];
    (state.done ? [] : state.highlights || []).forEach(h => {
      const name = names[h.layer]; if (!this.cells[name]) return;
      const k = h.what + name + ',' + h.x + ',' + h.y; if (seen.has(k)) return; seen.add(k);
      (h.what === 'write' ? write : match).push({ layer: name, x: h.x, y: h.y, i: h.y * this.w + h.x });
    });
    const hold = p.writeDelay ? p.writeDelay + 0.5 : life;
    match.forEach(m => this.fx.push({ kind: 'frame', color: C_MATCH, layer: m.layer, i: m.i, x: m.x, y: m.y, t0: now, life: hold }));
    // a read on one layer feeding a write on another: a beam up (or down) the stack
    write.forEach(wc => {
      const m = match.find(m => m.layer !== wc.layer && m.x === wc.x && m.y === wc.y);
      if (!m) return;
      const from = this.cellPos(m.x, m.y); from.y = this.topOf(m.layer, m.i) + 0.05;
      const to = this.cellPos(wc.x, wc.y); to.y = this.cells[wc.layer].y + 0.1;
      this.fx.push({ kind: 'beam', a: from, b: to, color: C_MATCH, t0: now, life: life + 0.15, travel: Math.min(0.3, life * 0.6) });
    });
    // node variables: from their site up to the node they bound, labelled
    this.bound = [];
    (state.done ? [] : state.bindings || []).forEach(b => {
      const G = b.graph && this.gs[b.graph];
      if (!G || !(b.node >= 0) || !G.pos[b.node]) return;
      const k = this.bound.length, t0 = now + 0.15 + k * 0.12, keep = p.writeDelay ? p.writeDelay + 0.4 : life + 0.35;
      const src = names[b.layer];
      if (b.x >= 0 && this.cells[src]) {
        const i = b.y * this.w + b.x, from = this.cellPos(b.x, b.y); from.y = this.topOf(src, i) + 0.05;
        this.fx.push({ kind: 'beam', a: from, b: G.pos[b.node].clone(), color: C_MATCH, t0, life: keep, travel: Math.min(0.4, keep * 0.6) });
      }
      this.fx.push({ kind: 'tag', label: '?' + b.name, graph: b.graph, node: b.node, t0: t0 + 0.2, life: keep - 0.1 });
      this.fx.push({ kind: 'halo', graph: b.graph, node: b.node, t0: t0 + 0.2, life: keep - 0.1 });
      this.bound.push(b);
    });
    const a = { state, write, life: p.writeDelay ? 1.0 : life, onWrite: p.onWrite };
    if (p.writeDelay) this.pending = Object.assign(a, { at: now + p.writeDelay });
    else this.applyWrite(a, now);
    this.kick(now + Math.max(life, p.writeDelay || 0) + 1);
  }
  applyWrite(a, now) {
    this.setLevel(a.state.level, now, true);
    this.setGraphs(now, true);
    a.write.forEach(wc => this.fx.push({ kind: 'frame', color: C_WRITE, layer: wc.layer, i: wc.i, x: wc.x, y: wc.y, t0: now, life: a.life }));
    if (a.onWrite) a.onWrite(Object.values(this.gs).reduce((s, G) => s + (G.added || 0), 0));
  }
  // a write still waiting is done now
  flush(now) { const a = this.pending; if (a) { this.pending = null; this.applyWrite(a, now || this.now()); } }
  clearFx() { this.flush(); this.fx = []; this.kick(); }

  // ---------- frames: drawn while something moves, then idle ----------
  now() { return performance.now() / 1000; }
  kick(until) {
    this.busy = Math.max(this.busy, until || this.now() + 0.3);
    if (!this.raf && !this.disposed) this.raf = requestAnimationFrame(this.frame);
  }
  onFrame() {
    this.raf = null;
    if (this.disposed || !this.canvas.clientWidth) return;   // hidden (another slide): the host kicks it again
    const now = this.now();
    if (this.o.onFrame) this.o.onFrame(now);
    if (this.pending && now >= this.pending.at) this.flush(now);
    const moved = this.render(now);
    // (a kick during this frame may have asked for the next one already)
    if (!this.raf && (moved || now < this.busy || this.pending || this.pointer || (this.o.sway && !this.userMoved) || this.o.onFrame))
      this.raf = requestAnimationFrame(this.frame);
  }

  render(now) {
    const r = this.renderer, cw = this.canvas.clientWidth, ch = this.canvas.clientHeight;
    if (!cw || !ch) return false;
    const pr = LV.pixelScale(this.canvas);
    if (cw !== this.cw || ch !== this.ch || pr !== this.pr) {
      this.cw = cw; this.ch = ch; this.pr = pr;
      r.setPixelRatio(pr); r.setSize(cw, ch, false);
      this.camera.aspect = cw / ch; this.camera.updateProjectionMatrix();
    }
    if (!this.userMoved && this.o.sway) this.place(now);
    const moved = this.controls.update();
    if (!this.cells) { r.render(this.scene, this.camera); return moved; }

    // cells: height eases in from the cell's birth
    const n = this.w * this.h;
    Object.values(this.cells).forEach(c => {
      for (let i = 0; i < n; i++) {
        const lk = c.look[i];
        if (!lk) { c.h[i] = 0; c.mesh.setMatrixAt(i, ZERO); continue; }
        const t = (now - c.born[i]) / 0.32;
        if (t <= 0) { c.h[i] = 0; c.mesh.setMatrixAt(i, ZERO); continue; }
        const hh = lk.h * easeBack(t), xz = lk.xz * (0.6 + 0.4 * easeOut(t));
        c.h[i] = hh;
        this.cellPos(i % this.w, Math.floor(i / this.w), _p).y = c.y;
        _m.compose(_p, _q.identity(), _s.set(xz, Math.max(0.001, hh), xz));
        c.mesh.setMatrixAt(i, _m);
      }
      c.mesh.instanceMatrix.needsUpdate = true;
    });

    // graphs: nodes ease to their region's centroid, new edges grow
    let nn = 0, ne = 0, ns = 0;
    const sp = this.stalks.geometry.attributes.position;
    Object.values(this.gs).forEach(G => {
      G.base = nn;
      const srcY = this.cells[G.source] ? this.cells[G.source].y + 0.2 : 0.2;
      for (let id = 0; id < G.n && nn < MAX_NODES; id++, nn++) {
        G.pos[id].lerp(G.target[id], 0.2);
        const s = 0.42 * easeBack((now - G.born[id]) / 0.35) * (0.85 + 0.06 * Math.sqrt(G.size[id] || 1));
        _m.compose(G.pos[id], _q.identity(), _s.set(s, s, s)); this.nodes.setMatrixAt(nn, _m);
        this.nodes.setColorAt(nn, G.color[id] || C_NODE);
        if (this.cells[G.source]) {
          sp.setXYZ(ns * 2, G.pos[id].x, G.pos[id].y, G.pos[id].z); sp.setXYZ(ns * 2 + 1, G.target[id].x, srcY, G.target[id].z); ns++;
        }
      }
      const g = G.grow && now - G.grow.t0 < G.grow.dur ? G.grow : null;
      G.edges.forEach(([a, b]) => {
        if (ne >= MAX_EDGES) return;
        let to = G.pos[b];
        if (g && g.keys.has(a + '-' + b)) to = _d.copy(G.pos[a]).lerp(G.pos[b], easeOut((now - g.t0) / g.dur)).clone();
        setSegment(this.edges, ne++, G.pos[a], to, 0.11);
      });
    });
    this.nodes.count = nn; this.nodes.instanceMatrix.needsUpdate = true;
    if (this.nodes.instanceColor) this.nodes.instanceColor.needsUpdate = true;
    this.edges.count = ne; this.edges.instanceMatrix.needsUpdate = true;
    sp.needsUpdate = true; this.stalks.geometry.setDrawRange(0, ns * 2);

    // effects
    this.fx = this.fx.filter(f => now - f.t0 < f.life);
    let nf = 0, nb = 0, nk = 0, nh = 0;
    const tags = [];
    this.fx.forEach(f => {
      const age = now - f.t0; if (age < 0) return;
      const fade = Math.min(1, age / 0.08) * (1 - clamp01((age - (f.life - 0.25)) / 0.25));
      if (f.kind === 'frame' && nf < MAX_FX) {
        if (!this.cells[f.layer]) return;
        this.cellPos(f.x, f.y, _p).y = this.topOf(f.layer, f.i) + 0.02;
        const s = 1.08 + 0.12 * (1 - easeOut(age / 0.2));
        _m.compose(_p, _q.identity(), _s.set(s, 1, s));
        this.frames.setMatrixAt(nf, _m); this.frames.setColorAt(nf, _c.copy(f.color).multiplyScalar(fade)); nf++;
      } else if (f.kind === 'beam' && nb < MAX_FX) {
        const t = easeOut(age / f.travel);
        const tip = _p.copy(f.a).lerp(f.b, t).clone();
        setSegment(this.beams, nb, f.a, tip, 0.045);
        this.beams.setColorAt(nb, _c.copy(f.color).multiplyScalar(0.7 * fade)); nb++;
        if (t < 1 && nk < MAX_FX) {
          _m.compose(tip, _q.identity(), _s.set(0.16, 0.16, 0.16));
          this.sparks.setMatrixAt(nk, _m); this.sparks.setColorAt(nk, _c.copy(f.color).multiplyScalar(fade)); nk++;
        }
      } else if (f.kind === 'halo' && nh < MAX_HALO) {
        const G = this.gs[f.graph]; if (!G || !G.pos[f.node]) return;
        const s = 0.7 + 0.06 * Math.sin(age * 9);
        _m.compose(G.pos[f.node], _q.identity(), _s.set(s, s, s));
        this.halo.setMatrixAt(nh, _m); this.halo.setColorAt(nh, _c.copy(C_HALO).multiplyScalar(0.22 * fade)); nh++;
      } else if (f.kind === 'tag' && tags.length < MAX_TAGS) tags.push(Object.assign({ fade }, f));
    });
    [[this.frames, nf], [this.beams, nb], [this.sparks, nk], [this.halo, nh]].forEach(([m, k]) => {
      m.count = k; m.instanceMatrix.needsUpdate = true; if (m.instanceColor) m.instanceColor.needsUpdate = true;
    });

    r.render(this.scene, this.camera);

    // HTML labels follow their anchors
    const proj = v => { _p.copy(v).project(this.camera); return [(_p.x + 1) / 2 * cw, (1 - _p.y) / 2 * ch]; };
    this.lblEls.forEach((el, k) => {
      const [x, y] = proj(this.labels[k].at);
      el.style.transform = 'translate(' + x.toFixed(1) + 'px,' + y.toFixed(1) + 'px)';
    });
    this.tagEls.forEach((el, k) => {
      const t = tags[k], G = t && this.gs[t.graph];
      if (!G || !G.pos[t.node]) { el.classList.add('hide'); return; }
      const [x, y] = proj(_d.copy(G.pos[t.node]).add(_up));
      if (el.textContent !== t.label) el.textContent = t.label;
      el.classList.remove('hide'); el.style.opacity = t.fade.toFixed(2);
      el.style.transform = 'translate(' + x.toFixed(1) + 'px,' + y.toFixed(1) + 'px)';
    });
    this.inspect();
    return moved;
  }

  // the inspector: the View's cell tip, for the cell (or the node's region) under the pointer
  inspect() {
    if (!this.pointer || this.dragging || !this.cells || !this.state) return;
    this.ray.setFromCamera(this.pointer, this.camera);
    const targets = [this.nodes].concat(Object.values(this.cells).map(c => c.mesh));
    // instances grow and move: drop the cached bounds so the raycast sees where they are now
    targets.forEach(m => { m.boundingSphere = null; m.boundingBox = null; });
    const hit = this.ray.intersectObjects(targets, false)[0];
    if (!hit || hit.instanceId === undefined) { this.hover(null); return; }
    let i = hit.instanceId;
    if (hit.object === this.nodes) {   // a node: the first cell of its region
      const G = Object.values(this.gs).find(G => i >= G.base && i < G.base + G.n);
      const id = G ? i - G.base : -1;
      i = G && G.gd ? G.gd.cells.indexOf(id) : -1;
      if (i < 0) { this.hover(null); return; }
    }
    this.hover({ x: i % this.w, y: Math.floor(i / this.w) });
  }
  hover(at) {
    const V = this.view, was = V.hoverAt;
    if (!at && !was) return;
    if (at && was && at.x === was.x && at.y === was.y) { if (V.o.tip && this.lastEvent) LV.placeTip(V.o.tip, this.lastEvent); return; }
    V.hoverAt = at; V.showTip();
    if (at && V.o.tip && this.lastEvent) LV.placeTip(V.o.tip, this.lastEvent);
  }

  dispose() {
    this.disposed = true;
    if (this.raf) cancelAnimationFrame(this.raf);
    removeEventListener('pointerup', this.up);
    if (this.ro) this.ro.disconnect();
    document.removeEventListener('ls-themechange', this.theme);
    this.controls.dispose();
    this.scene.traverse(o => { if (o.geometry) o.geometry.dispose(); if (o.material) o.material.dispose(); });
    this.renderer.dispose(); this.renderer.forceContextLoss();
    this.el.remove();
    this.view.hoverAt = null; this.view.showTip();
  }
}
