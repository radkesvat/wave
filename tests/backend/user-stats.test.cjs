const assert = require('node:assert/strict');
const { once } = require('node:events');
const { chmod, link, readFile, rename, stat, symlink, unlink, writeFile } = require('node:fs/promises');
const { createServer } = require('node:net');
const { basename, dirname, join, relative } = require('node:path');
const { test } = require('node:test');
const { setTimeout: delay } = require('node:timers/promises');
const { authFixture, fixtureSession, nextPreviewSnapshot, openPreview, requestPreview,
    seedCore, timeout } = require('./auth_fixture.cjs');
const { copyStatsUrl, setStatsPath, statsNode } = require('./user_stats_fixture.cjs');

const profileName = 'User Stats fixture';
const pathFor = node => `/customer-usage/${node}`;
const accountPath = (node, id = account.id) => `${pathFor(node)}/${id}`;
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
        return post(url.origin + url.pathname, { token: url.hash.slice(1) }, { Origin: url.origin });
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

async function copy(socket, id, node, userId) {
    const { ok, feedback, result } = await copyStatsUrl(socket, id, node, userId);
    assert.equal(ok, true, feedback);
    const url = new URL(result.url);
    assert.equal(url.pathname, accountPath(node, userId));
    assert.match(url.hash, /^#v2\.[1-9]\d{0,19}\.[a-f0-9]{64}$/);
    assert.equal(result.url.includes(fixturePassword), false);
    return result.url;
}

function privacyHeaders(response) {
    assert.equal(response.headers.get('cache-control'), 'private, no-store');
    assert.equal(response.headers.get('referrer-policy'), 'no-referrer');
    assert.equal(response.headers.get('x-content-type-options'), 'nosniff');
    assert.match(response.headers.get('content-security-policy'), /frame-ancestors 'none'/u);
}

test('saving returns current options and records each outcome once in Panel Logs', async t => {
    const fixture = await authFixture(t, undefined, { encrypted: false, managed: true });
    await fixture.start();
    const session = await fixtureSession(fixture);
    const { socket } = await openPreview(t, fixture.origin, session);
    const { id } = await createProfile(fixture, socket);
    const { socket: observer } = await openPreview(t, fixture.origin, session);
    const scope = { config_id: id, node: 'staff' };
    const get = viewer => requestPreview(viewer, 'user_stats_get_options', scope);
    const initial = await get(socket);
    const save = (previous, path) => requestPreview(socket, 'user_stats_set_options', {
        ...scope, enabled: true, base_path: path, port: initial.result.port, previous_options: previous,
    });
    const scopedLogs = frame => frame.data.logs.filter(row =>
        row.source === 'panel' && row.message.includes(profileName + ' / staff'));
    const before = scopedLogs(initial);
    const saved = await save(initial.result.options, '/TEAM/');
    assert.equal(saved.ok, true, saved.feedback);
    assert.equal(saved.feedback_in_logs_only, true);
    assert.notEqual(saved.result.options, initial.result.options);
    assert.deepEqual(saved.result, { ...initial.result, options: saved.result.options, base_path: '/team' });
    assert.match(saved.feedback, /User Stats fixture \/ staff/);
    assert.deepEqual(scopedLogs(saved).slice(before.length).map(row => [row.level, row.message]),
        [['success', saved.feedback]]);

    // The form can save its next change with the revision from the result.
    const second = await save(saved.result.options, '/team/new');
    assert.equal(second.ok, true, second.feedback);
    const read = await get(observer);
    assert.deepEqual(read.result, second.result);
    assert.equal(scopedLogs(read).length, before.length + 2);

    const stale = await save(initial.result.options, '/discarded');
    assert.equal(stale.ok, false);
    assert.equal(stale.feedback_in_logs_only, true);
    assert.match(stale.feedback, /options changed.*User Stats fixture \/ staff/);
    assert.deepEqual(scopedLogs(stale).slice(before.length + 2).map(row => [row.level, row.message]),
        [['error', stale.feedback]]);

    const copied = await copyStatsUrl(socket, id, 'staff', account.id);
    assert.equal(copied.ok, true, copied.feedback);
    const observed = await get(observer);
    assert.deepEqual(observed.result, second.result);
    assert.deepEqual(scopedLogs(observed), scopedLogs(stale));
    const observedData = JSON.stringify(observed.data);
    const { user_stats_key_v2: key } = JSON.parse(await readFile(fixture.database, 'utf8'));
    for (const secret of [copied.result.url, new URL(copied.result.url).hash.slice(1), key, fixturePassword]) {
        assert.ok(!observedData.includes(secret));
        assert.ok(!fixture.stderr.includes(secret));
    }
});

test('automatic links are private, stable, and bound to the node and account incarnation', async t => {
    const fixture = await authFixture(t, undefined, { encrypted: false });
    const { request, post, read } = client(fixture);
    await fixture.start();
    const cookie = await fixtureSession(fixture);
    const { socket } = await openPreview(t, fixture.origin, cookie);
    assert.equal((await request(accountPath('staff'))).status, 404);
    const { id, staffFile } = await createProfile(fixture, socket);
    const scope = { config_id: id, node: 'staff' };

    const actions = `${fixture.basePath}/api/workspace`;
    const copyAction = { action: 'user_stats_copy_url', ...scope, user_id: account.id };
    assert.equal((await post(actions, copyAction, { 'X-Wave-CSRF': '1' })).status, 401);
    assert.equal((await post(actions, copyAction, {
        Cookie: cookie, 'X-Wave-CSRF': '1', Origin: 'https://other.invalid',
    })).status, 403);

    const shell = await request(accountPath('staff'));
    assert.equal(shell.status, 200);
    privacyHeaders(shell);
    const csp = shell.headers.get('content-security-policy');
    const markup = await shell.text();
    const nonce = /script-src 'nonce-([0-9a-f]{32})'/u.exec(csp)?.[1];
    assert.ok(nonce && markup.includes(`<script nonce="${nonce}">`));
    assert.doesNotMatch(markup, /history\.replaceState|Fixture WaterWall password/);
    for (const path of [pathFor('staff'), `${accountPath('staff')}?token=fixture`, `${accountPath('staff')}/child`,
        `${pathFor('staff')}/042`, `${pathFor('staff')}/0`, `${pathFor('staff')}/18446744073709551616`]) {
        assert.equal((await request(path)).status, 404, path);
    }
    assert.equal((await request(accountPath('staff'), { method: 'OPTIONS' })).status, 404);

    const keyBefore = await readFile(fixture.database, 'utf8');
    const first = await copy(socket, id, 'staff', account.id);
    assert.equal(await copy(socket, id, 'staff', account.id), first);
    const other = await copy(socket, id, 'staff', neighbor.id);
    const sameIdOtherNode = await copy(socket, id, 'guest', guest.id);
    assert.equal(await readFile(fixture.database, 'utf8'), keyBefore);
    const firstToken = new URL(first).hash.slice(1);
    const badMac = firstToken.slice(0, -1) + (firstToken.endsWith('0') ? '1' : '0');
    const invalid = await post(accountPath('staff'), { token: badMac });
    assert.equal(invalid.status, 404);
    privacyHeaders(invalid);
    const rejection = await invalid.text();
    for (const response of [
        await post(accountPath('guest'), { token: firstToken }),
        await post(accountPath('staff', neighbor.id), { token: firstToken }),
        await post(accountPath('staff'), { token: firstToken, user_id: neighbor.id }),
        await post(accountPath('staff'), { token: '0'.repeat(32) + '.' + '1'.repeat(64) }),
    ]) {
        assert.equal(response.status, 404);
        assert.equal(await response.text(), rejection);
    }
    assert.equal((await post(accountPath('staff'), { token: firstToken }, { Origin: 'https://other.invalid' })).status, 403);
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
    assert.deepEqual((await (await read(other)).json()).traffic, { upload: null, download: '9' });
    assert.deepEqual((await (await read(sameIdOtherNode)).json()).traffic, { upload: '91', download: '92' });

    const largeId = '18446744073709551615';
    await writeFile(staffFile, JSON.stringify({ users: [
        { ...account, password: 'a different password' }, neighbor, { ...account, id: largeId },
        { ...account, id: '44', time: { 'created-at-ms': '0' } },
    ] }));
    const missingTime = await copyStatsUrl(socket, id, 'staff', '44');
    assert.equal(missingTime.ok, false);
    assert.match(missingTime.feedback, /creation timestamp/i);
    const large = await copy(socket, id, 'staff', largeId);
    assert.equal((await read(large)).status, 200);
    assert.equal(await copy(socket, id, 'staff', account.id), first);
    await fixture.stop();
    await fixture.start();
    assert.equal((await read(first)).status, 200);
    const nextSession = await fixtureSession(fixture, { setup: false });
    const { socket: nextSocket } = await openPreview(t, fixture.origin, nextSession);
    assert.equal(await copy(nextSocket, id, 'staff', account.id), first);

    await rename(staffFile, `${staffFile}.offline`);
    const unavailable = await read(first);
    assert.equal(unavailable.status, 503);
    privacyHeaders(unavailable);
    assert.deepEqual(await unavailable.json(), { error: 'Statistics are temporarily unavailable.' });
    await rename(`${staffFile}.offline`, staffFile);
    const newAccount = { ...account, time: { 'created-at-ms': '1800000000001' } };
    await writeFile(staffFile, JSON.stringify({ users: [newAccount, neighbor] }));
    const replaced = await read(first);
    assert.equal(replaced.status, 404);
    assert.equal(await replaced.text(), rejection);
    const newLink = await copy(nextSocket, id, 'staff', account.id);
    assert.notEqual(newLink, first);

    assert.equal((await setStatsPath(nextSocket, id, 'guest', undefined, undefined, false)).ok, true);
    assert.equal((await request(accountPath('guest'))).status, 404);
    assert.equal((await statsNode(nextSocket, id, 'guest')).base_path, pathFor('guest'));
    assert.equal((await setStatsPath(nextSocket, id, 'guest', pathFor('guest'))).ok, true);
    assert.equal((await read(sameIdOtherNode)).status, 404);
    assert.notEqual(await copy(nextSocket, id, 'guest', guest.id), sameIdOtherNode);
});

function statsCore({ profileName, createdAt }) {
    const { appendFileSync, existsSync, readFileSync, writeFileSync } = require('node:fs');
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
            appendFileSync('fixture-live-stats-reads', `${node}\n`);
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
            const answer = () => connection.end(Buffer.concat([length, payload]));
            if (staff && existsSync('fixture-hold-stats-reply')) {
                writeFileSync('fixture-held-stats-reply', '');
                const held = setInterval(() => {
                    if (!existsSync('fixture-hold-stats-reply')) {
                        clearInterval(held);
                        answer();
                    }
                }, 10);
                connection.once('close', () => clearInterval(held));
            } else {
                answer();
            }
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
    const staffLink = await copy(socket, id, 'staff', account.id);
    const guestLink = await copy(socket, id, 'guest', guest.id);
    const restrictedLink = await copy(socket, id, 'restricted', '42');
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
    const reads = join(dirname(fixture.backend), 'fixture-live-stats-reads');
    const beforeInvalid = await readFile(reads, 'utf8');
    assert.equal((await post(accountPath('staff'), { token: guestBearer })).status, 404);
    assert.equal(await readFile(reads, 'utf8'), beforeInvalid);
    assert.equal((await read(restrictedLink)).status, 503);
    const hold = join(dirname(fixture.backend), 'fixture-hold-stats-reply');
    const held = join(dirname(fixture.backend), 'fixture-held-stats-reply');
    await writeFile(hold, '');
    const pending = read(staffLink);
    try {
        const deadline = performance.now() + timeout;
        while (!(await stat(held).catch(error => {
            if (error.code !== 'ENOENT') throw error;
        }))) {
            assert.ok(performance.now() < deadline, 'The fixture should have received the live read');
            await delay(10);
        }
        const moved = await setStatsPath(socket, id, 'staff', '/moved-staff');
        assert.equal(moved.ok, true, moved.feedback);
    } finally {
        await unlink(hold);
    }
    assert.equal((await pending).status, 404);
    const currentStaffLink = (await apply(socket, 'user_stats_copy_url', { config_id: id, node: 'staff',
        user_id: account.id })).result.url;
    assert.equal(new URL(currentStaffLink).hash, new URL(staffLink).hash);
    await writeFile(join(dirname(fixture.backend), 'fixture-live-user-removed'), '');
    assert.equal((await read(currentStaffLink)).status, 404);
    assert.equal((await read(guestLink)).status, 200);

    assert.equal(await copy(socket, id, 'guest', guest.id), guestLink);
    assert.equal((await setStatsPath(socket, id, 'guest', undefined, undefined, false)).ok, true);
    assert.equal((await read(guestLink)).status, 404);
});

test('concurrent saved stats share one read and recheck replaced, ambiguous and malformed accounts', async t => {
    const fixture = await authFixture(t, undefined, { encrypted: false });
    await fixture.start();
    const { socket } = await openPreview(t, fixture.origin, await fixtureSession(fixture));
    const { id, staffFile } = await createProfile(fixture, socket);
    const first = await copy(socket, id, 'staff', account.id);
    const second = await copy(socket, id, 'staff', neighbor.id);
    const { read } = client(fixture);
    const rows = Array.from({ length: 3000 }, (_, i) => ({ ...account, id: String(i + 100) }));
    const data = JSON.stringify({ users: [account, ...rows, neighbor] });
    await writeFile(staffFile, data);

    // Linux counts bytes read even when the kernel serves a file from memory.
    const bytesRead = async () => {
        const io = await readFile(`/proc/${fixture.pid}/io`, 'utf8').catch(() => '');
        return Number(/^rchar:\s+(\d+)$/m.exec(io)?.[1]);
    };
    const before = await bytesRead();
    const started = performance.now();
    await Promise.all([first, second, first, second, first, second].map(async url => {
        const response = await read(url);
        assert.equal(response.status, 200);
        assert.deepEqual((await response.json()).traffic, url === first
            ? { upload: '18446744073709551615', download: '0' } : { upload: null, download: '9' });
    }));
    const bytes = await bytesRead() - before;
    if (Number.isFinite(bytes)) {
        t.diagnostic(`Six saved stats reads in ${Math.round(performance.now() - started)} ms read ${bytes} bytes for a ${data.length}-byte file.`);
        assert.ok(bytes < 2 * data.length, 'Concurrent reads should load the changed file only once.');
    }

    await writeFile(staffFile + '.new', JSON.stringify({ users: [
        { ...account, stats: { traffic: { u: '1200' } } }, { ...neighbor, enabled: 'invalid' },
    ] }), { mode: 0o600 });
    await rename(staffFile + '.new', staffFile);
    assert.deepEqual((await (await read(first)).json()).traffic, { upload: '1200', download: null });
    assert.equal((await read(second)).status, 503);
    await writeFile(staffFile, JSON.stringify({ users: [account, neighbor, { ...neighbor, id: ' 43 ' }] }));
    assert.equal((await read(second)).status, 503);
    assert.equal((await read(first)).status, 200);
    await writeFile(staffFile, JSON.stringify({ users: [account, { ...neighbor, id: 'invalid' }] }));
    assert.equal((await read(first)).status, 503);
});

test('saved stats verify cross-config database identity without changing file permissions or indexing the roster', async t => {
    const fixture = await authFixture(t, undefined, { encrypted: false });
    const root = dirname(fixture.backend);
    await seedCore(fixture.backend, { executable: true });
    await fixture.start();
    const cookie = await fixtureSession(fixture);
    const { socket } = await openPreview(t, fixture.origin, cookie);
    const { id, staffFile } = await createProfile(fixture, socket);
    const staffLink = await copy(socket, id, 'staff', account.id);
    const guestLink = await copy(socket, id, 'guest', guest.id);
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
    const otherConfig = join(root, 'configs', created.data.server.core.configs.find(config => config.id === otherId).storage_id, 'config.json');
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
