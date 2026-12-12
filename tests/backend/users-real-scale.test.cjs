const assert = require('node:assert/strict');
const { execFileSync } = require('node:child_process');
const { createHash } = require('node:crypto');
const { chmod, copyFile, mkdir, readFile, stat, writeFile } = require('node:fs/promises');
const { dirname, join, resolve } = require('node:path');
const { test } = require('node:test');
const { setTimeout: delay } = require('node:timers/promises');
const { authFixture, fixtureSession, nextPreviewSnapshot, openPreview, requestPreview, timeout } =
    require('./auth_fixture.cjs');
const { coreReleaseDir, schematicFile } = require('./tls_fixture.cjs');

const waterwall = process.env.WAVE_WATERWALL;
const accountCount = 50_000;
const oldLimit = 16 * 1024 * 1024;

async function restoreBackup(fixture, cookie, file) {
    const url = fixture.origin + fixture.basePath + '/api/backup';
    const headers = { Cookie: cookie, Origin: fixture.origin, 'X-Wave-CSRF': '1' };
    const download = await fetch(url, { headers });
    assert.equal(download.status, 200);
    const archive = await download.arrayBuffer();
    const digest = async path => createHash('sha256').update(await readFile(path)).digest('hex');
    const paths = [file, file + '.backup'];
    const expected = await Promise.all(paths.map(digest));
    for (const path of paths) await writeFile(path, '{"users":[]}');

    async function post(route, type, body) {
        const response = await fetch(url + route, {
            method: 'POST', headers: { ...headers, 'Content-Type': type }, body,
        });
        const reply = await response.json();
        assert.equal(response.ok && reply.ok, true, reply.error);
        return reply;
    }
    const { token } = await post('/prepare', 'application/zip', archive);
    await post('/apply', 'application/json', JSON.stringify({ token }));
    assert.deepEqual(await Promise.all(paths.map(digest)), expected);
}

test('50,000 accounts survive WaterWall checkpoint, offline lookup and ZIP restore', {
    skip: waterwall ? false : 'Set WAVE_WATERWALL to a supported WaterWall executable.',
    timeout: 120_000,
}, async t => {
    const fixture = await authFixture(t, undefined, { encrypted: false });
    const reported = execFileSync(resolve(waterwall), ['--version'], { cwd: fixture.cwd, encoding: 'utf8', timeout });
    const version = reported.trim().split(/\s+/).at(-1);
    assert.match(version, /^1\.6\.[023]$/);
    const directory = coreReleaseDir(fixture.backend, version);
    const program = join(directory, 'Waterwall');
    await mkdir(directory, { recursive: true, mode: 0o700 });
    await copyFile(waterwall, program);
    await chmod(program, 0o700);
    await copyFile(join(__dirname, '../../backend/schematics', `waterwall-${version}.json`),
        schematicFile(fixture.backend, version));
    const database = JSON.parse(await readFile(fixture.database, 'utf8'));
    await writeFile(fixture.database, JSON.stringify({ ...database, waterwall_version: version }));
    await fixture.start();
    const cookie = await fixtureSession(fixture);
    const { socket, schematicRevision } = await openPreview(t, fixture.origin, cookie);
    async function apply(action, fields) {
        const reply = await requestPreview(socket, action, fields);
        assert.equal(reply.ok, true, reply.feedback);
        return reply;
    }
    const created = await apply('create_core_config', { name: 'Large accounts', add_auth_nodes: true });
    const [profile] = created.data.server.core.configs;
    const [node] = profile.auth_nodes;
    const { result: { config } } = await apply('get_core_config', { id: profile.id });
    const listeners = config.nodes.filter(entry => entry.type === 'TcpListener');
    assert.ok(listeners.length && listeners.every(entry => entry.settings.address === '127.0.0.1'));
    const file = join(dirname(fixture.backend), config.nodes.find(entry => entry.name === node).settings['db-path']);
    const original = JSON.stringify({ users: Array.from({ length: accountCount }, (_, index) => ({
        id: String(index + 1), name: `Account ${index + 1}`, password: `fixture-${index + 1}`, enabled: true,
        email: `user${index}@example.test`,
        notes: 'Account managed by the north office. Contact the account holder at the next renewal.',
        limit: { traffic: { total: '10000000000' } }, stats: { traffic: { up: '100', down: '1000' } },
    })) });
    assert.ok(Buffer.byteLength(original) < oldLimit);
    await writeFile(file, original);
    await apply('set_core_config_enabled', { id: profile.id, enabled: true });
    await apply('apply_core_settings', { settings: { misc: { workers: 2 } } });
    async function transition(action, state) {
        const next = nextPreviewSnapshot(socket, frame =>
            frame.data.server.core.state === state || Boolean(frame.data.server.core.error), 30_000);
        await apply(action);
        const { data: { server: { core } } } = await next;
        assert.equal(core.state, state, core.error);
        const { source, run_id } = core.configs[0].users_access[node];
        return { config_id: profile.id, node, source, run_id, user_id: String(accountCount) };
    }
    const live = await transition('start_core', 'running');
    const deadline = Date.now() + 30_000;
    let detail;
    do {
        detail = await requestPreview(socket, 'get_live_config_user', live);
        if (detail.ok || detail.data.server.core.state !== 'running') break;
        // A newly started process can still be loading the JSON or checkpointing.
        await delay(100);
    } while (Date.now() < deadline);
    assert.equal(detail.ok, true, detail.feedback);
    const name = 'Last account after checkpoint';
    await apply('edit_live_config_user', { ...live, if_match: detail.result.if_match, user: { name } });
    const saved = await transition('stop_core', 'stopped');
    const { size } = await stat(file);
    t.diagnostic(`WaterWall ${version} grew the saved file from ${Buffer.byteLength(original)} to ${size} bytes.`);
    assert.ok(size > oldLimit);
    assert.equal(JSON.parse(await readFile(file, 'utf8')).users.length, accountCount);
    const reply = nextPreviewSnapshot(socket, frame => frame.request_id === 'offline-detail', 30_000);
    socket.send(JSON.stringify({ action: 'get_config_user', ...saved, request_id: 'offline-detail',
        schematic_revision: schematicRevision }));
    const offline = await reply;
    assert.equal(offline.ok, true, offline.feedback);
    assert.equal(offline.result.user.name, name);
    await restoreBackup(fixture, cookie, file);
});
