// LevelScript website - highlighting, live generator widget, gallery, lab.
// Programs run in the browser through the same WASM build the VS Code extension uses.

(function () {
  'use strict';

  // ---------- version ----------
  // From src/version.hpp via tools/build_site_data.py. data-ls-version="language" shows
  // MAJOR.MINOR (the spec version); empty shows the full MAJOR.MINOR.PATCH.
  if (window.LVS_VERSION) {
    document.querySelectorAll('[data-ls-version]').forEach(el => {
      el.textContent = el.dataset.lsVersion === 'language'
        ? window.LVS_VERSION.split('.').slice(0, 2).join('.') : window.LVS_VERSION;
    });
  }

  // ---------- nav ----------
  const here = location.pathname.split('/').pop() || 'index.html';
  document.querySelectorAll('nav .nav-links a').forEach(a => {
    if (a.getAttribute('href') === here) a.classList.add('active');
  });
  document.querySelectorAll('nav .nav-toggle').forEach(toggle => {
    toggle.addEventListener('click', () => {
      const open = toggle.getAttribute('aria-expanded') !== 'true';
      toggle.setAttribute('aria-expanded', open);
      toggle.setAttribute('aria-label', open ? 'Close navigation' : 'Open navigation');
      toggle.closest('nav').classList.toggle('nav-open', open);
    });
  });

  // ---------- syntax highlighting for .lvs ----------
  // The vocabulary comes from the grammar (window.LVS_EDITOR, built by tools/build_site_data.py);
  // the lexer and renderers live in editor-model.js.
  const model = window.LVS_model;

  // pattern-cell colors for both themes, as CSS variables (see cellVarsCss)
  if (window.LVS_EDITOR) {
    const st = document.createElement('style');
    st.textContent = model.cellVarsCss(window.LVS_EDITOR);
    document.head.appendChild(st);
  }

  function esc(s) {
    return s.replace(/&/g, '&amp;').replace(/</g, '&lt;').replace(/>/g, '&gt;');
  }

  function highlight(src) {
    return model.highlightHtml(src, window.LVS_EDITOR);
  }

  document.querySelectorAll('pre code.lvs, pre code.language-ls, pre code.language-lvs').forEach(el => {
    el.innerHTML = highlight(el.textContent);
  });

  // ---------- syntax highlighting for the C++ embedding snippets ----------
  // Just enough C++ for short examples, painted with the same tk-* classes as .lvs.
  const CPP_KW = new Set(('auto bool break case char class const constexpr continue default delete do double else enum ' +
    'false float for if int long namespace new nullptr return short signed sizeof static std struct switch ' +
    'template this true typename unsigned using void while').split(' '));
  const CPP_TOKEN = /(\/\/[^\n]*|\/\*[\s\S]*?\*\/)|("(?:\\.|[^"\\\n])*"|'(?:\\.|[^'\\\n])*')|(\b\d[\w.]*)|([A-Za-z_]\w*)(?=\s*::)|([A-Za-z_]\w*)(?=\s*\()|([A-Za-z_]\w*)|([-+*\/%=<>!&|^~?:]+)/g;
  function highlightCpp(src) {
    let out = '', last = 0, m;
    const span = (cls, s) => '<span class="' + cls + '">' + esc(s) + '</span>';
    CPP_TOKEN.lastIndex = 0;
    while ((m = CPP_TOKEN.exec(src))) {
      out += esc(src.slice(last, m.index));
      last = m.index + m[0].length;
      if (m[1]) out += span('tk-cm', m[0]);
      else if (m[2]) out += span('tk-str', m[0]);
      else if (m[3]) out += span('tk-num', m[0]);
      else if (m[4]) out += span('tk-ty', m[0]);                 // namespace: ls::
      else if (m[5]) out += span(CPP_KW.has(m[0]) ? 'tk-kw' : 'tk-fn', m[0]);   // call (or `if (`)
      else if (m[6]) out += CPP_KW.has(m[0]) ? span('tk-kw', m[0]) : esc(m[0]);
      else out += span('tk-op', m[0]);
    }
    return out + esc(src.slice(last));
  }
  document.querySelectorAll('pre code.language-cpp').forEach(el => {
    el.innerHTML = highlightCpp(el.textContent);
  });

  // ---------- WASM runtime ----------
  let runtime = null;
  function loadRuntime() {
    if (runtime) return runtime;
    runtime = new Promise((resolve, reject) => {
      if (typeof createLsModule !== 'function') {
        reject(new Error('The WebAssembly build (wasm/ls_wasm.js) is not on this server. ' +
          'See tools/build_site_data.py for how to build it.'));
        return;
      }
      createLsModule().then(resolve, reject);
    });
    return runtime;
  }

  // `use "path"` inside a sample resolves against the bundled sample files (samples/<group>/...).
  const resolver = from => window.LsView.resolver(from, window.LVS_FILES);

  // ---------- drawing: js/ls-view.js, shared with the talk deck ----------
  const LV = window.LsView;
  const lightTheme = () => document.documentElement.dataset.theme === 'light';
  const toHsl = LV.toHsl;

  // the editor's tag-value backgrounds: the map's colours, toned for behind text (js/ls-view.js)
  const editorTint = LV.editorTint;

  // ---------- the widget ----------
  // A runnable generator: editable source, seed + params, Run, and stepping through
  // rule applications. `opts.editor` false hides the source (used by the hero).
  function createWidget(host, sample, opts) {
    opts = opts || {};
    const init = opts.initial || {};
    const fileName = opts.fileName || sample.file || sample.name + '.lvs';
    const params = {};
    let seed = Number.isInteger(init.seed) ? init.seed : sample.seed;
    let worker = null, runToken = 0, runTimer = null, pending = false;
    let sessionId = -1;
    let mod = null;
    let playing = null;    // the player (js/ls-view.js) while Play runs
    let debounce = null;
    let last = null;

    host.classList.add('lvs-widget');
    const editorHtml = '<div class="editor"></div>';   // CodeMirror (js/cm-editor.js, built from web/)
    const diagHtml = '<div class="diag-list" hidden></div>';
    // diagUnderEditor: the diagnostics list goes below the editor instead of below the output
    host.innerHTML =
      (opts.editor === false ? '' :
        opts.diagUnderEditor ? '<div class="edit-col">' + editorHtml + diagHtml + '</div>' : editorHtml) +
      '<div class="output">' +
        '<div class="canvas-wrap"><canvas style="aspect-ratio: 960 / ' + (opts.height || 600) + '"></canvas>' +
        '<div class="status"></div><div class="cell-tip" hidden></div></div>' +
        '<div class="controls">' +
          '<button class="run"><i class="ph ph-play"></i> Run</button>' +
          '<button class="step" title="Apply one rule application"><i class="ph ph-skip-forward"></i> Step</button>' +
          '<button class="stmt" title="Run to the end of the current statement"><i class="ph ph-caret-double-right"></i> Statement</button>' +
          '<button class="play" title="Animate the generation"><i class="ph ph-film-strip"></i> Play</button>' +
          '<span class="spacer"></span>' +
          '<span class="seed-group"><label>seed <input class="seed" type="number" min="0" step="1"></label>' +
          '<button class="dice" title="Random seed"><i class="ph ph-dice-five"></i></button></span>' +
          '<span class="params"></span>' +
        '</div>' +
        '<div class="layer-chips"></div>' +
        '<div class="legend"></div>' +
        (opts.diagUnderEditor ? '' : diagHtml) +
        '<pre class="error" hidden></pre>' +
      '</div>';

    const $ = s => host.querySelector(s);
    const canvas = $('canvas'), errBox = $('.error');
    // the map, its chips, legend, cell inspector and status chip: js/ls-view.js. Graphs come from
    // the stepping session, or from the worker's run (lastGraphs)
    let lastGraphs = null;
    const view = new LV.View({ canvas, tip: $('.cell-tip'), chips: $('.layer-chips'), legend: $('.legend'), status: $('.status'),
      graphOf: n => sessionId >= 0 && mod ? JSON.parse(mod.run_graph(sessionId, n)) : lastGraphs && lastGraphs[n] ? JSON.parse(lastGraphs[n]) : null });
    host.lsView = view;   // for the console
    // errors (compile error, stopped, ...) are red like the error messages
    const setStatus = (text, isError) => view.setStatus(text, isError);
    const diagBox = $('.diag-list');
    if (opts.editor !== false && !window.LVS_CM) {
      // a local checkout without the bundle: say how to build it instead of failing silently
      $('.editor').innerHTML = '<pre class="error">The editor bundle is missing (docs/js/cm-editor.js).\n' +
        'Build it with:  npm --prefix web ci && npm --prefix web run build</pre>';
      opts.editor = false;
    }
    const ed = opts.editor === false ? null : window.LVS_CM.create({
      parent: $('.editor'),
      doc: typeof init.source === 'string' ? init.source : sample.source,
      fileName,
      onChange: () => {
        sync(true);
        if (opts.dynamicParams) buildParams(parseParams(ed.value()));
        changed();
        scheduleRun(SETTLE_MS);
      },
      onCursor: () => markActive(),
    });
    const seedInput = $('.seed');
    seedInput.value = seed;

    // params inputs; the lab rebuilds them from the source as it is edited, keeping the
    // values of names that survive and dropping the rest
    const paramBox = $('.params');
    const paramInputs = {};
    const unset = new Set();   // params neither saved nor typed into, so a file's @param applies
    let fileDirs = null;       // the root file's @seed and @param values, from the last inspection
    let paramKey = null;
    function changed() { opts.onChange && opts.onChange({ source: source(), seed, params: Object.assign({}, params) }); }
    function buildParams(list, saved) {
      const key = JSON.stringify(list);
      if (key === paramKey) return;
      paramKey = key;
      const keep = Object.assign({}, saved || params);
      Object.keys(params).forEach(k => delete params[k]);
      Object.keys(paramInputs).forEach(k => delete paramInputs[k]);
      paramBox.innerHTML = '';
      list.forEach(p => {
        const fileValue = fileDirs && fileDirs.params[p.name];
        if (saved) { if (Number.isInteger(saved[p.name])) unset.delete(p.name); else unset.add(p.name); }
        else if (!(p.name in keep)) unset.add(p.name);   // new while editing; survivors keep their state
        params[p.name] = Number.isInteger(keep[p.name]) ? keep[p.name] : fileValue ?? p.default;
        const lab = document.createElement('label');
        lab.innerHTML = esc(p.name) + ' <input type="number" step="1" value="' + params[p.name] + '">';
        paramInputs[p.name] = lab.querySelector('input');
        paramInputs[p.name].addEventListener('input', e => {
          const v = parseInt(e.target.value, 10);
          params[p.name] = Number.isNaN(v) ? p.default : v;
          unset.delete(p.name);
          changed();
          scheduleRun();
        });
        paramBox.appendChild(lab);
      });
    }
    buildParams(sample.params || [], init.params);

    function source() { return ed ? ed.value() : sample.source; }
    function showError(msg) { errBox.hidden = !msg; errBox.textContent = msg || ''; }
    function stopPlay() { if (playing) { playing.stop(); playing = null; } $('.play').innerHTML = '<i class="ph ph-film-strip"></i> Play'; }
    function endSession() { if (sessionId >= 0 && mod) { mod.run_end(sessionId); } sessionId = -1; }

    document.addEventListener('ls-themechange', () => { if (ed) sync(); });   // the editor tints follow the theme; the view redraws itself

    // ms: how long a whole run took (Run, or an edit), shown once it is done
    function render(state, ms) { last = state; view.render(state, ms); }

    // ---- inspection: decorations and diagnostics come from one inspect_json call per edit ----
    let insp = null, diag = null;
    // shown: the diagnostics on screen. While typing it only loses entries; new ones appear
    // once the edit has settled for SETTLE_MS, and the program reruns then too.
    let shown = null, deco = null, settleTimer = null;   // deco: the editor decorations
    const SETTLE_MS = 500;
    // the editor's tag-value backgrounds come from the map
    function editorColor(info) {
      if (info.number !== undefined) return editorTint(LV.numberColor(info.number));
      return editorTint(view.tagColor(info.tag, info.name));
    }
    function inspectNow() {
      insp = null;
      if (!mod) return;
      try { insp = JSON.parse(mod.inspect_json(source(), fileName, resolver(fileName))); } catch (e) { insp = null; }
      // the root and the modules it uses, for the status line's statement code
      const files = window.LVS_FILES || {}, sources = { [fileName]: source() };
      ((insp && insp.symbols && insp.symbols.modules) || []).forEach(n => { if (files[n]) sources[n] = files[n]; });
      view.setInspection(insp, sources);
    }
    // The file directives @seed and @param (spec Appendix B), as the debugger uses them: on the
    // first inspection @param fills the params that have no saved value, and later an edited
    // @seed or @param applies its new value. A seed or param the user set stays until then.
    function applyFileDirectives() {
      if (!insp) return;
      const now = { seed: undefined, params: {} };
      (insp.directives || []).forEach(d => {
        if (d.target.kind !== 'file' || d.loc.module !== fileName) return;
        if (d.key === 'seed') now.seed = Number(d.value);
        if (d.key === 'param') now.params[d.target.name] = parseInt(d.value, 10);
      });
      const prev = fileDirs;
      fileDirs = now;
      let dirty = false;
      if (prev && now.seed !== undefined && now.seed !== prev.seed) {
        seed = now.seed;
        seedInput.value = seed;
        dirty = true;
      }
      Object.keys(now.params).forEach(n => {
        if (!(n in params) || (prev ? now.params[n] === prev.params[n] : !unset.has(n))) return;
        params[n] = now.params[n];
        paramInputs[n].value = params[n];
        dirty = true;
      });
      if (dirty) changed();
    }
    function hasErrors() { return !!insp && (insp.diagnostics || []).some(d => d.severity === 'error'); }
    // Compile errors are shown by the diagnostics list, so a program that does not compile is not run.
    function blocked() {
      inspectNow();
      if (!hasErrors()) return false;
      stopPlay();
      endSession();
      if (worker) stopWorker();
      showError('');
      setStatus('compile error', true);
      return true;
    }
    function sync(typing) {
      const src = ed.value();
      inspectNow();
      const bgs = insp ? model.cellRanges(src, insp, window.LVS_EDITOR, fileName, editorColor) : [];
      diag = insp ? model.diagnosticRanges(src, insp, fileName) : null;
      deco = { bgs };
      applyFileDirectives();
      paint(typing);
    }
    function paint(typing) {
      clearTimeout(settleTimer);
      shown = typing && diag && shown ? model.keepDiagnostics(diag, shown) : diag;
      if (typing && shown !== diag) settleTimer = setTimeout(paint, SETTLE_MS);
      // underlines and hover messages: the diagnostics in this file
      const lint = (shown ? shown.rows : []).filter(r => r.at !== null && r.from !== null)
        .map(r => ({ from: r.from, to: r.to, severity: r.severity === 'error' ? 'error' : 'warning', message: r.message }));
      ed.paint(insp, deco.bgs, lint);
      renderDiagList();
    }
    function renderDiagList() {
      const rows = shown ? shown.rows : [];
      diagBox.hidden = !rows.length;
      diagBox.innerHTML = '';
      rows.forEach(r => {
        const el = document.createElement(r.at === null ? 'div' : 'button');
        el.className = 'diag-row ' + r.severity;
        el.textContent = (r.module ? r.module + ': ' : '') + r.line + ':' + r.col + '  ' + r.message;
        if (r.at !== null) { el.type = 'button'; el.onclick = () => { ed.goTo(r.at); markActive(); }; }
        diagBox.appendChild(el);
      });
      markActive();
    }
    // the list row of the diagnostic under the caret is marked
    function markActive() {
      if (!shown || !ed) return;
      const p = ed.cursor();
      [...diagBox.children].forEach((el, i) => {
        const r = shown.rows[i];
        el.classList.toggle('active', r.from !== null && p >= r.from && p <= r.to);
      });
    }

    function begin() {
      stopPlay();
      endSession();
      showError('');
      if (blocked()) return false;
      view.resetRun();
      const id = mod.run_begin(source(), fileName, seed >>> 0, 'main', resolver(fileName), params);
      if (id < 0) { showError(mod.run_last_error()); setStatus('compile error', true); return false; }
      sessionId = id;
      return true;
    }

    function runAll() {
      if (opts.worker && window.Worker) { runInWorker(); return; }
      if (!begin()) return;
      const t0 = performance.now();
      const out = mod.run_finish(sessionId);
      render(JSON.parse(out), performance.now() - t0);
    }

    // The lab runs programs in a worker. A program that never reaches its fixpoint
    // (a `grow` or `settle` without a count) is cut off after RUN_LIMIT_MS rather than
    // freezing the page.
    const RUN_LIMIT_MS = 5000;
    function stopWorker() {
      if (worker) { worker.terminate(); worker = null; }
      clearTimeout(runTimer);
      pending = false;
    }
    function runInWorker() {
      stopPlay();
      endSession();
      showError('');
      if (pending) stopWorker();
      if (blocked()) return;
      if (!worker) {
        try { worker = new Worker('js/run-worker.js'); }
        catch (err) { opts.worker = false; runAll(); return; }
      }
      const token = ++runToken;
      pending = true;
      setStatus('running…');
      worker.onmessage = e => {
        if (e.data.token !== token) return;
        clearTimeout(runTimer);
        pending = false;
        if (e.data.error) { showError(e.data.error); setStatus('compile error', true); return; }
        view.resetRun();
        lastGraphs = e.data.graphs || null;
        render(JSON.parse(e.data.state), e.data.ms);
      };
      worker.onerror = () => { stopWorker(); showError('The run worker failed to start.'); setStatus('runtime unavailable', true); };
      runTimer = setTimeout(() => {
        stopWorker();
        showError('Stopped: the run took longer than ' + RUN_LIMIT_MS / 1000 + ' s. A grow or settle without a count ' +
          'may never reach its fixpoint.');
        setStatus('stopped', true);
      }, RUN_LIMIT_MS);
      worker.postMessage({ token, source: source(), name: fileName, seed, params: Object.assign({}, params),
        files: window.LVS_FILES || {}, graphs: view.graphNames || [] });
    }

    function scheduleRun(ms) { clearTimeout(debounce); debounce = setTimeout(runAll, ms || 250); }

    function startStepping() {
      if (sessionId < 0 || (last && last.done)) { if (!begin()) return false; render(JSON.parse(mod.run_state(sessionId))); }
      return sessionId >= 0;
    }

    $('.run').onclick = runAll;
    $('.step').onclick = () => {
      if (!startStepping()) return;
      stopPlay();
      render(JSON.parse(mod.run_step(sessionId)));
    };
    $('.stmt').onclick = () => {
      if (!startStepping()) return;
      stopPlay();
      render(JSON.parse(mod.run_next_statement(sessionId)));
    };
    function startPlay() {
      clearTimeout(debounce);
      if (!begin()) return;
      render(JSON.parse(mod.run_state(sessionId)));
      $('.play').innerHTML = '<i class="ph ph-pause"></i> Pause';
      play();
    }
    $('.play').onclick = () => { if (playing) stopPlay(); else startPlay(); };
    $('.dice').onclick = () => { seed = Math.floor(Math.random() * 1e6); seedInput.value = seed; changed(); runAll(); };
    seedInput.addEventListener('input', () => {
      const v = parseInt(seedInput.value, 10);
      if (!Number.isNaN(v) && v >= 0) { seed = v; changed(); scheduleRun(); }
    });

    // Animate, paced by @speed and @hold (spec B.5, B.6): js/ls-view.js
    function play() {
      playing = LV.player({
        step: () => JSON.parse(mod.run_play_step(sessionId)),
        render, pace: st => view.paceOf(st), hold: st => view.holdOf(st),
        done: () => { playing = null; stopPlay(); opts.onFinish && opts.onFinish(); }
      });
      playing.play(last);
    }

    if (ed) sync();

    const api = {
      host, replay: () => $('.play').click(), restart: runAll, source,
      // replace the whole program (lab): source, and optionally seed and param values
      // fresh: another document (a different script), so undo cannot reach back into the old one
      setSource(src, newSeed, savedParams, fresh) {
        fileDirs = null;
        if (Number.isInteger(newSeed)) { seed = newSeed; seedInput.value = seed; }
        buildParams(parseParams(src), savedParams);
        if (!fresh) { ed.setValue(src); return; }   // one undoable edit; onChange inspects and reruns
        ed.reset(src);
        shown = null;
        sync();
        if (opts.autoplay && mod) startPlay(); else scheduleRun(0);
      },
      // put text at the caret, without replacing a selection
      insert(text) { ed.insert(text); }
    };
    opts.onApi && opts.onApi(api);
    if (opts.dynamicParams) {
      host.querySelectorAll('.controls button').forEach(b => { b.disabled = true; });
      setStatus('loading…');
    }

    return loadRuntime().then(m => {
      mod = m;
      host.querySelectorAll('.controls button').forEach(b => { b.disabled = false; });
      if (ed) sync();
      if (opts.autoplay) startPlay(); else runAll();
      return api;
    }).catch(err => {
      showError(String(err.message || err));
      setStatus('runtime unavailable', true);
    });
  }

  // `params { name: number = 5 }` -> [{name, default}], the same reading build_site_data.py does
  function parseParams(src) {
    const m = /\bparams\s*\{([\s\S]*?)\}/.exec(src);
    if (!m) return [];
    return [...m[1].matchAll(/(\w+)\s*:\s*number\s*=\s*(-?\d+)/g)]
      .map(p => ({ name: p[1], default: parseInt(p[2], 10) }));
  }

  function sampleByName(name) {
    return (window.LVS_SAMPLES || []).find(s => s.name === name);
  }

  // Create widgets only when scrolled into view, so the gallery starts fast.
  function lazy(el, fn) {
    if (!('IntersectionObserver' in window)) { fn(); return; }
    const io = new IntersectionObserver(entries => {
      if (entries.some(e => e.isIntersecting)) { io.disconnect(); fn(); }
    }, { rootMargin: '200px' });
    io.observe(el);
  }

  document.querySelectorAll('[data-demo]').forEach(el => {
    const s = sampleByName(el.dataset.demo);
    if (s) lazy(el, () => createWidget(el, s, { height: 400, autoplay: true }));
  });

  // ---------- hero: the dungeon generating itself, step by step ----------
  const HERO = 'roguelike';
  const hero = document.getElementById('hero-widget');
  if (hero && sampleByName(HERO)) {
    let w;
    const loop = () => setTimeout(() => w && w.replay(), 2500);
    createWidget(hero, sampleByName(HERO), { editor: false, autoplay: true, height: 600, onFinish: loop })
      .then(x => { w = x; });
  }

  // ---------- samples gallery ----------
  // one section per samples/ folder, in the order build_site_data.py emits them
  const GROUP_TITLES = { tutorial: 'Tutorial', techniques: 'Techniques', games: 'Games' };
  const gallery = document.getElementById('sample-grid');
  if (gallery) {
    let group = null;
    (window.LVS_SAMPLES || []).forEach(s => {
      if (s.group && s.group !== group) {
        group = s.group;
        const h = document.createElement('h2');
        h.className = 'sample-group';
        h.id = group;
        h.textContent = GROUP_TITLES[group] || group;
        gallery.appendChild(h);
      }
      const card = document.createElement('article');
      card.className = 'sample-card';
      card.id = s.name;
      card.innerHTML = '<header><h3>' + esc(s.name) + '.lvs</h3>' +
        '<a class="open-lab lab-badge" title="Open this sample as a new script in the lab" href="lab.html#sample=' + encodeURIComponent(s.name) + '">' +
        '<i class="ph ph-flask"></i> open in lab</a></header>' +
        (s.about ? '<p class="about">' + esc(s.about) + '</p>' : '') + '<div class="host"></div>';
      gallery.appendChild(card);
      lazy(card, () => createWidget(card.querySelector('.host'), s, { height: 560, autoplay: true }));
    });
    if (location.hash) {
      const t = document.getElementById(decodeURIComponent(location.hash.slice(1)));
      if (t) t.scrollIntoView();
    }
  }


  // GitHub Gists (optional, js/lab-gist.js): the OAuth app's client id (public) and the token
  // exchange Worker in auth/. AUTH_WORKER empty: no Gist UI, and lab-gist.js is never loaded.
  const GH_CLIENT_ID = 'Ov23li9w0TEHLbqagvBu';
  const AUTH_WORKER = 'https://levelscript-auth.enci-err.workers.dev';

  // ---------- lab: one editor, a draft kept in localStorage, a searchable reference ----------
  // lab.html (under the site nav) and standalone_lab.html (for the paper) hold only their own
  // branding in <header class="lab-head"> and an empty <main id="lab">. Everything else is built
  // here, once, so the two pages cannot drift apart. In the header: the badge, then the saved
  // flash (its margin-right: auto pushes the toolbar to the right), then the toolbar.
  const labRoot = document.getElementById('lab');
  const labHead = document.querySelector('.lab-head');
  if (labRoot && labHead) {
    labHead.insertAdjacentHTML('beforeend',
      '<span class="lab-badge" title="The LevelScript lab: write, run and keep scripts in your browser"><i class="ph ph-flask"></i> lab</span>' +
      '<span id="lab-saved" class="lab-saved" role="status" title="Saved in this browser"><i class="ph ph-floppy-disk" aria-hidden="true"></i><span class="sr-only"></span></span>' +
      '<div class="lab-bar">' +
        '<div class="lab-group" role="group" aria-label="Your script">' +
          '<span class="lab-label"><i class="ph ph-file-code"></i> script</span>' +
          '<button type="button" id="lab-new" title="Start a new script"><i class="ph ph-plus"></i> New</button>' +
          '<button type="button" id="lab-rename" title="Rename this script"><i class="ph ph-pencil-simple"></i> Rename</button>' +
          '<button type="button" id="lab-download" title="Save this script as a .lvs file (Ctrl/Cmd+Shift+S)"><i class="ph ph-download-simple"></i> Download</button>' +
          '<button type="button" id="lab-delete" class="danger" title="Delete this script"><i class="ph ph-trash"></i> Delete</button>' +
        '</div>' +
        '<div class="lab-group" role="group" aria-label="Open as a new script">' +
          '<span class="lab-label">open as new script</span>' +
          '<select id="lab-sample" aria-label="Open a sample as a new script"><option value="">sample&hellip;</option></select>' +
          '<label class="file-btn" title="Open a .lvs file from your computer as a new script"><i class="ph ph-folder-open"></i> File&hellip;<input type="file" id="lab-open" accept=".lvs,text/plain" hidden></label>' +
        '</div>' +
        '<span id="lab-note" role="status"></span>' +
      '</div>');
    labRoot.innerHTML =
      '<div class="lab-host"></div>' +
      '<section id="reference">' +
        '<h2>Reference</h2>' +
        '<input type="search" id="ref-q" placeholder="search: random, path, grow, ..." aria-label="Search the reference" autocomplete="off">' +
        '<div class="layer-chips" id="ref-kinds"></div>' +
        '<div id="ref-results"></div>' +
      '</section>';
    const labEl = labRoot.querySelector('.lab-host');
    // Your scripts, kept in localStorage under one key:
    //   { current: id, scripts: [{ id, name, source, seed, params, base, updated }] }
    // base: the sample a script was opened from (so an untouched copy is not opened twice).
    // Every change re-reads the stored library and edits only its own entry, so a second tab
    // does not wipe scripts made in the first.
    const LIB = 'lvs.scripts.v1';
    const DEFAULT_SAMPLE = 'roguelike';
    const STARTER = [
      'tag terrain { wall, floor }',
      'layers { level: grid of terrain }',
      '',
      '// every empty cell becomes wall or floor',
      'rule fill {',
      '    level[.]',
      '    =>',
      '    { any',
      '      (weight=45) level[wall]',
      '      (weight=55) level[floor]',
      '    }',
      '}',
      '',
      'sequence main {',
      '    resize(40, 25)',
      '    everywhere fill',
      '}',
      ''].join('\n');
    const note = document.getElementById('lab-note');
    const store = (() => { try { const st = window.localStorage; st.getItem(LIB); return st; } catch (e) { return null; } })();
    function say(msg) { note.textContent = msg || ''; }
    if (!store) say('Your scripts will not be kept: this browser is blocking local storage.');

    function readJson(key) {
      if (!store) return null;
      try { return JSON.parse(store.getItem(key)); } catch (e) { return null; }
    }
    function isScript(d) { return d && typeof d.source === 'string' && typeof d.id === 'string' && typeof d.name === 'string'; }
    let lib = { current: null, scripts: [] };   // in memory; the stored copy wins on every change
    function load() {
      const d = readJson(LIB);
      return d && Array.isArray(d.scripts) ? { current: d.current, scripts: d.scripts.filter(isScript) } : null;
    }
    function save() {
      if (!store) return;
      try { store.setItem(LIB, JSON.stringify(lib)); }
      catch (e) { say('Could not save (storage is full).'); }
    }
    // read-modify-write against what is stored now
    function change(fn) {
      lib = load() || lib;
      fn(lib);
      save();
      fillPicker();
    }
    const newId = () => Date.now().toString(36) + Math.random().toString(36).slice(2, 7);
    function byId(id) { return lib.scripts.find(x => x.id === id) || null; }
    function uniqueName(name) {
      name = (name || '').trim() || 'untitled';
      const taken = new Set(lib.scripts.map(x => x.name));
      if (!taken.has(name)) return name;
      let i = 2;
      while (taken.has(name + ' ' + i)) i++;
      return name + ' ' + i;
    }
    function make(name, d) {
      return { id: newId(), name: uniqueName(name), source: d.source, seed: Number.isInteger(d.seed) ? d.seed : 1,
        params: d.params || {}, base: d.base || null, updated: Date.now(), ...(d.gist ? { gist: d.gist } : {}) };
    }
    function fromSample(s) { return { source: s.source, seed: s.seed, params: {}, base: s.name }; }
    // untouched: still exactly the sample it came from
    function untouched(x) {
      const base = x.base && sampleByName(x.base);
      return !!base && base.source === x.source;
    }

    lib = load();
    if (!lib || !lib.scripts.length) {   // first visit: start with the default sample
      lib = { current: null, scripts: [] };
      const s = sampleByName(DEFAULT_SAMPLE) || (window.LVS_SAMPLES || [])[0];
      lib.scripts.push(s ? make(s.name, fromSample(s)) : make('untitled', { source: STARTER, seed: 1 }));
      lib.current = lib.scripts[0].id;
      save();
    }
    if (!byId(lib.current)) lib.current = lib.scripts[0].id;

    // edits: debounced into the current script
    let dirty = null, timer = null, widget = null;
    function flush() {
      clearTimeout(timer);
      if (!dirty) return;
      const d = dirty;
      dirty = null;
      change(l => {
        const x = l.scripts.find(y => y.id === d.id);
        if (x) Object.assign(x, { source: d.source, seed: d.seed, params: d.params, updated: Date.now() });
      });
    }
    function onChange(d) {
      dirty = Object.assign({ id: lib.current }, d);
      clearTimeout(timer);
      timer = setTimeout(flush, 400);
    }
    window.addEventListener('pagehide', flush);
    document.addEventListener('visibilitychange', () => { if (document.visibilityState === 'hidden') flush(); });

    // switch the editor to a script (saving the one being left first)
    function open(id) {
      flush();
      change(l => { l.current = id; });
      const x = byId(id);
      if (x && widget) widget.setSource(x.source, x.seed, x.params, true);
      say('');
    }
    function add(name, d) {
      flush();
      const x = make(name, d);
      change(l => { l.scripts.push(x); });
      open(x.id);
    }

    // the starting point: a #sample= link (as a new script, or its untouched copy), else the last script
    const hashed = /^#sample=([\w.-]+)$/.exec(location.hash);
    const linked = hashed && sampleByName(decodeURIComponent(hashed[1]));
    if (hashed) history.replaceState(null, '', location.pathname + location.search);
    if (linked) {
      const copy = lib.scripts.find(x => x.base === linked.name && untouched(x));
      if (copy) lib.current = copy.id;
      else { const x = make(linked.name, fromSample(linked)); lib.scripts.push(x); lib.current = x.id; }
      save();
    }
    const start = byId(lib.current);

    createWidget(labEl, {
      name: 'lab', source: start.source, seed: start.seed, params: parseParams(start.source)
    }, {
      height: 640, worker: true, dynamicParams: true, fileName: 'lab.lvs',
      autoplay: true,
      diagUnderEditor: true,
      initial: { source: start.source, seed: start.seed, params: start.params },
      onChange, onApi: api => { widget = api; window.LVS_lab = api; }
    });

    // tabs over the editor: one per script, in the order they were made (so they do not jump
    // around while you type). Click to open, double-click to rename, x to delete, + for a new one.
    const picker = document.createElement('div');
    picker.className = 'lab-tabs';
    picker.setAttribute('role', 'tablist');
    picker.setAttribute('aria-label', 'Your scripts');
    (labEl.querySelector('.edit-col') || labEl).prepend(picker);
    function fillPicker() {
      picker.innerHTML = '';
      lib.scripts.forEach(x => {
        const on = x.id === lib.current;
        const t = document.createElement('div');
        t.className = 'lab-tab' + (on ? ' on' : '');
        t.setAttribute('role', 'tab');
        t.setAttribute('aria-selected', on ? 'true' : 'false');
        t.tabIndex = on ? 0 : -1;
        t.dataset.id = x.id;
        t.title = x.name + ' (double-click to rename)';
        t.innerHTML = '<span class="lab-tab-name"></span>' +
          '<button type="button" class="lab-tab-close" tabindex="-1" aria-label="Delete script" title="Delete this script">&times;</button>';
        t.firstChild.textContent = x.name;
        picker.appendChild(t);
      });
      const plus = document.createElement('button');
      plus.type = 'button';
      plus.className = 'lab-tab-new';
      plus.title = 'Start a new script';
      plus.setAttribute('aria-label', 'New script');
      plus.innerHTML = '<i class="ph ph-plus"></i>';
      picker.appendChild(plus);
      if (onLibChange) onLibChange();
      // keep the open tab in view when it changes (not on every save, so the page stays put)
      const cur = picker.querySelector('.lab-tab.on');
      if (cur && shownTab !== lib.current) {
        shownTab = lib.current;
        picker.scrollLeft = Math.max(0, Math.min(picker.scrollLeft, cur.offsetLeft - 8),
          cur.offsetLeft + cur.offsetWidth + 40 - picker.clientWidth);
      }
    }
    let shownTab = null, onLibChange = null;
    fillPicker();
    picker.addEventListener('click', e => {
      if (e.target.closest('.lab-tab-new')) { document.getElementById('lab-new').click(); return; }
      const t = e.target.closest('.lab-tab');
      if (!t) return;
      if (e.target.closest('.lab-tab-close')) { removeScript(t.dataset.id); return; }
      if (t.dataset.id !== lib.current) open(t.dataset.id);
    });
    picker.addEventListener('dblclick', e => {
      const t = e.target.closest('.lab-tab');
      if (t && !e.target.closest('.lab-tab-close')) document.getElementById('lab-rename').click();
    });
    // a mouse wheel scrolls the tabs sideways (they have no scrollbar)
    picker.addEventListener('wheel', e => {
      if (Math.abs(e.deltaY) <= Math.abs(e.deltaX) || picker.scrollWidth <= picker.clientWidth) return;
      e.preventDefault();
      picker.scrollLeft += e.deltaY;
    }, { passive: false });
    // middle click closes, like browser tabs
    picker.addEventListener('auxclick', e => {
      const t = e.button === 1 && e.target.closest('.lab-tab');
      if (t) { e.preventDefault(); removeScript(t.dataset.id); }
    });
    picker.addEventListener('keydown', e => {
      const tabs = [...picker.querySelectorAll('.lab-tab')];
      const i = tabs.findIndex(t => t.dataset.id === lib.current);
      const j = e.key === 'ArrowRight' ? i + 1 : e.key === 'ArrowLeft' ? i - 1 : e.key === 'Home' ? 0 : e.key === 'End' ? tabs.length - 1 : -2;
      if (j === -2 || !tabs[j]) return;
      e.preventDefault();
      open(tabs[j].dataset.id);
      const t = picker.querySelector('.lab-tab.on');
      if (t) t.focus();
    });
    // another tab changed the library: refresh the list (the open script stays as it is here)
    window.addEventListener('storage', e => {
      if (e.key !== LIB) return;
      const cur = lib.current;
      lib = load() || lib;
      if (byId(cur)) lib.current = cur;
      fillPicker();
    });

    document.getElementById('lab-new').addEventListener('click', () => {
      const name = window.prompt('Name of the new script:', uniqueName('untitled'));
      if (name === null) return;
      add(name, { source: STARTER, seed: 1 });
    });
    document.getElementById('lab-rename').addEventListener('click', () => {
      const x = byId(lib.current);
      if (!x) return;
      const name = window.prompt('Rename "' + x.name + '" to:', x.name);
      if (name === null || !name.trim() || name.trim() === x.name) return;
      flush();
      const next = uniqueName(name);
      change(l => { const y = l.scripts.find(z => z.id === x.id); if (y) y.name = next; });
    });
    // delete a script; if it was the open one, its neighbour tab opens
    function removeScript(id) {
      const x = byId(id);
      if (!x || !window.confirm('Delete "' + x.name + '"? This cannot be undone.')) return;
      const wasOpen = id === lib.current;
      if (wasOpen) { dirty = null; clearTimeout(timer); } else flush();
      const at = lib.scripts.findIndex(y => y.id === id);
      change(l => { l.scripts = l.scripts.filter(y => y.id !== id); });
      if (!lib.scripts.length) { add('untitled', { source: STARTER, seed: 1 }); return; }
      if (wasOpen) open(lib.scripts[Math.min(at, lib.scripts.length - 1)].id);
    }
    document.getElementById('lab-delete').addEventListener('click', () => removeScript(lib.current));

    // a sample or a file always opens as a new script: nothing is overwritten
    const pick = document.getElementById('lab-sample');
    let optgroup = pick;
    (window.LVS_SAMPLES || []).forEach(s => {
      if (s.group && s.group !== optgroup.dataset.group) {
        optgroup = document.createElement('optgroup');
        optgroup.label = GROUP_TITLES[s.group] || s.group;
        optgroup.dataset.group = s.group;
        pick.appendChild(optgroup);
      }
      const o = document.createElement('option');
      o.value = s.name;
      o.textContent = s.name + '.lvs';
      optgroup.appendChild(o);
    });
    pick.addEventListener('change', () => {
      const s = sampleByName(pick.value);
      pick.value = '';
      if (s) add(s.name, fromSample(s));
    });
    // The `// @seed=N` directive of a file (spec Appendix B): on its own line before the first
    // declaration. undefined: none.
    function fileSeed(text) {
      for (const line of text.split('\n')) {
        const t = line.trim();
        if (!t) continue;
        if (!t.startsWith('//')) return undefined;
        const m = /^\/\/[ \t]*@.*?(?:^|[ \t])@seed=(\d+)(?=[ \t]|$)/.exec(t) || /^\/\/[ \t]*@seed=(\d+)(?=[ \t]|$)/.exec(t);
        if (m) return +m[1];
      }
      return undefined;
    }
    document.getElementById('lab-open').addEventListener('change', e => {
      const f = e.target.files[0];
      e.target.value = '';
      if (!f) return;
      f.text().then(text => add(f.name.replace(/\.lvs$/i, ''), { source: text, seed: fileSeed(text) ?? 1 }));
    });
    document.getElementById('lab-download').addEventListener('click', () => {
      flush();
      const x = byId(lib.current);
      const src = widget ? widget.source() : (x && x.source) || '';
      const url = URL.createObjectURL(new Blob([src], { type: 'text/plain' }));
      const a = document.createElement('a');
      a.href = url;
      a.download = ((x && x.name) || 'lab').replace(/[\\/:*?"<>|]+/g, '_') + '.lvs';
      a.click();
      setTimeout(() => URL.revokeObjectURL(url), 1000);
    });

    // Ctrl/Cmd+S out of habit: every edit is kept already, so it saves at once and says so,
    // instead of the browser's "save page". With Shift it downloads the .lvs file.
    const savedIcon = document.getElementById('lab-saved');
    document.addEventListener('keydown', e => {
      if (!(e.ctrlKey || e.metaKey) || e.altKey || e.key.toLowerCase() !== 's') return;
      e.preventDefault();
      if (e.shiftKey) { document.getElementById('lab-download').click(); return; }
      flush();
      if (!store || !savedIcon) return;   // the note already says the scripts are not kept
      savedIcon.classList.remove('flash');
      void savedIcon.offsetWidth;   // restart the blink on a quick second save
      savedIcon.classList.add('flash');
      savedIcon.lastChild.textContent = 'Saved';
    }, true);

    // GitHub Gists: only on lab.html, the page the OAuth app sends people back to
    if (AUTH_WORKER && here === 'lab.html') {
      import('./lab-gist.js').then(m => m.init({
        clientId: GH_CLIENT_ID, worker: AUTH_WORKER, esc,
        bar: labHead.querySelector('.lab-bar'), note,
        current: () => byId(lib.current),
        find: fn => lib.scripts.find(fn) || null,
        openId: open, add, flush, fileSeed,
        setGist(id, gist) { change(l => { const y = l.scripts.find(z => z.id === id); if (y) y.gist = gist; }); },
        onChange(fn) { onLibChange = fn; }
      })).catch(err => { console.error(err); say('GitHub Gists are unavailable: ' + (err.message || err)); });
    }

    // reference
    const refRoot = document.getElementById('reference');
    if (refRoot) {
      const entries = window.LVS_API || [];
      const q = document.getElementById('ref-q');
      const chips = document.getElementById('ref-kinds');
      const out = document.getElementById('ref-results');
      let kind = 'all';
      ['all', 'function', 'operation', 'mode', 'keyword', 'attribute'].forEach(k => {
        const c = document.createElement('span');
        c.className = 'chip' + (k === 'all' ? ' on' : '');
        c.textContent = k;
        c.onclick = () => {
          kind = k;
          chips.querySelectorAll('.chip').forEach(el => el.classList.toggle('on', el === c));
          show();
        };
        chips.appendChild(c);
      });
      // The inline markdown of docs/reference.md: `code`, **bold**, *italic* (escaped first).
      function inline(s) {
        return esc(s).split(/(`[^`]*`)/).map(part => part.startsWith('`') && part.length > 1
          ? '<code>' + part.slice(1, -1) + '</code>'
          : part.replace(/\*\*([^*]+)\*\*/g, '<strong>$1</strong>').replace(/\*([^*\s][^*]*)\*/g, '<em>$1</em>')
        ).join('');
      }
      // The detail of an entry: its blocks, then the related entries as links into the search.
      function detail(e) {
        let html = (e.doc || []).map(b =>
          b.p ? '<p>' + inline(b.p) + '</p>' :
          b.ul ? '<ul>' + b.ul.map(li => '<li>' + inline(li) + '</li>').join('') + '</ul>' :
          '<pre><code>' + highlight(b.code) + '</code></pre>').join('');
        if (e.related && e.related.length) {
          html += '<p class="ref-related">See also: ' + e.related.map(r =>
            '<a href="#" data-ref="' + esc(r) + '">' + esc(r) + '</a>').join(', ') + '</p>';
        }
        return html;
      }
      const open = new Set();   // names of the expanded entries, kept across searches
      function row(e) {
        const el = document.createElement('div');
        el.className = 'ref-row' + (open.has(e.name) ? ' open' : '');
        el.innerHTML = '<div class="ref-head" role="button" tabindex="0" aria-expanded="' + open.has(e.name) + '">' +
            '<code>' + esc(e.signature) + '</code><span class="ref-sum">' + inline(e.summary) + '</span>' +
            '<button type="button" title="Insert at the cursor">insert</button>' +
          '</div>' +
          '<div class="ref-detail">' + detail(e) + '</div>';
        const head = el.querySelector('.ref-head');
        const toggle = () => {
          const on = el.classList.toggle('open');
          head.setAttribute('aria-expanded', on);
          if (on) open.add(e.name); else open.delete(e.name);
        };
        head.onclick = ev => { if (!ev.target.closest('button')) toggle(); };
        head.onkeydown = ev => {
          if ((ev.key === 'Enter' || ev.key === ' ') && ev.target === head) { ev.preventDefault(); toggle(); }
        };
        el.querySelector('button').onclick = () => widget && widget.insert(e.insert);
        el.querySelectorAll('[data-ref]').forEach(a => a.onclick = ev => {
          ev.preventDefault();
          const name = a.dataset.ref;
          q.value = name;
          open.add(name);
          kind = 'all';   // the related entry may be of another kind than the filter
          chips.querySelectorAll('.chip').forEach(c => c.classList.toggle('on', c.textContent === 'all'));
          show();
          const hit = out.querySelector('.ref-row.open');
          if (hit) hit.scrollIntoView({ block: 'nearest' });
        });
        return el;
      }
      function show() {
        out.innerHTML = '';
        const hits = window.LVS_searchApi(entries, q.value, kind);
        if (!hits.length) {
          out.innerHTML = '<p class="ref-none">No results for <em>' + esc(q.value) +
            '</em>.</p>';
          return;
        }
        let group = null;
        hits.forEach(e => {
          if (!q.value.trim() && kind === 'all' && e.kind !== group) {
            group = e.kind;
            const h = document.createElement('h3');
            h.textContent = e.kind + 's';
            out.appendChild(h);
          }
          out.appendChild(row(e));
        });
      }
      q.addEventListener('input', show);
      show();
    }
  }
})();
