const assert = require('node:assert/strict');
const { execFileSync } = require('node:child_process');
const { createHash } = require('node:crypto');
const { chmod, copyFile, mkdir, readFile, stat, writeFile } = require('node:fs/promises');
const { delimiter, join, resolve } = require('node:path');
const { test } = require('node:test');
const { setTimeout: delay } = require('node:timers/promises');
const { authFixture, fixtureSession, nextPreviewSnapshot, openPreview, requestPreview,
    timeout } = require('./auth_fixture.cjs');
const { coreReleaseDir, schematicFile } = require('./tls_fixture.cjs');

const bundledVersion = '1.6.0';
const packagePlatform = { x64: 'linux-x86_64', arm64: 'linux-aarch64' }[process.arch];
const usersNode = 'AuthenticationServer';

function releaseSchematic(version) {
    return join(__dirname, '../../backend/schematics', `waterwall-${version}.json`);
}

async function selectRelease(fixture, version) {
    await mkdir(coreReleaseDir(fixture.backend, version), { mode: 0o700 });
    await copyFile(releaseSchematic(version), schematicFile(fixture.backend, version));
    const settings = JSON.parse(await readFile(fixture.database, 'utf8'));
    await writeFile(fixture.database, JSON.stringify({ ...settings, waterwall_version: version }));
}

async function releasePreview(t, version) {
    const fixture = await authFixture(t, undefined, { encrypted: false });
    await selectRelease(fixture, version);
    await fixture.start();
    const cookie = await fixtureSession(fixture);
    const preview = await openPreview(t, fixture.origin, cookie);
    assert.equal(preview.schematic.version, version);
    return preview;
}

async function createConfig(socket, name) {
    const created = await requestPreview(socket, 'create_core_config', { name });
    assert.equal(created.ok, true, created.feedback);
    const { id } = created.data.server.core.configs.find(profile => profile.name === name);
    const opened = await requestPreview(socket, 'get_core_config', { id });
    assert.equal(opened.ok, true, opened.feedback);
    return { id, ...opened.result };
}

for (const version of ['1.6.2', '1.6.3']) {
    test(`validates the WaterWall ${version} release schematic`, async () => {
        const path = releaseSchematic(version);
        const schematic = JSON.parse(await readFile(path, 'utf8'));
        assert.equal(schematic.version, version);
        assert.equal(schematic.source.tag, `v${version}`);
        assert.deepEqual(Object.keys(schematic.packages).sort(), ['linux-aarch64', 'linux-x86_64']);
        execFileSync(process.env.WAVE_BACKEND, ['--check-schematic', path], { timeout });
    });
}

test('validates WaterWall 1.6.2 core and node settings when saving configs', async t => {
    const { socket } = await releasePreview(t, '1.6.2');

    for (const limit of [1, 256]) {
        const reply = await requestPreview(socket, 'apply_core_settings', {
            settings: { misc: { 'lwip-max-ooseq-pbufs': limit } },
        });
        assert.equal(reply.ok, true, reply.feedback);
        assert.equal(reply.data.core_settings.misc['lwip-max-ooseq-pbufs'], limit);
    }
    for (const limit of [0, 257]) {
        const reply = await requestPreview(socket, 'apply_core_settings', {
            settings: { misc: { 'lwip-max-ooseq-pbufs': limit } },
        });
        assert.equal(reply.ok, false);
        assert.match(reply.feedback, /lwip-max-ooseq-pbufs/);
    }

    const { id, config, revision } = await createConfig(socket, 'Ping options fixture');
    const savePing = (previousRevision, type, code) => requestPreview(socket, 'save_core_config', {
        id,
        revision: previousRevision,
        config: { ...config, nodes: [{
            name: 'Ping', type: 'PingClient', settings: { 'icmp-type': type, 'icmp-code': code },
        }] },
    });
    const namedPing = await savePing(revision, 'destination-unreachable', 'port-unreachable');
    assert.equal(namedPing.ok, true, namedPing.feedback);
    const numericPing = await savePing(namedPing.result.revision, 3, 255);
    assert.equal(numericPing.ok, true, numericPing.feedback);
    for (const [type, code] of [[8, 'port-unreachable'], [3, 256]]) {
        const invalid = await savePing(numericPing.result.revision, type, code);
        assert.equal(invalid.ok, false);
        assert.match(invalid.feedback, /icmp.code/i);
    }
});

test('validates WaterWall 1.6.3 node settings and preserves legacy node JSON', async t => {
    const { socket, schematic } = await releasePreview(t, '1.6.3');
    const { id, config, revision } = await createConfig(socket, 'PreConnect options fixture');
    const { nodes: definitions } = schematic;
    assert.equal(definitions.UdpStatelessSocket.legacy, true);
    for (const type of ['TcpListener', 'TcpUdpListener']) {
        assert.equal(definitions[type].fields.find(field => field.key === 'nodelay').default, true);
    }
    const save = (previousRevision, nodes) => requestPreview(socket, 'save_core_config', {
        id, revision: previousRevision, config: { ...config, nodes },
    });
    const legacyNodes = [
        { name: 'Old UDP listener', type: 'UdpStatelessSocket', settings: {
            'listen-address': '127.0.0.1', 'listen-port': 5353,
        } },
        { name: 'Old IP settings', type: 'IpOverrider', settings: {
            direction: 'up', mode: 'source-ip', ipv4: '192.0.2.10',
        } },
    ];
    const nodes = [
        { name: 'Pool', type: 'PreConnectClient' },
        { name: 'Receiver', type: 'PreConnectServer' },
        ...legacyNodes,
    ];
    const omitted = await save(revision, nodes);
    assert.equal(omitted.ok, true, omitted.feedback);

    const maxTimeout = 2 ** 31 - 1;
    const boundedNodes = [
        { ...nodes[0], settings: { 'minimum-unused': 64, 'unused-timeout-ms': 1 } },
        { ...nodes[1], settings: { 'initial-idle-timeout-ms': maxTimeout } },
        ...legacyNodes,
    ];
    const bounded = await save(omitted.result.revision, boundedNodes);
    assert.equal(bounded.ok, true, bounded.feedback);
    const reopened = await requestPreview(socket, 'get_core_config', { id });
    assert.equal(reopened.ok, true, reopened.feedback);
    assert.deepEqual(reopened.result.config.nodes, boundedNodes);

    for (const [index, key, value, message] of [
        [0, 'minimum-unused', 0, /Spare connections per worker/],
        [0, 'minimum-unused', 65, /Spare connections per worker/],
        [0, 'minimum-unused', 1.5, /Spare connections per worker/],
        [0, 'minimum-unused', JSON.rawJSON('1.0'), /Spare connections per worker/],
        [0, 'unused-timeout-ms', maxTimeout + 1, /Unused connection timeout/],
        [1, 'initial-idle-timeout-ms', 0, /Initial idle timeout/],
    ]) {
        const invalidNodes = structuredClone(boundedNodes);
        invalidNodes[index].settings[key] = value;
        const invalid = await save(bounded.result.revision, invalidNodes);
        assert.equal(invalid.ok, false);
        assert.match(invalid.feedback, message);
    }

    let updatedRevision = bounded.result.revision;
    for (const type of ['TcpConnector', 'TcpUdpConnector']) {
        const saveLingerLimit = limit => save(updatedRevision, [...boundedNodes, {
            name: 'Connector', type, settings: {
                address: '127.0.0.1', port: 8080, 'linger-max-discard-bytes': limit,
            },
        }]);
        for (const limit of [0, JSON.rawJSON('9223372036854775807')]) {
            const valid = await saveLingerLimit(limit);
            assert.equal(valid.ok, true, valid.feedback);
            updatedRevision = valid.result.revision;
        }
        for (const limit of [-1, JSON.rawJSON('9223372036854775808')]) {
            const invalid = await saveLingerLimit(limit);
            assert.equal(invalid.ok, false);
            assert.match(invalid.feedback, /Linger discard limit/);
        }
    }
});

async function stageCatalog(fixture, target, targetArchive) {
    const path = releaseSchematic(target);
    const bytes = await readFile(path);
    const schematic = JSON.parse(bytes);
    const blob = createHash('sha1').update(`blob ${bytes.length}\0`).update(bytes).digest('hex');
    const tools = join(fixture.cwd, 'release tools');
    const listingFile = join(tools, 'catalog.json');
    const archiveCall = join(tools, 'archive-call.txt');
    const archive = schematic.packages[packagePlatform].archive;
    const archiveUrl = `https://github.com/radkesvat/WaterWall/releases/download/v${target}/${archive}`;
    await mkdir(tools);
    await writeFile(listingFile, '[]');
    // Serve the repository blob and the unmodified official archive without network access.
    await writeFile(join(tools, 'curl'), [
        '#!/bin/sh',
        'for url do :; done',
        'case "$url" in',
        '  "https://api.github.com/repos/radkesvat/wave/contents/backend/schematics?ref=main")',
        '    cat "$WAVE_TEST_LISTING" ;;',
        `  "https://api.github.com/repos/radkesvat/wave/git/blobs/${blob}")`,
        '    cat "$WAVE_TEST_SCHEMATIC" ;;',
        `  "${archiveUrl}")`,
        '    printf "%s\\n" "$url" >> "$WAVE_TEST_ARCHIVE_CALL"',
        '    cat "$WAVE_TEST_ARCHIVE" ;;',
        '  *) exit 22 ;;',
        'esac',
        '',
    ].join('\n'), { mode: 0o700 });
    const env = {
        PATH: tools + delimiter + process.env.PATH,
        WAVE_TEST_LISTING: listingFile,
        WAVE_TEST_SCHEMATIC: path,
        WAVE_TEST_ARCHIVE: resolve(targetArchive),
        WAVE_TEST_ARCHIVE_CALL: archiveCall,
    };
    const publish = () => writeFile(listingFile, JSON.stringify([
        { name: `waterwall-${target}.json`, sha: blob, size: bytes.length, type: 'file' },
    ]));
    return { archiveCall, archiveUrl, bytes, env, publish };
}

async function exerciseUpgrade(t, { previous, target, previousBinary, targetArchive }) {
    const fixture = await authFixture(t, undefined, { encrypted: false });
    if (previous !== bundledVersion) {
        await selectRelease(fixture, previous);
    }
    const program = join(coreReleaseDir(fixture.backend, previous), 'Waterwall');
    await copyFile(previousBinary, program);
    await chmod(program, 0o700);
    const version = path => execFileSync(path, ['--version'], { cwd: fixture.cwd, encoding: 'utf8', timeout }).trim();
    assert.equal(version(program), `Waterwall version ${previous}`);
    const { archiveCall, archiveUrl, bytes, env, publish } = await stageCatalog(fixture, target, targetArchive);
    await fixture.start(env);
    let cookie = await fixtureSession(fixture);
    let { socket, initial, schematic } = await openPreview(t, fixture.origin, cookie);
    assert.equal(schematic.version, previous);
    assert.deepEqual(initial.server.core.available_versions,
        previous === bundledVersion ? [previous] : [previous, bundledVersion]);

    const send = (action, fields) => requestPreview(socket, action, fields);
    async function apply(action, fields) {
        const reply = await send(action, fields);
        assert.equal(reply.ok, true, reply.feedback);
        return reply;
    }
    const name = 'Release upgrade fixture';
    const created = await apply('create_core_config', { name, add_auth_nodes: true });
    const { id } = created.data.server.core.configs.find(profile => profile.name === name);
    const configAction = { config_id: id, node: usersNode };
    const originalUser = { id: '508', name: 'Existing fixture account', password: 'Old fixture passphrase 8BZt' };
    await apply('create_config_user', { ...configAction, user: originalUser });
    await apply('set_core_config_enabled', { id, enabled: true });
    const misc = { workers: 2, splice: false, 'tcp-tune': false, 'try-enabling-bbr': false };
    await apply('apply_core_settings', { settings: { misc } });
    const savedConfig = (await apply('get_core_config', { id })).result.config;

    const status = match => nextPreviewSnapshot(socket, frame => match(frame.data.server.core, frame), 15_000);
    async function start(current) {
        const started = status(core => core.state === 'running' || Boolean(core.error));
        await apply('start_core');
        const frame = await started;
        const core = frame.data.server.core;
        assert.equal(core.state, 'running', core.error);
        assert.equal(core.version, current);
        const access = core.configs.find(profile => profile.id === id).users_access[usersNode];
        assert.equal(access.source, 'live', access.reason);
        return { ...configAction, source: access.source, run_id: access.run_id };
    }
    async function stop() {
        const stopped = status(core => core.state === 'stopped');
        await apply('stop_core');
        return stopped;
    }
    async function liveUsers(scope) {
        const deadline = Date.now() + timeout;
        let reply;
        do {
            reply = await send('get_live_config_users', scope);
            if (reply.ok) return reply.result.users;
            await delay(100);
        } while (Date.now() < deadline);
        assert.fail(reply.feedback);
    }
    const accountIds = users => users.map(user => user.id).sort();
    assert.deepEqual(accountIds(await liveUsers(await start(previous))), [originalUser.id]);

    await status(core => !core.checking_updates);
    await publish();
    const discovered = status(core => !core.checking_updates && core.available_versions.includes(target));
    await apply('check_core_updates');
    const latest = (await discovered).data.server.core;
    assert.equal(latest.latest_version, target);
    assert.equal(latest.update_available, true);
    assert.deepEqual(await readFile(schematicFile(fixture.backend, target)), bytes);
    await assert.rejects(stat(archiveCall), { code: 'ENOENT' });
    const blocked = await send('update_core', { version: target });
    assert.equal(blocked.ok, false);
    assert.match(blocked.feedback, /stop WaterWall/i);
    await stop();

    const changed = status(core => core.version === target || Boolean(core.update_error));
    await apply('update_core', { version: target });
    const upgraded = await changed;
    assert.equal(upgraded.data.server.core.version, target, upgraded.data.server.core.update_error);
    assert.equal(upgraded.data.server.core.state, 'stopped');
    assert.equal(upgraded.schematic.version, target);
    assert.equal(await readFile(archiveCall, 'utf8'), `${archiveUrl}\n`);
    assert.equal(version(join(coreReleaseDir(fixture.backend, target), 'Waterwall')), `Waterwall version ${target}`);
    assert.equal(JSON.parse(await readFile(fixture.database, 'utf8')).waterwall_version, target);
    assert.deepEqual(upgraded.data.core_settings.misc, misc);
    assert.deepEqual((await apply('get_core_config', { id })).result.config, savedConfig);
    assert.deepEqual(accountIds((await apply('get_config_users', configAction)).result.users), [originalUser.id]);

    const logs = status((_core, frame) => frame.data.logs.some(log =>
        log.source === 'core' && log.message === `Starting Waterwall version ${target}`));
    const scope = await start(target);
    await logs;
    const carriedUser = (await liveUsers(scope))[0];
    assert.equal(carriedUser.id, originalUser.id);
    assert.equal(carriedUser.name, originalUser.name);
    const nextUser = { id: '509', password: 'New fixture passphrase 9WGn' };
    const liveCreated = await apply('create_live_config_user', { ...scope, user: nextUser });
    assert.equal(liveCreated.result.outcome, 'applied');
    await stop();

    await fixture.stop();
    await fixture.start(env);
    cookie = await fixtureSession(fixture, { setup: false });
    ({ socket, initial, schematic } = await openPreview(t, fixture.origin, cookie));
    assert.equal(schematic.version, target);
    assert.equal(initial.server.core.version, target);
    const accounts = [originalUser.id, nextUser.id];
    assert.deepEqual(accountIds((await apply('get_config_users', configAction)).result.users), accounts);
    await status(core => !core.checking_updates);
    await apply('update_core', { version: previous });
    assert.deepEqual(accountIds(await liveUsers(await start(previous))), accounts);
    await stop();
    assert.equal(await readFile(archiveCall, 'utf8'), `${archiveUrl}\n`);
}

for (const [previous, target, executableEnv, archiveEnv] of [
    ['1.6.0', '1.6.2', 'WAVE_WATERWALL_V160', 'WAVE_WATERWALL_V162_ARCHIVE'],
    ['1.6.2', '1.6.3', 'WAVE_WATERWALL_V162', 'WAVE_WATERWALL_V163_ARCHIVE'],
]) {
    const previousBinary = process.env[executableEnv];
    const targetArchive = process.env[archiveEnv];
    test(`upgrades a running WaterWall ${previous} deployment to ${target} using the official archive`, {
        skip: process.platform === 'linux' && packagePlatform && previousBinary && targetArchive ? false
            : `On Linux x64 or arm64, set ${executableEnv} and ${archiveEnv} to the matching executable and archive.`,
        timeout: 75_000,
    }, t => exerciseUpgrade(t, { previous, target, previousBinary, targetArchive }));
}
