const assert = require('node:assert/strict');
const { execFile } = require('node:child_process');
const { mkdir, readFile, rm, stat, writeFile } = require('node:fs/promises');
const { createConnection, createServer } = require('node:net');
const { basename, dirname, join } = require('node:path');
const test = require('node:test');
const { setTimeout: delay } = require('node:timers/promises');
const { promisify } = require('node:util');
const { fixtureSession, nextPreviewSnapshot, openPreview, panelBasePath, requestPreview } =
    require('../tests/backend/auth_fixture.cjs');

const runCommand = promisify(execFile);
function run(program, args, input) {
    const command = runCommand(program, args, { timeout: 20_000 });
    if (input !== undefined) command.child.stdin.end(input);
    return command;
}
const [instance, panelPort, waveUnit, siblingUnit] = process.argv.slice(2);
const origin = `http://127.0.0.2:${panelPort}`;
const manager = join(instance, basename(instance));
const bridge = join(instance, '.wave-run/root-core-service');
const fixture = join(dirname(instance), 'approved-core');
const coreUnit = `waterwall-root-smoke-${basename(dirname(instance)).split('.').at(-1)}.service`;
const unitPath = join('/etc/systemd/system', coreUnit);

const listenerProgram = `import json
import os
import socket
import sys

assert os.geteuid() == 0, "WaterWall must run as root."
with open(sys.argv[1], encoding="utf-8") as settings:
    config = json.load(settings)
with socket.socket() as listener:
    listener.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    listener.bind(("127.0.0.1", config["port"]))
    listener.listen()
    while True:
        client, _ = listener.accept()
        with client:
            client.sendall(f"{config['message']}:{os.geteuid()}:{os.getpid()}\\n".encode())
`;

const bridgeRequest = `import socket
import sys

with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as client:
    client.settimeout(3)
    client.connect(sys.argv[1])
    client.sendall(sys.argv[2].encode())
    print(client.makefile("r").readline(), end="")
`;

async function lowPort() {
    const threshold = Number(await readFile('/proc/sys/net/ipv4/ip_unprivileged_port_start', 'utf8'));
    const first = threshold > 256 ? Math.min(threshold - 1, 900) : 900;
    for (let port = first; port >= 256; --port) {
        const server = createServer();
        try {
            await new Promise((resolve, reject) => {
                server.once('error', reject);
                server.listen(port, '127.0.0.1', resolve);
            });
            await new Promise((resolve, reject) => server.close(error => error ? reject(error) : resolve()));
            return port;
        } catch (error) {
            if (error.code !== 'EADDRINUSE') throw error;
        }
    }
    assert.fail('No free low TCP port for the root WaterWall fixture.');
}

async function property(unit, name) {
    return (await run('systemctl', ['show', `--property=${name}`, '--value', '--', unit])).stdout.trim();
}

function listenerResponse(port) {
    return new Promise((resolve, reject) => {
        const client = createConnection({ port, host: '127.0.0.1' });
        let response = '';
        client.setEncoding('utf8');
        client.setTimeout(1000, () => client.destroy(new Error('Root listener did not respond.')));
        client.on('data', data => { response += data; });
        client.once('end', () => resolve(response.trim()));
        client.once('error', reject);
    });
}

async function waitForRootListener(port, previousPid = '') {
    for (let attempt = 0; attempt < 100; ++attempt) {
        const pid = await property(coreUnit, 'MainPID');
        if (/^[1-9][0-9]*$/.test(pid) && pid !== previousPid) {
            const response = await listenerResponse(port).catch(error => {
                if (error.code !== 'ECONNREFUSED') throw error;
                return '';
            });
            if (response) {
                assert.equal(response, `root-approved:0:${pid}`);
                const status = await readFile(`/proc/${pid}/status`, 'utf8');
                assert.match(status, /^Uid:\s+0\s+0\s+0\s+0$/m);
                return pid;
            }
        }
        await delay(75);
    }
    assert.fail('The root WaterWall listener did not start.');
}

async function waitForCore(socket, snapshot, state) {
    if (snapshot.server.core.state !== state) {
        await nextPreviewSnapshot(socket, frame => frame.data.server.core.state === state, 10_000);
    }
}

test('a root-approved WaterWall service binds a low port and accepts only delegated lifecycle commands',
     { timeout: 60_000 }, async t => {
    const port = await lowPort();
    await mkdir(fixture, { mode: 0o700 });
    await writeFile(join(fixture, 'listener.py'), listenerProgram, { mode: 0o600 });
    await writeFile(join(fixture, 'core.json'), JSON.stringify({ port, message: 'root-approved' }), { mode: 0o600 });
    const unit = `[Unit]
Description=Root WaterWall smoke fixture

[Service]
Type=exec
User=root
WorkingDirectory=${fixture}
ExecStart=/usr/bin/python3 ${fixture}/listener.py ${fixture}/core.json
`;
    await writeFile(unitPath, unit.replace('User=root', 'User=nobody'), { flag: 'wx', mode: 0o644 });

    let attached = false;
    t.after(async () => {
        try {
            if (attached) {
                await run(manager, ['root-core', 'detach']).catch(async error => {
                    const details = await run('systemctl', ['show',
                        '-p', 'Id,FragmentPath,LoadState,NeedDaemonReload,DropInPaths,User,Group,DynamicUser,NoNewPrivileges',
                        '--', waveUnit]);
                    t.diagnostic(details.stdout.trim());
                    throw error;
                });
            }
        } finally {
            try {
                await run('systemctl', ['stop', '--', coreUnit]);
            } finally {
                await rm(unitPath);
                await run('systemctl', ['daemon-reload']);
            }
        }
    });
    await run('systemctl', ['daemon-reload']);
    const bridgeFile = await stat(bridge);
    assert.equal(bridgeFile.uid, 0);
    assert.equal(bridgeFile.mode & 0o022, 0);
    await assert.rejects(run(manager, ['root-core', 'attach', coreUnit]), { stderr: /User=root/ });
    await writeFile(unitPath, unit);
    await run('systemctl', ['daemon-reload']);
    await run(manager, ['root-core', 'attach', coreUnit]);
    attached = true;
    await run(manager, ['start']);

    const user = await property(waveUnit, 'User');
    const [, socketPath] = (await property(waveUnit, 'Environment')).match(/(?:^|\s)WAVE_WATERWALL_SOCKET=(\S+)/) ?? [];
    assert.ok(socketPath, 'The Wave service did not receive the root bridge socket.');
    const request = (account, action) => run('runuser', [
        '--user', account, '--', '/usr/bin/python3', '-c', bridgeRequest, socketPath, action + '\n',
    ]);
    await assert.rejects(request('nobody', 'status'), { stderr: /PermissionError/ });
    assert.equal((await request(user, `stop ${siblingUnit}`)).stdout, 'ERR\n');
    await run('systemctl', ['is-active', '--quiet', '--', siblingUnit]);
    const siblingPid = await property(siblingUnit, 'MainPID');

    const { setup_token: setupToken } = JSON.parse(await readFile(join(instance, '.wave-data/wave-db.json'), 'utf8'));
    assert.match(setupToken, /^[0-9a-f]{64}$/);
    const basePath = await fetch(origin + '/_wave-setup/api/auth/base-path', {
        method: 'POST',
        headers: {
            Origin: origin, 'X-Wave-CSRF': '1', 'Content-Type': 'application/json', 'X-Wave-Setup-Token': setupToken,
        },
        body: JSON.stringify({ 'panel-base-path': panelBasePath }),
        signal: AbortSignal.timeout(5000),
    });
    assert.equal(basePath.status, 201);
    const session = await fixtureSession({ origin, basePath: panelBasePath }, { setupToken });
    const { socket, initial } = await openPreview(t, origin, session);
    assert.equal(initial.server.core.management, 'systemd');
    assert.equal(initial.server.core.capabilities.lifecycle, true);
    await waitForCore(socket, initial, 'stopped');
    for (const action of ['install_core', 'check_core_updates', 'update_core']) {
        const reply = await requestPreview(socket, action);
        assert.equal(reply.ok, false, `External WaterWall unexpectedly accepted ${action}.`);
    }

    const start = await requestPreview(socket, 'start_core');
    assert.equal(start.ok, true, start.feedback);
    const firstPid = await waitForRootListener(port);
    await waitForCore(socket, start.data, 'running');
    const draft = await requestPreview(socket, 'create_core_config', { name: 'Draft only' });
    assert.equal(draft.ok, true, draft.feedback);
    const { id } = draft.data.server.core.configs.find(config => config.name === 'Draft only');
    const enable = await requestPreview(socket, 'set_core_config_enabled', { id, enabled: true });
    assert.equal(enable.ok, true, enable.feedback);
    assert.equal(enable.data.server.core.configs.find(config => config.id === id).active, false);

    const restart = await requestPreview(socket, 'restart_core');
    assert.equal(restart.ok, true, restart.feedback);
    const secondPid = await waitForRootListener(port, firstPid);
    await waitForCore(socket, restart.data, 'running');
    const stop = await requestPreview(socket, 'stop_core');
    assert.equal(stop.ok, true, stop.feedback);
    await waitForCore(socket, stop.data, 'stopped');
    assert.equal(await property(coreUnit, 'MainPID'), '0');
    await assert.rejects(listenerResponse(port), { code: 'ECONNREFUSED' });

    const startAgain = await requestPreview(socket, 'start_core');
    assert.equal(startAgain.ok, true, startAgain.feedback);
    const finalPid = await waitForRootListener(port, secondPid);
    socket.close();
    await run(manager, ['restart']);
    assert.equal(await waitForRootListener(port), finalPid);
    const reopened = await openPreview(t, origin, session);
    await waitForCore(reopened.socket, reopened.initial, 'running');
    reopened.socket.close();
    await run(manager, ['stop']);
    assert.equal(await waitForRootListener(port), finalPid);
    await run(manager, ['root-core', 'detach']);
    attached = false;
    assert.doesNotMatch(await property(waveUnit, 'Environment'), /WAVE_WATERWALL_SOCKET=/);
    assert.equal(await waitForRootListener(port), finalPid);

    await run(manager, ['root-core', 'attach', coreUnit]);
    attached = true;
    await run(manager, ['uninstall'], basename(instance) + '\n');
    attached = false;
    await assert.rejects(stat(socketPath), { code: 'ENOENT' });
    assert.equal(await property(basename(socketPath, '.sock') + '.socket', 'LoadState'), 'not-found');
    assert.equal(await waitForRootListener(port), finalPid);
    assert.equal(await property(siblingUnit, 'MainPID'), siblingPid);
});
