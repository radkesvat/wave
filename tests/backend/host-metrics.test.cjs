const assert = require('node:assert/strict');
const { execFile } = require('node:child_process');
const { appendFile, chown, mkdir, mkdtemp, readFile, readdir, rm, rmdir, stat, writeFile } = require('node:fs/promises');
const { tmpdir } = require('node:os');
const { join } = require('node:path');
const { test } = require('node:test');
const { promisify } = require('node:util');
const { crc32 } = require('node:zlib');
const { authFixture, fixtureSession, nextPreviewSnapshot, openPreview, timeout } = require('./auth_fixture.cjs');

const linuxOnly = { skip: process.platform !== 'linux' };
const unprivilegedUser = process.getuid?.() === 0 ? { uid: 65534, gid: 65534 } : undefined;
const run = promisify(execFile);
const sampleInterval = 500;
const day = 24 * 60 * 60 * 1000;
const histories = ['cpu_history', 'memory_history', 'upload_history', 'download_history'];
const metrics = ['cpu_percent', 'memory_used_gib', 'upload_rate', 'download_rate'];

async function metricsFixture(t, runAs) {
    const root = await mkdtemp(join(tmpdir(), 'wave-host-metrics-'));
    const instances = [];
    t.after(async () => {
        try {
            await Promise.all(instances.map(panel => panel.fixture.stop()));
        } finally {
            await rm(root, { recursive: true, force: true });
        }
    });
    if (runAs) await chown(root, runAs.uid, runAs.gid);
    return {
        root,
        async open(basePath, metricsRoot = root) {
            const panel = await instance(t, metricsRoot, basePath, runAs);
            instances.push(panel);
            return panel;
        },
    };
}

async function instance(t, metricsRoot, basePath, runAs) {
    const fixture = await authFixture(t, undefined, { encrypted: false, basePath, metricsRoot, runAs });
    let cookie;
    let preview;
    async function start(setup = true, env) {
        await fixture.start(env);
        cookie = await fixtureSession(fixture, { setup });
        preview = await openPreview(t, fixture.origin, cookie, fixture.basePath);
        return preview.initial.server;
    }
    async function waitFor(match) {
        if (match(preview.initial.server)) return preview.initial.server;
        const reply = await nextPreviewSnapshot(preview.socket, frame => match(frame.data.server), timeout);
        return reply.data.server;
    }
    async function request(query, { signedIn = true, prefix = fixture.basePath, endpoint = 'history' } = {}) {
        const url = new URL(`${prefix}/metrics/${endpoint}?${new URLSearchParams(query)}`, fixture.origin);
        return fetch(url, {
            headers: signedIn ? { Cookie: cookie } : {},
            redirect: 'manual', signal: AbortSignal.timeout(timeout),
        });
    }
    async function history(from_ms, to_ms, buckets = 720) {
        const response = await request({ from_ms, to_ms, buckets });
        assert.equal(response.status, 200, response.ok ? undefined : await response.text());
        return response.json();
    }
    async function minutes(from_ms, to_ms) {
        const response = await request({ from_ms, to_ms }, { endpoint: 'minutes' });
        assert.equal(response.status, 200, response.ok ? undefined : await response.text());
        assert.equal(response.headers.get('Content-Type'), 'application/octet-stream');
        const body = Buffer.from(await response.arrayBuffer());
        assert.equal(body.toString('ascii', 0, 8), 'WAVEMIN1');
        assert.equal(body.readBigUInt64LE(8), BigInt(from_ms));
        assert.equal(body.readBigUInt64LE(16), BigInt(to_ms));
        assert.equal((body.length - 24) % 152, 0);
        const points = [];
        for (let offset = 24; offset < body.length; offset += 152) {
            const row = body.subarray(offset, offset + 152);
            const flags = row.readUInt32LE(20);
            assert.ok(flags <= 3);
            const point = {
                start_ms: Number(row.readBigUInt64LE()), end_ms: Number(row.readBigUInt64LE(8)),
                count: row.readUInt32LE(16), break_before: Boolean(flags & 1), continuous: Boolean(flags & 2),
            };
            for (const [i, name] of metrics.entries()) {
                const pos = 24 + i * 32;
                const count = Number(row.readBigUInt64LE(pos + 24));
                point[name] = count ? aggregate(row.readDoubleLE(pos), row.readDoubleLE(pos + 8),
                    row.readDoubleLE(pos + 16), count) : null;
            }
            points.push(point);
        }
        return points;
    }
    return { fixture, start, waitFor, request, history, minutes };
}

function archiveFile(time) {
    return `${new Date(time).toISOString().slice(0, 10)}.ndjson`;
}

function binaryFile(time) {
    return `${new Date(time).toISOString().slice(0, 10)}.v1.bin`;
}

async function rawSamples(archive, files) {
    const raw = [];
    for (const file of files) {
        const contents = await readFile(join(archive, file));
        for (let offset = 0; offset + 48 <= contents.length; offset += 48) {
            const row = contents.subarray(offset, offset + 48);
            assert.equal(row.readUInt32LE(44), crc32(row.subarray(0, 44)));
            const values = metrics.map((_, index) => row.readDoubleLE(8 + 8 * index));
            raw.push(sample(Number(row.readBigUInt64LE()), row.readUInt32LE(40) === 1,
                values.map(value => value === -1 ? null : value)));
        }
    }
    return raw;
}

function assertSharedSample(first, second, time) {
    assert.ok(first.history_times_ms.includes(time));
    assert.ok(second.history_times_ms.includes(time), 'Both panels show the same archived sample time.');
    const firstIndex = first.history_times_ms.indexOf(time);
    const secondIndex = second.history_times_ms.indexOf(time);
    for (const key of histories) {
        assert.equal(first[key].length, first.history_times_ms.length, key);
        assert.equal(second[key].length, second.history_times_ms.length, key);
        assert.equal(second[key][secondIndex], first[key][firstIndex], key);
    }
    assert.equal(first.history_breaks[firstIndex], second.history_breaks[secondIndex]);
}

test('coordinates a single host metrics writer and preserves the archive across process takeover', linuxOnly, async t => {
    const { root, open } = await metricsFixture(t);
    const writer = await open('/writer');
    const reader = await open('/reader');
    // Choose a process timezone in which the current local day differs from UTC.
    const zone = new Date().getUTCHours() < 12 ? 'UTC+12' : 'UTC-14';
    await writer.start(true, { TZ: zone });
    await reader.start();
    const sharedSample = await writer.waitFor(server => server.metrics_recording === true &&
        server.history_times_ms.length >= 4);
    const target = sharedSample.history_times_ms.at(-1);
    const affected = await reader.waitFor(server => server.metrics_recording === true &&
        server.history_times_ms?.includes(target));
    assertSharedSample(sharedSample, affected, target);
    const lockPath = join(root, 'run', 'metrics.lock');
    const lockInode = (await stat(lockPath)).ino;
    const lockProbe = () => run('flock', ['-n', '-E', '42', lockPath, 'true']);
    await assert.rejects(lockProbe(), { code: 42 });

    const from = sharedSample.history_times_ms[0];
    const before = await reader.history(from, target + 1);
    assert.equal(before.resolution_ms, sampleInterval);
    assert.ok(before.points.length >= 4);
    for (const point of before.points) {
        assert.equal(point.count, 1);
        assert.equal(point.start_ms, point.end_ms);
    }
    assert.deepEqual(before.points.map(point => point.start_ms), sharedSample.history_times_ms);
    assert.ok(before.points.slice(1).some((point, index) =>
        Math.abs(point.start_ms - before.points[index].start_ms - sampleInterval) < 250),
        'Raw samples include consecutive half-second readings.');

    assert.deepEqual(await writer.fixture.stop('SIGKILL'), [null, 'SIGKILL']);
    const departed = Date.now();
    assert.equal((await stat(lockPath)).ino, lockInode);
    await lockProbe();
    const fallback = await reader.waitFor(server => server.metrics_recording === false &&
        server.metrics_last_recorded_ms >= target && server.metrics_last_sample_ms > server.metrics_last_recorded_ms &&
        typeof server.cpu_percent === 'number' && typeof server.upload_rate === 'number');
    const firstLocal = fallback.history_times_ms.findIndex(time => time > fallback.metrics_last_recorded_ms);
    assert.ok(firstLocal >= 0);
    assert.equal(fallback.history_breaks[firstLocal], true);
    assert.deepEqual((await reader.history(departed + 1, fallback.metrics_last_sample_ms + 1)).points, []);
    const archive = join(root, 'archive');
    const interrupted = binaryFile(fallback.metrics_last_recorded_ms);
    await appendFile(join(archive, interrupted), Buffer.alloc(17));
    const interruptedIndex = join(archive, interrupted.replace('.v1.bin', '.v1.minutes.bin'));
    await appendFile(interruptedIndex, Buffer.alloc(21));
    await writer.start(false, { TZ: zone });
    const replacement = await writer.waitFor(server =>
        server.metrics_recording === true && server.history_times_ms.at(-1) >= departed);
    const latest = replacement.history_times_ms.at(-1);
    assert.equal((await stat(lockPath)).ino, lockInode);
    await assert.rejects(lockProbe(), { code: 42 });
    const following = await reader.waitFor(server => server.metrics_recording === true &&
        server.history_times_ms?.includes(latest));
    assertSharedSample(replacement, following, latest);

    const after = await reader.history(from, latest + 1);
    assert.deepEqual(after.points.filter(point => point.start_ms <= target), before.points);
    const handoff = after.points.find(point => point.start_ms >= departed);
    assert.ok(handoff, 'The replacement writes new points into the same archive.');
    assert.equal(handoff.break_before, true);
    assert.equal(handoff.upload_rate, null);
    assert.equal(handoff.download_rate, null);
    const files = await readdir(archive);
    const days = new Set(after.points.map(point => binaryFile(point.start_ms)));
    assert.ok([...days].every(file => files.includes(file)));
    const raw = await rawSamples(archive, days);
    assert.deepEqual(raw.filter(point => point.time_ms >= from && point.time_ms <= latest),
        after.points.map(point => sample(point.start_ms, point.break_before, metrics.map(key => point[key]?.avg ?? null))));
    assert.deepEqual(await writer.fixture.stop(), [0, null]);
    if (binaryFile(latest) === interrupted) {
        const index = await readFile(interruptedIndex);
        assert.ok(index.length > 0);
        assert.equal(index.length % 176, 0);
        for (let offset = 0; offset < index.length; offset += 176) {
            const row = index.subarray(offset, offset + 176);
            assert.equal(row.readUInt32LE(172), crc32(row.subarray(0, 172)));
        }
    }
});

test('shares the unprivileged archive and writer lock across runtime environments', linuxOnly, async t => {
    const { root, open } = await metricsFixture(t, unprivilegedUser);
    const state = join(root, 'state');
    const runtime = join(root, 'runtime');
    await mkdir(runtime, { mode: 0o700 });
    if (unprivilegedUser) await chown(runtime, unprivilegedUser.uid, unprivilegedUser.gid);

    const writer = await open('/writer', null);
    await writer.start(true, { XDG_STATE_HOME: state, XDG_RUNTIME_DIR: runtime });
    await writer.waitFor(server => server.metrics_recording === true);
    const lockPath = join(state, 'wave', 'run', 'metrics.lock');
    assert.ok((await stat(lockPath)).isFile());
    await assert.rejects(run('flock', ['-n', '-E', '42', lockPath, 'true']), { code: 42 });
    assert.deepEqual(await readdir(runtime), []);

    const reader = await open('/reader', null);
    await reader.start(true, { XDG_STATE_HOME: state });
    const sample = await writer.waitFor(server => server.metrics_recording === true && server.history_times_ms.length >= 4);
    const time = sample.history_times_ms.at(-1);
    const shared = await reader.waitFor(server =>
        server.metrics_recording === true && server.history_times_ms.includes(time));
    assertSharedSample(sample, shared, time);

    const from = sample.history_times_ms[0];
    assert.deepEqual(await reader.history(from, time + 1), await writer.history(from, time + 1));
    assert.deepEqual(await writer.fixture.stop(), [0, null]);
    await run('flock', ['-n', '-E', '42', lockPath, 'true']);

    const archive = join(state, 'wave', 'metrics');
    const files = await readdir(archive);
    assert.ok(files.some(name => name.endsWith('.v1.minutes.bin')));
    const raw = await rawSamples(archive, files.filter(name => /^\d{4}-\d{2}-\d{2}\.v1\.bin$/.test(name)));
    const to = from + 90_000;
    const expected = raw.filter(point => point.time_ms >= from && point.time_ms < to);
    const aggregate = await reader.history(from, to, 1);
    assert.ok(expected.length >= 4);
    assert.equal(aggregate.points.length, 1);
    assert.equal(aggregate.points[0].count, expected.length);
});

test('keeps live readings when the shared lock cannot be opened', linuxOnly, async t => {
    const { root, open } = await metricsFixture(t);
    await mkdir(join(root, 'run', 'metrics.lock'), { recursive: true, mode: 0o700 });
    const panel = await open('/unavailable-lock');
    await panel.start();
    const sample = await panel.waitFor(server => server.history_times_ms.length >= 2 &&
        typeof server.cpu_percent === 'number' && typeof server.memory_used_gib === 'number');
    assert.equal(sample.metrics_recording, false);
    assert.equal(sample.metrics_last_recorded_ms, null);
    assert.deepEqual((await panel.history(sample.history_times_ms[0], sample.history_times_ms.at(-1) + 1)).points, []);
});

test('keeps live readings and rejoins the writer when shared snapshots recover', linuxOnly, async t => {
    const { root, open } = await metricsFixture(t);
    const blockedSnapshot = join(root, 'run', '.latest.tmp');
    await mkdir(blockedSnapshot, { recursive: true, mode: 0o700 });
    const writer = await open('/writer');
    await writer.start();
    const recorded = await writer.waitFor(server => server.metrics_recording === true &&
        server.history_times_ms.length >= 2);

    const reader = await open('/reader');
    await reader.start();
    const local = await reader.waitFor(server => server.history_times_ms.length >= 2 &&
        typeof server.cpu_percent === 'number' && typeof server.memory_used_gib === 'number');
    assert.equal(local.metrics_recording, false);
    assert.equal(local.metrics_last_recorded_ms, null);
    const lockPath = join(root, 'run', 'metrics.lock');
    await assert.rejects(run('flock', ['-n', '-E', '42', lockPath, 'true']), { code: 42 });

    const target = recorded.metrics_last_recorded_ms;
    const history = await reader.history(recorded.history_times_ms[0], target + 1);
    assert.deepEqual(history.points.map(point => point.start_ms), recorded.history_times_ms);

    await rmdir(blockedSnapshot);
    const shared = await reader.waitFor(server => server.metrics_recording === true);
    const time = shared.metrics_last_sample_ms;
    const active = await writer.waitFor(server => server.history_times_ms?.includes(time));
    assertSharedSample(active, shared, time);
    const recovered = await reader.history(shared.history_times_ms[0], time + 1);
    assert.deepEqual(recovered.points.map(point => point.start_ms), shared.history_times_ms);
});

test('shares the full live window with a compatible view for older recorders', linuxOnly, async t => {
    const { root, open } = await metricsFixture(t);
    const capacity = 61;
    const legacyCapacity = 19;
    const latestTime = Date.now() - sampleInterval;
    const times = Array.from({ length: capacity }, (_, index) => latestTime - (capacity - 1 - index) * sampleInterval);
    const live = {
        name: 'seeded', platform: 'Linux', cpu_cores: 1, cpu_percent: 5, memory_used_gib: 1, memory_total_gib: 2,
        uptime_minutes: 42, upload_rate: 0, download_rate: 0, upload_total: 0, download_total: 0,
        history_times_ms: times, history_breaks: times.map((_, index) => index === 0),
        cpu_history: times.map(() => 5), memory_history: times.map(() => 1), upload_history: times.map(() => 0),
        download_history: times.map(() => 0), metrics_recording: true, metrics_last_sample_ms: latestTime,
        metrics_last_recorded_ms: latestTime,
    };
    const historyFields = ['history_times_ms', 'history_breaks', ...histories];
    const legacy = { ...live };
    for (const key of historyFields) {
        legacy[key] = live[key].slice(-legacyCapacity);
    }
    const runtime = join(root, 'run');
    await mkdir(runtime, { mode: 0o700 });
    const snapshot = join(runtime, 'latest.json');
    // Seed a completed recording so the test need not wait for the full window to fill.
    await writeFile(snapshot, JSON.stringify({ version: 1, steady_ms: 0, metrics: legacy, live_metrics: live }),
        { mode: 0o600 });

    const writer = await open('/writer');
    await writer.start();
    const recorded = await writer.waitFor(server => server.metrics_recording === true &&
        server.metrics_last_sample_ms > latestTime);
    assert.equal(recorded.history_times_ms.length, capacity);
    const olderSample = times.at(-legacyCapacity - 1);
    assert.ok(recorded.history_times_ms.includes(olderSample), 'The writer restores samples beyond the legacy window.');

    const packageOnDisk = JSON.parse(await readFile(snapshot, 'utf8'));
    assert.equal(packageOnDisk.version, 1);
    assert.equal(packageOnDisk.live_metrics.history_times_ms.length, capacity);
    for (const key of historyFields) {
        assert.deepEqual(packageOnDisk.metrics[key], packageOnDisk.live_metrics[key].slice(-legacyCapacity), key);
    }

    const reader = await open('/reader');
    await reader.start();
    const shared = await reader.waitFor(server => server.metrics_recording === true);
    assert.equal(shared.history_times_ms.length, capacity);
    assertSharedSample(recorded, shared, olderSample);
});

function sample(time_ms, break_before, values) {
    return { time_ms, break_before, ...Object.fromEntries(metrics.map((key, index) => [key, values[index]])) };
}

function minuteSeries(min, max, sum, count) {
    return { min, max, sum, count };
}

async function seedArchive(root, samples) {
    const directory = join(root, 'archive');
    await mkdir(directory, { mode: 0o700 });
    const files = new Map();
    for (const row of samples) {
        const filename = archiveFile(row.time_ms);
        if (!files.has(filename)) files.set(filename, []);
        files.get(filename).push(JSON.stringify(row));
    }
    await Promise.all([...files].map(([file, rows]) =>
        writeFile(join(directory, file), rows.join('\n') + '\n', { mode: 0o600 })));
}

const aggregate = (min, max, avg, count) => ({ min, max, avg, count });

test('reads both formats on upgrade, skips damaged samples and falls back from a broken binary index', linuxOnly, async t => {
    const { root, open } = await metricsFixture(t);
    const start = (Math.floor(Date.now() / day) - 1) * day;
    await seedArchive(root, [sample(start, true, [10, null, null, null])]);
    const archive = join(root, 'archive');
    const file = join(archive, binaryFile(start));
    const index = file.replace('.v1.bin', '.v1.minutes.bin');
    const raw = Buffer.alloc(96);
    for (const [offset, cpu] of [[0, 20], [48, 30]]) {
        const row = raw.subarray(offset, offset + 48);
        row.writeBigUInt64LE(BigInt(start + (offset ? 1000 : 500)));
        row.writeDoubleLE(cpu, 8);
        for (const i of [16, 24, 32]) row.writeDoubleLE(-1, i);
        row.writeUInt32LE(offset ? 0 : 1, 40);
        row.writeUInt32LE(crc32(row.subarray(0, 44)), 44);
    }
    const minute = Buffer.alloc(176);
    minute.writeBigUInt64LE(96n, 8);
    minute.writeBigUInt64LE(BigInt(start + 500), 16);
    minute.writeBigUInt64LE(BigInt(start + 1000), 24);
    minute.writeBigUInt64LE(2n, 32);
    minute.writeDoubleLE(20, 40);
    minute.writeDoubleLE(30, 48);
    minute.writeDoubleLE(50, 56);
    minute.writeBigUInt64LE(2n, 64);
    minute.writeUInt32LE(3, 168);
    minute.writeUInt32LE(crc32(minute.subarray(0, 172)), 172);
    await writeFile(file, raw, { mode: 0o600 });
    await writeFile(index, minute, { mode: 0o600 });
    const expired = join(archive, binaryFile(start - 31 * day));
    await writeFile(expired, raw, { mode: 0o600 });
    const panel = await open('/binary-history');
    await panel.start();
    await panel.waitFor(server => server.metrics_recording === true);
    assert.ok(!(await readdir(archive)).includes(binaryFile(start - 31 * day)));
    const recorded = await panel.history(start, start + 1500);
    assert.deepEqual(recorded.points.map(point => point.cpu_percent.avg), [10, 20, 30]);
    assert.deepEqual(recorded.points.map(point => point.break_before), [true, true, false]);
    const summary = await panel.history(start, start + 60_000, 1);
    assert.equal(summary.points[0].continuous, false);
    assert.deepEqual(summary.points[0].cpu_percent, aggregate(10, 30, 20, 3));
    raw[8] ^= 1;
    await writeFile(file, raw);
    assert.deepEqual(await panel.history(start, start + 60_000, 1), summary,
        'The intact minute summary covers a damaged raw sample.');
    assert.deepEqual(await panel.minutes(start, start + 60_000), summary.points,
        'The preload combines legacy readings with indexed binary summaries in the same minute.');
    assert.deepEqual((await panel.history(start, start + 1500)).points.map(point => point.cpu_percent.avg), [10, 30]);
    minute[56] ^= 1;
    await writeFile(index, minute);
    const fallback = await panel.history(start, start + 60_000, 1);
    assert.deepEqual(fallback.points[0].cpu_percent, aggregate(10, 30, 20, 2));
    raw[8] ^= 1;
    await writeFile(file, raw);
    assert.deepEqual(await panel.history(start, start + 60_000, 1), summary);
});

test('protects dated UTC history and aggregates a month without inventing samples across gaps', linuxOnly, async t => {
    const { root, open } = await metricsFixture(t);
    const to = Math.floor(Date.now() / day) * day;
    const from = to - 30 * day;
    const first = from + day + 60 * 60 * 1000;
    const endOfMonth = to - sampleInterval;
    await seedArchive(root, [
        sample(from, false, [1, 1, 1, 1]),
        sample(first, true, [10, 4, 0, 1]),
        sample(first + 500, false, [30, null, 2, 3]),
        sample(first + 1500, true, [null, 8, 4, null]),
        sample(endOfMonth, true, [80, 16, 5, 10]),
        sample(to, false, [90, 32, 90, 90]),
    ]);
    const archive = join(root, 'archive');
    const firstFile = archiveFile(first);
    const { size } = await stat(join(archive, firstFile));
    const index = {
        raw_begin: 0, raw_end: size,
        start_ms: first, end_ms: first + 1500, count: 3, break_before: true, continuous: false,
        cpu_percent: minuteSeries(10, 30, 40, 2),
        memory_used_gib: minuteSeries(4, 8, 12, 2),
        upload_rate: minuteSeries(0, 4, 6, 3),
        download_rate: minuteSeries(1, 3, 4, 2),
    };
    const indexPath = join(archive, firstFile.replace('.ndjson', '.minutes.ndjson'));
    await writeFile(indexPath, JSON.stringify(index) + '\n', { mode: 0o600 });
    const panel = await open('/test/nested-panel');
    await panel.start();
    const query = { from_ms: from, to_ms: to, buckets: 30 };
    assert.equal((await panel.request(query, { signedIn: false })).status, 401);
    assert.equal((await panel.request(query, { prefix: '' })).status, 404);
    for (const invalid of [
        { to_ms: to }, { from_ms: 'yesterday', to_ms: to }, { from_ms: to, to_ms: from },
        { from_ms: from, to_ms: to, buckets: 0 }, { from_ms: from, to_ms: to, buckets: 1201 },
        { from_ms: from, to_ms: to + 1 },
    ]) {
        assert.equal((await panel.request(invalid)).status, 400, JSON.stringify(invalid));
    }

    const raw = await panel.history(first, first + 2000, 8);
    assert.equal(raw.from_ms, first);
    assert.equal(raw.to_ms, first + 2000);
    assert.equal(raw.resolution_ms, sampleInterval);
    assert.deepEqual(raw.points.map(point => point.start_ms), [first, first + 500, first + 1500]);
    assert.deepEqual(raw.points.map(point => point.break_before), [true, false, true]);
    assert.ok(raw.points.every(point => point.start_ms === point.end_ms && point.count === 1));
    assert.deepEqual(raw.points[0].upload_rate, aggregate(0, 0, 0, 1));
    assert.equal(raw.points[1].memory_used_gib, null);
    assert.equal(raw.points[2].cpu_percent, null);
    const clippedMinute = await panel.history(first + 500, first + 1500, 1);
    assert.deepEqual(clippedMinute.points, [raw.points[1]]);

    const month = await panel.history(from, to, 30);
    assert.equal(month.from_ms, from);
    assert.equal(month.to_ms, to);
    assert.ok(month.resolution_ms > sampleInterval);
    assert.deepEqual(month.points.map(point => point.start_ms), [first, endOfMonth]);
    assert.deepEqual(month.points[0], {
        start_ms: first, end_ms: first + 1500, count: 3, break_before: true, continuous: false,
        cpu_percent: aggregate(10, 30, 20, 2),
        memory_used_gib: aggregate(4, 8, 6, 2),
        upload_rate: aggregate(0, 4, 2, 3),
        download_rate: aggregate(1, 3, 2, 2),
    });
    assert.equal(month.points[1].count, 1);
    assert.deepEqual(month.points[1].cpu_percent, aggregate(80, 80, 80, 1));
    assert.equal(month.points[1].break_before, true);
    assert.deepEqual(await panel.minutes(from, to), month.points);
    assert.deepEqual(await panel.minutes(first + day, to - day), []);

    // An incomplete index must fall back to the raw rows, preserving recorded CPU readings.
    delete index.cpu_percent;
    await writeFile(indexPath, JSON.stringify(index) + '\n');
    assert.deepEqual(await panel.history(from, to, 30), month);

    const acrossMidnight = await panel.history(endOfMonth, to + sampleInterval, 4);
    assert.deepEqual(acrossMidnight.points.map(point => point.start_ms), [endOfMonth, to]);
    assert.deepEqual((await panel.history(first + day, to - day)).points, []);
});

test('protects the minute preload and clips UTC minutes beyond the history bucket limit', linuxOnly, async t => {
    const { root, open } = await metricsFixture(t);
    const midnight = (Math.floor(Date.now() / day) - 1) * day;
    const from = midnight + 59_500;
    const to = midnight + 1200 * 60_000 + 500;
    const times = [from, ...Array.from({ length: 1200 }, (_, i) => midnight + (i + 1) * 60_000)];
    await seedArchive(root, [from - 500, ...times, to].map(time => sample(time, false, [10, 4, 0, 1])));
    const panel = await open('/test/nested-panel');
    await panel.start();
    const query = { from_ms: from, to_ms: to };
    const endpoint = 'minutes';
    assert.equal((await panel.request(query, { endpoint, signedIn: false })).status, 401);
    assert.equal((await panel.request(query, { endpoint, prefix: '' })).status, 404);
    for (const invalid of [
        { to_ms: to }, { from_ms: from }, { from_ms: 'yesterday', to_ms: to },
        { from_ms: to, to_ms: to }, { from_ms: to - 30 * day - 1, to_ms: to },
        { ...query, buckets: 720 }, { from_ms: from, to_ms: from + 1000, raw: 1 },
    ]) {
        assert.equal((await panel.request(invalid, { endpoint })).status, 400, JSON.stringify(invalid));
    }
    const points = await panel.minutes(from, to);
    assert.deepEqual(points.map(point => point.start_ms), times);
    assert.ok(points.every(point => point.count === 1 && point.continuous && point.start_ms === point.end_ms));
    assert.equal(points[1].break_before, false);
    assert.ok(points.slice(2).every(point => point.break_before));

    await mkdir(join(root, 'archive', binaryFile(midnight)));
    assert.equal((await panel.request(query, { endpoint })).status, 503,
        'An unreadable archive must not return a partial minute preload.');
});

test('uses indexed minutes in an unaligned history range and reads raw data for edges and missing index entries', linuxOnly, async t => {
    const { root, open } = await metricsFixture(t);
    const first = (Math.floor(Date.now() / day) - 1) * day;
    const from = first + 30_000;
    const to = first + 270_000;
    const readings = [
        [29_500, 90], [30_000, 1], [59_500, 2], [89_500, 3], [90_000, 5],
        [150_000, 7], [210_000, 9], [269_500, 11], [270_000, 90],
    ].map(([offset, cpu]) => sample(first + offset, false, [cpu, null, null, null]));
    const rows = readings.map(reading => `${JSON.stringify(reading)}\n`);
    const offsets = [0];
    for (const row of rows) offsets.push(offsets.at(-1) + Buffer.byteLength(row));
    function rollup(begin, end, continuous = true) {
        const values = readings.slice(begin, end).map(reading => reading.cpu_percent);
        return {
            raw_begin: offsets[begin], raw_end: offsets[end],
            start_ms: readings[begin].time_ms, end_ms: readings[end - 1].time_ms,
            count: values.length, break_before: false, continuous,
            cpu_percent: minuteSeries(Math.min(...values), Math.max(...values),
                values.reduce((sum, value) => sum + value, 0), values.length),
            memory_used_gib: null, upload_rate: null, download_rate: null,
        };
    }
    const archive = join(root, 'archive');
    const file = archiveFile(first);
    await mkdir(archive, { mode: 0o700 });
    const index = [rollup(0, 3, false), rollup(3, 5), { ...rollup(6, 7), continuous: null }, rollup(7, 9)];
    // Simulate damaged raw rows after a valid index was written. Their offsets stay intact.
    for (const row of [3, 4]) rows[row] = ' '.repeat(rows[row].length - 1) + '\n';
    await writeFile(join(archive, file), rows.join(''), { mode: 0o600 });
    await writeFile(join(archive, file.replace('.ndjson', '.minutes.ndjson')),
        index.map(entry => JSON.stringify(entry)).join('\n') + '\n', { mode: 0o600 });

    const panel = await open('/unaligned-history');
    await panel.start();
    const history = await panel.history(from, to, 4);
    assert.equal(history.from_ms, from);
    assert.equal(history.to_ms, to);
    assert.deepEqual(history.points.map(point => point.cpu_percent), [
        aggregate(1, 5, 2.75, 4), aggregate(7, 7, 7, 1), aggregate(9, 9, 9, 1), aggregate(11, 11, 11, 1),
    ]);
    assert.equal(history.resolution_ms, 120_000);
    assert.equal(history.points[0].start_ms, from);
    assert.equal(history.points.at(-1).end_ms, to - 500);
    assert.equal(history.points[0].continuous, false);
    assert.ok(history.points.slice(1).every(point => point.break_before));
    const minutes = await panel.minutes(from, to);
    assert.deepEqual(minutes.map(point => point.cpu_percent), [
        aggregate(1, 2, 1.5, 2), aggregate(3, 5, 4, 2), aggregate(7, 7, 7, 1),
        aggregate(9, 9, 9, 1), aggregate(11, 11, 11, 1),
    ]);
});

test('requires a shorter raw range when more than 1200 readings fit in ten minutes', linuxOnly, async t => {
    const { root, open } = await metricsFixture(t);
    const from = Date.now() - 3_600_000;
    const to = from + 600_000;
    const readings = Array.from({ length: 1201 }, (_, index) =>
        sample(from + Math.max(0, index * sampleInterval - 250), index < 2, [10 + index % 20, 1, 0, 0]));
    await seedArchive(root, readings);
    const panel = await open('/raw-history');
    await panel.start();

    const query = { from_ms: from, to_ms: to, buckets: 1200, raw: 1 };
    const overflow = await panel.request(query);
    assert.equal(overflow.status, 422);
    assert.match((await overflow.json()).error, /Choose a shorter range/);
    assert.equal((await panel.request({ ...query, raw: 0 })).status, 400);
    assert.equal((await panel.request({ ...query, to_ms: to + 1 })).status, 400);

    const summary = await panel.history(from, to, 1200);
    assert.equal(summary.points.reduce((count, point) => count + point.count, 0), readings.length);
    assert.ok(summary.points.some(point => point.count > 1));

    const response = await panel.request({ ...query, from_ms: readings[1].time_ms });
    assert.equal(response.status, 200);
    const raw = await response.json();
    assert.equal(raw.resolution_ms, sampleInterval);
    assert.deepEqual(raw.points.map(point => point.start_ms), readings.slice(1).map(row => row.time_ms));
    assert.ok(raw.points.every(point => point.count === 1 && point.end_ms === point.start_ms));
});
