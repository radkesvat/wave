const assert = require('node:assert/strict');
const { once } = require('node:events');
const { readFile } = require('node:fs/promises');
const http = require('node:http');
const https = require('node:https');
const { createServer } = require('node:net');
const { networkInterfaces } = require('node:os');
const { test } = require('node:test');
const { authFixture, openPreview, requestPreview, timeout } = require('./auth_fixture.cjs');

function requester(fixture) {
    const origin = new URL(fixture.origin);
    const transport = origin.protocol === 'https:' ? https : http;
    return (path, data, headers = {}) => {
        const body = data === undefined ? undefined : JSON.stringify(data);
        return new Promise((resolve, reject) => {
            const req = transport.request(new URL(path, origin), {
                ca: fixture.ca,
                lookup: fixture.lookup,
                servername: origin.hostname,
                agent: false,
                signal: AbortSignal.timeout(timeout),
                method: body === undefined ? 'GET' : 'POST',
                headers: {
                    ...(body === undefined ? {} : {
                        Origin: fixture.origin,
                        'Content-Type': 'application/json',
                        'Content-Length': Buffer.byteLength(body),
                    }),
                    ...headers,
                },
            }, async response => {
                try {
                    const chunks = [];
                    for await (const chunk of response) chunks.push(chunk);
                    resolve({ status: response.statusCode, headers: response.headers,
                        body: Buffer.concat(chunks).toString() });
                } catch (error) {
                    reject(error);
                }
            });
            req.on('error', reject);
            req.end(body);
        });
    };
}

async function admin(fixture, { setup = true } = {}) {
    const request = requester(fixture);
    const credentials = { username: 'fixture-admin', password: 'synthetic transport fixture 4Gq6z password' };
    const auth = (path, data, headers) => request(fixture.basePath + path, data, headers);
    const csrf = { 'X-Wave-CSRF': '1' };
    if (setup) assert.equal((await auth('/api/auth/setup', credentials, csrf)).status, 201);
    const signedIn = await auth('/api/auth/sign-in', credentials, csrf);
    assert.equal(signedIn.status, 204);
    const Cookie = signedIn.headers['set-cookie'][0].split(';', 1)[0];
    const session = await auth('/api/session', undefined, { Cookie });
    assert.equal(session.status, 200);
    const identity = { Cookie, 'X-Wave-Session': JSON.parse(session.body).session_id };
    const snapshot = await auth('/api/workspace', undefined, identity);
    assert.equal(snapshot.status, 200);
    const action = async (name, fields = {}, headers = {}) => {
        const reply = await auth('/api/workspace', { action: name, ...fields }, {
            ...identity, ...csrf, 'X-Wave-Workspace': JSON.parse(snapshot.body).workspace_id, ...headers,
        });
        assert.equal(reply.status, 200);
        return JSON.parse(reply.body);
    };
    return { request, action, cookie: Cookie };
}

async function prepareAccount(action, label) {
    async function perform(name, fields) {
        const reply = await action(name, fields);
        assert.equal(reply.ok, true, reply.feedback);
        return reply;
    }
    const created = await perform('create_core_config', { name: label, add_auth_nodes: true });
    const config_id = created.data.server.core.configs.find(config => config.name === label).id;
    const node = 'AuthenticationServer';
    const target = { config_id, node };
    const options = async () => (await perform('user_stats_get_options', target)).result;
    const enable = async (path, port) => action('user_stats_set_options', {
        ...target, previous_options: (await options()).options, enabled: true, base_path: path, port,
    });
    const user_id = '17';
    await perform('create_config_user', {
        ...target, user: { id: user_id, password: 'synthetic account password' },
    });
    return { scope: { ...target, user_id }, options, enable };
}

async function copyUrl(action, scope) {
    const reply = await action('user_stats_copy_url', scope);
    assert.equal(reply.ok, true, reply.feedback);
    const url = new URL(reply.result.url);
    assert.match(url.hash, /^#v2\.[1-9][0-9]*\.[a-f0-9]{64}$/);
    return url;
}

async function findPort(host = '127.0.0.1') {
    const listener = createServer().listen(0, host);
    await once(listener, 'listening');
    const { port } = listener.address();
    await new Promise(resolve => listener.close(resolve));
    return port;
}

test('IPv4 loopback HTTP shares the panel listener and reserves admin/setup routes on that port', async t => {
    const fixture = await authFixture(t, undefined, { encrypted: false, basePath: '/authorized-panel' });
    await fixture.start();
    const { request, action, cookie } = await admin(fixture);
    const { scope, enable, options } = await prepareAccount(action, 'Loopback transport');
    const port = Number(new URL(fixture.origin).port);
    assert.equal((await options()).port, port);
    for (const path of ['/authorized-panel', '/authorized-panel/private', '/_wave-setup/private']) {
        const reply = await enable(path, port);
        assert.equal(reply.ok, false, path);
        assert.match(reply.feedback, /reserved|overlap|conflict/i);
    }
    const configured = await enable('/Subscriber/Traffic/', port);
    assert.equal(configured.ok, true, configured.feedback);
    const url = await copyUrl(action, scope);
    assert.equal(url.origin, fixture.origin);
    assert.equal(url.pathname, '/subscriber/traffic/17');
    assert.equal((await request('/elsewhere/api/session', undefined, { Cookie: cookie })).status, 404);
    const token = url.hash.slice(1);
    const stats = await request(url.pathname, { token }, { Cookie: cookie });
    assert.equal(stats.status, 200);
    assert.equal(stats.headers['set-cookie'], undefined);
    assert.equal(JSON.parse(stats.body).source, 'saved');

    const forwarded = { 'X-Forwarded-Proto': 'https' };
    const blocked = await action('user_stats_copy_url', scope, forwarded);
    assert.equal(blocked.ok, false);
    assert.match(blocked.feedback, /https|loopback/i);
    assert.equal((await request(url.pathname, { token }, forwarded)).status, 403);
    assert.equal((await request(url.pathname, { token }, { Host: `not-loopback.test:${port}` })).status, 403);
});

test('HTTPS stats use the configured hostname on both listener types and follow activated TLS settings', async t => {
    const fixture = await authFixture(t);
    await fixture.start();
    const { action, cookie } = await admin(fixture);
    const shared = await prepareAccount(action, 'Shared TLS transport');
    const dedicated = await prepareAccount(action, 'Dedicated TLS transport');
    const adminPort = Number(new URL(fixture.origin).port);
    const dedicatedPort = await findPort();
    for (const [node, path, port] of [[shared, '/subscriber/secured', adminPort],
        [dedicated, fixture.basePath, dedicatedPort]]) {
        const enabled = await node.enable(path, port);
        assert.equal(enabled.ok, true, enabled.feedback);
    }

    async function readStats(url, requesterFixture) {
        const request = requester({ ...requesterFixture, origin: url.origin });
        const shell = await request(url.pathname);
        assert.equal(shell.status, 200);
        assert.equal(shell.headers['referrer-policy'], 'no-referrer');
        const token = url.hash.slice(1);
        const data = await request(url.pathname, { token });
        assert.equal(data.status, 200);
        assert.equal(data.headers['cache-control'], 'private, no-store');
        assert.equal(JSON.parse(data.body).current_month, null);
        assert.equal((await request(url.pathname, { token }, { Origin: 'https://other.example.test' })).status, 403);
        assert.equal((await request(url.pathname, { token }, { 'X-Forwarded-Port': url.port })).status, 403);
        const port = url.port === String(adminPort) ? dedicatedPort : adminPort;
        assert.equal((await request(url.pathname, { token }, { Host: `${url.hostname}:${port}` })).status, 403);
        return request;
    }

    const sharedUrl = await copyUrl(action, shared.scope);
    const dedicatedUrl = await copyUrl(action, dedicated.scope);
    assert.equal(sharedUrl.origin, fixture.origin);
    assert.equal(dedicatedUrl.origin, `https://${fixture.hostname}:${dedicatedPort}`);
    await readStats(sharedUrl, fixture);
    const requestDedicated = await readStats(dedicatedUrl, fixture);
    for (const suffix of ['/', '/index.js', '/api/session', '/api/workspace', '/ws/workspace', '/ws/console']) {
        assert.equal((await requestDedicated(fixture.basePath + suffix, undefined, { Cookie: cookie })).status, 404);
    }
    assert.equal((await requestDedicated('/_wave-setup/base-path', undefined, { Cookie: cookie })).status, 404);

    const { tls } = JSON.parse(await readFile(fixture.database, 'utf8'));
    const domain = 'next-panel.example.test';
    const saved = await action('apply_tls_settings', { settings: { ...tls, domain } });
    assert.equal(saved.ok, true, saved.feedback);
    assert.equal((await copyUrl(action, dedicated.scope)).href, dedicatedUrl.href);
    await readStats(dedicatedUrl, fixture);
    await fixture.stop();
    await fixture.start();

    const restarted = { ...fixture, origin: `https://${domain}:${adminPort}` };
    const { action: afterRestart } = await admin(restarted, { setup: false });
    for (const [node, original] of [[shared, sharedUrl], [dedicated, dedicatedUrl]]) {
        const updated = await copyUrl(afterRestart, node.scope);
        assert.equal(updated.hostname, domain);
        assert.equal(updated.port, original.port);
        assert.equal(updated.hash, original.hash);
        await readStats(updated, restarted);
        assert.equal((await requester({ ...fixture, origin: original.origin })(original.pathname)).status, 403);
    }
});

test('IPv6 loopback HTTP uses a bracketed link authority', async t => {
    let port;
    try {
        port = await findPort('::1');
    } catch (error) {
        if (!['EAFNOSUPPORT', 'EADDRNOTAVAIL', 'EPROTONOSUPPORT'].includes(error.code)) throw error;
        t.skip('IPv6 loopback is unavailable.');
        return;
    }
    const fixture = await authFixture(t, undefined, { encrypted: false, listenHost: '::1' });
    await fixture.start();
    const { action } = await admin(fixture);
    const node = await prepareAccount(action, 'IPv6 transport');
    for (const listener of [Number(new URL(fixture.origin).port), port]) {
        const configured = await node.enable('/local-stats', listener);
        assert.equal(configured.ok, true, configured.feedback);
        const url = await copyUrl(action, node.scope);
        assert.equal(url.origin, `http://[::1]:${listener}`);
        const request = requester({ ...fixture, origin: url.origin });
        const response = await request(url.pathname, { token: url.hash.slice(1) });
        assert.equal(response.status, 200);
        assert.equal(JSON.parse(response.body).source, 'saved');
    }
});

test('a wildcard plaintext listener cannot activate routes even through local connections', async t => {
    if (Object.values(networkInterfaces()).flat().some(address => !address.internal)) {
        t.skip('Run inside a network namespace that contains only the loopback interface.');
        return;
    }
    const fixture = await authFixture(t, undefined, { encrypted: false, listenHost: '0.0.0.0' });
    await fixture.start();
    const { request, action, cookie } = await admin(fixture);
    const { scope, options, enable } = await prepareAccount(action, 'Wildcard transport');
    const { transport_allowed, port } = await options();
    assert.equal(transport_allowed, false);
    const path = '/subscriber/wildcard-policy';
    const activation = await enable(path, port);
    assert.equal(activation.ok, false);
    assert.match(activation.feedback, /https|loopback/i);
    const blockedHttp = await action('user_stats_copy_url', scope);
    assert.equal(blockedHttp.ok, false);
    const { socket } = await openPreview(t, fixture.origin, cookie, fixture.basePath);
    const blockedSocket = await requestPreview(socket, 'user_stats_copy_url', scope);
    assert.equal(blockedSocket.ok, false);
    assert.equal((await request(`${path}/17`)).status, 404);
    assert.equal((await request(`${path}/17`, { token: 'fixture placeholder' })).status, 404);
});
