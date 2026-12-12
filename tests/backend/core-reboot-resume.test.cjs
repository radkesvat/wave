const assert = require('node:assert/strict');
const { readFile, unlink, writeFile } = require('node:fs/promises');
const { basename, dirname, join } = require('node:path');
const { test } = require('node:test');
const { setTimeout: delay } = require('node:timers/promises');
const { isDeepStrictEqual } = require('node:util');
const { assertPackedCoreLaunch, authFixture, fixtureSession, nextPreviewSnapshot, openPreview, requestPreview, seedCore, timeout } =
    require('./auth_fixture.cjs');

const previousBoot = '00000000-0000-4000-8000-000000000001';
const linuxOnly = { skip: process.platform !== 'linux' };
const sink = { name: 'Original sink', type: 'BlackHole' };

async function waitForLaunch(file, previousPid) {
    const deadline = Date.now() + timeout;
    for (;;) {
        try {
            const launch = JSON.parse(await readFile(file, 'utf8'));
            if (launch.pid !== previousPid) return launch;
        } catch (error) {
            if (error.code !== 'ENOENT' && !(error instanceof SyntaxError)) throw error;
        }
        assert.ok(Date.now() < deadline, 'Expected a WaterWall process launch.');
        await delay(25);
    }
}

async function rebootFixture(t) {
    const fixture = await authFixture(t, undefined, { encrypted: false });
    const core = await seedCore(fixture.backend, { executable: true, observeShutdown: true });
    const currentBoot = (await readFile('/proc/sys/kernel/random/boot_id', 'utf8')).trim();
    assert.notEqual(currentBoot, previousBoot);
    let client;
    let observer;

    const coreState = frame => frame.data.server.core;
    async function startWave(setup = false) {
        await fixture.start();
        const session = await fixtureSession(fixture, { setup });
        client = await openPreview(t, fixture.origin, session);
        observer = await openPreview(t, fixture.origin, session);
        return observer.initial.server.core;
    }
    const initial = await startWave(true);
    const send = (action, fields) => requestPreview(client.socket, action, fields);
    async function resumeRecord() {
        return JSON.parse(await readFile(fixture.database, 'utf8')).core_reboot_resume;
    }
    async function launchRecord() {
        return (await resumeRecord())?.launch;
    }
    async function perform(action, fields) {
        const reply = await send(action, fields);
        assert.equal(reply.ok, true, reply.feedback);
        return reply;
    }
    function watch(predicate) {
        return nextPreviewSnapshot(observer.socket, frame => predicate(coreState(frame)), 15_000).then(coreState);
    }
    function bootOutcome(state) {
        const finished = core => ['resumed', 'failed', 'kept_stopped'].includes(core.reboot_resume.status);
        return finished(state) ? state : watch(finished);
    }
    async function restartWave({ coldBoot = false, crash = false, interrupt = false, beforeStart } = {}) {
        const signal = crash ? 'SIGKILL' : interrupt ? 'SIGINT' : 'SIGTERM';
        const stopped = await fixture.stop(signal);
        assert.deepEqual(stopped, signal === 'SIGTERM' ? [0, null] : [null, signal], fixture.stderr);
        await beforeStart?.();
        if (coldBoot) {
            const data = JSON.parse(await readFile(fixture.database, 'utf8'));
            // Only replace the previous boot marker, so startup still uses the real Linux detector.
            data.core_reboot_resume.boot_id = previousBoot;
            await writeFile(fixture.database, JSON.stringify(data));
        }
        return startWave();
    }
    const storage = new Map();
    async function createConfig(name, enabled = true, nodes = [sink]) {
        const created = coreState(await perform('create_core_config', { name }));
        const { id, storage_id } = created.configs.find(row => row.name === name);
        storage.set(name, storage_id);
        const { result: { config, revision } } = await perform('get_core_config', { id });
        await perform('save_core_config', { id, config: { ...config, nodes }, revision });
        if (enabled) await perform('set_core_config_enabled', { id, enabled });
        return id;
    }
    async function startCore(previousPid) {
        const running = watch(state => state.state === 'running');
        await perform('start_core');
        await running;
        const launched = await waitForLaunch(core.processFile, previousPid);
        const { configs: _, ...settings } = launched.settings;
        const deadline = Date.now() + 15_000;
        for (;;) {
            const record = await launchRecord();
            if (record && isDeepStrictEqual(record.settings, settings) &&
                isDeepStrictEqual(record.configs.map(config => config.name), launched.configNames.map(name => storage.get(name)))) {
                return launched;
            }
            assert.ok(Date.now() < deadline, 'Expected Wave to remember the healthy WaterWall launch.');
            await delay(50);
        }
    }
    async function stopCore() {
        const stopped = watch(state => state.state === 'stopped');
        const reply = await perform('stop_core');
        return { requested: coreState(reply), stopped: await stopped };
    }
    async function setResume(enabled) {
        const reply = await perform('set_core_reboot_resume', { enabled });
        assert.equal(coreState(reply).reboot_resume.enabled, enabled);
    }
    async function assertKeptStopped(lastLaunch) {
        await delay(650);
        assert.equal(coreState(await perform('refresh')).state, 'stopped');
        assert.deepEqual(JSON.parse(await readFile(core.processFile, 'utf8')), lastLaunch);
    }
    const getConfig = async id => (await perform('get_core_config', { id })).result;
    const file = name => join(core.configDir, storage.get(name), 'config.json');
    return { core, initial, fixture, file, getConfig, perform, createConfig, startCore, stopCore,
        restartWave, assertKeptStopped, setResume, bootOutcome, watch, send, launchRecord, resumeRecord };
}

test('resumes the last healthy launch after Wave crashes and after a host reboot', linuxOnly, async t => {
    const wave = await rebootFixture(t);
    await wave.setResume(false);
    const node = 'Subscriber accounts';
    const gateway = await wave.createConfig('Gateway', true, [sink, { name: node, type: 'AuthenticationServer' }]);
    const monitor = await wave.createConfig('Monitor');
    const staged = await wave.createConfig('Staged config', false);
    const monitorFile = wave.file('Monitor');
    const monitorConfig = (await readFile(monitorFile, 'utf8')).padEnd(256 * 1024 + 1, ' ');
    await writeFile(monitorFile, monitorConfig);
    const effective = { misc: { workers: 2 } };
    const stagedSettings = { misc: { workers: 3 } };
    await wave.perform('apply_core_settings', { settings: effective });
    const prior = await wave.startCore();
    const priorRecord = await wave.launchRecord();
    const statsScope = { config_id: gateway, node };
    const { result: { options, port } } = await wave.perform('user_stats_get_options', statsScope);
    const base_path = '/reboot-stats';
    await wave.perform('user_stats_set_options', { ...statsScope, previous_options: options, base_path, port, enabled: true });
    const saved = await wave.getConfig(gateway);
    assert.notEqual(saved.revision, priorRecord.configs[0].revision);
    assert.deepEqual(await wave.launchRecord(), {
        ...priorRecord, configs: [{ ...priorRecord.configs[0], revision: saved.revision }, ...priorRecord.configs.slice(1)],
    });
    assert.deepEqual(JSON.parse(await readFile(wave.core.processFile, 'utf8')), prior);
    const draft = { ...saved.config, nodes: [...saved.config.nodes, { name: 'Draft sink', type: 'BlackHole' }] };
    await wave.perform('save_core_config_draft', {
        id: gateway, config: draft, base_revision: saved.revision, revision: null,
    });
    await wave.perform('apply_core_settings', { settings: stagedSettings });
    await wave.perform('set_core_config_enabled', { id: staged, enabled: true });
    await wave.setResume(true);

    const sameBoot = await wave.bootOutcome(await wave.restartWave({ crash: true }));
    assert.equal(sameBoot.reboot_resume.enabled, true);
    assert.equal(sameBoot.reboot_resume.status, 'resumed', sameBoot.reboot_resume.message);
    assert.match(sameBoot.reboot_resume.message, /resumed when Wave started/i);
    assert.equal(sameBoot.state, 'running');
    const restarted = await waitForLaunch(wave.core.processFile, prior.pid);
    assertPackedCoreLaunch(restarted, effective, ['Gateway', 'Monitor']);

    const resumed = await wave.bootOutcome(await wave.restartWave({ coldBoot: true }));
    assert.equal(resumed.reboot_resume.status, 'resumed', resumed.reboot_resume.message);
    assert.match(resumed.reboot_resume.message, /resumed after the host restarted/i);
    if (resumed.reboot_resume.booted_at) {
        assert.ok(Number.isFinite(Date.parse(resumed.reboot_resume.booted_at)));
    }
    assert.equal(resumed.reboot_resume.enabled, true);
    assert.equal(resumed.state, 'running');
    assert.deepEqual(resumed.configs.filter(row => row.active).map(row => row.id), [gateway, monitor]);
    assert.ok(resumed.configs.find(row => row.id === staged).enabled);
    const launched = await waitForLaunch(wave.core.processFile, restarted.pid);
    assertPackedCoreLaunch(prior, effective, ['Gateway', 'Monitor']);
    assertPackedCoreLaunch(launched, effective, ['Gateway', 'Monitor']);
    const graph = await wave.getConfig(gateway);
    assert.deepEqual(graph.config, saved.config);
    assert.deepEqual(graph.draft.config, draft);
    const { result: resumedStats } = await wave.perform('user_stats_get_options', statsScope);
    assert.equal(resumedStats.enabled, true);
    assert.equal(resumedStats.base_path, base_path);
    assert.equal(resumedStats.port, port);
    const page = await fetch(new URL(`${base_path}/1`, wave.fixture.origin), { signal: AbortSignal.timeout(timeout) });
    assert.equal(page.status, 200);
    const { data } = await wave.perform('refresh');
    assert.deepEqual(data.core_settings, stagedSettings);

    const { requested, stopped } = await wave.stopCore();
    assert.deepEqual(requested.reboot_resume, { enabled: true });
    assert.deepEqual(stopped.reboot_resume, { enabled: true });
    const stoppedBoot = await wave.restartWave();
    assert.equal(stoppedBoot.reboot_resume.enabled, true);
    assert.equal(stoppedBoot.state, 'stopped');
    assert.equal(stoppedBoot.reboot_resume.status, 'kept_stopped');
    await wave.assertKeptStopped(launched);
    const stoppedAfterReboot = await wave.restartWave({ coldBoot: true });
    assert.equal(stoppedAfterReboot.reboot_resume.status, 'kept_stopped');
    await wave.assertKeptStopped(launched);

    // An already-connected observer must receive the cleared outcome after a healthy
    // manual start, without sending a refresh or reconnecting.
    const manualOutcome = wave.watch(state => state.state === 'running' && !state.reboot_resume.status);
    await wave.startCore(launched.pid);
    assert.deepEqual((await manualOutcome).reboot_resume, { enabled: true });
});

test('resumes by default and preserves an explicit opt-out across backend restarts and host reboots', linuxOnly, async t => {
    const wave = await rebootFixture(t);
    assert.equal(wave.initial.reboot_resume.enabled, true);
    assert.equal(wave.initial.state, 'stopped');
    await wave.createConfig('Gateway');
    const first = await wave.startCore();
    const defaultBoot = await wave.bootOutcome(await wave.restartWave());
    assert.equal(defaultBoot.reboot_resume.enabled, true);
    assert.equal(defaultBoot.reboot_resume.status, 'resumed', defaultBoot.reboot_resume.message);
    assert.equal(defaultBoot.state, 'running');
    const resumed = await waitForLaunch(wave.core.processFile, first.pid);

    const malformed = await wave.send('set_core_reboot_resume', { enabled: 'true' });
    assert.equal(malformed.ok, false);
    assert.equal(malformed.data.server.core.reboot_resume.enabled, true);
    await wave.setResume(false);
    const sameBoot = await wave.restartWave();
    assert.equal(sameBoot.reboot_resume.enabled, false);
    await wave.assertKeptStopped(resumed);

    const disabledBoot = await wave.restartWave({ coldBoot: true });
    assert.equal(disabledBoot.reboot_resume.enabled, false);
    await wave.assertKeptStopped(resumed);
    await wave.setResume(true);
    const reenabled = await wave.restartWave();
    assert.equal(reenabled.reboot_resume.status, 'kept_stopped');
    await wave.assertKeptStopped(resumed);
});

test('recovering accounts disarms a saved launch across host reboots even for a launch-only graph', linuxOnly, async t => {
    const wave = await rebootFixture(t);
    const name = 'Accounts recovery';
    const id = await wave.createConfig(name, true, [{ name: 'Accounts', type: 'AuthenticationServer' }, sink]);
    const { config } = await wave.getConfig(id);
    const primary = join(dirname(wave.fixture.backend), config.nodes[0].settings['db-path']);
    const backup = '{"users":[{"id":"18","password":"old-account"}]}';
    const graph = wave.file(name);
    // The core can still run a graph above the 256 KiB editor limit.
    await writeFile(graph, (await readFile(graph, 'utf8')).padEnd(300 * 1024, ' '));
    const launch = await wave.startCore();
    const recovered = await wave.restartWave({
        coldBoot: true,
        beforeStart: async () => {
            await writeFile(primary + '.backup', backup, { mode: 0o600 });
            await writeFile(primary, '{"users":[');
        },
    });
    assert.equal(recovered.state, 'stopped');
    assert.match(recovered.reboot_resume.message, /AuthenticationServer database needs review/);
    assert.equal(await readFile(primary, 'utf8'), backup);
    assert.equal(await wave.launchRecord(), undefined);
    const again = await wave.restartWave({ coldBoot: true });
    assert.equal(again.reboot_resume.status, 'kept_stopped');
    await wave.assertKeptStopped(launch);
});

test('refuses missing or externally changed launch files and does not retry on the same boot', linuxOnly, async t => {
    const wave = await rebootFixture(t);
    const name = 'Required gateway';
    await wave.createConfig(name);
    await wave.setResume(true);
    const first = await wave.startCore();
    const file = wave.file(name);
    const [record] = (await wave.launchRecord()).configs;
    assert.equal(record.name, basename(dirname(file)));
    assert.equal(record.display_name, name);
    const saved = await readFile(file);
    const failed = await wave.bootOutcome(await wave.restartWave({
        coldBoot: true, beforeStart: () => unlink(file),
    }));
    assert.equal(failed.reboot_resume.status, 'failed');
    assert.equal(failed.state, 'stopped');
    assert.match(failed.reboot_resume.message, /Required gateway/);
    assert.match(failed.reboot_resume.message, /recovered configuration/);
    assert.deepEqual(await readFile(file), saved);
    assert.notEqual(failed.reboot_resume.retryable, true);
    assert.equal((await wave.resumeRecord()).attempts, 1);
    await wave.assertKeptStopped(first);

    const sameBoot = await wave.restartWave();
    assert.equal(sameBoot.state, 'stopped');
    assert.equal(sameBoot.reboot_resume.enabled, true);
    assert.equal(sameBoot.reboot_resume.status, 'failed');
    assert.equal(sameBoot.reboot_resume.message, failed.reboot_resume.message);
    assert.equal((await wave.resumeRecord()).attempts, 1, 'Validation failure must not spend further attempts.');
    await wave.assertKeptStopped(first);

    const altered = JSON.parse(saved);
    altered.nodes[0].name = 'External edit';
    const changed = await wave.bootOutcome(await wave.restartWave({
        coldBoot: true, beforeStart: () => writeFile(file, JSON.stringify(altered)),
    }));
    assert.equal(changed.reboot_resume.status, 'failed');
    assert.match(changed.reboot_resume.message, /Required gateway.*changed/i);
    await wave.assertKeptStopped(first);

    const commented = '// External comment\n' + saved;
    const unsupported = await wave.bootOutcome(await wave.restartWave({
        coldBoot: true, beforeStart: () => writeFile(file, commented),
    }));
    assert.equal(unsupported.reboot_resume.status, 'failed');
    assert.equal(unsupported.state, 'stopped');
    const message = `Config "${name}" contains WaterWall variables or JSON comments. ` +
        'Resolve the variables and remove the comments, then try again.';
    assert.equal(unsupported.startup_error, message);
    assert.ok(unsupported.reboot_resume.message.includes(message), unsupported.reboot_resume.message);
    assert.equal(await readFile(file, 'utf8'), commented);
    await wave.assertKeptStopped(first);
});

test('limits failed automatic launches to five Wave starts and allows a manual recovery', linuxOnly, async t => {
    const wave = await rebootFixture(t);
    await wave.createConfig('Gateway');
    await wave.setResume(true);
    const first = await wave.startCore();
    const attempts = join(dirname(wave.fixture.backend), 'fixture-failed-launches');
    const failingCore = '#!/bin/sh\nprintf "%s\\n" "$$" >> fixture-failed-launches\nexit 17\n';
    let failed;
    for (let attempt = 1; attempt <= 5; ++attempt) {
        failed = await wave.bootOutcome(await wave.restartWave({
            beforeStart: attempt === 1 ? () => writeFile(wave.core.program, failingCore) : undefined,
        }));
        assert.equal(failed.reboot_resume.status, 'failed');
        assert.equal(failed.state, 'stopped');
        assert.equal(failed.reboot_resume.enabled, true);
        assert.equal((await wave.resumeRecord()).attempts, attempt);
        assert.equal((await readFile(attempts, 'utf8')).trim().split('\n').length, attempt);
        if (attempt < 5) {
            assert.equal(failed.reboot_resume.retryable, true);
            assert.ok(failed.reboot_resume.message.includes('attempt ' + attempt + ' of 5'));
            assert.match(failed.reboot_resume.message, /retry when it next starts/i);
        } else {
            assert.notEqual(failed.reboot_resume.retryable, true);
            assert.match(failed.reboot_resume.message, /failed after 5 attempts.*manually/i);
        }
        await wave.assertKeptStopped(first);
        assert.equal((await readFile(attempts, 'utf8')).trim().split('\n').length, attempt,
            'No further attempts during the same Wave session.');
    }

    const launchAttempts = await readFile(attempts, 'utf8');
    const sameBoot = await wave.restartWave();
    assert.equal(sameBoot.state, 'stopped');
    assert.equal(sameBoot.reboot_resume.message, failed.reboot_resume.message);
    await wave.assertKeptStopped(first);
    assert.equal(await readFile(attempts, 'utf8'), launchAttempts, 'A sixth start is blocked.');

    const record = await wave.launchRecord();
    const changedSettings = { misc: { workers: 3 } };
    await wave.perform('apply_core_settings', { settings: changedSettings });
    await writeFile(wave.core.program, '#!/bin/sh\nsleep 2\nexit 17\n');
    const running = wave.watch(state => state.state === 'running');
    await wave.perform('start_core');
    await running;
    const shortLived = await wave.watch(state => state.state === 'stopped');
    assert.equal(shortLived.reboot_resume.status, 'failed');
    assert.deepEqual(await wave.launchRecord(), record, 'A short-lived manual start does not replace the last launch.');

    await seedCore(wave.fixture.backend, { executable: true, observeShutdown: true });
    const manualOutcome = wave.watch(state => state.state === 'running' && !state.reboot_resume.status);
    const manual = await wave.startCore(first.pid);
    assert.deepEqual((await manualOutcome).reboot_resume, { enabled: true });
    assert.equal((await wave.resumeRecord()).attempts ?? 0, 0);
    assertPackedCoreLaunch(manual, changedSettings, first.configNames);
    const rearmed = await wave.bootOutcome(await wave.restartWave());
    assert.equal(rearmed.reboot_resume.status, 'resumed', rearmed.reboot_resume.message);
    assert.equal(rearmed.state, 'running');
    assert.equal((await wave.resumeRecord()).attempts ?? 0, 0);
    const restored = await waitForLaunch(wave.core.processFile, manual.pid);
    assertPackedCoreLaunch(restored, changedSettings, first.configNames);

    const restartOutcome = wave.watch(state => state.state === 'running' && !state.reboot_resume.status);
    await wave.perform('restart_core');
    const restarted = await waitForLaunch(wave.core.processFile, restored.pid);
    assert.deepEqual((await restartOutcome).reboot_resume, { enabled: true });
    assertPackedCoreLaunch(restarted, changedSettings, first.configNames);
});

test('retries interrupted starts, migrates legacy failures, and resets after success or host reboot', linuxOnly, async t => {
    const wave = await rebootFixture(t);
    await wave.createConfig('Gateway');
    const first = await wave.startCore();

    const assertStarting = async (core, attempt) => {
        assert.equal(core.reboot_resume.status, 'starting', core.reboot_resume.message);
        assert.ok(core.reboot_resume.message.includes('attempt ' + attempt + ' of 5'));
        assert.equal((await wave.resumeRecord()).attempts, attempt);
    };

    // The old release's terminal interruption message must not strand existing users.
    const legacy = await wave.restartWave({ beforeStart: async () => {
        const db = JSON.parse(await readFile(wave.fixture.database, 'utf8'));
        delete db.core_reboot_resume.attempts;
        db.core_reboot_resume.outcome = {
            status: 'failed',
            message: 'Automatic WaterWall start failed because Wave stopped before confirming WaterWall startup.',
        };
        await writeFile(wave.fixture.database, JSON.stringify(db));
    } });
    await assertStarting(legacy, 2);
    const afterInterrupt = await wave.restartWave({ interrupt: true });
    await assertStarting(afterInterrupt, 3);
    const afterCrash = await wave.restartWave({ crash: true });
    await assertStarting(afterCrash, 4);
    const healthy = await wave.bootOutcome(afterCrash);
    assert.equal(healthy.reboot_resume.status, 'resumed', healthy.reboot_resume.message);
    assert.equal((await wave.resumeRecord()).attempts ?? 0, 0);
    await waitForLaunch(wave.core.processFile, first.pid);

    // Every interruption consumes one persisted attempt, including SIGINT and SIGKILL.
    let starting = await wave.restartWave();
    await assertStarting(starting, 1);
    for (let attempt = 2; attempt <= 5; ++attempt) {
        starting = await wave.restartWave({ interrupt: true });
        await assertStarting(starting, attempt);
    }
    const blocked = await wave.restartWave({ interrupt: true });
    assert.equal(blocked.state, 'stopped');
    assert.equal(blocked.reboot_resume.status, 'failed');
    assert.match(blocked.reboot_resume.message, /failed after 5 attempts.*stopped before confirming.*manually/i);
    assert.equal((await wave.resumeRecord()).attempts, 5);
    const previousLaunch = JSON.parse(await readFile(wave.core.processFile, 'utf8'));
    const stillBlocked = await wave.restartWave();
    assert.equal(stillBlocked.reboot_resume.message, blocked.reboot_resume.message);
    await wave.assertKeptStopped(previousLaunch);

    const rebooted = await wave.restartWave({ coldBoot: true });
    await assertStarting(rebooted, 1);
    // Stopping the core explicitly during the observation window clears the resume
    // intent and budget instead of recording another interrupted attempt.
    if (rebooted.state !== 'running') await wave.watch(state => state.state === 'running');
    const { stopped } = await wave.stopCore();
    assert.deepEqual(stopped.reboot_resume, { enabled: true });
    assert.equal((await wave.resumeRecord()).attempts ?? 0, 0);
    assert.equal(await wave.launchRecord(), undefined);
    const stoppedAgain = await wave.restartWave();
    assert.equal(stoppedAgain.reboot_resume.status, 'kept_stopped');
    assert.equal(stoppedAgain.state, 'stopped');
});

test('resumes accepted drafts and waits for explicit recovery of a failed draft', linuxOnly, async t => {
    const wave = await rebootFixture(t);
    const id = await wave.createConfig('Gateway');
    await wave.setResume(true);
    const first = await wave.startCore();
    const { config } = await wave.getConfig(id);
    const accepted = { ...config, nodes: [{ name: 'Accepted sink', type: 'BlackHole' }] };
    const rejected = { ...config, nodes: [{ name: 'Rejected sink', type: 'BlackHole' }] };
    async function propose(candidate) {
        const { revision: base_revision } = await wave.getConfig(id);
        const { result: { draft } } = await wave.perform('save_core_config_draft', {
            id, config: candidate, base_revision, revision: null,
        });
        const { result: { token } } = await wave.perform('preflight_core_config_draft', {
            id, revision: draft.revision,
        });
        assert.equal(typeof token, 'string');
        return token;
    }

    const acceptedToken = await propose(accepted);
    const confirmed = wave.watch(state => state.state === 'running' && !state.draft_apply &&
        !state.configs.find(row => row.id === id).has_draft);
    await wave.perform('apply_core_config_draft', { id, token: acceptedToken });
    await confirmed;
    const appliedLaunch = await waitForLaunch(wave.core.processFile, first.pid);
    const beforeFailure = await wave.bootOutcome(await wave.restartWave({ coldBoot: true }));
    assert.equal(beforeFailure.reboot_resume.status, 'resumed', beforeFailure.reboot_resume.message);
    const resumedLaunch = await waitForLaunch(wave.core.processFile, appliedLaunch.pid);
    assert.deepEqual((await wave.getConfig(id)).config, accepted);

    const rejectedToken = await propose(rejected);
    await writeFile(wave.core.program, '#!/bin/sh\nexit 17\n');
    const recoveryAvailable = wave.watch(state => state.draft_apply?.state === 'recovery_available');
    await wave.perform('apply_core_config_draft', { id, token: rejectedToken });
    await recoveryAvailable;
    const putCoreBack = () => seedCore(wave.fixture.backend, { executable: true, observeShutdown: true });
    const blocked = await wave.bootOutcome(await wave.restartWave({ coldBoot: true, beforeStart: putCoreBack }));
    assert.equal(blocked.reboot_resume.status, 'failed');
    assert.match(blocked.reboot_resume.message, /draft restart still needs attention/i);
    assert.equal(blocked.draft_apply.state, 'recovery_available');
    await wave.assertKeptStopped(resumedLaunch);

    const recovered = wave.watch(state => state.state === 'running' && !state.draft_apply);
    await wave.perform('recover_core_config_draft', { id });
    await recovered;
    const recoveredLaunch = await waitForLaunch(wave.core.processFile, resumedLaunch.pid);
    const afterRecovery = await wave.bootOutcome(await wave.restartWave({ coldBoot: true }));
    assert.equal(afterRecovery.reboot_resume.status, 'resumed', afterRecovery.reboot_resume.message);
    const returned = await waitForLaunch(wave.core.processFile, recoveredLaunch.pid);
    const { configs: _, ...originalSettings } = first.settings;
    assertPackedCoreLaunch(returned, originalSettings, first.configNames);
    const graph = await wave.getConfig(id);
    assert.deepEqual(graph.config, accepted);
    assert.deepEqual(graph.draft.config, rejected);
});
