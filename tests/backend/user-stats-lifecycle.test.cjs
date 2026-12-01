const assert = require('node:assert/strict');
const { link, readFile, unlink } = require('node:fs/promises');
const { test } = require('node:test');
const { authFixture, fixtureSession, openPreview, requestPreview, timeout } = require('./auth_fixture.cjs');
const { issueStatsLink, setStatsPath, statsNode } = require('./user_stats_fixture.cjs');

const userId = '50';

async function workspace(t) {
    const fixture = await authFixture(t, undefined, { encrypted: false });
    await fixture.start();
    const session = await fixtureSession(fixture);
    const { socket } = await openPreview(t, fixture.origin, session);
    const perform = async (action, fields) => {
        const reply = await requestPreview(socket, action, fields);
        assert.equal(reply.ok, true, reply.feedback);
        return reply;
    };
    const profile = async (name, path) => {
        const { data } = await perform('create_core_config', { name, add_auth_nodes: true });
        const { id } = data.server.core.configs.find(config => config.name === name);
        const loaded = await perform('get_core_config', { id });
        const node = loaded.result.config.nodes.find(entry => entry.type === 'AuthenticationServer').name;
        await perform('create_config_user', {
            config_id: id, node, user: { id: userId, password: 'synthetic lifecycle account passphrase' },
        });
        const reply = await setStatsPath(socket, id, node, path);
        assert.equal(reply.ok, true, reply.feedback);
        return { id, node };
    };
    const issue = async target => {
        const reply = await issueStatsLink(socket, target.id, target.node, userId);
        assert.equal(reply.ok, true, reply.feedback);
        return reply.result.link;
    };
    const redeem = async bearer => {
        const address = new URL(bearer, fixture.origin);
        return fetch(new URL(address.pathname, fixture.origin), {
            method: 'POST',
            headers: { Origin: fixture.origin, 'Content-Type': 'application/json' },
            body: JSON.stringify({ token: address.hash.slice(1) }),
            signal: AbortSignal.timeout(timeout),
        });
    };
    return { fixture, socket, perform, profile, issue, redeem };
}

test('failed account and config writes preserve grants and successful deletion retires them', async t => {
    const { fixture, socket, profile, issue, redeem, perform } = await workspace(t);
    const target = await profile('Deletion fixture', '/deletion-fixture');
    const bearer = await issue(target);
    const deleteAccount = fields => requestPreview(socket, 'delete_config_user', {
        config_id: target.id, node: target.node, user_id: userId, ...fields,
    });

    const invalid = await deleteAccount({ page: 'invalid' });
    assert.equal(invalid.ok, false);
    assert.match(invalid.feedback, /nonnegative/i);
    assert.equal((await redeem(bearer)).status, 200);

    const blockedDatabase = fixture.database + '.test-write-block';
    await link(fixture.database, blockedDatabase);
    try {
        const account = await deleteAccount({});
        assert.equal(account.ok, false);
        assert.match(account.feedback, /kept the account/i);
        const config = await requestPreview(socket, 'remove_core_config', { id: target.id });
        assert.equal(config.ok, false);
        assert.match(config.feedback, /could not update configs/i);
    } finally {
        await unlink(blockedDatabase);
    }

    assert.equal((await redeem(bearer)).status, 200);
    const { node_id } = await statsNode(socket, target.id, target.node);
    const scope = { config_id: target.id, node: target.node, node_id };
    assert.deepEqual((await perform('user_stats_grants', scope)).result.grants, [{ id: userId }]);
    const deleted = await deleteAccount({});
    assert.equal(deleted.ok, true, deleted.feedback);
    assert.deepEqual((await perform('user_stats_grants', scope)).result.grants, []);
    assert.equal((await redeem(bearer)).status, 404);

    await perform('create_config_user', {
        config_id: target.id, node: target.node, user: { id: userId, password: 'synthetic replacement passphrase' },
    });
    const newBearer = await issue(target);
    await perform('remove_core_config', { id: target.id });
    assert.equal((await redeem(newBearer)).status, 404);
    const stored = JSON.parse(await readFile(fixture.database, 'utf8'));
    assert.deepEqual(stored.user_stats_links.grants, {});
});
