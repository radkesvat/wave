const assert = require('node:assert/strict');
const { once } = require('node:events');
const { chmod, link, rename, stat, symlink, unlink, writeFile } = require('node:fs/promises');
const { createServer } = require('node:net');
const { basename, dirname, join, relative } = require('node:path');
const { test } = require('node:test');
const { setTimeout: delay } = require('node:timers/promises');
const { authFixture, fixtureSession, nextPreviewSnapshot, openPreview, requestPreview,
    seedCore, timeout } = require('./auth_fixture.cjs');
const { confirmStatsLink, issueStatsLink, setStatsPath, statsNode } = require('./user_stats_fixture.cjs');

const profileName = 'User Stats fixture';
const pathFor = node => `/customer-usage/${node}`;
const fixturePassword = 'Fixture WaterWall password';
const createdAt = '1800000000000';
const account = {
    id: '42', name: 'Staff account', email: 'private@example.test', notes: 'Private fixture notes',
    password: fixturePassword,
    enabled: false,
    time: { 'created-at-ms': createdAt },
    stats: { traffic: { u: '18446744073709551615', d: '0' } },
    limit: { traffic: { u: '123', total: '0' } },
};
const neighbor = {
    ...account, id: '43', name: 'Neighbor account', password: 'Fixture neighbor password',
    stats: { traffic: { d: '9' } }, limit: {},
};
const guest = {
    ...account, name: 'Guest account', password: 'Fixture guest password', enabled: true,
    stats: { traffic: { u: '91', d: '92' } }, limit: {},
};

function client(fixture) {
    const request = (path, options = {}) => fetch(new URL(path, fixture.origin), {
        redirect: 'manual', signal: AbortSignal.timeout(timeout), ...options,
    });
    const post = (path, body, headers = {}) => request(path, {
        method: 'POST', headers: { Origin: fixture.origin, 'Content-Type': 'application/json', ...headers },
        body: JSON.stringify(body),
    });
    const read = link => {
        const url = new URL(link, fixture.origin);
        return post(url.pathname, { token: url.hash.slice(1) });
    };
    return { request, post, read };
}

async function apply(socket, action, fields) {
    const reply = await requestPreview(socket, action, fields);
    assert.equal(reply.ok, true, reply.feedback);
    return reply;
}

async function createProfile(fixture, socket, extraNodes = []) {
    const created = await apply(socket, 'create_core_config', { name: profileName });
    const { id } = created.data.server.core.configs.find(config => config.name === profileName);
    const { result: { config, revision } } = await apply(socket, 'get_core_config', { id });
    config.nodes = [
        { name: 'staff', type: 'AuthenticationServer' },
        { name: 'guest', type: 'AuthenticationServer' },
        ...extraNodes,
    ];
    const saved = await apply(socket, 'save_core_config', { id, config, revision });
    const staffFile = join(dirname(fixture.backend), saved.result.config.nodes[0].settings['db-path']);
    const guestFile = join(dirname(fixture.backend), saved.result.config.nodes[1].settings['db-path']);
    await writeFile(staffFile, JSON.stringify({ users: [account, neighbor] }));
    await writeFile(guestFile, JSON.stringify({ users: [guest] }));
    for (const node of ['staff', 'guest']) {
        const pathReply = await setStatsPath(socket, id, node, pathFor(node));
        assert.equal(pathReply.ok, true, pathReply.feedback);
    }
    return { id, staffFile, guestFile };
}

async function issue(socket, id, node, userId) {
    const { ok, feedback, result } = await issueStatsLink(socket, id, node, userId);
    assert.equal(ok, true, feedback);
    assert.ok(result.link.startsWith(`${pathFor(node)}#`));
    assert.equal(result.link.includes(fixturePassword), false);
    return result.link;
}

function privacyHeaders(response) {
    assert.equal(response.headers.get('cache-control'), 'private, no-store');
    assert.equal(response.headers.get('referrer-policy'), 'no-referrer');
    assert.equal(response.headers.get('x-content-type-options'), 'nosniff');
    assert.match(response.headers.get('content-security-policy'), /frame-ancestors 'none'/u);
}

test('public stats links only disclose their own account and support persistent rotation and revocation', async t => {
    const fixture = await authFixture(t, undefined, { encrypted: false });
    const { request, post, read } = client(fixture);
    await fixture.start();
    const cookie = await fixtureSession(fixture);
    const { socket } = await openPreview(t, fixture.origin, cookie);
    assert.equal((await request(pathFor('staff'))).status, 404);
    const { id, staffFile } = await createProfile(fixture, socket);
    const extra = await apply(socket, 'create_core_config', { name: 'Other User Stats profile' });
    const extraId = extra.data.server.core.configs.find(config => config.name === 'Other User Stats profile').id;
    const { result: { config, revision } } = await apply(socket, 'get_core_config', { id: extraId });
    config.nodes = [{ name: 'members', type: 'AuthenticationServer' }];
    await apply(socket, 'save_core_config', { id: extraId, config, revision });
    for (const base_path of ['/CUSTOMER-USAGE/STAFF/', '/customer-usage', '/customer-usage/guest/history',
        '/panel/child', '/api/extra', '/ws', '/_wave-setup/child', '/spaced path', '/a//b', '/a/%2e', '/α']) {
        const conflict = await setStatsPath(socket, extraId, 'members', base_path);
        assert.equal(conflict.ok, false, base_path);
    }
    const panelOverlap = await post(`${fixture.basePath}/api/auth/base-path`, {
        'panel-base-path': '/Customer-Usage',
    }, { Cookie: cookie, 'X-Wave-CSRF': '1' });
    assert.equal(panelOverlap.status, 409);

    const actions = `${fixture.basePath}/api/workspace`;
    const { node_id } = await statsNode(socket, id, 'staff');
    const staffScope = { config_id: id, node: 'staff', node_id };
    const grant = { ...staffScope, user_id: account.id };
    const stalePath = await requestPreview(socket, 'user_stats_set_path', {
        ...staffScope, previous_base_path: '/obsolete-path', base_path: '/unexpected-path',
    });
    assert.equal(stalePath.ok, false);
    assert.match(stalePath.feedback, /path changed/i);
    const unprivileged = await post(actions, { action: 'user_stats_issue_link', ...grant }, { 'X-Wave-CSRF': '1' });
    assert.equal(unprivileged.status, 401);
    const crossOrigin = await post(actions, { action: 'user_stats_issue_link', ...grant },
        { Cookie: cookie, 'X-Wave-CSRF': '1', Origin: 'https://other.invalid' });
    assert.equal(crossOrigin.status, 403);

    const shell = await request(pathFor('staff'));
    assert.equal(shell.status, 200);
    privacyHeaders(shell);
    const csp = shell.headers.get('content-security-policy');
    const markup = await shell.text();
    const nonce = /script-src 'nonce-([0-9a-f]{32})'/u.exec(csp)?.[1];
    assert.ok(nonce && markup.includes(`<script nonce="${nonce}">`));
    assert.match(markup, /<title>User Stats · Wave<\/title>/u);
    assert.equal(markup.includes(fixturePassword), false);
    assert.equal((await request(`${pathFor('staff')}/child`)).status, 404);
    assert.equal((await request(`${pathFor('staff')}?token=fixture`)).status, 404);
    assert.equal((await request(pathFor('staff'), { method: 'OPTIONS' })).status, 404);

    const first = await issue(socket, id, 'staff', account.id);
    const other = await issue(socket, id, 'staff', neighbor.id);
    const sameIdOtherNode = await issue(socket, id, 'guest', guest.id);
    const staffConfirmation = await confirmStatsLink(socket, id, 'staff', account.id);
    assert.equal(staffConfirmation.ok, true, staffConfirmation.feedback);
    const guestNode = await statsNode(socket, id, 'guest');
    const wrongNode = await requestPreview(socket, 'user_stats_issue_link', {
        config_id: id, node: 'guest', node_id: guestNode.node_id, user_id: guest.id,
        confirmation: staffConfirmation.result.confirmation,
    });
    assert.equal(wrongNode.ok, false);
    assert.match(wrongNode.feedback, /confirm the current account/i);
    const firstToken = first.split('#')[1];
    const invalid = await post(pathFor('staff'), {
        token: firstToken.slice(0, -1) + (firstToken.endsWith('0') ? '1' : '0'),
    });
    assert.equal(invalid.status, 404);
    privacyHeaders(invalid);
    const rejection = await invalid.text();
    for (const response of [
        await post(pathFor('guest'), { token: firstToken }),
        await post(pathFor('staff'), { token: firstToken, user_id: neighbor.id }),
        await post(pathFor('staff'), { token: fixturePassword }),
    ]) {
        assert.equal(response.status, 404);
        assert.equal(await response.text(), rejection);
    }
    assert.equal((await post(pathFor('staff'), { token: firstToken }, { Origin: 'https://other.invalid' })).status, 403);
    assert.equal((await post(actions, { action: 'user_stats_revoke_link', ...grant },
        { 'X-Wave-CSRF': '1', Authorization: `Bearer ${firstToken}` })).status, 401);
    assert.equal((await request(`${fixture.basePath}/api/session`,
        { headers: { Authorization: `Bearer ${firstToken}` } })).status, 401);

    const staff = await read(first);
    assert.equal(staff.status, 200);
    privacyHeaders(staff);
    assert.deepEqual(await staff.json(), {
        source: 'saved', enabled: false, current_month: null,
        traffic: { upload: '18446744073709551615', download: '0' },
        quota: { upload: '123', download: null, total: '0' },
    });
    const neighborStats = await read(other);
    assert.equal(neighborStats.status, 200);
    assert.deepEqual((await neighborStats.json()).traffic, { upload: null, download: '9' });
    const guestStats = await read(sameIdOtherNode);
    assert.equal(guestStats.status, 200);
    assert.deepEqual((await guestStats.json()).traffic, { upload: '91', download: '92' });
    const { result: roster } = await apply(socket, 'user_stats_users', staffScope);
    assert.deepEqual(roster.users, [
        { id: account.id, username: account.name, link_active: true },
        { id: neighbor.id, username: neighbor.name, link_active: true },
    ]);

    const replacement = await issue(socket, id, 'staff', account.id);
    assert.ok(replacement !== first);
    assert.equal((await read(first)).status, 404);
    assert.equal((await read(replacement)).status, 200);
    await apply(socket, 'user_stats_revoke_link', { ...grant, user_id: neighbor.id });
    assert.equal((await read(other)).status, 404);

    await fixture.stop();
    await fixture.start();
    assert.equal((await read(first)).status, 404);
    assert.equal((await read(other)).status, 404);
    assert.equal((await read(replacement)).status, 200);
    assert.equal((await read(sameIdOtherNode)).status, 200);
    const nextSession = await fixtureSession(fixture, { setup: false });
    const { socket: nextSocket } = await openPreview(t, fixture.origin, nextSession);

    await rename(staffFile, `${staffFile}.offline`);
    const unavailable = await read(replacement);
    assert.equal(unavailable.status, 503);
    privacyHeaders(unavailable);
    assert.deepEqual(await unavailable.json(), { error: 'Statistics are temporarily unavailable.' });
    await rename(`${staffFile}.offline`, staffFile);
    const stale = await confirmStatsLink(nextSocket, id, 'staff', account.id);
    assert.equal(stale.ok, true, stale.feedback);
    const newAccount = { ...account, name: 'New fixture owner', time: { 'created-at-ms': '1800000000001' } };
    await writeFile(staffFile, JSON.stringify({ users: [newAccount, neighbor] }));
    const refused = await requestPreview(nextSocket, 'user_stats_issue_link', {
        ...grant, confirmation: stale.result.confirmation,
    });
    assert.equal(refused.ok, false);
    assert.match(refused.feedback, /confirm the current account/i);
    assert.equal(refused.result?.link, undefined);
    // The replacement is read before a missing-account response could retire the old grant.
    const replaced = await read(replacement);
    assert.equal(replaced.status, 404);
    assert.equal(await replaced.text(), rejection);
    const newLink = await issue(nextSocket, id, 'staff', account.id);
    await writeFile(staffFile, JSON.stringify({ users: [neighbor] }));
    const removed = await read(newLink);
    assert.equal(removed.status, 404);
    assert.equal(await removed.text(), rejection);
    assert.equal((await read(sameIdOtherNode)).status, 200);
    const disabled = await setStatsPath(nextSocket, id, 'guest', '');
    assert.equal(disabled.ok, true, disabled.feedback);
    assert.equal((await request(pathFor('guest'))).status, 404);
    const enabled = await setStatsPath(nextSocket, id, 'guest', pathFor('guest'));
    assert.equal(enabled.ok, true, enabled.feedback);
    assert.equal((await read(sameIdOtherNode)).status, 404);
});

function statsCore({ profileName, createdAt }) {
    const { existsSync, readFileSync, writeFileSync } = require('node:fs');
    const { createServer } = require('node:net');
    const settings = JSON.parse(readFileSync(0, 'utf8'));
    const config = settings.configs.map(path => JSON.parse(readFileSync(path, 'utf8')))
        .find(config => config.name === profileName);
    const listener = config.nodes.find(node => node.name === 'stats API listener');
    createServer(connection => {
        let frame = Buffer.alloc(0);
        connection.on('error', () => {});
        connection.on('data', chunk => {
            frame = Buffer.concat([frame, chunk]);
            if (frame.length < 4 || frame.length < 4 + frame.readUInt32BE(0)) return;
            const request = JSON.parse(frame.subarray(4, 4 + frame.readUInt32BE(0)).toString());
            const node = request.selector.node;
            const staff = node === 'staff';
            const auth = staff ? { client: 'fixture-staff', token: '3'.repeat(64) }
                : { client: 'fixture-guest', token: '4'.repeat(64) };
            if (request.selector.config !== profileName || (!staff && node !== 'guest') ||
                request.auth.client !== auth.client || request.auth.token !== auth.token ||
                request.operation !== 'get-user' || JSON.parse(request.body).id !== '42') return connection.destroy();
            const missing = staff && existsSync('fixture-live-user-removed');
            const user = {
                id: '42', gid: '0', enabled: true, name: 'Live fixture account', email: '', notes: '',
                wireguard_allowed_ips: '', record_stat_interval_ms: '120000',
                time: { expire_at_ms: '0', expire_after_first_usage_ms: '0', first_usage_at_ms: '0',
                    created_at_ms: createdAt },
                limit: { traffic: { u: '311', d: '0', total: '400' }, bandwidth: { u: '0', d: '0' },
                    ips: '0', devices: '0', cons_in: '0', cons_out: '0' },
                usage: staff ? { u: '123', d: '456' } : { u: '789', d: '432' },
            };
            const body = missing ? { error: { code: 'not_found' } } : {
                user, config_revision: '1', stats_revision: '1', accounting_time_ms: createdAt,
                edit_token: '9a'.repeat(24),
            };
            const payload = Buffer.from(JSON.stringify({ id: request.id, error: null, result: {
                code: missing ? 1 : 0, content_type: 'application/json', body_encoding: 'utf8',
                body: JSON.stringify(body),
            } }));
            const length = Buffer.alloc(4);
            length.writeUInt32BE(payload.length);
            connection.end(Buffer.concat([length, payload]));
        });
    }).listen(listener.settings.port, '127.0.0.1', () => writeFileSync('fixture-stats-ready', ''));
}

test('keeps independently authorized live nodes separate and refuses stale saved data for a launched node', {
    skip: process.platform !== 'linux',
}, async t => {
    const fixture = await authFixture(t, undefined, { encrypted: false });
    const core = await seedCore(fixture.backend);
    await writeFile(core.program, `#!/usr/bin/env node\n(${statsCore})(${JSON.stringify({ profileName, createdAt })});\n`,
        { mode: 0o700 });
    const reservation = createServer();
    reservation.listen(0, '127.0.0.1');
    await once(reservation, 'listening');
    t.after(() => reservation.listening && new Promise(resolve => reservation.close(resolve)));
    const { port } = reservation.address();

    await fixture.start();
    const cookie = await fixtureSession(fixture);
    const { socket } = await openPreview(t, fixture.origin, cookie);
    const { id } = await createProfile(fixture, socket, [
        { name: 'restricted', type: 'AuthenticationServer' },
        { name: 'stats API listener', type: 'TcpListener', next: 'stats API',
            settings: { address: '127.0.0.1', port } },
        { name: 'stats API', type: 'APIServer', settings: { clients: [
            { name: 'fixture-staff', token: '3'.repeat(64),
                allow: [{ config: profileName, node: 'staff', operations: ['get-user'] }] },
            { name: 'fixture-guest', token: '4'.repeat(64),
                allow: [{ config: profileName, node: 'guest', operations: ['get-user'] }] },
        ] } },
    ]);
    const enabled = await setStatsPath(socket, id, 'restricted', pathFor('restricted'));
    assert.equal(enabled.ok, true, enabled.feedback);
    await apply(socket, 'create_config_user', { config_id: id, node: 'restricted',
        user: { id: '42', password: 'Restricted fixture password' } });
    const staffLink = await issue(socket, id, 'staff', account.id);
    const guestLink = await issue(socket, id, 'guest', guest.id);
    const restrictedLink = await issue(socket, id, 'restricted', '42');
    await apply(socket, 'set_core_config_enabled', { id, enabled: true });
    await new Promise(resolve => reservation.close(resolve));
    const running = nextPreviewSnapshot(socket, frame => frame.data.server.core.state === 'running');
    await apply(socket, 'start_core');
    await running;

    const marker = join(dirname(fixture.backend), 'fixture-stats-ready');
    const deadline = performance.now() + timeout;
    while (performance.now() < deadline) {
        const ready = await stat(marker).catch(error => {
            if (error.code !== 'ENOENT') throw error;
        });
        if (ready) break;
        await delay(20);
    }
    assert.ok(await stat(marker));

    const { post, read } = client(fixture);
    const live = await read(staffLink);
    assert.equal(live.status, 200);
    assert.deepEqual(await live.json(), {
        source: 'live', enabled: true, current_month: null,
        traffic: { upload: '123', download: '456' },
        quota: { upload: '311', download: '0', total: '400' },
    });
    const guestLive = await read(guestLink);
    assert.equal(guestLive.status, 200);
    const { source, traffic } = await guestLive.json();
    assert.equal(source, 'live');
    assert.deepEqual(traffic, { upload: '789', download: '432' });
    const guestBearer = new URL(guestLink, fixture.origin).hash.slice(1);
    assert.equal((await post(pathFor('staff'), { token: guestBearer })).status, 404);
    assert.equal((await read(restrictedLink)).status, 503);
    await writeFile(join(dirname(fixture.backend), 'fixture-live-user-removed'), '');
    assert.equal((await read(staffLink)).status, 404);
    assert.equal((await read(guestLink)).status, 200);

    const { node_id } = await statsNode(socket, id, 'guest');
    const guestScope = { config_id: id, node: 'guest', node_id };
    const list = await requestPreview(socket, 'user_stats_users', guestScope);
    assert.equal(list.ok, false);
    const grants = await apply(socket, 'user_stats_grants', guestScope);
    assert.deepEqual(grants.result.grants, [{ id: guest.id }]);
    await apply(socket, 'user_stats_revoke_link', { ...guestScope, user_id: guest.id });
    assert.equal((await read(guestLink)).status, 404);
});

test('saved stats verify cross-config database identity without changing file permissions or indexing the roster', async t => {
    const fixture = await authFixture(t, undefined, { encrypted: false });
    const root = dirname(fixture.backend);
    await seedCore(fixture.backend, { executable: true });
    await fixture.start();
    const cookie = await fixtureSession(fixture);
    const { socket } = await openPreview(t, fixture.origin, cookie);
    const { id, staffFile } = await createProfile(fixture, socket);
    const staffLink = await issue(socket, id, 'staff', account.id);
    const guestLink = await issue(socket, id, 'guest', guest.id);
    const { read } = client(fixture);

    await chmod(staffFile, 0o640);
    assert.equal((await read(staffLink)).status, 503);
    assert.equal((await stat(staffFile)).mode & 0o777, 0o640);
    await chmod(staffFile, 0o600);
    await writeFile(staffFile, JSON.stringify({ users: [account, { ...neighbor, notes: { legacy: true } }] }));
    assert.equal((await read(staffLink)).status, 200);
    await writeFile(staffFile, JSON.stringify({ users: [account, { ...account, id: ' 42 ' }] }));
    assert.equal((await read(staffLink)).status, 503);
    await writeFile(staffFile, JSON.stringify({ users: [account, neighbor] }));
    assert.equal((await read(staffLink)).status, 200);

    const otherName = 'Legacy stats profile';
    const created = await apply(socket, 'create_core_config', { name: otherName });
    const otherId = created.data.server.core.configs.find(config => config.name === otherName).id;
    const otherConfig = join(root, 'configs', otherName, 'config.json');
    const configure = path => writeFile(otherConfig, JSON.stringify({ name: otherName, nodes: [
        { type: 'AuthenticationServer', name: 'Legacy accounts', settings: { 'db-path': path } },
    ] }));
    await configure(relative(root, staffFile));
    assert.equal((await read(staffLink)).status, 503);
    assert.equal((await read(guestLink)).status, 200);
    await writeFile(otherConfig, '{');
    assert.equal((await read(staffLink)).status, 503);

    const aliasDirectory = join(root, 'legacy-directory');
    await symlink(dirname(staffFile), aliasDirectory);
    await configure(join(aliasDirectory, basename(staffFile)));
    assert.equal((await read(staffLink)).status, 503);
    const hardlink = join(root, 'legacy-database.json');
    await link(staffFile, hardlink);
    await configure(hardlink);
    assert.equal((await read(staffLink)).status, 503);
    await unlink(hardlink);

    await configure(relative(root, staffFile));
    await apply(socket, 'set_core_config_enabled', { id: otherId, enabled: true });
    const running = nextPreviewSnapshot(socket, frame => frame.data.server.core.state === 'running');
    await apply(socket, 'start_core');
    await running;
    await configure(join(root, 'standalone-legacy-database.json'));
    assert.equal((await read(staffLink)).status, 503);
    assert.equal((await read(guestLink)).status, 200);

    const stopped = nextPreviewSnapshot(socket, frame => frame.data.server.core.state === 'stopped');
    await apply(socket, 'stop_core');
    await stopped;
    assert.equal((await read(staffLink)).status, 200);
});
