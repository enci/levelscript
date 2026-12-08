// The LevelScript lab's server side, a Cloudflare Worker:
//
//   POST /         {code} -> {token, error}   GitHub sign-in: trades an OAuth code for a token.
//                                             (also at /token)
//   POST /index    {gist}, Authorization: Bearer <the user's GitHub token>
//                                             adds a public gist of the signed-in user to the
//                                             gallery and research index (docs/js/lab-gist.js)
//   GET  /gallery  ?cursor=                   the index, public, 100 at a time
//   GET  /export   Authorization: Bearer <EXPORT_KEY>
//                                             the whole index, for the research
//
// Secrets (wrangler secret put): CLIENT_ID, CLIENT_SECRET (the OAuth app), EXPORT_KEY (the export),
// GH_TOKEN (optional, a GitHub token without scopes: the cron re-checks gists with it and drops the
// deleted ones). The index lives in the GALLERY KV namespace, one key per gist ("gist:<id>"), its
// record also kept as the key's metadata so the gallery is one list call.
// Only what the lab's notice names is kept: the gist id, owner, file name, description, and dates.

// pages allowed to sign in and index from a browser; their Origin is reflected back
const ALLOWED_ORIGINS = new Set(['https://enci.github.io', 'http://localhost:5500']);
const GH = 'https://api.github.com';
const PREFIX = 'gist:';
const CURSOR_KEY = 'meta:cursor';   // where the cron's re-check got to
const CHECKS_PER_RUN = 40;          // under the 50 subrequests a Worker run may make

function corsHeaders(origin, open) {
	const h = { Vary: 'Origin' };
	const allow = open ? '*' : origin && ALLOWED_ORIGINS.has(origin) ? origin : null;
	if (allow) {
		h['Access-Control-Allow-Origin'] = allow;
		h['Access-Control-Allow-Methods'] = 'GET, POST, OPTIONS';
		h['Access-Control-Allow-Headers'] = 'Content-Type, Authorization';
		h['Access-Control-Max-Age'] = '86400';
	}
	return h;
}

function reply(status, body, origin, extra, open) {
	return new Response(JSON.stringify(body), {
		status,
		headers: { 'Content-Type': 'application/json', 'Cache-Control': 'no-store', ...corsHeaders(origin, open), ...extra },
	});
}

const bearer = request => {
	const m = /^Bearer\s+(\S+)$/i.exec(request.headers.get('Authorization') || '');
	return m ? m[1] : null;
};

function github(path, token) {
	const headers = { Accept: 'application/vnd.github+json', 'X-GitHub-Api-Version': '2022-11-28', 'User-Agent': 'levelscript-auth' };
	if (token) headers.Authorization = 'Bearer ' + token;
	return fetch(GH + path, { headers });
}

const lvsFile = g => Object.keys(g.files || {}).find(f => /\.lvs$/i.test(f)) || null;

// what the index keeps of a gist (small: it is also the KV metadata, at most 1024 bytes)
function record(g, prev) {
	const now = new Date().toISOString();
	return {
		id: g.id,
		owner: g.owner && g.owner.login,
		file: lvsFile(g).slice(0, 100),
		description: (g.description || '').slice(0, 120),
		created: g.created_at,
		updated: g.updated_at,
		indexed: (prev && prev.indexed) || now,
		checked: now,
	};
}
async function putRecord(env, rec) {
	await env.GALLERY.put(PREFIX + rec.id, JSON.stringify(rec), { metadata: rec });
}

// ---- POST / : the GitHub sign-in ----
async function exchange(request, env, origin) {
	let code = null;
	try {
		const body = await request.json();
		if (body && typeof body.code === 'string' && body.code) code = body.code;
	} catch (e) {
		// not JSON: same as no code
	}
	if (!code) return reply(400, { token: null, error: 'missing_code' }, origin);
	if (!env.CLIENT_ID || !env.CLIENT_SECRET) return reply(500, { token: null, error: 'not_configured' }, origin);

	let data;
	try {
		const r = await fetch('https://github.com/login/oauth/access_token', {
			method: 'POST',
			headers: { Accept: 'application/json', 'Content-Type': 'application/json', 'User-Agent': 'levelscript-auth' },
			body: JSON.stringify({ client_id: env.CLIENT_ID, client_secret: env.CLIENT_SECRET, code }),
		});
		data = await r.json();
	} catch (e) {
		return reply(502, { token: null, error: 'github_unreachable' }, origin);
	}
	if (data && data.access_token) return reply(200, { token: data.access_token, error: null }, origin);
	return reply(400, { token: null, error: (data && data.error) || 'exchange_failed' }, origin);
}

// ---- POST /index : a public gist of the signed-in user joins the index ----
// The user's token proves who is asking; the gist must be theirs, public, and hold a .lvs file.
// The token is used for these two reads only and never kept.
async function indexGist(request, env, origin) {
	const token = bearer(request);
	if (!token) return reply(401, { error: 'missing_token' }, origin);
	let id = null;
	try {
		const body = await request.json();
		if (body && typeof body.gist === 'string' && /^[0-9a-f]{1,64}$/i.test(body.gist)) id = body.gist;
	} catch (e) {
		// not JSON: same as no gist
	}
	if (!id) return reply(400, { error: 'missing_gist' }, origin);

	let user, g;
	try {
		const [ru, rg] = await Promise.all([github('/user', token), github('/gists/' + id, token)]);
		if (ru.status === 401) return reply(401, { error: 'bad_token' }, origin);
		if (rg.status === 404) return reply(404, { error: 'no_such_gist' }, origin);
		if (!ru.ok || !rg.ok) return reply(502, { error: 'github_' + (ru.ok ? rg.status : ru.status) }, origin);
		user = await ru.json();
		g = await rg.json();
	} catch (e) {
		return reply(502, { error: 'github_unreachable' }, origin);
	}
	if (!g.public) return reply(422, { error: 'not_public' }, origin);
	if (!g.owner || g.owner.login !== user.login) return reply(403, { error: 'not_owner' }, origin);
	if (!lvsFile(g)) return reply(422, { error: 'no_lvs_file' }, origin);

	const prev = await env.GALLERY.get(PREFIX + id, 'json');
	const rec = record(g, prev);
	await putRecord(env, rec);
	return reply(200, { indexed: true, gist: rec }, origin);
}

// ---- GET /gallery : the index, for anyone ----
async function gallery(url, env, origin) {
	const cursor = url.searchParams.get('cursor') || undefined;
	const page = await env.GALLERY.list({ prefix: PREFIX, limit: 100, cursor });
	return reply(200, {
		gists: page.keys.map(k => k.metadata).filter(Boolean),
		cursor: page.list_complete ? null : page.cursor,
	}, origin, { 'Cache-Control': 'public, max-age=60' }, true);
}

// ---- GET /export : everything, for the research (EXPORT_KEY) ----
async function sameSecret(a, b) {
	const enc = new TextEncoder();
	const [ha, hb] = await Promise.all([crypto.subtle.digest('SHA-256', enc.encode(a)), crypto.subtle.digest('SHA-256', enc.encode(b))]);
	return crypto.subtle.timingSafeEqual(ha, hb);
}
async function exportAll(request, env, origin) {
	const key = bearer(request);
	if (!env.EXPORT_KEY || !key || !(await sameSecret(key, env.EXPORT_KEY))) return reply(401, { error: 'unauthorized' }, origin);
	const gists = [];
	let cursor;
	do {
		const page = await env.GALLERY.list({ prefix: PREFIX, limit: 1000, cursor });
		page.keys.forEach(k => k.metadata && gists.push(k.metadata));
		cursor = page.list_complete ? null : page.cursor;
	} while (cursor);
	return reply(200, { exported: new Date().toISOString(), count: gists.length, gists }, origin);
}

// ---- cron: re-check a batch of indexed gists; a deleted (or no longer .lvs) gist leaves the index ----
async function recheck(env) {
	if (!env.GH_TOKEN) {
		console.log('recheck skipped: no GH_TOKEN secret');
		return;
	}
	const cursor = (await env.GALLERY.get(CURSOR_KEY)) || undefined;
	const page = await env.GALLERY.list({ prefix: PREFIX, limit: CHECKS_PER_RUN, cursor });
	let removed = 0, updated = 0;
	for (const k of page.keys) {
		const r = await github('/gists/' + k.name.slice(PREFIX.length), env.GH_TOKEN);
		if (r.status === 403 || r.status === 429) break;   // rate limited: the rest next run
		if (r.status === 404) { await env.GALLERY.delete(k.name); removed++; continue; }
		if (!r.ok) continue;
		const g = await r.json();
		if (!g.public || !lvsFile(g)) { await env.GALLERY.delete(k.name); removed++; continue; }
		if (!k.metadata || k.metadata.updated !== g.updated_at) { await putRecord(env, record(g, k.metadata)); updated++; }
	}
	if (page.list_complete) await env.GALLERY.delete(CURSOR_KEY);
	else await env.GALLERY.put(CURSOR_KEY, page.cursor);
	console.log('recheck: ' + page.keys.length + ' checked, ' + updated + ' updated, ' + removed + ' removed');
}

export default {
	async fetch(request, env) {
		const origin = request.headers.get('Origin');
		const url = new URL(request.url);
		const path = url.pathname.replace(/\/+$/, '') || '/';
		const open = path === '/gallery';
		if (request.method === 'OPTIONS') return new Response(null, { status: 204, headers: corsHeaders(origin, open) });

		const routes = {
			'/': ['POST', exchange],
			'/token': ['POST', exchange],
			'/index': ['POST', indexGist],
			'/gallery': ['GET', () => gallery(url, env, origin)],
			'/export': ['GET', exportAll],
		};
		const route = routes[path];
		if (!route) return reply(404, { error: 'not_found' }, origin);
		if (request.method !== route[0]) return reply(405, { token: null, error: 'method_not_allowed' }, origin, { Allow: route[0] + ', OPTIONS' }, open);
		// a browser on another site may read the gallery, nothing else (a request without Origin,
		// like curl, still works: a sign-in code is useless without the secret, and single-use)
		if (!open && origin && !ALLOWED_ORIGINS.has(origin)) return reply(403, { token: null, error: 'origin_not_allowed' }, origin);
		return route[1](request, env, origin);
	},

	async scheduled(event, env, ctx) {
		ctx.waitUntil(recheck(env));
	},
};
