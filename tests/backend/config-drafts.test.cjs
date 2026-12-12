const assert = require('node:assert/strict');
const { once } = require('node:events');
const { chmod, readFile, stat, unlink, writeFile } = require('node:fs/promises');
const { createConnection } = require('node:net');
const { dirname, join } = require('node:path');
const { test } = require('node:test');
const { setTimeout: delay } = require('node:timers/promises');
const { assertPackedCoreLaunch, authFixture, fixtureSession, nextPreviewSnapshot, openPreview, requestPreview,
    seedCore, timeout } =
    require('./auth_fixture.cjs');
const { setStatsPath } = require('./user_stats_fixture.cjs');

async function fixtureCore(allowConfigRead) {
    const assert = require('node:assert/strict');
    const { appendFileSync, existsSync, readFileSync, writeFileSync } = require('node:fs');
    const { createServer } = require('node:net');
    const { setTimeout: delay } = require('node:timers/promises');
    assert.deepEqual(process.argv.slice(2), ['--config:stdin']);
    const settings = JSON.parse(readFileSync(0, 'utf8'));
    while (allowConfigRead && !existsSync(allowConfigRead)) {
        await delay(20);
    }
    const contents = settings.configs.map(path => readFileSync(path, 'utf8'));
    const configs = contents.map(input => JSON.parse(input));
    const launch = { pid: process.pid, settings, configs, contents, configNames: configs.map(config => config.name) };
    appendFileSync('fixture-launches.jsonl', JSON.stringify(launch) + '\n');
    if (configs.some(config => config.nodes.some(node => node.settings?.port === 9444))) process.exit(17);
    const connections = new Set();
    const listener = createServer(socket => {
        connections.add(socket);
        socket.on('close', () => connections.delete(socket));
        socket.pipe(socket);
    });
    listener.listen(0, '127.0.0.1', () => {
        writeFileSync('fixture-process.json', JSON.stringify({ ...launch, port: listener.address().port }));
    });
    process.on('SIGTERM', () => {
        for (const socket of connections) socket.destroy();
        listener.close(() => process.exit(0));
    });
    const parent = process.ppid;
    setInterval(() => {
        try {
            process.kill(parent, 0);
        } catch {
            process.exit(0);
        }
    }, 100);
}

async function waitForJson(path, matches = () => true) {
    const deadline = Date.now() + timeout;
    for (;;) {
        try {
            const value = JSON.parse(await readFile(path, 'utf8'));
            if (matches(value)) return value;
        } catch (error) {
            if (Date.now() >= deadline || (error.code !== 'ENOENT' && !(error instanceof SyntaxError))) throw error;
        }
        assert.ok(Date.now() < deadline, `Expected matching JSON in ${path}.`);
        await delay(20);
    }
}

async function assertEcho(socket, payload) {
    const expected = Buffer.from(payload);
    const signal = AbortSignal.timeout(timeout);
    socket.write(expected);
    for (;;) {
        const received = socket.read(expected.length);
        if (received) {
            assert.deepEqual(received, expected);
            return;
        }
        assert.equal(socket.readableEnded, false, 'WaterWall closed the existing connection.');
        await once(socket, 'readable', { signal });
    }
}

async function draftFixture(t, { delayedOpen = false } = {}) {
    const fixture = await authFixture(t, undefined, { encrypted: false });
    const core = await seedCore(fixture.backend);
    const allowConfigRead = delayedOpen ? join(dirname(fixture.backend), 'fixture-allow-config-read') : '';
    await writeFile(core.program, `#!/usr/bin/env node\n(${fixtureCore})(${JSON.stringify(allowConfigRead)});\n`,
        { mode: 0o700 });
    await fixture.start();
    let session = await fixtureSession(fixture);
    const open = () => openPreview(t, fixture.origin, session);
    let client = await open();
    let observer = await open();
    const send = (action, fields, socket = client.socket) => requestPreview(socket, action, fields);
    async function perform(action, fields, socket) {
        const reply = await send(action, fields, socket);
        assert.equal(reply.ok, true, reply.feedback);
        return reply;
    }
    const storage = new Map();
    async function create(name, nodes, enabled) {
        const reply = await perform('create_core_config', { name });
        const { id, storage_id } = reply.data.server.core.configs.find(config => config.name === name);
        storage.set(name, storage_id);
        const { result: { config, revision } } = await perform('get_core_config', { id });
        await perform('save_core_config', { id, config: { ...config, nodes }, revision });
        if (enabled) await perform('set_core_config_enabled', { id, enabled });
        return id;
    }
    const coreState = (matches, wait = timeout) =>
        nextPreviewSnapshot(observer.socket, frame => matches(frame.data.server.core), wait)
            .then(frame => frame.data.server.core);
    async function start() {
        const running = coreState(core => core.state === 'running');
        await perform('start_core');
        await running;
        return waitForJson(core.processFile);
    }
    async function restartWave() {
        assert.deepEqual(await fixture.stop(), [0, null], fixture.stderr);
        await fixture.start();
        session = await fixtureSession(fixture, { setup: false });
        client = await open();
        observer = await open();
        return observer.initial.server.core;
    }
    const file = name => join(core.configDir, storage.get(name), 'config.json');
    const launchesFile = join(dirname(fixture.backend), 'fixture-launches.jsonl');
    const launches = async () => (await readFile(launchesFile, 'utf8')).trim().split('\n').map(line => JSON.parse(line));
    return { core, client, open, send, perform, create, coreState, start, restartWave, file, launches, allowConfigRead,
        database: fixture.database };
}

const name = 'Main gateway';
const activeNames = [name, 'Internal guard', 'Backup ingress'];
const sink = { name: 'Sink', type: 'BlackHole' };
const listener = { name: 'Listener', type: 'TcpListener', next: sink.name, settings: { address: '127.0.0.1', port: 8443 } };

async function createProfiles(fixture) {
    const id = await fixture.create(name, [listener, sink], true);
    for (const other of activeNames.slice(1)) await fixture.create(other, [sink], true);
    await fixture.create('Disabled profile', [sink], false);
    return id;
}

function withPort(config, port) {
    return {
        ...config,
        nodes: config.nodes.map(node => node.name === listener.name
            ? { ...node, settings: { ...node.settings, port } } : node),
    };
}

function assertPlan(result) {
    assert.equal(typeof result.token, 'string');
    assert.ok(result.token);
    assert.deepEqual([...result.affected_configs].sort(), [...activeNames].sort());
    assert.equal(result.checks.find(check => check.id === 'graph')?.status, 'passed');
    assert.equal(result.checks.find(check => check.id === 'files')?.status, 'passed');
    assert.equal(result.checks.find(check => check.id === 'startup')?.status, 'pending');
    assert.ok(result.checks.every(check => check.status !== 'failed' && check.label));
    return result.token;
}

async function getDraft(fixture, id, socket) {
    return (await fixture.perform('get_core_config', { id }, socket)).result;
}

async function saveDraft(fixture, id, config, previous, socket) {
    return (await fixture.perform('save_core_config_draft', {
        id, config, base_revision: previous.draft?.base_revision ?? previous.revision,
        revision: previous.draft?.revision ?? null,
    }, socket)).result;
}

async function preflight(fixture, id, revision) {
    return assertPlan((await fixture.perform('preflight_core_config_draft', { id, revision })).result);
}

test('saves compact configs and drafts through the 256 KiB boundary', async t => {
    const fixture = await draftFixture(t);
    const id = await fixture.create(name, [listener, sink], true);
    const { config, revision } = await getDraft(fixture, id);
    const limit = 256 * 1024;
    config.notes = '';
    config.notes = 'x'.repeat(limit - Buffer.byteLength(JSON.stringify(config)));
    assert.ok(Buffer.byteLength(JSON.stringify(config, null, 2)) > limit);

    const saved = await fixture.perform('save_core_config', { id, config, revision });
    const contents = await readFile(fixture.file(name), 'utf8');
    assert.equal(Buffer.byteLength(contents), limit);
    assert.deepEqual(JSON.parse(contents), config);
    const tooBig = { ...config, notes: config.notes + 'x' };
    const rejected = await fixture.send('save_core_config', { id, config: tooBig, revision: saved.result.revision });
    assert.equal(rejected.ok, false);
    assert.match(rejected.feedback, /256 KiB/);
    assert.equal(await readFile(fixture.file(name), 'utf8'), contents);

    await fixture.start();
    const running = await getDraft(fixture, id);
    const changed = withPort(running.config, 9443);
    await saveDraft(fixture, id, changed, running);
    assert.deepEqual((await getDraft(fixture, id)).draft.config, changed);
    assert.equal(await readFile(fixture.file(name), 'utf8'), contents);
});

test('keeps a live connection and launch unchanged while editing, reopening, checking, and discarding a draft',
    { skip: process.platform !== 'linux' }, async t => {
        const fixture = await draftFixture(t);
        const { core, client, open, send, perform, file, launches } = fixture;
        const id = await createProfiles(fixture);
        const started = await fixture.start();
        const connection = createConnection({ host: '127.0.0.1', port: started.port });
        t.after(() => connection.destroy());
        await once(connection, 'connect', { signal: AbortSignal.timeout(timeout) });
        await assertEcho(connection, 'connected before edit');
        const bytes = await readFile(file(name), 'utf8');

        const running = await getDraft(fixture, id);
        assert.equal(running.editable, false);
        assert.equal(running.draft, null);
        assert.equal(running.config.nodes[0].settings.port, 8443);
        const changed = withPort(running.config, 9443);
        const direct = await send('save_core_config', { id, config: changed, revision: running.revision });
        assert.equal(direct.ok, false, direct.feedback);
        const broken = { ...changed, nodes: [{ ...changed.nodes[0], next: 'Missing node' }, sink] };
        const rejected = await send('save_core_config_draft', {
            id, config: broken, base_revision: running.revision, revision: null,
        });
        assert.equal(rejected.ok, false, rejected.feedback);
        assert.match(rejected.feedback, /next node/i);
        assert.equal((await getDraft(fixture, id)).draft, null);
        const edited = await saveDraft(fixture, id, changed, running);
        assert.deepEqual(edited.config, running.config);
        assert.deepEqual(edited.draft.config, changed);
        assert.equal(edited.draft.base_revision, running.revision);
        assert.equal(await readFile(file(name), 'utf8'), bytes);
        await assertEcho(connection, 'still connected after save');

        client.socket.close();
        const reopened = await open();
        assert.equal(reopened.initial.server.core.configs.find(config => config.id === id).has_draft, true);
        const loaded = await getDraft(fixture, id, reopened.socket);
        assert.deepEqual(loaded, edited);
        const review = await perform('preflight_core_config_draft', { id, revision: loaded.draft.revision },
            reopened.socket);
        const firstToken = assertPlan(review.result);
        await assertEcho(connection, 'still connected after review');
        const next = withPort(changed, 9555);
        next.nodes.push({ name: 'New accounts', type: 'AuthenticationServer' });
        const revised = await saveDraft(fixture, id, next, loaded, reopened.socket);
        const database = revised.draft.config.nodes.at(-1).settings['db-path'];
        const accountFile = join(dirname(core.configDir), database);
        await assert.rejects(stat(accountFile), { code: 'ENOENT' });
        const staleSave = await send('save_core_config_draft', {
            id, config: changed, base_revision: running.revision, revision: loaded.draft.revision,
        }, reopened.socket);
        assert.equal(staleSave.ok, false, staleSave.feedback);
        const stalePlan = await send('apply_core_config_draft', { id, token: firstToken }, reopened.socket);
        assert.equal(stalePlan.ok, false, stalePlan.feedback);
        const ready = await perform('preflight_core_config_draft', { id, revision: revised.draft.revision },
            reopened.socket);
        await assert.rejects(stat(accountFile), { code: 'ENOENT' });
        const otherFile = file(activeNames[1]);
        const permission = (await stat(otherFile)).mode & 0o777;
        try {
            await chmod(otherFile, permission | 0o022);
            const unsafe = await send('apply_core_config_draft', { id, token: assertPlan(ready.result) },
                reopened.socket);
            assert.equal(unsafe.ok, false, unsafe.feedback);
            assert.equal(unsafe.data.server.core.state, 'running');
        } finally {
            await chmod(otherFile, permission);
        }

        const router = {
            name: 'GeoIP router', type: 'Router', next: sink.name, settings: {
                'geoip-db-path': 'missing-geoip.mmdb',
                rules: [{ 'source-ips': ['192.0.2.0/24', '!GeoIP:IR'], target: sink.name }],
            },
        };
        const missing = await saveDraft(fixture, id, {
            ...revised.draft.config, nodes: [...revised.draft.config.nodes, router],
        }, revised, reopened.socket);
        const blocked = await perform('preflight_core_config_draft', { id, revision: missing.draft.revision },
            reopened.socket);
        assert.ok(!blocked.result.token);
        assert.ok(blocked.result.checks.some(check => check.status === 'failed' &&
            /missing-geoip\.mmdb/.test(check.message)));
        await assertEcho(connection, 'still connected after blocked preflight');
        await perform('discard_core_config_draft', { id, revision: missing.draft.revision }, reopened.socket);
        assert.equal((await getDraft(fixture, id, reopened.socket)).draft, null);
        assert.ok(!(await open()).initial.server.core.configs.find(config => config.id === id).has_draft);
        await assertEcho(connection, 'still connected after discard');
        assert.equal(await readFile(file(name), 'utf8'), bytes);
        assert.equal((await waitForJson(core.processFile)).pid, started.pid);
        assert.equal((await launches()).length, 1);
    });

test('saves only node positions on a live graph and rechecks the exact graph and launch before publishing',
    { skip: process.platform !== 'linux' }, async t => {
        const fixture = await draftFixture(t);
        const { perform, send, file, launches, database } = fixture;
        const id = await createProfiles(fixture);
        const sequence = JSON.rawJSON('18446744073709551615');
        const base = { ...JSON.parse(await readFile(file(name), 'utf8')), sequence };
        const original = JSON.stringify(base);
        await writeFile(file(name), original);
        const started = await fixture.start();
        const connection = createConnection({ host: '127.0.0.1', port: started.port });
        t.after(() => connection.destroy());
        await once(connection, 'connect', { signal: AbortSignal.timeout(timeout) });
        await assertEcho(connection, 'before layout');

        const running = await getDraft(fixture, id);
        const positions = { x: 41, y: 87 };
        const changed = { ...base, nodes: [{ ...listener, 'panel-settings': positions }, sink] };
        const check = async ({ draft: { revision } }) =>
            (await perform('preflight_core_config_draft', { id, revision })).result;
        const layout = await saveDraft(fixture, id, changed, running);
        const plan = await check(layout);
        assert.equal(plan.apply_mode, 'layout');
        assert.deepEqual(plan.affected_configs, []);
        assert.equal(typeof plan.token, 'string', JSON.stringify(plan.checks));

        // A runtime integer can compare equal to a different unsigned value in nlohmann::json.
        const runtime = await saveDraft(fixture, id, { ...changed, sequence: -1 }, layout);
        const restart = await check(runtime);
        assert.equal(restart.apply_mode, 'restart');
        assertPlan(restart);
        assert.equal((await send('apply_core_config_draft', { id, token: plan.token })).ok, false);
        const other = await saveDraft(fixture, id, {
            ...base, nodes: [{ ...listener, 'panel-settings': { ...positions, 'custom-json': true } }, sink],
        }, runtime);
        assert.equal((await check(other)).apply_mode, 'restart');
        const metadata = await saveDraft(fixture, id, {
            ...base, nodes: [changed.nodes[0], { ...sink, 'panel-settings': {} }],
        }, other);
        assert.equal((await check(metadata)).apply_mode, 'restart');
        const reviewed = await check(await saveDraft(fixture, id, changed, metadata));
        assert.equal((await send('apply_core_config_draft', { id, token: restart.token })).ok, false);
        await writeFile(file(name), original + ' ');
        const stale = await send('apply_core_config_draft', { id, token: reviewed.token });
        assert.equal(stale.ok, false);
        assert.equal(stale.result.token, null);
        assert.equal(await readFile(file(name), 'utf8'), original + ' ');
        await writeFile(file(name), original);

        const applied = await perform('apply_core_config_draft', { id, token: reviewed.token });
        assert.equal(applied.data.server.core.state, 'running');
        assert.equal(applied.data.server.core.draft_apply, undefined);
        assert.equal(applied.data.server.core.configs.find(config => config.id === id).has_draft, undefined);
        const updated = await getDraft(fixture, id);
        assert.equal(updated.draft, null);
        assert.equal(updated.editable, false);
        assert.notEqual(updated.revision, running.revision);
        assert.deepEqual(updated.config.nodes[0]['panel-settings'], positions);
        const bytes = await readFile(file(name), 'utf8');
        assert.match(bytes, /18446744073709551615/);
        assert.deepEqual(JSON.parse(bytes), updated.config);
        await assertEcho(connection, 'after layout');
        assert.equal((await launches()).length, 1);
        await waitForJson(database, db => db.core_reboot_resume?.launch?.configs
            .find(config => config.id === id)?.revision === updated.revision);
        const next = await saveDraft(fixture, id, withPort(changed, 9443), updated);
        assertPlan(await check(next));
    });

test('applies a saved draft while its config is inactive without starting or restarting WaterWall',
    { skip: process.platform !== 'linux' }, async t => {
        const fixture = await draftFixture(t);
        const { core, perform, send, coreState, file, launches } = fixture;
        const id = await fixture.create(name, [listener, sink], true);
        const peer = await fixture.create('Other running config', [sink], true);
        const started = await fixture.start();
        const running = await getDraft(fixture, id);
        const changed = { ...withPort(running.config, 9443), name: 'Updated internal config name' };
        const { draft } = await saveDraft(fixture, id, changed, running);

        // Creating another disabled config must not invalidate an unrelated running draft.
        await fixture.create('New disabled config', [sink], false);
        const livePlan = (await perform('preflight_core_config_draft', { id, revision: draft.revision })).result;
        assert.equal(typeof livePlan.token, 'string', JSON.stringify(livePlan.checks));
        assert.equal(livePlan.apply_mode, 'restart');

        // An external JSON rename of a different running config makes a live restart
        // unsafe, but must not prevent saving this unchanged-base draft after stopping.
        const peerFile = file('Other running config');
        const peerGraph = JSON.parse(await readFile(peerFile, 'utf8'));
        await writeFile(peerFile, JSON.stringify({ ...peerGraph, name: 'Renamed peer',
            sequence: JSON.rawJSON('18446744073709551615') }));
        const blockedLive = (await perform('preflight_core_config_draft', { id, revision: draft.revision })).result;
        assert.equal(blockedLive.token, null);
        assert.match(blockedLive.checks.find(check => check.id === 'files').message, /Other running config.*changed/i);

        const stopped = coreState(state => state.state === 'stopped');
        await perform('stop_core');
        await stopped;
        const saved = await getDraft(fixture, id);
        assert.equal(saved.editable, true);
        assert.equal(saved.draft.revision, draft.revision);
        const offline = (await perform('preflight_core_config_draft', { id, revision: draft.revision })).result;
        assert.equal(typeof offline.token, 'string', JSON.stringify(offline.checks));
        assert.equal(offline.apply_mode, 'save');
        assert.deepEqual(offline.affected_configs, []);

        const stale = await send('apply_core_config_draft', { id, token: livePlan.token });
        assert.equal(stale.ok, false, 'A live-restart token cannot publish a stopped draft.');
        assert.equal((await getDraft(fixture, id)).draft.revision, draft.revision);

        // The target stays inactive while a different config is started.
        await perform('set_core_config_enabled', { id, enabled: false });
        await unlink(core.processFile);
        const other = await fixture.start();
        const runningOther = await coreState(state => state.state === 'running' &&
            state.configs.find(config => config.id === peer).active);
        assert.equal(runningOther.configs.find(config => config.id === id).active, false);
        assert.equal((await send('apply_core_config_draft', { id, token: offline.token })).ok, false,
            'A new run invalidates the previously checked plan.');
        const newPlan = (await perform('preflight_core_config_draft', { id, revision: draft.revision })).result;
        assert.equal(newPlan.apply_mode, 'save');
        assert.deepEqual(newPlan.affected_configs, []);
        assert.equal(typeof newPlan.token, 'string', JSON.stringify(newPlan.checks));
        const applied = await perform('apply_core_config_draft', { id, token: newPlan.token });
        assert.equal(applied.data.server.core.state, 'running');
        assert.equal(applied.data.server.core.configs.find(config => config.id === id).has_draft, undefined);
        assert.deepEqual(JSON.parse(await readFile(file(name), 'utf8')), changed);
        assert.equal((await getDraft(fixture, id)).draft, null);
        assert.equal((await waitForJson(core.processFile)).pid, other.pid);
        assert.notEqual(other.pid, started.pid);
        assert.equal((await launches()).length, 2, 'Applying an inactive draft must not restart the shared process.');

        // A stopped core can also apply a draft directly, with no launch side effect.
        const otherRunning = await getDraft(fixture, peer);
        // UINT64_MAX and -1 must remain distinct when the number is the draft's only change.
        const otherChanged = { ...otherRunning.config, sequence: -1 };
        const otherDraft = await saveDraft(fixture, peer, otherChanged, otherRunning);
        const review = await perform('preflight_core_config_draft', { id: peer, revision: otherDraft.draft.revision });
        assert.equal(typeof review.result.token, 'string', JSON.stringify(review.result.checks));
        const stoppedAgain = coreState(state => state.state === 'stopped');
        await perform('stop_core');
        await stoppedAgain;
        const otherFile = file('Other running config');
        const baseBytes = await readFile(otherFile, 'utf8');
        await writeFile(otherFile, JSON.stringify({ ...otherRunning.config, name: 'Externally renamed' }));
        const conflict = (await perform('preflight_core_config_draft', { id: peer, revision: otherDraft.draft.revision })).result;
        assert.equal(conflict.token, null);
        assert.match(conflict.checks.find(check => check.id === 'base').message, /saved configuration changed/i);
        assert.equal((await getDraft(fixture, peer)).draft.revision, otherDraft.draft.revision);
        await writeFile(otherFile, baseBytes);
        const stopPlan = (await perform('preflight_core_config_draft', { id: peer, revision: otherDraft.draft.revision })).result;
        assert.equal(stopPlan.apply_mode, 'save');
        assert.equal(typeof stopPlan.token, 'string', JSON.stringify(stopPlan.checks));
        const stoppedApply = await perform('apply_core_config_draft', { id: peer, token: stopPlan.token });
        assert.equal(stoppedApply.data.server.core.state, 'stopped');
        assert.equal((await getDraft(fixture, peer)).draft, null);
        assert.deepEqual(JSON.parse(await readFile(file('Other running config'), 'utf8')), otherChanged);
        assert.equal((await launches()).length, 2);
    });

test('restarts exactly the affected run and retires the applied draft after the startup window',
    { skip: process.platform !== 'linux' }, async t => {
        const fixture = await draftFixture(t);
        const { core, perform, coreState, file, launches } = fixture;
        const id = await createProfiles(fixture);
        const peer = file(activeNames[1]);
        const largePeer = (await readFile(peer, 'utf8')).padEnd(256 * 1024 + 1, ' ');
        await writeFile(peer, largePeer);
        const started = await fixture.start();
        const before = (await fixture.open()).initial.server.core;
        await perform('apply_core_settings', { settings: { misc: { workers: 3 } } });
        const disabled = before.configs.find(config => config.name === 'Disabled profile');
        await perform('set_core_config_enabled', { id: disabled.id, enabled: true });
        const running = await getDraft(fixture, id);
        const changed = withPort(running.config, 9443);
        const { draft } = await saveDraft(fixture, id, changed, running);
        await writeFile(peer, '// External comment\n' + largePeer);
        const blocked = await perform('preflight_core_config_draft', { id, revision: draft.revision });
        assert.equal(blocked.result.token, null);
        assert.match(blocked.result.checks.find(check => check.id === 'files').message,
            /Config "Internal guard" contains WaterWall variables or JSON comments/);
        await writeFile(peer, largePeer);
        const token = await preflight(fixture, id, draft.revision);
        await unlink(core.processFile);

        const healthy = coreState(state => state.state === 'running' && !state.draft_apply &&
            !state.configs.find(config => config.id === id).has_draft, 15_000);
        const applying = await perform('apply_core_config_draft', { id, token });
        assert.equal(applying.feedback_in_logs_only, true);
        assert.equal(applying.data.logs.filter(log => log.source === 'panel' &&
            log.level === 'info' && log.message === 'Restarting WaterWall to apply the draft for ' + name + '.').length, 1);
        const restarted = await waitForJson(core.processFile);
        const after = await healthy;
        const { initial } = await fixture.open();
        assert.equal(initial.logs.filter(log => log.source === 'panel' &&
            log.level === 'success' && log.message === 'WaterWall is running the applied draft for ' + name + '.').length, 1);
        assert.notEqual(restarted.pid, started.pid);
        assert.ok(after.run_revision > before.run_revision);
        assert.throws(() => process.kill(started.pid, 0), { code: 'ESRCH' });
        const { configs: _, ...originalSettings } = started.settings;
        assertPackedCoreLaunch(restarted, originalSettings, started.configNames);
        assert.deepEqual(restarted.configs, [changed, ...started.configs.slice(1)]);
        assert.equal(restarted.contents[1], largePeer);
        assert.deepEqual(after.configs.filter(config => config.active).map(config => config.name).sort(),
            [...activeNames].sort());
        assert.deepEqual(JSON.parse(await readFile(file(name), 'utf8')), changed);
        const runningAfter = await getDraft(fixture, id);
        assert.deepEqual(runningAfter.config, changed);
        assert.equal(runningAfter.draft, null);
        assert.equal((await launches()).length, 2);
    });

test('preserves User Stats settings through graph saves and drafts and omits them at core startup',
    { skip: process.platform !== 'linux' }, async t => {
        const fixture = await draftFixture(t);
        const { core, perform, send, coreState, file } = fixture;
        const type = 'AuthenticationServer';
        const layout = { x: 15, y: 24 };
        const id = await fixture.create(name, [{ name: 'Accounts', type, 'panel-settings': layout }, sink], true);
        await fixture.create('Unchanged profile', [sink], true);
        const graph = () => getDraft(fixture, id);
        const setPath = (node, path) => setStatsPath(fixture.client.socket, id, node, path);
        const stats = node => node['panel-settings']?.['user-stats'];
        const containsStats = config => config.nodes.some(node => Object.hasOwn(node['panel-settings'] ?? {}, 'user-stats'));
        const readSaved = async () => JSON.parse(await readFile(file(name), 'utf8'));
        const draftFile = join(dirname(file(name)), '.wave-draft.json');

        const before = await graph();
        const enabled = await setPath('Accounts', '/Shared/Accounts/');
        assert.equal(enabled.ok, true, enabled.feedback);
        const configured = await graph();
        assert.equal(containsStats(configured.config), false);
        const savedNode = (await readSaved()).nodes[0];
        const original = stats(savedNode);
        assert.equal(original.enabled, true);
        assert.equal(original['base-path'], '/shared/accounts');
        assert.ok(Number.isInteger(original.port) && original.port > 0);
        assert.match(original['node-id'], /^[a-f0-9]{32}$/);
        assert.equal(savedNode['panel-settings'].x, layout.x);
        assert.equal(savedNode['panel-settings'].y, layout.y);
        assert.equal((await send('save_core_config', { id, ...before })).ok, false);

        const edited = structuredClone(configured.config);
        edited.nodes[0].name = 'Renamed accounts';
        edited.nodes[0]['panel-settings']['user-stats'] = { ...original, 'base-path': '/spoofed' };
        edited.nodes[1]['panel-settings'] = { 'user-stats': { ...original, 'base-path': '/spoofed' } };
        edited.nodes.push({ name: 'Imported accounts', type, 'panel-settings': { 'user-stats': original } });
        await perform('save_core_config', { id, config: edited, revision: configured.revision });
        const saved = await readSaved();
        assert.deepEqual(stats(saved.nodes[0]), original);
        assert.equal(stats(saved.nodes[1]), undefined);
        assert.equal(stats(saved.nodes[2]), undefined);

        const started = await fixture.start();
        assert.equal(started.settings.configs.length, 2);
        assert.ok(started.settings.configs.every(path => /^\/proc\/self\/fd\/\d+$/.test(path)));
        assert.equal(started.contents[1], await readFile(file('Unchanged profile'), 'utf8'));
        assert.equal(started.configs.some(containsStats), false);
        assert.equal(started.configs[0].nodes[0].settings['db-path'], saved.nodes[0].settings['db-path']);
        const activePath = await setPath('Renamed accounts', '/shared/revised');
        assert.equal(activePath.ok, true, activePath.feedback);
        assert.equal((await waitForJson(core.processFile)).pid, started.pid);

        const running = await graph();
        assert.equal(containsStats(running.config), false);
        const draftChange = structuredClone(running.config);
        const current = stats((await readSaved()).nodes[0]);
        assert.deepEqual(current, { ...original, 'base-path': '/shared/revised' });
        draftChange.nodes[0]['panel-settings']['user-stats'] = { ...current, 'base-path': '/spoofed-draft' };
        draftChange.nodes[0].name = 'Draft accounts';
        const { draft } = await saveDraft(fixture, id, draftChange, running);
        assert.equal(containsStats(draft.config), false);
        const draftBytes = await readFile(draftFile, 'utf8');
        assert.deepEqual(stats(JSON.parse(JSON.parse(draftBytes).config).nodes[0]), current);
        assert.equal((await setPath('Renamed accounts', '/shared/while-drafting')).ok, false);
        assert.equal(await readFile(draftFile, 'utf8'), draftBytes);
        const preflight = await perform('preflight_core_config_draft', { id, revision: draft.revision });
        assert.equal(typeof preflight.result.token, 'string');

        await unlink(core.processFile);
        const healthy = coreState(state => state.state === 'running' && !state.draft_apply &&
            !state.configs.find(config => config.id === id).has_draft, 15_000);
        await perform('apply_core_config_draft', { id, token: preflight.result.token });
        const restarted = await waitForJson(core.processFile);
        await healthy;
        assert.notEqual(restarted.pid, started.pid);
        assert.equal(restarted.configs[0].nodes[0].name, 'Draft accounts');
        assert.equal(restarted.configs.some(containsStats), false);
        assert.deepEqual(stats((await readSaved()).nodes[0]), current);
    });

test('stores QR code syntax per user node and omits it from WaterWall runtime files',
    { skip: process.platform !== 'linux' }, async t => {
        const fixture = await draftFixture(t);
        const { perform, send, file, coreState, database, core } = fixture;
        const type = 'AuthenticationServer';
        const primary = 'Accounts';
        const neighbor = 'Other accounts';
        const id = await fixture.create(name, [{ name: primary, type }, { name: neighbor, type }, sink], true);
        const get = async node =>
            (await perform('user_share_get_options', { config_id: id, node })).result;
        const set = (node, previous_options, template) =>
            send('user_share_set_options', { config_id: id, node, previous_options, template });
        const disabled = { syntax: '', variables: [] };
        const template = {
            syntax: 'vless://{password}@{domain}:8443?mode={variable 1}#{name}',
            variables: [{ name: 'domain', value: 'sample.example' }, { name: 'variable 1', value: 'tcp' }],
        };
        const initial = await get(primary);
        assert.deepEqual(initial.template, disabled);
        assert.equal(initial.editable, true);
        assert.equal((await set(primary, initial.options, { ...template, variables: [] })).ok, false);
        const oversized = await set(primary, initial.options, { ...template, syntax: 'x'.repeat(145 * 1024) });
        assert.match(oversized.feedback, /request is too large/);
        assert.equal((await set(neighbor, initial.options, template)).ok, false);
        const saved = await set(primary, initial.options, template);
        assert.equal(saved.ok, true, saved.feedback);
        assert.equal(saved.feedback, `Saved QR code syntax for ${name} / ${primary}.`);
        assert.deepEqual(saved.result.template, template);
        assert.notEqual(saved.result.options, initial.options);
        assert.equal(JSON.stringify(saved.data).includes('sample.example'), false);
        assert.equal((await set(primary, initial.options, disabled)).ok, false);
        assert.deepEqual((await get(neighbor)).template, disabled);
        assert.deepEqual((await get(primary)).template, template);

        const { config, revision } = await getDraft(fixture, id);
        const stored = node => node['panel-settings']?.['user-share'];
        const hidden = graph => graph.nodes.every(node => stored(node) === undefined);
        assert.equal(hidden(config), true);
        const renamed = 'Renamed accounts';
        config.nodes[0].name = renamed;
        config.nodes[1]['panel-settings']['user-share'] = template;
        await perform('save_core_config', { id, config, revision });
        const readSaved = async () => JSON.parse(await readFile(file(name), 'utf8'));
        assert.deepEqual(stored((await readSaved()).nodes[0]), template);
        assert.equal(stored((await readSaved()).nodes[1]), undefined);
        const launched = await fixture.start();
        assert.equal(launched.configs.every(hidden), true);
        const active = await get(renamed);
        assert.deepEqual(active.template, template);
        assert.equal(active.editable, true);
        const revised = { ...template, variables: [template.variables[0], { name: 'variable 1', value: 'ws' }] };
        const changed = await set(renamed, active.options, revised);
        assert.equal(changed.ok, true, changed.feedback);
        const running = await getDraft(fixture, id);
        const launchRevision = db => db.core_reboot_resume?.launch?.configs.find(file => file.id === id)?.revision;
        await waitForJson(database, db => launchRevision(db) === running.revision);
        const changedAgain = await set(renamed, changed.result.options, template);
        assert.equal(changedAgain.ok, true, changedAgain.feedback);
        const updated = await getDraft(fixture, id);
        assert.notEqual(updated.revision, running.revision);
        assert.equal(launchRevision(await waitForJson(database)), updated.revision);
        assert.equal((await waitForJson(core.processFile)).pid, launched.pid);

        updated.config.nodes[0].name = 'Draft accounts';
        const { draft } = await saveDraft(fixture, id, updated.config, updated);
        assert.equal(hidden(draft.config), true);
        const locked = await get(renamed);
        assert.deepEqual(locked.template, template);
        assert.equal(locked.editable, false);
        assert.match((await set(renamed, locked.options, disabled)).feedback, /Apply or discard/);
        await perform('discard_core_config_draft', { id, revision: draft.revision });

        const stopped = coreState(state => state.state === 'stopped');
        await perform('stop_core');
        await stopped;
        await fixture.restartWave();
        assert.deepEqual((await get(renamed)).template, template);
        assert.equal((await set(renamed, (await get(renamed)).options, disabled)).ok, true);
        assert.equal(hidden(await readSaved()), true);
    });

test('packs every startup file before the first User Stats opt-in',
    { skip: process.platform !== 'linux' }, async t => {
        const fixture = await draftFixture(t, { delayedOpen: true });
        const { allowConfigRead, core, file, perform } = fixture;
        const id = await fixture.create(name, [{ name: 'Accounts', type: 'AuthenticationServer' }, sink], true);
        const peerName = 'Unchanged profile';
        await fixture.create(peerName, [sink], true);
        const peer = await readFile(file(peerName), 'utf8');
        const original = await readFile(file(name), 'utf8');

        assert.equal((await perform('start_core')).data.server.core.state, 'starting');
        const saved = await setStatsPath(fixture.client.socket, id, 'Accounts', '/first-opt-in');
        assert.equal(saved.ok, true, saved.feedback);
        const optedIn = await readFile(file(name), 'utf8');
        assert.ok(optedIn.includes('"user-stats"'));

        await writeFile(allowConfigRead, '');
        const launch = await waitForJson(core.processFile);
        assert.equal(launch.settings.configs.length, 2);
        assert.ok(launch.settings.configs.every(path => /^\/proc\/self\/fd\/\d+$/.test(path)));
        assert.deepEqual(launch.contents, [original, peer]);
    });

test('requires plain saved JSON for WaterWall starts and restarts',
    { skip: process.platform !== 'linux' }, async t => {
        const fixture = await draftFixture(t);
        const { core, coreState, file, perform, send } = fixture;
        await fixture.create(name, [{ ...sink, name: 'user-stats' }], true);
        const filename = file(name);
        const config = JSON.parse(await readFile(filename, 'utf8'));
        config.notes = { variables: 'An example URL https://example.test/a/*b*/ and a literal "$name$"' };
        const plain = JSON.stringify(config);
        const message = `Config "${name}" contains WaterWall variables or JSON comments. ` +
            'Resolve the variables and remove the comments, then try again.';
        const unsupported = [
            '// A comment\n' + plain,
            '/* A comment */\n' + plain,
            JSON.stringify({ ...config, variables: { node: 'user-stats' } }),
            plain.replace('"name":"user-stats"', '"name":$node$'),
        ];
        for (const contents of unsupported) {
            await writeFile(filename, contents);
            const refused = await send('start_core');
            assert.equal(refused.ok, false);
            assert.equal(refused.feedback, message);
            assert.equal(refused.data.server.core.state, 'stopped');
            assert.equal(refused.data.server.core.startup_error, message);
            assert.equal(await readFile(filename, 'utf8'), contents);
        }
        await writeFile(filename, plain.slice(0, -1));
        const malformed = await send('start_core');
        assert.equal(malformed.ok, false);
        assert.match(malformed.feedback, /valid JSON object/);
        assert.doesNotMatch(malformed.feedback, /variables or JSON comments/);
        assert.equal(malformed.data.server.core.startup_error, undefined);
        await assert.rejects(stat(core.processFile), { code: 'ENOENT' });

        await writeFile(filename, plain);
        assert.deepEqual((await fixture.start()).contents, [plain]);
        assert.equal((await perform('refresh')).data.server.core.startup_error, undefined);

        await writeFile(filename, unsupported[0]);
        const rejected = coreState(state => state.startup_error === message);
        await perform('restart_core');
        assert.equal((await rejected).state, 'stopped');
        assert.equal((await fixture.launches()).length, 1);
        assert.equal(await readFile(filename, 'utf8'), unsupported[0]);
    });

test('starts configs up to the launch limit while keeping the graph editor limit',
    { skip: process.platform !== 'linux' }, async t => {
        const fixture = await draftFixture(t);
        const { create, file, send } = fixture;
        const largeName = 'Large profile';
        const largeId = await create(largeName, [sink], true);
        const statsId = await create(name, [{ name: 'Accounts', type: 'AuthenticationServer' }, sink], true);
        const optedIn = await setStatsPath(fixture.client.socket, statsId, 'Accounts', '/large-config-stats');
        assert.equal(optedIn.ok, true, optedIn.feedback);

        const launchLimit = 5 * 1024 * 1024;
        const plain = (await readFile(file(largeName), 'utf8')).padEnd(launchLimit, ' ');
        const statsConfig = (await readFile(file(name), 'utf8'))
            .replace('"user-stats"', '"user-stat\\u0073"').padEnd(256 * 1024 + 1, ' ');
        await writeFile(file(name), statsConfig);
        await writeFile(file(largeName), plain + ' ');

        const refused = await send('start_core');
        assert.equal(refused.ok, false);
        assert.match(refused.feedback, /5 MiB/);
        assert.equal(refused.data.server.core.state, 'stopped');

        await writeFile(file(largeName), plain);
        const offlineGraph = await send('get_core_config', { id: largeId });
        assert.equal(offlineGraph.ok, false);
        assert.match(offlineGraph.feedback, /256 KiB/);

        const started = await fixture.start();
        assert.deepEqual(started.configNames, [largeName, name]);
        assert.ok(started.settings.configs.every(path => /^\/proc\/self\/fd\/\d+$/.test(path)));
        assert.ok(started.contents[0] === plain, 'The launch snapshot preserves the plain config bytes');
        const expected = JSON.parse(statsConfig);
        assert.ok(expected.nodes[0]['panel-settings']['user-stats']);
        delete expected.nodes[0]['panel-settings']['user-stats'];
        assert.deepEqual(started.configs[1], expected);

        const runningGraph = await send('get_core_config', { id: statsId });
        assert.equal(runningGraph.ok, false);
        assert.match(runningGraph.feedback, /256 KiB/);
    });

test('offers recovery after immediate startup failure and returns only the previous configuration',
    { skip: process.platform !== 'linux' }, async t => {
        const fixture = await draftFixture(t);
        const { core, send, perform, coreState, file, launches } = fixture;
        const id = await fixture.create(name, [listener, sink, { name: 'Accounts', type: 'AuthenticationServer' }], true);
        for (const other of activeNames.slice(1)) await fixture.create(other, [sink], true);
        const started = await fixture.start();
        const previous = await getDraft(fixture, id);
        const { draft } = await saveDraft(fixture, id, withPort(previous.config, 9444), previous);
        const users = previous.config.nodes.find(node => node.name === 'Accounts').settings['db-path'];
        const accountFile = join(dirname(core.configDir), users);
        const newUser = {
            id: '29', name: 'New since initial launch', password: 'fixture checkpoint credential',
            stats: { traffic: { up: '13', down: '29' } },
        };
        const currentUsers = { users: [newUser] };
        await writeFile(accountFile, JSON.stringify(currentUsers));
        const accountBytes = await readFile(accountFile, 'utf8');
        const token = await preflight(fixture, id, draft.revision);
        await unlink(core.processFile);
        const failed = coreState(state => state.draft_apply?.state === 'recovery_available');
        await perform('apply_core_config_draft', { id, token });
        const failedState = await failed;
        assert.equal(failedState.draft_apply.id, id);
        assert.ok(failedState.draft_apply.error || failedState.error);
        assert.equal(failedState.state, 'stopped');
        assert.equal((await launches()).at(-1).configs[0].nodes[0].settings.port, 9444);
        assert.equal(await readFile(accountFile, 'utf8'), accountBytes);
        const afterFailure = await getDraft(fixture, id);
        assert.deepEqual(afterFailure.config, previous.config);
        assert.deepEqual(afterFailure.draft.config, draft.config);

        const afterWaveRestart = await fixture.restartWave();
        assert.equal(afterWaveRestart.draft_apply?.state, 'recovery_available');
        assert.equal(afterWaveRestart.draft_apply.id, id);
        const recovered = coreState(state => state.state === 'running' && !state.draft_apply, 15_000);
        await perform('recover_core_config_draft', { id });
        const previousLaunch = await waitForJson(core.processFile);
        await recovered;
        const { initial } = await fixture.open();
        assert.equal(initial.logs.filter(log => log.source === 'panel' &&
            log.level === 'success' && log.message === 'WaterWall is running the previous configuration. The draft is still saved.').length, 1);
        assert.notEqual(previousLaunch.pid, started.pid);
        const { configs: _, ...originalSettings } = started.settings;
        assertPackedCoreLaunch(previousLaunch, originalSettings, started.configNames);
        assert.deepEqual(previousLaunch.configs, started.configs);
        assert.deepEqual(JSON.parse(await readFile(file(name), 'utf8')), previous.config);
        assert.equal(await readFile(accountFile, 'utf8'), accountBytes);
        assert.deepEqual((await getDraft(fixture, id)).draft.config, draft.config);
        assert.equal((await send('recover_core_config_draft', { id })).ok, false);
        const stopped = coreState(state => state.state === 'stopped');
        await perform('stop_core');
        await stopped;
        const { result } = await perform('get_config_users', { config_id: id, node: 'Accounts' });
        const { password: _password, ...user } = newUser;
        assert.deepEqual(result.users, [{ ...user, enabled: true }]);
    });
