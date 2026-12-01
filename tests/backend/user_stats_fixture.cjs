const assert = require('node:assert/strict');
const { requestPreview } = require('./auth_fixture.cjs');

async function statsNode(socket, configId, node) {
    const reply = await requestPreview(socket, 'user_stats_get_options', { config_id: configId, node });
    assert.equal(reply.ok, true, reply.feedback);
    return reply.result;
}

async function setStatsPath(socket, configId, node, basePath, port, enabled = true) {
    const options = await statsNode(socket, configId, node);
    return requestPreview(socket, 'user_stats_set_options', {
        config_id: configId, node, previous_options: options.options, enabled,
        base_path: basePath ?? options.base_path, port: port ?? options.port,
    });
}

function copyStatsUrl(socket, configId, node, userId) {
    return requestPreview(socket, 'user_stats_copy_url', { config_id: configId, node, user_id: userId });
}

module.exports = { copyStatsUrl, setStatsPath, statsNode };
