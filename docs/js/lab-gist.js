// GitHub Gists for the lab: sign in with GitHub, save the open script as a gist, list and open
// your gists, and open a shared one from lab.html?gist=<id> (no sign-in needed for that).
// Loaded by js/main.js with import() only when AUTH_WORKER is set; without it this file is never
// fetched. Everything here lives in its own toolbar group and the lab note: a GitHub failure is
// said there and never breaks the lab. Scripts stay in localStorage as before; a script saved as
// a gist remembers it (script.gist), so saving again updates that gist instead of making another.

const API = 'https://api.github.com';
const AUTH_KEY = 'lvs.github.v1';       // localStorage: { token, login }
const STATE_KEY = 'lvs.github.state';   // sessionStorage: the sign-in request's state, until GitHub answers
const REVOKE_URL = 'https://github.com/settings/applications';
// The notice shown before the first public gist: public gists go into the gallery and the research
// index. Seen once per browser; a new version of the wording (bump the key) is shown again.
const NOTICE_KEY = 'lvs.gallery.notice.v1';
const ISSUES_URL = 'https://github.com/enci/levelscript/issues';

class GhError extends Error {}

// lab (from js/main.js): { clientId, worker, bar, note, esc, current(), find(fn), openId(id),
//   add(name, d), setGist(id, gist), flush(), fileSeed(text), onChange(fn) }
export function init(lab) {
  const store = (() => { try { return window.localStorage; } catch (e) { return null; } })();
  let auth = readAuth();
  let busy = false;

  function readAuth() {
    try { const a = JSON.parse(store.getItem(AUTH_KEY)); return a && typeof a.token === 'string' ? a : null; }
    catch (e) { return null; }
  }
  function writeAuth(a) {
    auth = a;
    try { if (a) store.setItem(AUTH_KEY, JSON.stringify(a)); else store.removeItem(AUTH_KEY); } catch (e) { /* kept for this page only */ }
  }

  // the lab note: red for problems (as the lab uses it), muted for news
  function say(msg, ok) {
    lab.note.textContent = msg || '';
    lab.note.classList.toggle('ok', !!ok);
  }

  // ---- GitHub REST ----
  function rateLimited(r) {
    const reset = Number(r.headers.get('x-ratelimit-reset'));
    const when = reset ? ' Try again after ' + new Date(reset * 1000).toLocaleTimeString([], { hour: '2-digit', minute: '2-digit' }) + '.' : ' Try again later.';
    return new GhError('GitHub\'s rate limit is reached.' + when + (auth ? '' : ' Signing in raises the limit.'));
  }
  // o: { method, body, anon (no token), notFound (the 404 message) }
  async function gh(url, o) {
    o = o || {};
    const headers = { Accept: 'application/vnd.github+json', 'X-GitHub-Api-Version': '2022-11-28' };
    const withToken = !!auth && !o.anon;
    if (withToken) headers.Authorization = 'Bearer ' + auth.token;
    if (o.body) headers['Content-Type'] = 'application/json';
    let r;
    try {
      r = await fetch(url.startsWith('https:') ? url : API + url,
        { method: o.method || 'GET', headers, body: o.body ? JSON.stringify(o.body) : undefined, cache: 'no-store' });
    } catch (e) {
      throw new GhError('Could not reach GitHub. Check your connection and try again.');
    }
    if (r.ok) return r;
    if (r.status === 401 && withToken) {
      signedOut();
      const e = new GhError('Your GitHub sign-in has expired or was revoked. Sign in again.');
      e.unauthorized = true;
      throw e;
    }
    if (r.status === 429 || (r.status === 403 && r.headers.get('x-ratelimit-remaining') === '0')) throw rateLimited(r);
    if (r.status === 403) throw new GhError('GitHub refused this (403). The lab may lack access to your gists: sign out and in again.');
    if (r.status === 404) { const e = new GhError(o.notFound || 'Not found on GitHub.'); e.notFound = true; throw e; }
    if (r.status === 422) throw new GhError('GitHub did not accept the gist (422). An empty script cannot be saved.');
    throw new GhError('GitHub answered ' + r.status + '. Try again later.');
  }
  // a gist and its .lvs file, the whole file even when the API cut it short (over 1 MB)
  async function fetchGist(id, anon) {
    const r = await gh('/gists/' + encodeURIComponent(id),
      { anon, notFound: 'There is no gist ' + id + ': it may have been deleted, or the link is wrong.' });
    const g = await r.json();
    const file = Object.keys(g.files || {}).find(isLvs);
    if (!file) throw new GhError('That gist has no .lvs file.');
    const f = g.files[file];
    let content = f.content;
    if (f.truncated || typeof content !== 'string') {
      let raw;
      try { raw = await fetch(f.raw_url); } catch (e) { raw = null; }
      if (!raw || !raw.ok) throw new GhError('Could not download ' + file + ' from the gist.');
      content = await raw.text();
    }
    return { g, file, content };
  }
  const isLvs = name => /\.lvs$/i.test(name);
  const fileOf = name => (name || 'untitled').replace(/[\\/:*?"<>|]+/g, '_') + '.lvs';
  const shareUrl = id => location.origin + location.pathname + '?gist=' + encodeURIComponent(id);
  const mine = x => !!(auth && x && x.gist && x.gist.owner && x.gist.owner === auth.login);

  // run one GitHub action at a time; its error goes to the note
  async function act(fn) {
    if (busy) return;
    busy = true;
    render();
    try { await fn(); }
    catch (e) { say(e instanceof GhError ? e.message : 'Something went wrong talking to GitHub.'); if (!(e instanceof GhError)) console.error(e); }
    finally { busy = false; render(); }
  }

  // ---- sign in / out ----
  function signIn() {
    const bytes = crypto.getRandomValues(new Uint8Array(16));
    const state = Array.from(bytes, b => b.toString(16).padStart(2, '0')).join('');
    try { sessionStorage.setItem(STATE_KEY, state); }
    catch (e) { say('Cannot sign in: this browser is blocking session storage.'); return; }
    lab.flush();
    const u = new URL('https://github.com/login/oauth/authorize');
    u.search = new URLSearchParams({ client_id: lab.clientId, scope: 'gist', state, redirect_uri: location.origin + location.pathname });
    location.assign(u.href);
  }
  // GitHub sent us back with ?code&state (or ?error): check the state, trade the code for a token
  async function finishSignIn() {
    const q = new URLSearchParams(location.search);
    const code = q.get('code'), state = q.get('state'), error = q.get('error');
    if (!code && !error) return;
    ['code', 'state', 'error', 'error_description', 'error_uri'].forEach(k => q.delete(k));
    history.replaceState(history.state, '', location.pathname + (q.toString() ? '?' + q : '') + location.hash);
    let expected = null;
    try { expected = sessionStorage.getItem(STATE_KEY); sessionStorage.removeItem(STATE_KEY); } catch (e) { /* no storage: no match */ }
    if (error) { say(error === 'access_denied' ? 'GitHub sign-in was cancelled.' : 'GitHub sign-in failed (' + error + ').'); return; }
    if (!expected || state !== expected) { say('GitHub sign-in was refused: the answer did not match a sign-in started in this tab. Try again.'); return; }
    say('Signing in to GitHub…', true);
    let data = null;
    try {
      const r = await fetch(lab.worker, { method: 'POST', headers: { 'Content-Type': 'application/json' }, body: JSON.stringify({ code }) });
      data = await r.json();
    } catch (e) {
      throw new GhError('Could not reach the sign-in service. Try again later.');
    }
    if (!data || !data.token) {
      throw new GhError(data && data.error === 'bad_verification_code'
        ? 'GitHub did not accept the sign-in code (it may have been used already). Sign in again.'
        : 'GitHub sign-in failed (' + ((data && data.error) || 'no token') + ').');
    }
    writeAuth({ token: data.token, login: null });
    await whoAmI();
    if (auth) say('Signed in to GitHub as ' + auth.login + '.', true);
  }
  async function whoAmI() {
    const r = await gh('/user');
    const u = await r.json();
    writeAuth(Object.assign({}, auth, { login: u.login }));
  }
  function signedOut() { writeAuth(null); closePanel(); render(); }
  function signOut() {
    signedOut();
    lab.note.classList.add('ok');
    lab.note.innerHTML = 'Signed out of GitHub in this browser. To revoke the lab\'s access completely: ' +
      '<a href="' + REVOKE_URL + '" target="_blank" rel="noopener">GitHub Settings &rarr; Applications</a>.';
  }

  // ---- save / share ----
  async function save() {
    lab.flush();
    const x = lab.current();
    if (!x) return;
    if (!x.source.trim()) throw new GhError('An empty script cannot be saved as a gist.');
    const file = fileOf(x.name), description = 'LevelScript: ' + x.name;
    let g = null;
    if (mine(x)) {
      // the old file is renamed when the script was (a missing old name just adds the file)
      const files = { [x.gist.file]: { filename: file, content: x.source } };
      try { g = await (await gh('/gists/' + x.gist.id, { method: 'PATCH', body: { description, files } })).json(); }
      catch (e) { if (!e.notFound) throw e; }   // deleted on GitHub: make a new one below
    }
    const created = !g;
    if (created) {
      let isPublic = publicBox.checked;
      if (isPublic) {
        const choice = await askPublic();
        if (!choice) { say('Not saved.', true); return; }
        isPublic = choice === 'public';   // for this save only: the box keeps its default
      }
      const body = { description, public: isPublic, files: { [file]: { content: x.source } } };
      g = await (await gh('/gists', { method: 'POST', body })).json();
    }
    lab.setGist(x.id, { id: g.id, file, public: !!g.public, owner: g.owner && g.owner.login, url: g.html_url });
    const listed = g.public && noticeSeen() ? await addToGallery(g.id) : null;
    say((created ? 'Saved as a new ' : 'Updated the ') + (g.public ? 'public' : 'secret') + ' gist' +
      (listed === true ? ', in the gallery. ' : '. ') + (listed && listed !== true ? listed + ' ' : '') +
      '“Copy link” shares it' + (g.public ? '.' : ': anyone with the link can open it.'), true);
  }
  // A public gist joins the gallery and research index (the Worker's /index), only once the
  // notice was accepted in this browser. true, or what went wrong: the gist itself is saved anyway.
  function noticeSeen() { try { return !!store.getItem(NOTICE_KEY); } catch (e) { return false; } }
  async function addToGallery(id) {
    try {
      const r = await fetch(new URL('index', lab.worker.replace(/\/?$/, '/')).href, {
        method: 'POST',
        headers: { 'Content-Type': 'application/json', Authorization: 'Bearer ' + auth.token },
        body: JSON.stringify({ gist: id }),
      });
      if (r.ok) return true;
      console.warn('gallery index:', r.status, await r.text());
    } catch (e) {
      console.warn('gallery index:', e);
    }
    return 'It could not be added to the gallery just now; saving it again retries.';
  }
  // Before the first public gist: what public means here. Resolves 'public', 'secret' or null (cancel).
  function askPublic() {
    try { if (store.getItem(NOTICE_KEY)) return Promise.resolve('public'); } catch (e) { /* ask every time */ }
    const d = document.createElement('dialog');
    d.className = 'gist-notice';
    d.setAttribute('aria-labelledby', 'gist-notice-title');
    d.innerHTML =
      '<h2 id="gist-notice-title">Saving a public gist</h2>' +
      '<p>A public gist can be seen by anyone on GitHub and is listed on your GitHub profile.</p>' +
      '<p>Public LevelScript gists saved from the lab are also <strong>collected in the LevelScript gallery</strong>, ' +
        'where anyone can open them, and <strong>used for research</strong> on how people write level generators. ' +
        'The research was approved by an ethics committee.</p>' +
      '<p>What is collected: the gist (its script and later versions), your GitHub username, and when it was saved. ' +
        'Secret gists are not collected.</p>' +
      '<p>To take a script out again, delete the gist on GitHub. Questions: ' +
        '<a href="' + ISSUES_URL + '" target="_blank" rel="noopener">open an issue</a>.</p>' +
      '<form method="dialog" class="gist-notice-buttons">' +
        '<button value="cancel" formnovalidate>Cancel</button>' +
        '<button value="secret">Save as secret instead</button>' +
        '<button value="public" class="primary" autofocus>Save publicly</button>' +
      '</form>';
    document.body.appendChild(d);
    return new Promise(resolve => {
      d.addEventListener('close', () => {
        const v = d.returnValue;
        d.remove();
        if (v === 'public') { try { store.setItem(NOTICE_KEY, String(Date.now())); } catch (e) { /* asked again next time */ } }
        resolve(v === 'public' || v === 'secret' ? v : null);   // Escape closes with no value: cancel
      });
      d.showModal();
    });
  }
  async function copyLink() {
    const x = lab.current();
    if (!x || !x.gist) return;
    const url = shareUrl(x.gist.id);
    try { await navigator.clipboard.writeText(url); say('Copied the share link: ' + url, true); }
    catch (e) { say('Share link (copy it from here): ' + url, true); }   // no clipboard access
  }

  // ---- open ----
  // a gist becomes a new script, unless it is open already
  function openGist({ g, file, content }) {
    const gist = { id: g.id, file, public: !!g.public, owner: g.owner && g.owner.login, url: g.html_url };
    const name = file.replace(/\.lvs$/i, '');
    const linked = lab.find(x => x.gist && x.gist.id === g.id && (x.source === content || mine(x)));
    if (linked) {
      lab.openId(linked.id);
      say(linked.source === content ? 'This gist is open already as "' + linked.name + '".'
        : '"' + linked.name + '" is this gist, with changes made here; Save updates the gist with them.', true);
      return;
    }
    lab.add(name, { source: content, seed: lab.fileSeed(content) ?? 1, gist });
    say('Opened ' + (mine({ gist }) ? 'your gist ' : 'the gist ') + file + (gist.owner && !mine({ gist }) ? ' by ' + gist.owner : '') + '.', true);
  }
  // lab.html?gist=<id>: anyone can open it, signed in or not (a dropped sign-in retries without it)
  async function openShared() {
    const q = new URLSearchParams(location.search);
    const id = q.get('gist');
    if (!id) return;
    q.delete('gist');
    history.replaceState(history.state, '', location.pathname + (q.toString() ? '?' + q : '') + location.hash);
    if (!/^[\w-]+$/.test(id)) throw new GhError('That gist link is not valid.');
    say('Opening the gist…', true);
    let got;
    try { got = await fetchGist(id); }
    catch (e) { if (!e.unauthorized) throw e; got = await fetchGist(id, true); }
    openGist(got);
  }

  // ---- my gists: a list under the toolbar, only those with a .lvs file ----
  async function listGists() {
    const out = [];
    let url = '/gists?per_page=100';
    for (let page = 0; url && page < 30; page++) {
      const r = await gh(url);
      (await r.json()).forEach(g => { if (Object.keys(g.files || {}).some(isLvs)) out.push(g); });
      const next = /<([^>]+)>;\s*rel="next"/.exec(r.headers.get('Link') || '');
      url = next ? next[1] : null;
    }
    return out;
  }
  async function showList() {
    if (!panel.hidden) { closePanel(); return; }
    panel.hidden = false;
    panel.innerHTML = '<p class="gist-empty">Loading your gists…</p>';
    let list;
    try { list = await listGists(); }
    catch (e) { closePanel(); throw e; }
    if (panel.hidden) return;
    panel.innerHTML = '';
    if (!list.length) { panel.innerHTML = '<p class="gist-empty">No gists with a .lvs file yet. Save opens one.</p>'; return; }
    list.forEach(g => {
      const file = Object.keys(g.files).find(isLvs);
      const b = document.createElement('button');
      b.type = 'button';
      b.className = 'gist-item';
      b.innerHTML = '<span class="gist-name"></span><span class="gist-meta"></span>';
      b.firstChild.textContent = file.replace(/\.lvs$/i, '');
      b.lastChild.textContent = (g.public ? 'public' : 'secret') + ' · ' + new Date(g.updated_at).toLocaleDateString();
      b.title = (g.description || file) + ' (open as a script)';
      b.onclick = () => { closePanel(); act(async () => openGist(await fetchGist(g.id))); };
      panel.appendChild(b);
    });
  }
  function closePanel() { if (panel) { panel.hidden = true; panel.innerHTML = ''; } }

  // ---- the toolbar group ----
  const group = document.createElement('div');
  group.className = 'lab-group gist-group';
  group.setAttribute('role', 'group');
  group.setAttribute('aria-label', 'GitHub Gists');
  lab.bar.insertBefore(group, lab.note);
  const panel = document.createElement('div');
  panel.className = 'gist-panel';
  panel.hidden = true;
  let publicBox = { checked: true };   // new gists are public unless unticked
  // composedPath: the clicked button may be gone by now (the group re-renders on click)
  document.addEventListener('click', e => { if (!panel.hidden && !e.composedPath().includes(group)) closePanel(); });
  document.addEventListener('keydown', e => { if (e.key === 'Escape' && !panel.hidden) closePanel(); });

  function button(icon, text, title, onclick, cls) {
    const b = document.createElement('button');
    b.type = 'button';
    if (cls) b.className = cls;
    b.title = title;
    b.innerHTML = (icon ? '<i class="ph ph-' + icon + '"></i> ' : '') + lab.esc(text);
    b.disabled = busy;
    b.onclick = onclick;
    return b;
  }
  function render() {
    const keepOpen = !panel.hidden;
    group.innerHTML = '';
    const label = document.createElement('span');
    label.className = 'lab-label';
    label.innerHTML = '<i class="ph ph-github-logo"></i> gist';
    group.appendChild(label);
    if (!auth) {
      group.appendChild(button('', 'Sign in · access your gists',
        'Sign in with GitHub to save scripts as gists. This grants the lab access to read and write your gists, nothing else.',
        signIn));
      return;
    }
    if (auth.login) label.title = 'Signed in to GitHub as ' + auth.login;
    const x = lab.current();
    group.appendChild(button('floppy-disk', 'Save', mine(x)
      ? 'Update the ' + (x.gist.public ? 'public' : 'secret') + ' gist of this script'
      : 'Save this script as a new gist', () => act(save)));
    if (!mine(x)) {
      // only when making one: GitHub cannot turn a secret gist public later (nor back)
      const l = document.createElement('label');
      l.className = 'gist-public';
      l.title = 'Make the new gist public: anyone can see it on GitHub, and it is collected in the LevelScript gallery ' +
        'and used for research. Unticked, it is secret: only people with the link can open it, and it is not collected.';
      l.innerHTML = '<input type="checkbox"> public · gallery';
      const box = l.firstChild;
      box.checked = publicBox.checked;
      box.disabled = busy;
      publicBox = box;
      group.appendChild(l);
    }
    if (x && x.gist) {
      group.appendChild(button('', 'Copy link', 'Copy a link that opens this gist in the lab, no sign-in needed', () => act(copyLink)));
    }
    group.appendChild(button('folder-open', 'My gists', 'Open one of your gists that holds a .lvs file, as a new script',
      () => act(showList)));
    group.appendChild(button('', 'Sign out', 'Forget the GitHub sign-in in this browser', signOut));
    group.appendChild(panel);
    if (!keepOpen) panel.hidden = true;
  }

  lab.onChange(render);   // another script opened, renamed or saved: its Save / Copy link
  render();
  // a sign-in coming back first, so a shared link that was also in the URL opens with it
  act(async () => {
    try { await finishSignIn(); } catch (e) { say(e.message); }
    if (auth && !auth.login) await whoAmI();
    await openShared();
  });
}
