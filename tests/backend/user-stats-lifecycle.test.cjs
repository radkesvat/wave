const assert = require('node:assert/strict');
const { once } = require('node:events');
const { chmod, link, readFile, unlink, writeFile } = require('node:fs/promises');
const { createConnection, createServer } = require('node:net');
const { dirname, join } = require('node:path');
const { test } = require('node:test');
const { authFixture, fixtureSession, openPreview, requestPreview, timeout } = require('./auth_fixture.cjs');
const { copyStatsUrl, setStatsPath, statsNode } = require('./user_stats_fixture.cjs');

const userId = '50';

async function perform(socket, action, fields) {
    const reply = await requestPreview(socket, action, fields);
    assert.equal(reply.ok, true, reply.feedback);
    return reply;
}

async function profile(fixture, socket, name, upload) {
    const { data } = await perform(socket, 'create_core_config', { name, add_auth_nodes: true });
    const { id, storage_id } = data.server.core.configs.find(config => config.name === name);
    const { result } = await perform(socket, 'get_core_config', { id });
    const auth = result.config.nodes.find(entry => entry.type === 'AuthenticationServer');
    await perform(socket, 'create_config_user', {
        config_id: id, node: auth.name, user: { id: userId, password: 'synthetic lifecycle account passphrase' },
    });
    const database = join(dirname(fixture.backend), auth.settings['db-path']);
    const saved = JSON.parse(await readFile(database, 'utf8'));
    saved.users[0].stats = { traffic: { u: String(upload) } };
    await writeFile(database, JSON.stringify(saved));
    return { id, node: auth.name, name, storage_id };
}

async function setRoute(socket, target, path, port, enabled = true) {
    const reply = await setStatsPath(socket, target.id, target.node, path, port, enabled);
    assert.equal(reply.ok, true, reply.feedback);
}

async function copy(socket, target) {
    const reply = await copyStatsUrl(socket, target.id, target.node, userId);
    assert.equal(reply.ok, true, reply.feedback);
    return reply.result.url;
}

function redeem(bearer, token = new URL(bearer).hash.slice(1)) {
    const url = new URL(bearer);
    return fetch(url.origin + url.pathname, {
        method: 'POST',
        headers: { Origin: url.origin, 'Content-Type': 'application/json' },
        body: JSON.stringify({ token }),
        signal: AbortSignal.timeout(timeout),
    });
}

async function expectUpload(bearer, upload) {
    const response = await redeem(bearer);
    assert.equal(response.status, 200);
    const account = await response.json();
    assert.equal(account.source, 'saved');
    assert.equal(account.traffic.upload, String(upload));
}

async function bind(port = 0) {
    const server = createServer(socket => socket.destroy());
    server.listen(port, '127.0.0.1');
    await once(server, 'listening');
    return server;
}

function close(server) {
    return new Promise((resolve, reject) => server.close(error => error ? reject(error) : resolve()));
}

async function freePort() {
    const server = await bind();
    const { port } = server.address();
    await close(server);
    return port;
}

async function assertClosed(port) {
    const socket = createConnection({ port, host: '127.0.0.1' });
    try {
        await assert.rejects(once(socket, 'connect', { signal: AbortSignal.timeout(timeout) }), { code: 'ECONNREFUSED' });
    } finally {
        socket.destroy();
    }
}

function get(fixture, path, port) {
    const url = new URL(path, fixture.origin);
    if (port) url.port = port;
    return fetch(url, { signal: AbortSignal.timeout(timeout), redirect: 'manual' });
}

test('failed account and config writes preserve automatic links and successful deletion invalidates them', async t => {
    const fixture = await authFixture(t, undefined, { encrypted: false });
    await fixture.start();
    const session = await fixtureSession(fixture);
    const { socket } = await openPreview(t, fixture.origin, session);
    const target = await profile(fixture, socket, 'Deletion fixture', 112);
    await setRoute(socket, target, '/deletion-fixture', Number(new URL(fixture.origin).port));
    const bearer = await copy(socket, target);
    const deleteAccount = fields => requestPreview(socket, 'delete_config_user', {
        config_id: target.id, node: target.node, user_id: userId, ...fields,
    });

    const invalid = await deleteAccount({ page: 'invalid' });
    assert.equal(invalid.ok, false);
    assert.match(invalid.feedback, /nonnegative/i);
    await expectUpload(bearer, 112);

    const blockedDatabase = fixture.database + '.test-write-block';
    await link(fixture.database, blockedDatabase);
    try {
        const config = await requestPreview(socket, 'remove_core_config', { id: target.id });
        assert.equal(config.ok, false);
        assert.match(config.feedback, /could not update configs/i);
    } finally {
        await unlink(blockedDatabase);
    }
    await expectUpload(bearer, 112);
    assert.equal((await deleteAccount({})).ok, true);
    assert.equal((await redeem(bearer)).status, 404);

    await perform(socket, 'create_config_user', {
        config_id: target.id, node: target.node, user: { id: userId, password: 'synthetic replacement passphrase' },
    });
    const newBearer = await copy(socket, target);
    assert.notEqual(newBearer, bearer);
    await perform(socket, 'remove_core_config', { id: target.id });
    assert.equal((await redeem(newBearer)).status, 404);
    const stored = JSON.parse(await readFile(fixture.database, 'utf8'));
    assert.equal(Object.hasOwn(stored, 'user_stats_links'), false);
});

test('port and exact base select routes across configs and panel socket changes preserve the sharers', async t => {
    const fixture = await authFixture(t, undefined, { encrypted: false, managed: true });
    await fixture.start();
    const session = await fixtureSession(fixture);
    let { socket } = await openPreview(t, fixture.origin, session);
    const adminPort = Number(new URL(fixture.origin).port);
    const dedicatedPort = await freePort();
    const shared = await profile(fixture, socket, 'Shared panel port', 31);
    const clients = await profile(fixture, socket, 'Dedicated clients', 52);
    const team = await profile(fixture, socket, 'Dedicated team', 73);
    const reserved = await profile(fixture, socket, 'Reserved namespace', 94);

    await setRoute(socket, shared, '/staff', adminPort);
    await setRoute(socket, clients, '/staff', dedicatedPort);
    const duplicate = await setStatsPath(socket, team.id, team.node, '/Staff/', dedicatedPort);
    assert.equal(duplicate.ok, false);
    assert.ok(duplicate.feedback.includes(clients.name), duplicate.feedback);
    await setRoute(socket, team, '/staff/team', dedicatedPort);
    const adminPathConflict = await fetch(new URL(fixture.basePath + '/api/auth/base-path', fixture.origin), {
        method: 'POST',
        headers: { Cookie: session, Origin: fixture.origin, 'Content-Type': 'application/json', 'X-Wave-CSRF': '1' },
        body: JSON.stringify({ 'panel-base-path': '/staff' }),
        signal: AbortSignal.timeout(timeout),
    });
    assert.equal(adminPathConflict.status, 409);
    const reservedShared = await setStatsPath(socket, reserved.id, reserved.node, fixture.basePath, adminPort);
    assert.equal(reservedShared.ok, false);
    await setRoute(socket, reserved, fixture.basePath, dedicatedPort);
    const moveConflict = await requestPreview(socket, 'apply_panel_port', { port: dedicatedPort });
    assert.equal(moveConflict.ok, false);
    assert.ok(moveConflict.feedback.includes(reserved.name), moveConflict.feedback);

    const sharedUrl = await copy(socket, shared);
    const clientsUrl = await copy(socket, clients);
    const teamUrl = await copy(socket, team);
    await expectUpload(sharedUrl, 31);
    await expectUpload(clientsUrl, 52);
    await expectUpload(teamUrl, 73);
    assert.equal((await redeem(clientsUrl, new URL(sharedUrl).hash.slice(1))).status, 404);
    assert.equal((await redeem(teamUrl, new URL(clientsUrl).hash.slice(1))).status, 404);
    assert.equal((await get(fixture, fixture.basePath + '/index.js')).status, 200);
    assert.equal((await get(fixture, fixture.basePath + '/index.js', dedicatedPort)).status, 404);
    assert.equal((await get(fixture, fixture.basePath + '/api/session', dedicatedPort)).status, 404);

    const { socket: secondAdmin } = await openPreview(t, fixture.origin, session);
    const previous = await statsNode(socket, shared.id, shared.node);
    const relocate = (admin, path) => requestPreview(admin, 'user_stats_set_options', {
        config_id: shared.id, node: shared.node, previous_options: previous.options,
        enabled: true, base_path: path, port: dedicatedPort,
    });
    const concurrent = await Promise.all([relocate(socket, '/transferred'), relocate(secondAdmin, '/moved')]);
    assert.deepEqual(concurrent.map(reply => reply.ok).sort(), [false, true]);
    assert.match(concurrent.find(reply => !reply.ok).feedback, /options changed/i);
    const transferred = await copy(socket, shared);
    assert.equal(new URL(transferred).hash, new URL(sharedUrl).hash);
    assert.equal((await redeem(sharedUrl)).status, 404);
    await expectUpload(transferred, 31);
    await expectUpload(teamUrl, 73);
    await setRoute(socket, shared, '/staff', adminPort);
    assert.equal(await copy(socket, shared), sharedUrl);
    await setRoute(socket, reserved, fixture.basePath, dedicatedPort, false);

    // Both ports are already owned by Wave. Each socket changes its role.
    await perform(socket, 'apply_panel_port', { port: dedicatedPort });
    const moved = new URL(fixture.origin);
    moved.port = dedicatedPort;
    const identity = await fetch(new URL(fixture.basePath + '/api/session', moved), {
        headers: { Cookie: session }, signal: AbortSignal.timeout(timeout),
    });
    assert.equal(identity.status, 200, fixture.stderr);
    const movedPreview = await openPreview(t, moved.origin, session).catch(error => {
        throw new Error(`The workspace did not reconnect on the promoted port. ${fixture.stderr}`, { cause: error });
    });
    ({ socket } = movedPreview);
    await expectUpload(sharedUrl, 31);
    await expectUpload(clientsUrl, 52);
    await expectUpload(teamUrl, 73);
    assert.equal((await get(fixture, fixture.basePath + '/index.js')).status, 404);
    assert.equal((await get(fixture, fixture.basePath + '/index.js', dedicatedPort)).status, 200);

    await setRoute(socket, team, '/staff/team', adminPort);
    const movedTeam = await copy(socket, team);
    await perform(socket, 'remove_core_config', { id: shared.id });
    assert.equal((await redeem(sharedUrl)).status, 404);
    await expectUpload(movedTeam, 73);
    await perform(socket, 'remove_core_config', { id: team.id });
    await assertClosed(adminPort);
    await expectUpload(clientsUrl, 52);
    assert.deepEqual(await fixture.stop(), [0, null]);
    await assertClosed(dedicatedPort);
});

test('an occupied secondary at boot leaves healthy routes up and Options can retry', async t => {
    const fixture = await authFixture(t, undefined, { encrypted: false });
    await fixture.start();
    let session = await fixtureSession(fixture);
    let { socket } = await openPreview(t, fixture.origin, session);
    const adminPort = Number(new URL(fixture.origin).port);
    const dedicatedPort = await freePort();
    const shared = await profile(fixture, socket, 'Healthy primary', 13);
    const secondary = await profile(fixture, socket, 'Retried secondary', 29);
    await setRoute(socket, shared, '/primary', adminPort);
    await setRoute(socket, secondary, '/secondary', dedicatedPort);
    const sharedUrl = await copy(socket, shared);
    const secondaryUrl = await copy(socket, secondary);
    assert.deepEqual(await fixture.stop(), [0, null]);
    const foreign = await bind(dedicatedPort);
    t.after(() => foreign.listening ? close(foreign) : undefined);

    await fixture.start();
    session = await fixtureSession(fixture, { setup: false });
    const preview = await openPreview(t, fixture.origin, session);
    ({ socket } = preview);
    for (const target of [shared, secondary]) {
        target.id = preview.initial.server.core.configs.find(entry => entry.name === target.name).id;
    }
    await expectUpload(sharedUrl, 13);
    const options = await statsNode(socket, secondary.id, secondary.node);
    assert.equal(options.enabled, true);
    assert.match(options.route_error, /could not bind/i);
    const failure = await copyStatsUrl(socket, secondary.id, secondary.node, userId);
    assert.equal(failure.ok, false);
    assert.match(failure.feedback, /could not bind/i);
    await close(foreign);
    await setRoute(socket, secondary, '/secondary', dedicatedPort);
    assert.equal(await copy(socket, secondary), secondaryUrl);
    await expectUpload(secondaryUrl, 29);
});

test('an unsaved route releases its reserved socket and retains the current settings', async t => {
    const runAs = process.getuid?.() === 0 ? { uid: 65534, gid: 65534 } : undefined;
    const fixture = await authFixture(t, undefined, { encrypted: false, runAs });
    await fixture.start();
    const session = await fixtureSession(fixture);
    const { socket } = await openPreview(t, fixture.origin, session);
    const adminPort = Number(new URL(fixture.origin).port);
    const dedicatedPort = await freePort();
    const target = await profile(fixture, socket, 'Write failure', 87);
    await setRoute(socket, target, '/existing', adminPort);
    const oldUrl = await copy(socket, target);
    const directory = join(dirname(fixture.backend), 'configs', target.storage_id);
    const file = join(directory, 'config.json');
    const before = await readFile(file, 'utf8');
    const keyBefore = JSON.parse(await readFile(fixture.database, 'utf8')).user_stats_key_v2;
    await chmod(directory, 0o500);
    try {
        const blocked = await setStatsPath(socket, target.id, target.node, '/unsaved', dedicatedPort);
        assert.equal(blocked.ok, false);
        assert.match(blocked.feedback, /could not save the user stats options/i);
        const reservationReleased = await bind(dedicatedPort);
        await close(reservationReleased);
    } finally {
        await chmod(directory, 0o700);
    }
    assert.equal(await readFile(file, 'utf8'), before);
    assert.equal(JSON.parse(await readFile(fixture.database, 'utf8')).user_stats_key_v2, keyBefore);
    assert.equal((await statsNode(socket, target.id, target.node)).base_path, '/existing');
    assert.equal(await copy(socket, target), oldUrl);
    await expectUpload(oldUrl, 87);
});

test('worker startup failure preserves options and a stopped worker is reported and retried', {
    skip: !process.env.WAVE_TEST_LISTENER_FAULTS,
}, async t => {
    const fixture = await authFixture(t, undefined, { encrypted: false });
    const dedicatedPort = await freePort();
    await fixture.start({ LD_PRELOAD: process.env.WAVE_TEST_LISTENER_FAULTS,
        WAVE_TEST_LISTENER_FAULT_PORT: String(dedicatedPort) });
    const session = await fixtureSession(fixture);
    const { socket } = await openPreview(t, fixture.origin, session);
    const target = await profile(fixture, socket, 'Listener recovery', 61);
    const adminPort = Number(new URL(fixture.origin).port);
    await setRoute(socket, target, '/healthy', adminPort);
    const healthy = await copy(socket, target);
    const file = join(dirname(fixture.backend), 'configs', target.storage_id, 'config.json');
    const before = await readFile(file, 'utf8');

    for (const failure of ['fail-listener-worker', 'fail-listener-accept-worker']) {
        const marker = join(fixture.cwd, failure);
        await writeFile(marker, '');
        try {
            const failed = await setStatsPath(socket, target.id, target.node, '/dedicated', dedicatedPort);
            assert.equal(failed.ok, false, failure);
            assert.match(failed.feedback, /could not start.*listener/i);
        } finally {
            await unlink(marker);
        }
        assert.equal(await readFile(file, 'utf8'), before);
        await assertClosed(dedicatedPort);
        await expectUpload(healthy, 61);
    }

    await setRoute(socket, target, '/dedicated', dedicatedPort);
    const url = await copy(socket, target);
    await expectUpload(url, 61);
    await writeFile(join(fixture.cwd, 'fail-listener-accept'), '');
    await assert.rejects(get(fixture, new URL(url).pathname, dedicatedPort));
    const options = await statsNode(socket, target.id, target.node);
    assert.equal(options.enabled, true);
    assert.match(options.route_error, /listener.*unavailable.*retry/i);
    const failedCopy = await copyStatsUrl(socket, target.id, target.node, userId);
    assert.equal(failedCopy.ok, false);
    assert.equal(failedCopy.feedback, options.route_error);
    await setRoute(socket, target, '/dedicated', dedicatedPort);
    assert.equal(await copy(socket, target), url);
    await expectUpload(url, 61);
});

test('stats use the bound port and an admin can pin it without restarting the automatic listener', async t => {
    const fixture = await authFixture(t, undefined, { encrypted: false, automaticPort: true });
    await fixture.start();
    const session = await fixtureSession(fixture);
    const { socket, initial } = await openPreview(t, fixture.origin, session);
    const actualPort = Number(new URL(fixture.origin).port);
    assert.equal(initial.settings.panel_port, 0);
    const target = await profile(fixture, socket, 'Automatic admin port', 41);
    const defaults = await statsNode(socket, target.id, target.node);
    assert.equal(defaults.enabled, false);
    assert.equal(defaults.port, actualPort);
    await setRoute(socket, target, '/automatic');
    const file = join(dirname(fixture.backend), 'configs', target.storage_id, 'config.json');
    const saved = JSON.parse(await readFile(file, 'utf8'));
    assert.equal(saved.nodes.find(node => node.name === target.node)['panel-settings']['user-stats'].port, actualPort);
    assert.equal(JSON.parse(await readFile(fixture.database, 'utf8')).listen.port, 0);
    const bearer = await copy(socket, target);
    assert.equal(new URL(bearer).origin, fixture.origin);
    await expectUpload(bearer, 41);
    const pinned = await perform(socket, 'apply_panel_port', { port: actualPort });
    assert.equal(pinned.data.settings.panel_port, actualPort);
    assert.ok(!pinned.result?.base_path, 'Pinning the active socket must not redirect the browser.');
    assert.equal(JSON.parse(await readFile(fixture.database, 'utf8')).listen.port, actualPort);
    assert.equal(await copy(socket, target), bearer, 'The same workspace connection remains open.');
    await fixture.stop();
    await fixture.start();
    const reopened = await openPreview(t, fixture.origin, await fixtureSession(fixture, { setup: false }));
    assert.equal(reopened.initial.settings.panel_port, actualPort);
    assert.equal(await copy(reopened.socket, target), bearer);
    await expectUpload(bearer, 41);
});

test('a failed admin listener clears managed readiness before Wave exits', {
    skip: !process.env.WAVE_TEST_LISTENER_FAULTS,
}, async t => {
    const fixture = await authFixture(t, undefined, { encrypted: false, managed: true });
    await fixture.start({ LD_PRELOAD: process.env.WAVE_TEST_LISTENER_FAULTS,
        WAVE_TEST_LISTENER_FAULT_PORT: new URL(fixture.origin).port });
    assert.equal(await readFile(fixture.ready, 'utf8'), `${fixture.pid}\n${fixture.origin}${fixture.basePath}/\n`);

    await writeFile(join(fixture.cwd, 'fail-listener-accept'), '');
    await assert.rejects(get(fixture, fixture.basePath));
    // Signal 0 waits for Wave's own exit without requesting a graceful shutdown.
    assert.deepEqual(await fixture.stop(0), [1, null], fixture.stderr);
    assert.match(fixture.stderr, /Could not serve requests on the active panel listener/);
    await assert.rejects(readFile(fixture.ready), { code: 'ENOENT' });
});
