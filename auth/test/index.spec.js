import { env, SELF, createExecutionContext, waitOnExecutionContext, createScheduledController } from 'cloudflare:test';
import { describe, it, expect, vi, afterEach } from 'vitest';
import worker from '../src';

const LAB = 'https://enci.github.io';

// GitHub, stubbed: the signed-in user is "me"; gists by id
function stubGitHub(gists, login = 'me') {
	return vi.spyOn(globalThis, 'fetch').mockImplementation(async input => {
		const url = String(input instanceof Request ? input.url : input);
		const json = (b, s = 200) => new Response(JSON.stringify(b), { status: s, headers: { 'Content-Type': 'application/json' } });
		if (url.endsWith('/user')) return json({ login });
		const m = /\/gists\/(\w+)$/.exec(url);
		if (m) return gists[m[1]] ? json(gists[m[1]]) : json({ message: 'Not Found' }, 404);
		return json({}, 500);
	});
}
const gist = (id, over) => ({
	id, public: true, owner: { login: 'me' }, description: 'LevelScript: ' + id,
	created_at: '2026-12-01T00:00:00Z', updated_at: '2026-12-02T00:00:00Z', files: { [id + '.lvs']: {} }, ...over,
});
async function call(path, init, extraEnv) {
	const ctx = createExecutionContext();
	const r = await worker.fetch(new Request('http://worker' + path, init), { ...env, ...extraEnv }, ctx);
	await waitOnExecutionContext(ctx);
	return r;
}
const index = (id, token = 'tok') =>
	call('/index', { method: 'POST', headers: { Origin: LAB, Authorization: 'Bearer ' + token }, body: JSON.stringify({ gist: id }) });

afterEach(() => vi.restoreAllMocks());

describe('sign-in', () => {
	it('answers a preflight from the lab with its origin', async () => {
		const r = await SELF.fetch('http://example.com', { method: 'OPTIONS', headers: { Origin: LAB } });
		expect(r.status).toBe(204);
		expect(r.headers.get('Access-Control-Allow-Origin')).toBe(LAB);
		expect(r.headers.get('Vary')).toBe('Origin');
	});

	it('does not allow other origins', async () => {
		const r = await SELF.fetch('http://example.com', { method: 'OPTIONS', headers: { Origin: 'https://evil.example' } });
		expect(r.headers.get('Access-Control-Allow-Origin')).toBeNull();
		const p = await SELF.fetch('http://example.com', { method: 'POST', headers: { Origin: 'https://evil.example' }, body: '{"code":"x"}' });
		expect(p.status).toBe(403);
	});

	it('refuses other methods and paths', async () => {
		expect((await SELF.fetch('http://example.com')).status).toBe(405);
		expect((await SELF.fetch('http://example.com/nope')).status).toBe(404);
	});

	it('needs a code', async () => {
		const r = await SELF.fetch('http://example.com', { method: 'POST', headers: { Origin: 'http://localhost:5500' }, body: '{}' });
		expect(r.status).toBe(400);
		expect((await r.json()).error).toBe('missing_code');
		expect(r.headers.get('Access-Control-Allow-Origin')).toBe('http://localhost:5500');
	});
});

describe('index and gallery', () => {
	it('indexes a public gist of the signed-in user, and lists it', async () => {
		stubGitHub({ a1: gist('a1') });
		const r = await index('a1');
		expect(r.status).toBe(200);
		const g = await call('/gallery', { headers: { Origin: 'https://anywhere.example' } });
		expect(g.headers.get('Access-Control-Allow-Origin')).toBe('*');
		const list = (await g.json()).gists;
		expect(list.find(x => x.id === 'a1')).toMatchObject({ owner: 'me', file: 'a1.lvs' });
	});

	it('keeps the first indexed date on a re-index', async () => {
		stubGitHub({ a2: gist('a2') });
		const first = (await (await index('a2')).json()).gist.indexed;
		await new Promise(r => setTimeout(r, 5));
		const again = (await (await index('a2')).json()).gist;
		expect(again.indexed).toBe(first);
	});

	it('refuses secret gists, other people\'s gists and gists without a .lvs file', async () => {
		stubGitHub({
			b1: gist('b1', { public: false }),
			b2: gist('b2', { owner: { login: 'someone-else' } }),
			b3: gist('b3', { files: { 'notes.md': {} } }),
		});
		expect((await index('b1')).status).toBe(422);
		expect((await index('b2')).status).toBe(403);
		expect((await index('b3')).status).toBe(422);
		expect((await index('ff')).status).toBe(404);
		expect(await env.GALLERY.get('gist:b1')).toBeNull();
	});

	it('needs a token and a gist id', async () => {
		expect((await call('/index', { method: 'POST', headers: { Origin: LAB }, body: '{"gist":"a1"}' })).status).toBe(401);
		expect((await call('/index', { method: 'POST', headers: { Origin: LAB, Authorization: 'Bearer t' }, body: '{"gist":"../user"}' })).status).toBe(400);
	});

	it('refuses indexing from other sites', async () => {
		const r = await call('/index', { method: 'POST', headers: { Origin: 'https://evil.example', Authorization: 'Bearer t' }, body: '{"gist":"a1"}' });
		expect(r.status).toBe(403);
	});
});

describe('export', () => {
	it('needs the export key', async () => {
		expect((await call('/export', {}, { EXPORT_KEY: 'k' })).status).toBe(401);
		expect((await call('/export', { headers: { Authorization: 'Bearer wrong' } }, { EXPORT_KEY: 'k' })).status).toBe(401);
		expect((await call('/export', { headers: { Authorization: 'Bearer k' } })).status).toBe(401);   // no key set: closed
	});

	it('returns every indexed gist', async () => {
		stubGitHub({ e1: gist('e1'), e2: gist('e2') });
		await index('e1');
		await index('e2');
		const r = await call('/export', { headers: { Authorization: 'Bearer k' } }, { EXPORT_KEY: 'k' });
		const body = await r.json();
		expect(body.gists.map(g => g.id)).toEqual(expect.arrayContaining(['e1', 'e2']));   // KV is shared across tests
		expect(body.count).toBe(body.gists.length);
	});
});

describe('cron re-check', () => {
	it('drops deleted gists and refreshes changed ones', async () => {
		stubGitHub({ c1: gist('c1'), c2: gist('c2') });
		await index('c1');
		await index('c2');
		vi.restoreAllMocks();
		stubGitHub({ c1: gist('c1', { updated_at: '2026-12-09T00:00:00Z' }) });   // c2 deleted on GitHub
		const ctx = createExecutionContext();
		await worker.scheduled(createScheduledController(), { ...env, GH_TOKEN: 't' }, ctx);
		await waitOnExecutionContext(ctx);
		expect(await env.GALLERY.get('gist:c2')).toBeNull();
		expect((await env.GALLERY.get('gist:c1', 'json')).updated).toBe('2026-12-09T00:00:00Z');
	});

	it('does nothing without GH_TOKEN', async () => {
		stubGitHub({ d1: gist('d1') });
		await index('d1');
		vi.restoreAllMocks();
		const spy = stubGitHub({});
		const ctx = createExecutionContext();
		await worker.scheduled(createScheduledController(), env, ctx);
		await waitOnExecutionContext(ctx);
		expect(spy).not.toHaveBeenCalled();
		expect(await env.GALLERY.get('gist:d1')).not.toBeNull();
	});
});
