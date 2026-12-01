const assert = require('node:assert/strict');
const { requestPreview } = require('./auth_fixture.cjs');

async function statsNode(socket, configId, node) {
    const reply = await requestPreview(socket, 'user_stats_list');
    assert.equal(reply.ok, true, reply.feedback);
    const selected = reply.result.nodes.find(row => row.config_id === configId && row.node === node);
    assert.ok(selected, 'The fixture AuthenticationServer should be listed');
    return selected;
}

async function setStatsPath(socket, configId, node, basePath) {
    const { node_id, base_path } = await statsNode(socket, configId, node);
    return requestPreview(socket, 'user_stats_set_path', {
        config_id: configId, node, node_id, previous_base_path: base_path, base_path: basePath,
    });
}

async function confirmStatsLink(socket, configId, node, userId) {
    const { node_id } = await statsNode(socket, configId, node);
    return requestPreview(socket, 'user_stats_confirm_link', { config_id: configId, node, node_id, user_id: userId });
}

async function issueStatsLink(socket, configId, node, userId) {
    const confirmed = await confirmStatsLink(socket, configId, node, userId);
    assert.equal(confirmed.ok, true, confirmed.feedback);
    const { node_id } = await statsNode(socket, configId, node);
    return requestPreview(socket, 'user_stats_issue_link', {
        config_id: configId, node, node_id, user_id: userId, confirmation: confirmed.result.confirmation,
    });
}

module.exports = { confirmStatsLink, issueStatsLink, setStatsPath, statsNode };
