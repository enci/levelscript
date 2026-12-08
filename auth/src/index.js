// The LevelScript lab's GitHub sign-in: trades an OAuth `code` for an access token.
// The lab (docs/js/lab-gist.js) sends POST {code}; this answers {token, error}. The client
// secret lives only here, as a Worker secret (wrangler secret put CLIENT_SECRET).

// pages allowed to call this from a browser; their Origin is reflected back
const ALLOWED_ORIGINS = new Set(['https://enci.github.io', 'http://localhost:5500']);

function corsHeaders(origin) {
	const h = { Vary: 'Origin' };
	if (origin && ALLOWED_ORIGINS.has(origin)) {
		h['Access-Control-Allow-Origin'] = origin;
		h['Access-Control-Allow-Methods'] = 'POST, OPTIONS';
		h['Access-Control-Allow-Headers'] = 'Content-Type';
		h['Access-Control-Max-Age'] = '86400';
	}
	return h;
}

function reply(status, body, origin, extra) {
	return new Response(JSON.stringify(body), {
		status,
		headers: { 'Content-Type': 'application/json', 'Cache-Control': 'no-store', ...corsHeaders(origin), ...extra },
	});
}

export default {
	async fetch(request, env) {
		const origin = request.headers.get('Origin');
		if (request.method === 'OPTIONS') return new Response(null, { status: 204, headers: corsHeaders(origin) });
		if (request.method !== 'POST') return reply(405, { token: null, error: 'method_not_allowed' }, origin, { Allow: 'POST, OPTIONS' });
		// a browser on another site: refused (a request without Origin, like curl, still works:
		// the code alone is useless without the secret, and is single-use)
		if (origin && !ALLOWED_ORIGINS.has(origin)) return reply(403, { token: null, error: 'origin_not_allowed' }, origin);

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
	},
};
