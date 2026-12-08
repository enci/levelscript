import { SELF } from 'cloudflare:test';
import { describe, it, expect } from 'vitest';

// Only the paths that do not reach GitHub.
describe('token exchange worker', () => {
	it('answers a preflight from the lab with its origin', async () => {
		const r = await SELF.fetch('http://example.com', { method: 'OPTIONS', headers: { Origin: 'https://enci.github.io' } });
		expect(r.status).toBe(204);
		expect(r.headers.get('Access-Control-Allow-Origin')).toBe('https://enci.github.io');
		expect(r.headers.get('Vary')).toBe('Origin');
	});

	it('does not allow other origins', async () => {
		const r = await SELF.fetch('http://example.com', { method: 'OPTIONS', headers: { Origin: 'https://evil.example' } });
		expect(r.headers.get('Access-Control-Allow-Origin')).toBeNull();
		const p = await SELF.fetch('http://example.com', { method: 'POST', headers: { Origin: 'https://evil.example' }, body: '{"code":"x"}' });
		expect(p.status).toBe(403);
	});

	it('refuses other methods', async () => {
		const r = await SELF.fetch('http://example.com');
		expect(r.status).toBe(405);
	});

	it('needs a code', async () => {
		const r = await SELF.fetch('http://example.com', { method: 'POST', headers: { Origin: 'http://localhost:5500' }, body: '{}' });
		expect(r.status).toBe(400);
		expect((await r.json()).error).toBe('missing_code');
		expect(r.headers.get('Access-Control-Allow-Origin')).toBe('http://localhost:5500');
	});
});
