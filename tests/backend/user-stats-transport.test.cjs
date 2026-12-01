const assert = require('node:assert/strict');
const http = require('node:http');
const https = require('node:https');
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

async function admin(fixture) {
    const request = requester(fixture);
    const credentials = { username: 'fixture-admin', password: 'synthetic transport fixture 4Gq6z password' };
    const auth = (path, data, headers) => request(fixture.basePath + path, data, headers);
    const csrf = { 'X-Wave-CSRF': '1' };
    assert.equal((await auth('/api/auth/setup', credentials, csrf)).status, 201);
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

async function prepareAccount(action, basePath) {
    async function perform(name, fields) {
        const reply = await action(name, fields);
        assert.equal(reply.ok, true, reply.feedback);
        return reply;
    }
    const label = 'TLS and local transport profile';
    const created = await perform('create_core_config', { name: label, add_auth_nodes: true });
    const config_id = created.data.server.core.configs.find(config => config.name === label).id;
    const list = async () => (await perform('user_stats_list')).result.nodes.find(row => row.config_id === config_id);
    const first = await list();
    const setPath = (row, path) => action('user_stats_set_path', {
        config_id, node: row.node, node_id: row.node_id, previous_base_path: row.base_path, base_path: path,
    });
    const configured = await setPath(first, basePath);
    assert.equal(configured.ok, true, configured.feedback);
    const current = await list();
    const user_id = '17';
    await perform('create_config_user', {
        config_id, node: current.node, user: { id: user_id, password: 'synthetic account password' },
    });
    const scope = { config_id, node: current.node, node_id: current.node_id, user_id };
    return { scope, setPath, current };
}

async function issue(action, scope) {
    const confirmed = await action('user_stats_confirm_link', scope);
    assert.equal(confirmed.ok, true, confirmed.feedback);
    const issued = await action('user_stats_issue_link', { ...scope, confirmation: confirmed.result.confirmation });
    assert.equal(issued.ok, true, issued.feedback);
    return issued.result.link.split('#')[1];
}

test('local HTTP uses an explicitly loopback-bound listener and keeps panel route namespaces reserved', async t => {
    const fixture = await authFixture(t, undefined, { encrypted: false, basePath: '/authorized-panel' });
    await fixture.start();
    const { request, action, cookie } = await admin(fixture);
    const path = '/subscriber/traffic';
    const { scope, setPath, current } = await prepareAccount(action, path);
    for (const suffix of [
        '/api/auth/sign-in', '/api/auth/sign-out', '/api/auth/setup', '/api/auth/admin', '/api/auth/base-path',
        '/api/session', '/api/workspace', '/api/backup', '/api/backup/prepare', '/api/backup/apply',
        '/ws', '/ws/panel', '/ws/workspace', '/ws/overview', '/ws/console', '/metrics/history',
        '/_wave-setup', '/panel', '/setup', '/sign-in', '/base-path', '/json-editor', '/terminal', '/licenses',
    ]) {
        const reply = await setPath(current, '/subscriber' + suffix);
        assert.equal(reply.ok, false, suffix);
        assert.match(reply.feedback, /reserved|overlap/i);
    }
    assert.equal((await request('/elsewhere/api/session', undefined, { Cookie: cookie })).status, 404);
    const token = await issue(action, scope);
    const stats = await request(path, { token }, { Cookie: cookie });
    assert.equal(stats.status, 200);
    assert.equal(stats.headers['set-cookie'], undefined);
    assert.equal(JSON.parse(stats.body).source, 'saved');

    const forwarded = { 'X-Forwarded-Proto': 'https' };
    const blocked = await action('user_stats_issue_link', scope, forwarded);
    assert.equal(blocked.ok, false);
    assert.match(blocked.feedback, /https|loopback/i);
    assert.equal((await request(path, { token }, forwarded)).status, 403);
});

test('trusted TLS permits link issuance and redemption over the native HTTP routes', async t => {
    const fixture = await authFixture(t);
    await fixture.start();
    const { request, action } = await admin(fixture);
    const path = '/subscriber/secure-traffic';
    const { scope } = await prepareAccount(action, path);
    const token = await issue(action, scope);
    assert.ok(token);
    const shell = await request(path);
    assert.equal(shell.status, 200);
    assert.equal(shell.headers['referrer-policy'], 'no-referrer');
    const data = await request(path, { token });
    assert.equal(data.status, 200);
    assert.equal(data.headers['cache-control'], 'private, no-store');
    assert.equal(JSON.parse(data.body).current_month, null);
});

test('a wildcard plaintext listener cannot issue or redeem links even through local connections', async t => {
    if (Object.values(networkInterfaces()).flat().some(address => !address.internal)) {
        t.skip('Run inside a network namespace that contains only the loopback interface.');
        return;
    }
    const fixture = await authFixture(t, undefined, { encrypted: false, listenHost: '0.0.0.0' });
    await fixture.start();
    const { request, action, cookie } = await admin(fixture);
    const path = '/subscriber/wildcard-policy';
    const { scope } = await prepareAccount(action, path);
    const blockedHttp = await action('user_stats_issue_link', scope);
    assert.equal(blockedHttp.ok, false);
    assert.match(blockedHttp.feedback, /https|loopback/i);
    const { socket } = await openPreview(t, fixture.origin, cookie, fixture.basePath);
    const blockedSocket = await requestPreview(socket, 'user_stats_issue_link', scope);
    assert.equal(blockedSocket.ok, false);
    assert.match(blockedSocket.feedback, /https|loopback/i);
    assert.equal((await request(path)).status, 403);
    assert.equal((await request(path, { token: 'fixture placeholder' })).status, 403);
});
