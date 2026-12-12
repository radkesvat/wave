const assert = require('node:assert/strict');
const { test } = require('node:test');
const { randomBytes } = require('node:crypto');
const {
    setupWorkspace,
    coreDesktop,
    rosterColumnX,
    portrait,
    timeout,
    fixture,
    status,
    expectLoggedOnce,
    settleCanvas,
    click,
    replaceText,
    copyUserField,
    readUserField,
    assertRequest,
    selectConfigTab,
    horizontalRuns,
    verticalRuns,
    drawerActionBounds,
    drawerActionY,
    dialogFrame,
    confirmDialog,
} = require('./workspace_fixture.cjs');

const workspace = setupWorkspace();
const { mockPreview } = workspace;
const offlineScope = { source: 'offline', run_id: 'staff-stopped' };
const offlineAccess = { ...offlineScope, database_generation: 'staff-database-1' };
const accountTab = [891, 62];
const othersTab = [964, 62];
const statsTab = [1019, 62];
const accountName = [951, 137];
// The password field overlaps a roster column divider.
const accountPassword = [942, 203];
const passwordVisibility = [1156, 203];
const expireAfter = [951, 269];
const startAfterFirstUse = [1109, 269];
const trafficMode = [1211, 335];
const totalTraffic = [951, 335];
const uploadTraffic = [951, 335];
const downloadTraffic = [951, 401];
const userIdField = [951, 137];
const groupId = [951, 236];
const allowedIpsField = [951, 302];
const recordStatsInterval = [951, 401];
const compactDrawerActionX = 20;
const rowOptionHeight = 23;
const rowOptionDividerHeight = 6;
const editOptionOffset = 18 + rowOptionHeight + rowOptionDividerHeight;
const deleteOptionOffset = editOptionOffset + 3 * rowOptionHeight + rowOptionDividerHeight;

async function saveUser(page) {
    await click(page, 896, await drawerActionY(page));
}

async function createUser(page) {
    await click(page, 901, await drawerActionY(page));
}

async function assertDrawerKeepsDocumentExtent(page) {
    await settleCanvas(page);
    const [documentExtent, canvasExtent] = await page.evaluate(() => {
        const documentRoot = document.scrollingElement;
        const canvas = document.querySelector('#canvas');
        return [
            [documentRoot.scrollWidth, documentRoot.scrollHeight],
            [canvas.clientWidth, canvas.clientHeight],
        ];
    });
    assert.deepEqual(documentExtent, canvasExtent, 'Drawer overlays fit inside the canvas extent.');
}

async function assertDrawerFrame(page, x, buttonScanX) {
    const height = page.viewportSize().height;
    const [topBorder] = await verticalRuns(page, x, 0, 24, [61, 58, 67]);
    assert.ok(topBorder, 'The drawer has a visible top border.');
    const topGap = topBorder[0];
    assert.ok(topGap >= 6 && topGap <= 18,
        `Expected a small gap between the drawer and viewport top, got ${topGap}px.`);
    const [bottomBorder] = await verticalRuns(page, x, height - 24, height, [61, 58, 67]);
    assert.ok(bottomBorder, 'The drawer has a visible bottom border.');
    const viewportGap = height - bottomBorder[1];
    assert.ok(viewportGap >= 6 && viewportGap <= 18,
        `Expected a small gap between the drawer and viewport bottom, got ${viewportGap}px.`);
    assert.ok(Math.abs(topGap - viewportGap) <= 1, 'The drawer viewport gaps match.');
    const [actionTop, actionBottom] = await drawerActionBounds(page, buttonScanX);
    const drawerPadding = bottomBorder[1] - actionBottom;
    assert.ok(drawerPadding >= 6 && drawerPadding <= 18,
        `Expected the actions just above the bottom of the drawer, got ${drawerPadding}px.`);
    const bodyBorder = await verticalRuns(page, x, actionTop - 16, actionTop, [138, 132, 149]);
    assert.ok(bodyBorder.length > 0, 'The scrollable tab body extends to the actions.');
}

async function drawerBounds(page) {
    // Sample below the rounded corners to measure the width of the drawer itself.
    const [bounds] = await horizontalRuns(page, 20, 0, page.viewportSize().width, [13, 11, 14], 40);
    return bounds;
}

async function rosterRowOptions(page, id) {
    const bounds = await page.getByRole('button', { name: `Copy stats URL for account ${id}`, exact: true })
        .boundingBox({ timeout });
    assert.ok(bounds, 'Expected a row Options button.');
    return bounds;
}

async function assertInlineFrames(page, input, controlX, description) {
    const [inputX, y] = input;
    const frameEdges = x => verticalRuns(page, x, y - 18, y + 18, [138, 132, 149]);
    const [inputEdges, controlEdges] = await Promise.all([frameEdges(inputX), frameEdges(controlX)]);
    assert.equal(inputEdges.length, 2, `Expected both edges of the ${description} input.`);
    assert.deepEqual(controlEdges, inputEdges, `Expected the ${description} controls to share a row.`);
    const topEdges = await horizontalRuns(page, inputEdges[0][0], inputX, controlX + 1, [138, 132, 149]);
    assert.equal(topEdges.length, 2, `Expected two separate frames on the ${description} row.`);
}

async function openOfflineEditor(page, y = 226, item = 0) {
    await click(page, rosterColumnX.options, y);
    await click(page, rosterColumnX.options + 40, y + editOptionOffset + rowOptionHeight * item);
}

async function chooseUserConfirmation(page, choice) {
    await page.waitForFunction(() => document.getElementById('panel-controls').inert, null, { timeout });
    await page.mouse.move(0, 0);
    const { width, height } = page.viewportSize();
    const { bottom } = await dialogFrame(page, Math.floor(height / 2) - 100);
    const y = bottom - 15;
    const buttons = await horizontalRuns(page, y, 0, width, [69, 64, 79], 40);
    assert.equal(buttons.length, 2, 'Expected No and Yes buttons in the confirmation popup.');
    const [left, right] = buttons[choice === 'Yes' ? 1 : 0];
    await click(page, (left + right) / 2, y);
}

test('scopes stats options to the node and copies each account URL from its row', async () => {
    const page = await workspace.browser.newPage({ viewport: coreDesktop, permissions: ['clipboard-read'] });
    const data = fixture('stopped');
    const config = { name: 'Stats fixture',
        nodes: ['staff', 'customers'].map(name => ({ name, type: 'AuthenticationServer' })) };
    data.server.core.configs = [{
        id: 11, name: config.name, enabled: true, active: false, auth_nodes: ['staff', 'customers'],
        users_access: { customers: offlineAccess },
    }];
    const preview = await mockPreview(page, data);
    const customers = { config_id: 11, node: 'customers' };
    const options = { options: 'saved-options', enabled: false, base_path: '/legacy', port: 8443, transport_allowed: true };
    const john = { id: '9007199254740993', name: 'John', enabled: true };
    const paul = { id: '9007199254740994', name: 'Paul', enabled: false };
    const mac = randomBytes(32).toString('hex');
    const link = id => `https://stats.example:9444/customers/${id}#v2.1800000000000.${mac}`;
    const optionsButton = page.getByRole('button', { name: 'Node options' });
    const openOptions = () => optionsButton.press('Enter');
    const formFor = node => page.getByRole('form', { name: `Per-user stats options for ${node}`, exact: true });
    const form = formFor('customers');
    const shareOptions = { options: 'unset-share', editable: true, template: { syntax: '', variables: [] } };
    async function focused(control) {
        const element = await control.elementHandle({ timeout });
        await page.waitForFunction(el => el === document.activeElement, element, { timeout });
    }
    async function expectSaveLog(message) {
        await page.waitForFunction(text => document.querySelector('#canvas').getAttribute('aria-label')
            .includes('Latest log: ' + text), message, { timeout });
        assert.equal(await form.isVisible(), true);
        assert.equal((await form.innerText()).includes(message), false);
        const description = await page.locator('#canvas').getAttribute('aria-label');
        assert.equal(description.split(message).length - 1, 1, 'Only the Logs pane reports the save result.');
    }
    const copyRow = (y = 226) => openOfflineEditor(page, y, 2);
    let next = 0;
    async function request(action, fields) {
        const call = await preview.action(next++);
        assertRequest(call.request, { action, ...fields });
        return call;
    }
    await page.addInitScript(() => {
        window.copiedStatsUrls = [];
        window.blockClipboard = false;
        Object.defineProperty(navigator.clipboard, 'writeText', { value: async text => {
            if (window.blockClipboard) throw new DOMException('Denied', 'NotAllowedError');
            window.copiedStatsUrls.push(text);
        } });
        document.execCommand = () => false;
    });
    try {
        await page.goto(workspace.url);
        await page.getByRole('link', { name: config.name, exact: true }).focus();
        await page.keyboard.press('Enter');
        (await request('get_core_config', { id: 11 })).reply({ result: { config, revision: 'fixture', editable: true } });
        await selectConfigTab(page, 'staff');
        await openOptions();
        const staffOptions = await request('user_stats_get_options', { config_id: 11, node: 'staff' });
        const staffShareOptions = await request('user_share_get_options', { config_id: 11, node: 'staff' });
        const staffForm = formFor('staff');
        await staffForm.waitFor({ timeout });
        assert.equal(await staffForm.evaluate(el => !!el.closest('#node-stats-drawer')), true);
        await page.keyboard.press('Escape');
        await staffForm.waitFor({ state: 'hidden', timeout });
        await focused(optionsButton);
        await selectConfigTab(page, 'customers');
        const { subscription } = await preview.rosterAction(0);
        await preview.roster(subscription, [john]);
        await status(page, /1 users\./);
        // The account stats shortcut mirrors the canvas Options button's bounds.
        const rowOptions = await rosterRowOptions(page, john.id);
        assert.equal(await page.getByRole('button', { name: `Reveal stats URL for account ${john.id}` }).count(), 0);
        const rowBottom = rowOptions.y + rowOptions.height;
        const [[optionsLeft], [optionsRight]] = await horizontalRuns(page, rowBottom + 13, rosterColumnX.enable,
            rosterColumnX.trafficUsage, [61, 58, 67]);
        const leftPadding = rowOptions.x - optionsLeft;
        const rightPadding = optionsRight - (rowOptions.x + rowOptions.width);
        assert.ok(leftPadding > 0 && rightPadding > 0 && Math.abs(leftPadding - rightPadding) <= 2,
            'Options fills its column with even padding.');
        const switchTrack = await verticalRuns(page, rosterColumnX.enable, rowOptions.y - 5, rowBottom + 5,
            [243, 129, 74]);
        assert.deepEqual([switchTrack[0]?.[0], switchTrack.at(-1)?.[1]], [rowOptions.y, rowBottom],
            'Options matches the Enable switch height and alignment.');
        await openOptions();
        (await request('user_stats_get_options', customers)).reply({ result: options });
        (await request('user_share_get_options', customers)).reply({ result: shareOptions });
        staffOptions.reply({ result: { ...options, base_path: '/staff', port: 7443 } });
        staffShareOptions.reply({ result: shareOptions });

        const enable = form.getByRole('checkbox', { name: 'Enable per-user stats' });
        await focused(enable);
        assert.equal(await enable.isChecked(), false);
        assert.equal(await form.getByRole('textbox', { name: 'Path' }).inputValue(), '/legacy');
        assert.equal(await form.getByRole('textbox', { name: 'Port' }).inputValue(), '8443');
        await page.keyboard.press('Space');
        await page.keyboard.press('Tab');
        assert.equal(await form.getByRole('textbox', { name: 'Path' }).evaluate(el => el === document.activeElement), true);
        await form.getByRole('textbox', { name: 'Path' }).fill('/Customers/');
        await form.getByRole('textbox', { name: 'Port' }).fill('0');
        await form.getByRole('textbox', { name: 'Port' }).press('Enter');
        await expectSaveLog('Enter a port from 1 to 65535.');
        assert.equal(preview.actions.length, next, 'Invalid input remains local.');
        await form.getByRole('textbox', { name: 'Port' }).fill('9443');
        await form.getByRole('textbox', { name: 'Port' }).press('Enter');
        const expected = { ...customers, previous_options: 'saved-options', enabled: true, base_path: '/Customers/', port: 9443 };
        const occupied = 'Port 9443 is in use.';
        (await request('user_stats_set_options', expected)).reply({
            ok: false, feedback: occupied, feedback_in_logs_only: true,
        });
        await expectSaveLog(occupied);
        assert.equal(await form.getByRole('textbox', { name: 'Path' }).inputValue(), '/Customers/');
        assert.equal(await form.getByRole('textbox', { name: 'Port' }).inputValue(), '9443');
        const savedFeedback = 'Saved User Stats options.';
        const saved = { ...options, options: 'new-options', enabled: true, base_path: '/customers', port: 9443 };
        await form.getByRole('button', { name: 'Save stats options' }).press('Enter');
        (await request('user_stats_set_options', expected)).reply({
            feedback: savedFeedback, feedback_in_logs_only: true, result: saved,
        });
        await expectSaveLog(savedFeedback);
        assert.equal(await enable.isChecked(), true);
        assert.equal(await form.getByRole('textbox', { name: 'Path' }).inputValue(), '/customers');
        assert.equal(await form.getByRole('textbox', { name: 'Port' }).inputValue(), '9443');
        await form.getByRole('textbox', { name: 'Port' }).fill('9444');
        await form.getByRole('button', { name: 'Save stats options' }).press('Enter');
        (await request('user_stats_set_options', {
            ...customers, previous_options: 'new-options', enabled: true, base_path: '/customers', port: 9444,
        })).reply({
            feedback: savedFeedback, feedback_in_logs_only: true, result: { ...saved, options: 'next-options', port: 9444 },
        });
        await form.getByRole('textbox', { name: 'Path' }).fill('/cancelled');
        await page.getByRole('button', { name: 'Close user drawer' }).press('Enter');
        await form.waitFor({ state: 'hidden', timeout });
        await focused(optionsButton);
        await status(page, /1 users\./);
        assert.equal(preview.actions.length, next, 'Cancel makes no request.');

        await copyRow();
        (await request('user_stats_copy_url', { ...customers, user_id: john.id })).reply({ result: { url: link(john.id) } });
        await expectLoggedOnce(page, 'Stats URL copied.');
        assert.deepEqual(await page.evaluate(() => window.copiedStatsUrls), [link(john.id)]);
        assert.equal((await page.locator('#canvas').getAttribute('aria-label')).includes(mac), false);
        const statsField = page.getByRole('textbox', { name: 'Private stats URL' });
        assert.equal(await statsField.count(), 0);
        await copyRow();
        await page.evaluate(() => { window.blockClipboard = true; });
        (await request('user_stats_copy_url', { ...customers, user_id: john.id })).reply({ result: { url: link(john.id) } });
        await status(page, /Latest log: Clipboard unavailable\. Copy the stats URL from the Access tab\./);
        const copyFailure = await page.locator('#canvas').getAttribute('aria-label');
        assert.equal(copyFailure.split('Clipboard unavailable').length - 1, 1);
        assert.equal(copyFailure.includes(mac), false);
        assert.equal(await statsField.count(), 0);
        assert.deepEqual(await page.evaluate(() => window.copiedStatsUrls), [link(john.id)]);
        await selectConfigTab(page, 'staff');
        await status(page, /staff tab\./);
        assert.equal((await page.locator('#canvas').getAttribute('aria-label')).includes(mac), false);

        await selectConfigTab(page, 'customers');
        await preview.roster((await preview.rosterAction(2)).subscription, [john, paul]);
        await status(page, /2 users\./);
        await page.evaluate(() => { window.blockClipboard = false; });
        await page.getByRole('button', { name: `Copy stats URL for account ${paul.id}` }).press('Enter');
        (await request('user_stats_copy_url', { ...customers, user_id: paul.id })).reply({ result: { url: link(paul.id) } });
        await expectLoggedOnce(page, 'Stats URL copied.');
        assert.deepEqual(await page.evaluate(() => window.copiedStatsUrls), [link(john.id), link(paul.id)]);
        assert.equal(preview.actions.length, next, 'Copy needs only the account-scoped request.');
    } finally {
        await page.close();
    }
});

test('edits WaterWall user access and limits and creates a user with an exact ID while offline', async () => {
    const page = await workspace.browser.newPage({
        viewport: coreDesktop, permissions: ['clipboard-read', 'clipboard-write'], reducedMotion: 'reduce',
    });
    const data = fixture('stopped');
    const config = { name: 'Offline fixture', nodes: [{ name: 'staff', type: 'AuthenticationServer' }] };
    data.server.core.configs = [
        { id: 11, name: config.name, enabled: true, active: false, auth_nodes: ['staff'],
            users_access: { staff: offlineAccess } },
    ];
    const user = {
        id: '9007199254740993', name: 'Fixture account', enabled: false, gid: '4', 'wireguard-allowed-ips': '',
        time: { 'created-at-ms': '1920000000000', 'expire-at-ms': '1924992000000' },
        limit: { traffic: { up: '9875654321', down: '1000', total: '18446744073709551615' } },
        stats: { traffic: { up: '20', down: '30' } },
    };
    const schematic = structuredClone(workspace.waterwallSchematic);
    const uploadBandwidth = schematic.ui.users.limit_groups.flatMap(group => group.fields)
        .find(field => field.path === '/limit/bandwidth/up');
    uploadBandwidth.help = 'Bandwidth limits are rates for each direction. Enter 1048576 for 1 MiB/s.';
    const preview = await mockPreview(page, data, Promise.resolve(), schematic);
    const selector = { config_id: 11, node: 'staff', ...offlineScope, roster: true };
    const detailSelector = { action: 'get_config_user', config_id: 11, node: 'staff',
        user_id: user.id, ...offlineScope, include_password: true, include_revision: true };
    const storedPassword = 'fixture-saved-credential';
    const statsUrl = `https://stats.example/staff/${user.id}#v2.1800000000000.${randomBytes(32).toString('hex')}`;
    const statsField = page.getByRole('textbox', { name: 'Private stats URL' });
    let actionIndex = 0;
    let rosterIndex = 0;
    let subscription;
    let sequence = 1;
    const load = async rows => {
        const action = await preview.rosterAction(rosterIndex++);
        assert.equal(action.action, 'users_roster_subscribe');
        assert.equal(action.database_generation, offlineAccess.database_generation);
        subscription = action.subscription;
        await preview.roster(subscription, rows, { sequence: String(sequence++) });
    };
    const leave = async () => {
        await selectConfigTab(page, 'Nodes');
        assert.deepEqual(await preview.rosterAction(rosterIndex++),
            { action: 'users_roster_unsubscribe', subscription });
    };
    const requestDetails = async () => {
        await openOfflineEditor(page);
        const detail = await preview.action(actionIndex++);
        assertRequest(detail.request, detailSelector);
        return detail;
    };
    const details = async (record, password) => {
        const detail = await requestDetails();
        detail.reply({ result: { user: record, password } });
        await status(page, /Edit user\. Account section\./);
        await settleCanvas(page);
        assert.equal(preview.actions.length, actionIndex, 'Opening Edit makes one account detail request.');
    };
    try {
        await page.goto(workspace.url);
        await page.getByRole('link', { name: config.name, exact: true }).focus();
        await page.keyboard.press('Enter');
        const opened = await preview.action(actionIndex++);
        assertRequest(opened.request, { action: 'get_core_config', id: 11 });
        opened.reply({ result: { config, revision: 'fixture', editable: true } });

        await selectConfigTab(page, 'staff');
        await load([user]);
        await status(page, /staff tab\. AuthenticationServer users\..*1 users?\./);

        const initialDetail = await requestDetails();
        await status(page, /Loading account details\./);
        await leave();
        await selectConfigTab(page, 'staff');
        await load([user]);
        await status(page, /Loading account details\./);
        assert.equal(preview.actions.length, actionIndex, 'Returning to the tab keeps its pending account details.');
        initialDetail.reply({ result: { user, password: storedPassword } });
        await status(page, /Edit user\. Account section\./);
        await assertDrawerKeepsDocumentExtent(page);
        assert.equal(await page.getByRole('button', { name: `Copy stats URL for account ${user.id}`, exact: true })
            .count(), 0, 'Account has no stats shortcut in the footer.');
        assert.equal(await statsField.count(), 0);
        await assertDrawerFrame(page, 1200);
        assert.equal(await readUserField(page, ...accountPassword), storedPassword,
            'The saved password is visible when Edit opens.');
        assert.ok(!(await page.locator('#canvas').getAttribute('aria-label')).includes(storedPassword));
        await click(page, ...passwordVisibility);
        await copyUserField(page, ...accountPassword);
        await settleCanvas(page);
        assert.equal(await page.evaluate(() => navigator.clipboard.readText()), '', 'Hide masks the saved password.');
        await click(page, ...passwordVisibility);
        assert.equal(await readUserField(page, ...accountPassword), storedPassword,
            'Show reveals the password again without another request.');
        await saveUser(page);
        assert.equal(preview.actions.length, actionIndex, 'The saved password alone leaves the editor unchanged.');
        await click(page, ...othersTab);
        await status(page, /Edit user\. Access section\./);
        const statsRequest = await preview.action(actionIndex++);
        const statsSelector = { action: 'user_stats_copy_url', config_id: 11, node: 'staff', user_id: user.id };
        assertRequest(statsRequest.request, statsSelector);
        statsRequest.reply({ result: { url: statsUrl } });
        await statsField.waitFor({ timeout });
        assert.equal(await statsField.inputValue(), statsUrl);
        assert.ok(await statsField.evaluate(input => input.readOnly && document.activeElement !== input),
            'The link arrives without moving keyboard focus.');
        assert.equal(await page.evaluate(() => navigator.clipboard.readText()), '');
        assert.ok(!(await page.locator('#canvas').getAttribute('aria-label')).includes(statsUrl));
        const revealedStatsField = await statsField.elementHandle();
        await page.getByRole('button', { name: 'Copy stats URL', exact: true }).press('Enter');
        await page.waitForFunction(async url => (await navigator.clipboard.readText()) === url, statsUrl, { timeout });
        await page.evaluate(() => navigator.clipboard.writeText(''));
        assert.equal(preview.actions.length, actionIndex, 'Copy uses the link already loaded in Access.');
        await assertDrawerKeepsDocumentExtent(page);
        await assertDrawerFrame(page, 1200);
        await assertInlineFrames(page, groupId, 1152, 'group and enabled');
        await assertInlineFrames(page, [951, 500], 1152, 'incoming and outgoing connections');
        await replaceText(page, ...groupId, '18446744073709551616');
        await status(page, /Group ID requires a whole number/);
        await saveUser(page);
        assert.equal(preview.actions.length, actionIndex);
        const gid = '18446744073709551615';
        const allowedIps = '192.0.2.15/32';
        await replaceText(page, ...groupId, gid);
        await replaceText(page, ...allowedIpsField, allowedIps);

        // The two recorded tables add one shaded time row and three shaded usage rows.
        const statsRows = () => verticalRuns(page, 1200, 100, 1000, [31, 27, 34], 14);
        assert.deepEqual(await statsRows(), [], 'Access has no recorded tables.');
        await click(page, ...statsTab);
        await status(page, /Edit user\. Stats section\./);
        await statsField.waitFor({ state: 'detached', timeout });
        assert.equal(await revealedStatsField.evaluate(input => input.value), '');
        assert.equal(preview.actions.length, actionIndex, 'Stats does not fetch the private URL.');
        assert.equal((await statsRows()).length, 4, 'Stats shows Recorded times and Recorded usage.');
        await assertDrawerFrame(page, 1200);

        await click(page, ...othersTab);
        const staleStats = await preview.action(actionIndex++);
        assertRequest(staleStats.request, statsSelector);
        await click(page, ...accountTab);
        await status(page, /Edit user\. Account section\./);
        staleStats.reply({ result: { url: statsUrl } });
        await settleCanvas(page);
        assert.equal(await statsField.count(), 0, 'A late link reply cannot appear in Account.');
        await replaceText(page, ...expireAfter, '2.5001');
        await status(page, /Expire after requires a supported number of days with up to three decimal places/);
        await saveUser(page);
        assert.equal(preview.actions.length, actionIndex, 'Invalid expiry days cannot be saved.');
        await replaceText(page, ...expireAfter, '2.5');
        await click(page, ...startAfterFirstUse);

        assert.equal(await readUserField(page, ...totalTraffic), '18446744073.709');
        await click(page, ...trafficMode);
        assert.equal(await readUserField(page, ...uploadTraffic), '9.875');
        assert.equal(await readUserField(page, ...downloadTraffic), '0.000');
        await page.mouse.move(1067, 434);
        await status(page, 'Bandwidth limits are rates for each direction. Enter 1000000 for 1 MB/s.');
        for (const invalid of ['10.5312', '18446744073.710']) {
            await replaceText(page, ...uploadTraffic, invalid);
            await status(page, /Upload traffic \(GB\).*three decimal places/);
            await saveUser(page);
            assert.equal(preview.actions.length, actionIndex, 'Invalid traffic quotas cannot be saved.');
        }
        await replaceText(page, ...uploadTraffic, '10.531');
        await replaceText(page, ...downloadTraffic, '');
        await replaceText(page, 951, 467, '1000000');
        await saveUser(page);
        const save = await preview.action(actionIndex++);
        assertRequest(save.request, {
            action: 'edit_config_user', ...selector, user_id: user.id,
            user: { gid, 'wireguard-allowed-ips': allowedIps,
                time: { 'expire-at-ms': null, 'expire-after-first-usage-ms': '216000000' },
                limit: { traffic: { up: '10531000000', down: null, total: null }, bandwidth: { up: '1000000' } } },
        });
        const updated = { ...user, gid, 'wireguard-allowed-ips': allowedIps,
            time: { 'created-at-ms': user.time['created-at-ms'], 'expire-after-first-usage-ms': '216000000' },
            limit: { traffic: { up: '10531000000' }, bandwidth: { up: '1000000' } } };
        await leave();
        save.reply({ feedback: 'Saved fixture user.', feedback_in_logs_only: true, result: { user_id: user.id } });
        await selectConfigTab(page, 'staff');
        await load([updated]);
        await status(page, /staff tab\. AuthenticationServer users\.(?!.*Edit user\.).*1 users\./);
        await expectLoggedOnce(page, 'Saved fixture user.');
        assert.equal(preview.actions.length, actionIndex, 'Returning to the tab preserves the pending save result.');

        await click(page, 320, 226);
        await status(page, /Selected account 9007199254740993 is disabled\. Group 18446744073709551615\./);

        const replacementPassword = 'fixture-replacement-credential';
        await details(updated, storedPassword);
        await replaceText(page, ...accountPassword, replacementPassword);
        await saveUser(page);
        const replacement = await preview.action(actionIndex++);
        const passwordChange = {
            action: 'edit_config_user', ...selector, user_id: user.id, user: { password: replacementPassword },
        };
        assertRequest(replacement.request, passwordChange);
        replacement.reply({ ok: false, feedback: 'Fixture password save failed.', feedback_in_logs_only: true });
        await expectLoggedOnce(page, 'Fixture password save failed.');
        assert.ok(await readUserField(page, ...accountPassword) === replacementPassword,
            'A rejected save leaves the replacement available to retry.');
        await saveUser(page);
        const retryPassword = await preview.action(actionIndex++);
        assertRequest(retryPassword.request, passwordChange);
        retryPassword.reply({ result: { user_id: user.id } });
        await status(page, /staff tab\. AuthenticationServer users\.(?!.*Edit user\.).*1 users\./);

        await details(updated);
        await copyUserField(page, ...accountPassword);
        await settleCanvas(page);
        assert.equal(await page.evaluate(() => navigator.clipboard.readText()), '',
            'Opening an account without a returned password leaves the field empty.');
        await click(page, ...passwordVisibility);
        await click(page, ...passwordVisibility);
        assert.equal(preview.actions.length, actionIndex, 'Visibility changes never request an omitted password.');
        await click(page, 974, await drawerActionY(page));
        await status(page, /staff tab\. AuthenticationServer users\.(?!.*Edit user\.).*1 users\./);

        await click(page, 235, 137);
        await status(page, /Add user\. Account section\./);
        await assertDrawerKeepsDocumentExtent(page);
        const password = 'fixture-new-credential';
        const id = '9007199254740995';
        await replaceText(page, ...accountPassword, password);
        await click(page, ...othersTab);
        await status(page, /Add user\. Access section\./);
        assert.equal(preview.actions.length, actionIndex, 'Add does not request a private URL.');
        await replaceText(page, ...userIdField, id);
        await createUser(page);
        const create = await preview.action(actionIndex++);
        assertRequest(create.request, {
            action: 'create_config_user', ...selector, user: { id, password, enabled: true },
        });
        create.reply({ result: { user_id: id } });
        await preview.roster(subscription, [updated, { id, enabled: true }], { sequence: String(sequence++) });
        await status(page, /staff tab\. AuthenticationServer users\..*2 users\./);

        await page.setViewportSize(portrait);
        await settleCanvas(page);
        const filters = await page.getByRole('button', { name: 'Filter accounts' }).boundingBox();
        await replaceText(page, 150, filters.y + filters.height + 16, user.id);
        await status(page, /1 matches of 2 users/);
        const rowOptions = await rosterRowOptions(page, user.id);
        const rowY = rowOptions.y + rowOptions.height / 2;
        await click(page, rowOptions.x + rowOptions.width / 2, rowY);
        await click(page, 250, rowY + deleteOptionOffset);
        await status(page, /Delete user\..*Delete Fixture account \(ID 9007199254740993\) from staff\?/);
        assert.equal(preview.actions.length, actionIndex, 'The compact Options menu waits for deletion confirmation.');
        await chooseUserConfirmation(page, 'Yes');
        const deletion = await preview.action(actionIndex++);
        assertRequest(deletion.request, { action: 'delete_config_user', ...selector, user_id: user.id });
        deletion.reply({ result: { user_id: user.id } });
        await preview.roster(subscription, [{ id, enabled: true }], { sequence: String(sequence++) });
        await status(page, /1 users\./);
    } finally {
        await page.close();
    }
});

test('uses adapter ranges, automatic IDs, and whole-megabyte quota bounds', async () => {
    const page = await workspace.browser.newPage({ viewport: coreDesktop, reducedMotion: 'reduce' });
    const data = fixture('stopped');
    const config = { name: 'User ranges fixture', nodes: [{ name: 'staff', type: 'AuthenticationServer' }] };
    data.server.core.configs = [{ id: 12, name: config.name, enabled: true, active: false, auth_nodes: ['staff'],
        users_access: { staff: offlineAccess } }];
    const schematic = structuredClone(workspace.waterwallSchematic);
    const controls = schematic.ui.users;
    delete controls.fields.id.minimum;
    delete controls.access_fields.find(field => field.path === '/record-stat-interval-ms').maximum;
    const uploadQuota = controls.limit_groups[0].fields.find(field => field.path === '/limit/traffic/up');
    Object.assign(uploadQuota, { minimum: 500000, maximum: 2500000 });
    const preview = await mockPreview(page, data, Promise.resolve(), schematic);
    const selector = { config_id: 12, node: 'staff', ...offlineScope, roster: true };
    try {
        await page.goto(workspace.url);
        await page.getByRole('link', { name: config.name, exact: true }).focus();
        await page.keyboard.press('Enter');
        const opened = await preview.action(0);
        assertRequest(opened.request, { action: 'get_core_config', id: 12 });
        opened.reply({ result: { config, revision: 'fixture', editable: true } });
        await selectConfigTab(page, 'staff');
        const { subscription } = await preview.rosterAction(0);
        const hostClock = 1795000000000;
        const sentRosterAt = Date.now();
        await preview.roster(subscription, [], { host_time: String(hostClock) });
        await status(page, /staff tab\. AuthenticationServer users\..*0 users\./);

        await click(page, 235, 137);
        await status(page, /Add user\. Account section\./);
        await settleCanvas(page);
        await assertDrawerFrame(page, 1200);
        const paneBorders = await horizontalRuns(page, 76, 145, coreDesktop.width, [61, 58, 67]);
        assert.ok(paneBorders.length >= 3, 'Expected the sidebar edge and both workspace edges.');
        const panePadding = 11;
        const contentLeft = paneBorders[1][0] + panePadding;
        const drawerRight = coreDesktop.width - 5;
        const drawerWidth = Math.floor((paneBorders.at(-1)[1] - panePadding - contentLeft) * 0.4);
        assert.deepEqual(await drawerBounds(page), [drawerRight - drawerWidth + 1, drawerRight - 1],
            'The drawer uses 40% of the Users content width and the five-pixel right gutter.');
        const [divider] = await horizontalRuns(page, 75, 846, 1248, [61, 58, 67], 30);
        assert.ok(divider && accountTab[0] < divider[0] && divider[0] < othersTab[0] && othersTab[0] < divider[1],
            'The divider opens beneath Account and continues beneath Access.');
        await click(page, ...statsTab);
        await status(page, /Add user\. Account section\./);
        await assertInlineFrames(page, expireAfter, startAfterFirstUse[0], 'expiry');
        await assertInlineFrames(page, totalTraffic, trafficMode[0], 'total traffic');
        await click(page, 640, 137);
        await status(page, /staff tab\. AuthenticationServer users\.(?!.*Add user\.).*0 users\./);
        assert.equal(await drawerBounds(page), undefined,
            'With reduced motion, an outside click closes the drawer immediately.');
        assert.equal(preview.rosterActions.length, 1, 'Dismissing the drawer does not activate the refresh button.');
        await click(page, 235, 137);
        await status(page, /Add user\. Account section\./);
        const password = 'fixture-explicit-id';
        await replaceText(page, ...accountPassword, password);
        await replaceText(page, ...expireAfter, '2');
        await replaceText(page, ...totalTraffic, '1.5');
        await click(page, ...trafficMode);
        await click(page, ...othersTab);
        await status(page, /Add user\. Access section\./);
        await assertDrawerFrame(page, 1200);
        await replaceText(page, ...userIdField, '0');
        await status(page, /User ID requires a whole number from 1 to 18446744073709551615\./);
        await createUser(page);
        assert.equal(preview.actions.length, 1, 'Explicit ID 0 cannot be submitted.');

        await replaceText(page, ...userIdField, '1');
        await replaceText(page, ...recordStatsInterval, '2147483648');
        await status(page, /Record stats interval \(ms\) requires a whole number from 0 to 2147483647\./);
        await createUser(page);
        assert.equal(preview.actions.length, 1, 'An interval above INT_MAX cannot be submitted.');
        const interval = '2147483647';
        await replaceText(page, ...recordStatsInterval, interval);
        await click(page, ...accountTab);
        await status(page, /Add user\. Account section\./);
        await settleCanvas(page);
        for (const outside of ['0', '0.003']) {
            await replaceText(page, ...uploadTraffic, outside);
            await status(page, /Upload traffic \(GB\) must be between 0\.001 and 0\.002/);
            await createUser(page);
            assert.equal(preview.actions.length, 1, 'A quota outside the whole-megabyte range cannot be submitted.');
        }
        await replaceText(page, ...uploadTraffic, '0.001');
        await createUser(page);
        const explicit = await preview.action(1);
        const minimumQuota = { traffic: { up: '1000000' } };
        const deadline = Number(explicit.request.user.time['expire-at-ms']);
        const earliest = hostClock + 2 * 86400000;
        assert.ok(deadline >= earliest && deadline <= earliest + Date.now() - sentRosterAt,
            'Expiry is two days after the server clock at submission.');
        assertRequest(explicit.request, {
            action: 'create_config_user', ...selector,
            user: { id: '1', password, enabled: true, 'record-stat-interval-ms': interval, limit: minimumQuota,
                time: { 'expire-at-ms': String(deadline) } },
        });
        const created = { id: '1', enabled: true, 'record-stat-interval-ms': interval, limit: minimumQuota };
        explicit.reply({ result: { user_id: created.id } });
        await preview.roster(subscription, [created], { sequence: '2' });
        await status(page, /staff tab\. AuthenticationServer users\..*1 users\./);

        await click(page, 235, 137);
        await status(page, /Add user\. Account section\. Next ID 2\./);
        const automaticPassword = 'fixture-automatic-id';
        await page.setViewportSize(portrait);
        await settleCanvas(page);
        await assertDrawerFrame(page, 300, compactDrawerActionX);
        assert.deepEqual(await drawerBounds(page), [6, portrait.width - 6],
            'The portrait drawer has five-pixel gutters on both sides.');
        await assertInlineFrames(page, [110, 269], 219, 'portrait expiry');
        await assertInlineFrames(page, [110, 335], 321, 'portrait total traffic');
        await replaceText(page, 110, 203, automaticPassword);
        await click(page, 321, 335);
        await replaceText(page, 110, 335, '0.002');
        await click(page, 321, 335);
        await replaceText(page, 110, 335, '18446744073.709');

        // The Account fields scroll inside the portrait editor, with the actions below them.
        await page.setViewportSize({ ...portrait, height: 550 });
        await settleCanvas(page);
        await page.mouse.move(260, 440);
        await page.mouse.wheel(0, 1000);
        await settleCanvas(page);
        assert.equal(await page.evaluate(() => window.scrollY), 0);
        const actionY = await drawerActionY(page, compactDrawerActionX);
        await replaceText(page, 110, actionY - 156, '4');
        await click(page, 78, actionY);
        const automatic = await preview.action(2);
        assertRequest(automatic.request, {
            action: 'create_config_user', ...selector,
            user: { password: automaticPassword, enabled: true,
                limit: { traffic: { total: '18446744073709000000' }, ips: '4' } },
        });
        // Another operator took ID 2 before the backend opened the saved database for this create.
        automatic.reply({ result: { user_id: '3' } });
        await preview.roster(subscription, [created, { id: '2', enabled: true }, { id: '3', enabled: true }],
            { sequence: '3' });
        await status(page, /staff tab\. AuthenticationServer users\..*3 users\./);
    } finally {
        await page.close();
    }
});

const liveOperations = ['list-users', 'get-user', 'status', 'create-user', 'update-user', 'change-user-password'];

async function openRosterFixture(page, source = 'offline', options = {}) {
    const node = 'staff';
    const config = { name: 'Roster fixture', nodes: [{ name: node, type: 'AuthenticationServer' }] };
    const configId = 11;
    const live = source === 'live';
    const access = { source, run_id: 'staff-run', database_generation: 'staff-db',
        ...(live ? { operations: liveOperations } : {}), ...options.access };
    const entry = { id: configId, name: config.name, enabled: true, active: live, auth_nodes: [node],
        users_access: { [node]: access } };
    const data = fixture(live ? 'running' : 'stopped');
    data.server.core.configs = [entry];
    const preview = await mockPreview(page, data, Promise.resolve(), options.schematic);
    await page.goto(workspace.url);
    await page.getByRole('link', { name: config.name, exact: true }).focus();
    await page.keyboard.press('Enter');
    const configRead = await preview.action(0);
    assertRequest(configRead.request, { action: 'get_core_config', id: configId });
    configRead.reply({ result: { config, revision: 'fixture', editable: !live } });
    await selectConfigTab(page, node);
    const scope = { config_id: configId, node, source, run_id: access.run_id };
    return { preview, data, entry, scope };
}

test('slides the Edit user drawer out on an outside click', async () => {
    const page = await workspace.browser.newPage({ viewport: coreDesktop, reducedMotion: 'no-preference' });
    try {
        await page.clock.install();
        const { preview } = await openRosterFixture(page);
        const { subscription } = await preview.rosterAction(0);
        const account = { id: '1', name: 'Existing account', enabled: true };
        await preview.roster(subscription, [account]);
        await status(page, /Saved · 1 users/);

        await openOfflineEditor(page);
        (await preview.action(1)).reply({ result: { user: account } });
        await status(page, /Edit user\. Account section\./);
        await page.clock.pauseAt(new Date(await page.evaluate(() => Date.now()) + 500));
        const opened = await drawerBounds(page);
        assert.ok(opened, 'The opened drawer has a visible background.');
        assert.equal(coreDesktop.width - opened[1] - 1, 5, 'The edit drawer stops at the five-pixel right gutter.');

        await page.mouse.click(235, 137);
        await page.clock.runFor(130);
        const exiting = await drawerBounds(page);
        assert.ok(exiting && exiting[0] > opened[0] && exiting[0] < opened[1],
            'The drawer slides toward the right before disappearing.');
        await page.clock.runFor(180);
        assert.equal(await drawerBounds(page), undefined);
        assert.doesNotMatch(await page.locator('#canvas').getAttribute('aria-label'), /Edit user|Add user/,
            'The outside click closes Edit without opening Add.');
        assert.equal(preview.actions.length, 2, 'Closing the drawer does not send an account request.');
    } finally {
        await page.close();
    }
});

test('prefills and regenerates user passwords locally', async () => {
    const page = await workspace.browser.newPage({
        viewport: coreDesktop, reducedMotion: 'reduce', permissions: ['clipboard-read', 'clipboard-write'],
    });
    const regeneratePassword = [1198, 203];
    const regenerateUuid = [1233, 203];
    const generated = /^[A-Za-z0-9]{10}$/;
    const uuidV4 = /^[0-9a-f]{8}-[0-9a-f]{4}-4[0-9a-f]{3}-[89ab][0-9a-f]{3}-[0-9a-f]{12}$/;
    try {
        const { preview, scope } = await openRosterFixture(page);
        const { subscription } = await preview.rosterAction(0);
        await preview.roster(subscription, []);
        await status(page, /Saved · 0 users/);

        await click(page, 235, 137);
        await status(page, /Add user\. Account section\./);
        const initialPassword = await readUserField(page, ...accountPassword);
        assert.match(initialPassword, generated);
        assert.ok(!(await page.locator('#canvas').getAttribute('aria-label')).includes(initialPassword));
        await click(page, ...passwordVisibility);
        await copyUserField(page, ...accountPassword);
        await settleCanvas(page);
        assert.equal(await page.evaluate(() => navigator.clipboard.readText()), '', 'Hide masks a generated password.');
        assert.equal(preview.actions.length, 1, 'Opening Add user and toggling visibility require no request.');
        await createUser(page);
        const initial = await preview.action(1);
        assertRequest(initial.request, {
            action: 'create_config_user', ...scope, roster: true, user: { password: initialPassword, enabled: true },
        });
        const first = { id: '1', enabled: true };
        initial.reply({ result: { user_id: first.id } });
        await preview.roster(subscription, [first], { sequence: '2' });
        await status(page, /staff tab\. AuthenticationServer users\.(?!.*Add user\.).*1 users\./);

        await click(page, 235, 137);
        await status(page, /Add user\. Account section\./);
        await replaceText(page, ...accountPassword, 'manual-create-password');
        await click(page, ...regeneratePassword);
        assert.match(await readUserField(page, ...accountPassword), generated);
        await click(page, ...regenerateUuid);
        const firstUuid = await readUserField(page, ...accountPassword);
        assert.match(firstUuid, uuidV4);
        await click(page, ...regenerateUuid);
        const refreshedPassword = await readUserField(page, ...accountPassword);
        assert.match(refreshedPassword, uuidV4);
        assert.notEqual(refreshedPassword, firstUuid);
        assert.equal(preview.actions.length, 2, 'Regenerating an Add user password requires no request.');
        await createUser(page);
        const refreshed = await preview.action(2);
        assertRequest(refreshed.request, {
            action: 'create_config_user', ...scope, roster: true, user: { password: refreshedPassword, enabled: true },
        });
        const second = { id: '2', enabled: true };
        refreshed.reply({ result: { user_id: second.id } });
        await preview.roster(subscription, [first, second], { sequence: '3' });
        await status(page, /staff tab\. AuthenticationServer users\.(?!.*Add user\.).*2 users\./);

        await openOfflineEditor(page, 226, 0);
        const detail = await preview.action(3);
        assertRequest(detail.request, { action: 'get_config_user', ...scope, user_id: first.id, include_password: true, include_revision: true });
        detail.reply({ result: { user: first } });
        await status(page, /Edit user\. Account section\./);
        await replaceText(page, ...accountPassword, 'manual-edit-password');
        await click(page, ...regeneratePassword);
        assert.match(await readUserField(page, ...accountPassword), generated);
        await click(page, ...regenerateUuid);
        const draftPassword = await readUserField(page, ...accountPassword);
        assert.match(draftPassword, uuidV4);
        assert.equal(preview.actions.length, 4, 'Generating a visible Edit password draft requires no request.');
        await saveUser(page);
        const edited = await preview.action(4);
        assertRequest(edited.request, {
            action: 'edit_config_user', ...scope, roster: true, user_id: first.id, user: { password: draftPassword },
        });
    } finally {
        await page.close();
    }
});

test('toggles a saved account from the compact roster', async () => {
    const page = await workspace.browser.newPage({ viewport: coreDesktop });
    try {
        const { preview, scope } = await openRosterFixture(page);
        const { subscription } = await preview.rosterAction(0);
        const row = { id: '41', name: 'Alice', enabled: true };
        await preview.roster(subscription, [row]);
        await status(page, /Saved · 1 users/);
        await page.setViewportSize(portrait);
        await settleCanvas(page);

        const options = await rosterRowOptions(page, row.id);
        const rowY = options.y + options.height / 2;
        const dividers = await horizontalRuns(page, rowY, 22, portrait.width, [61, 58, 67]);
        const [right] = dividers[2];
        await click(page, right - 10, rowY);
        const toggle = await preview.action(1);
        assertRequest(toggle.request, { action: 'edit_config_user', ...scope, user_id: row.id,
            roster: true, user: { enabled: false } });
        toggle.reply({ result: { user_id: row.id } });
        await preview.roster(subscription, [{ ...row, enabled: false }], { sequence: '2' });
        await status(page, /Selected account 41 is disabled/);
    } finally {
        await page.close();
    }
});

test('cancels a pending live lookup from the compact roster', async () => {
    const page = await workspace.browser.newPage({ viewport: coreDesktop });
    try {
        const { preview, data, scope } = await openRosterFixture(page, 'live');
        const { subscription } = await preview.rosterAction(0);
        const row = { id: '41', enabled: true };
        await preview.roster(subscription, [row]);
        await status(page, /Live · 1 users/);
        await page.setViewportSize(portrait);
        await settleCanvas(page);

        const options = await rosterRowOptions(page, row.id);
        const rowY = options.y + options.height / 2;
        const scanBottom = rowY + 80;
        const border = [61, 58, 67];
        const dividers = await horizontalRuns(page, scanBottom, 22, portrait.width, border);
        const [toggleLeft] = dividers[1];
        const optionsX = options.x + options.width / 2;
        await click(page, optionsX, rowY);
        await click(page, portrait.width / 2, rowY + editOptionOffset);
        const lookup = await preview.action(1);
        assertRequest(lookup.request, { action: 'get_live_config_user', ...scope, user_id: row.id });
        await status(page, /Loading account details/);
        const tableOutline = await verticalRuns(page, toggleLeft, rowY - 90, scanBottom, border, 20);
        const divider = tableOutline.find(([, end]) => end === scanBottom);
        assert.ok(divider, 'Expected the roster divider below Cancel lookup.');
        const [top] = divider;
        await click(page, portrait.width - 110, top - 14);
        await page.waitForFunction(() => !document.querySelector('#canvas').ariaLabel.includes('Loading account details'));
        lookup.reply({ result: { user: row, if_match: '34'.repeat(24) } });
        const refreshed = 'Received a workspace snapshot after the cancelled lookup.';
        data.logs.push({ source: 'panel', ts: '09:41:04', level: 'info', message: refreshed });
        await preview.broadcast();
        await status(page, `Latest log: ${refreshed}`);
        assert.doesNotMatch(await page.locator('#canvas').getAttribute('aria-label'), /Account section/);
    } finally {
        await page.close();
    }
});

test('sorts, searches and scrolls 1,000 live accounts locally', async () => {
    const page = await workspace.browser.newPage({ viewport: coreDesktop });
    try {
        const { preview, scope } = await openRosterFixture(page, 'live');
        const sub = await preview.rosterAction(0);
        assert.deepEqual(sub, { action: 'users_roster_subscribe', ...scope, database_generation: 'staff-db',
            subscription: sub.subscription });
        await status(page, /Loading users/);
        const id = index => String(9007199254740993n + BigInt(index));
        const alice = '18446744073709551615';
        const rows = Array.from({ length: 1000 }, (_, index) => ({
            id: index === 999 ? alice : id(index), enabled: true, gid: '0',
            name: index === 999 ? 'Élodie##team' : index === 998 ? 'Elodie' : `Account ${index}`,
            name_preview_state: index === 999 ? 'truncated' : 'complete',
            stats: { traffic: { up: index === 998 ? '1' : '18446744073709551615',
                down: index === 999 ? '18446744073709551615' : String(20 + index) } },
            time: { 'expire-at-ms': '0', 'expire-after-first-usage-ms': '0' },
        }));
        await preview.rosterFrame(sub.subscription, { event: 'begin', attempt: '1', sequence: '1', total: 1000 });
        await preview.rosterFrame(sub.subscription, { event: 'chunk', attempt: '1', index: 0,
            rows: rows.slice(0, 250), removed: [] });
        await status(page, /Loading 250 of 1000/);
        await replaceText(page, 420, 137, '  ÉLODIE  ');
        await status(page, /Loading 250 of 1000/);
        assert.doesNotMatch(await page.locator('#canvas').getAttribute('aria-label'), /No matches/);
        for (let index = 1; index < 4; ++index) {
            await preview.rosterFrame(sub.subscription, { event: 'chunk', attempt: '1', index,
                rows: rows.slice(index * 250, (index + 1) * 250), removed: [] });
        }
        await preview.rosterFrame(sub.subscription, { event: 'end', attempt: '1', chunks: 4 });
        await status(page, /1 matches of 1000 users/);
        await click(page, 320, 222);
        await status(page, new RegExp(`Selected account ${alice}`));
        await replaceText(page, 420, 137, '  000' + id(474) + '  ');
        await status(page, /1 matches of 1000 users/);
        await click(page, 320, 222);
        await status(page, new RegExp(`Selected account ${id(474)}`));
        await replaceText(page, 420, 137, 'ELODIE');
        await status(page, /1 matches of 1000 users/);
        await click(page, 320, 222);
        await status(page, new RegExp(`Selected account ${id(998)}`));

        await replaceText(page, 420, 137, '  Account 474  ');
        await status(page, /1 matches of 1000 users/);
        await replaceText(page, 420, 137, 'Account  474');
        await status(page, /0 matches of 1000 users.*No matches/);
        await replaceText(page, 420, 137, ' 18446744073709551616 ');
        await status(page, /0 matches of 1000 users.*No matches/);
        await replaceText(page, 420, 137, '   ');
        await status(page, /1000 users\. Sorted by ID ascending/);
        const headerDividers = async () => (await horizontalRuns(
            page, 185, 185, page.viewportSize().width, [61, 58, 67])).map(([x]) => x);
        const desktopDividers = await headerDividers();
        await page.setViewportSize({ ...coreDesktop, width: 1536 });
        await settleCanvas(page);
        const wideDividers = await headerDividers();
        assert.deepEqual(wideDividers.slice(0, 8), desktopDividers.slice(0, 8),
            'Name and the other leading columns keep their widths as the viewport grows.');
        assert.equal(wideDividers.length, 11, 'Days Left has its own divider before the outer table and pane borders.');
        assert.ok(wideDividers[9] - wideDividers[8] > 200, 'Spare width follows the last visible column.');
        await page.setViewportSize(coreDesktop);
        await settleCanvas(page);
        await click(page, rosterColumnX.trafficUsage, 194);
        await status(page, /Sorted by Traffic usage ascending/);
        await click(page, 320, 222);
        await status(page, new RegExp(`Selected account ${id(998)}`));
        await page.mouse.move(350, 430);
        await page.mouse.wheel(0, 600);
        await settleCanvas(page);
        await click(page, 320, 222);
        assert.doesNotMatch(await page.locator('#canvas').getAttribute('aria-label'),
            new RegExp(`Selected account ${id(998)} is`), 'The frozen header keeps the first visible row clickable.');
        await page.mouse.wheel(0, -1000);
        await settleCanvas(page);

        await preview.roster(sub.subscription, [{ ...rows[999], stats: { traffic: { up: '0', down: '0' } } }],
            { sequence: '2', base_sequence: '1', total: 1000, attempt: '2' });
        await click(page, 320, 222);
        await status(page, new RegExp(`Selected account ${alice} is enabled\\. Group Default\\. Traffic usage 0 B`));
        assert.equal(preview.actions.length, 1, 'Search, sort and scrolling leave the ordinary socket action queue unchanged.');
        assert.equal(preview.rosterActions.length, 1);

        await page.setViewportSize(portrait);
        await settleCanvas(page);
        await status(page, /Sorted by Traffic usage ascending/);
        await click(page, 110, 505);
        await status(page, new RegExp(`Selected account ${alice}`));
        const options = await rosterRowOptions(page, alice);
        await click(page, 44, options.y - 20);
        await status(page, /Sorted by ID ascending/);
        assert.equal(preview.rosterActions.length, 1);
    } finally {
        await page.close();
    }
});

test('combines and saves local roster filters and tracks quota crossings without another read', async () => {
    const page = await workspace.browser.newPage({ viewport: coreDesktop });
    try {
        const { preview } = await openRosterFixture(page);
        const { subscription } = await preview.rosterAction(0);
        const max = '18446744073709551615';
        const large = { id: '1', name: 'Large', enabled: true, gid: max,
            stats: { traffic: { up: max, down: '1' } }, limit: { traffic: { total: max } },
            time: { 'expire-at-ms': '1795086400000' } };
        const small = { ...large, id: '4', stats: { traffic: { up: '1', down: '2' } } };
        await preview.roster(subscription, [large, { ...large, id: '2', enabled: false },
            { ...large, id: '3', gid: '3' }, small, { ...large, id: '5', time: {} }]);
        await status(page, /Saved · 5 users/);
        const filters = page.getByRole('button', { name: 'Filter accounts' });
        const { x, y, height } = await filters.boundingBox();
        await filters.press('Enter');
        await settleCanvas(page);
        const at = (dx, dy) => click(page, x + dx, y + height + dy);
        const choose = async (row, index) => {
            const middle = 28 + 33 * row;
            await at(125, middle);
            await at(125, middle + 32 + 23 * index);
        };
        await choose(0, 1);
        await status(page, /4 matches of 5 users.*Filters · Enabled/);
        await choose(1, 2);
        await status(page, /3 matches of 5 users.*Next 7 days/);
        await choose(2, 2);
        await status(page, /2 matches of 5 users.*Quota reached/);
        await replaceText(page, x + 120, y + height + 127, max);
        await status(page, /1 matches of 5 users/);
        await at(26, 160);
        await status(page, /Compact rows/);
        await at(50, 193);
        await at(130, 193);
        await status(page, /Saved · 5 users/);
        await at(165, 250);
        await status(page, /1 matches of 5 users.*Group 18446744073709551615/);
        await preview.roster(subscription, [{ ...large, stats: small.stats }],
            { sequence: '2', base_sequence: '1', total: 5 });
        await status(page, /0 matches of 5 users.*No matches/);
        await preview.roster(subscription, [{ ...small, limit: { traffic: { down: '2' } } }],
            { sequence: '3', base_sequence: '2', total: 5 });
        await status(page, /1 matches of 5 users/);
        assert.ok(await rosterRowOptions(page, small.id));
        assert.equal(preview.actions.length, 1);
        assert.equal(preview.rosterActions.length, 1);
    } finally {
        await page.close();
    }
});

test('sorts combined traffic exactly across the 64-bit boundary and keeps missing usage last', async () => {
    const page = await workspace.browser.newPage({ viewport: coreDesktop });
    try {
        const { preview } = await openRosterFixture(page, 'live');
        const { subscription } = await preview.rosterAction(0);
        const max = '18446744073709551615';
        const row = (id, up, down) => ({ id: String(id), enabled: true, stats: { traffic: { up, down } } });
        await preview.roster(subscription, [
            row(1, max, max), row(2, '10', null), row(7, max, '1'), row(9, max, '2'),
            row(11, max, '0'), row(12, '1', max), row(20, '0', '0'),
        ]);
        await status(page, /Live · 7 users/);
        for (const [direction, ids] of [
            ['ascending', [20, 11, 7, 12, 9, 1, 2]],
            ['descending', [1, 9, 7, 12, 11, 20, 2]],
        ]) {
            await click(page, rosterColumnX.trafficUsage, 194);
            await status(page, new RegExp(`Sorted by Traffic usage ${direction}`));
            for (const [index, id] of ids.entries()) {
                await click(page, 320, 222 + 38 * index);
                await status(page, new RegExp(`Selected account ${id} is enabled`));
                if (id === 1) {
                    await status(page, /Traffic usage 36\.9 EB\. Avg upload speed Unavailable\. Avg download speed Unavailable\./);
                }
            }
            await status(page, /Traffic usage Unavailable\./);
        }
        assert.equal(preview.actions.length, 1, 'Sorting and reading unavailable speeds use the local roster.');
        assert.equal(preview.rosterActions.length, 1);
    } finally {
        await page.close();
    }
});

for (const source of ['live', 'offline']) {
    test(`shows per-direction average charged speeds only over observed live reports (${source})`, async () => {
        const page = await workspace.browser.newPage({ viewport: coreDesktop });
        try {
            const { preview } = await openRosterFixture(page, source);
            const { subscription } = await preview.rosterAction(0);
            const origin = await page.evaluate(() => Math.ceil(performance.now()));
            const row = (id, up, down) => ({ id, enabled: true, stats: { traffic: { up, down } } });
            const report = async (sequence, rows) => {
                const elapsed = (sequence - 1) * 2000;
                await page.evaluate(time => { performance.now = () => time; }, origin + elapsed);
                await preview.roster(subscription, rows, { sequence: String(sequence), total: 3,
                    base_sequence: sequence === 1 ? undefined : String(sequence - 1),
                    host_time: String(1795000000000 + elapsed) });
            };
            const unavailable = /Avg upload speed Unavailable\. Avg download speed Unavailable\./;
            await report(1, [row('1', '10', '50'), row('2', '0', '0'), row('3', '0', '0')]);
            await status(page, /3 users/);
            await click(page, 320, 222);
            await status(page, unavailable);
            await report(2, [row('1', '6000000', '2000000'), row('2', '5000', '1000')]);
            await status(page, /Traffic usage 8\.0 MB\. Avg upload speed Unavailable\. Avg download speed Unavailable\./);
            await report(3, [row('1', '2006000000', '2000000'), row('2', '5000', '2001000')]);
            await status(page, /Traffic usage 2\.0 GB/);
            if (source === 'offline') {
                await status(page, unavailable);
                return;
            }
            await status(page, /Avg upload speed 1\.0 GB\/s\. Avg download speed 0 B\/s\./);

            await click(page, rosterColumnX.uploadSpeed, 194);
            await status(page, /Sorted by Avg upload speed ascending/);
            await click(page, 320, 298);
            await status(page, /Selected account 3 .*Avg upload speed Unavailable\./);
            await click(page, 320, 222);
            await status(page, /Selected account 2 .*Avg upload speed 0 B\/s\. Avg download speed 1\.0 MB\/s\./);
            await report(4, [{ ...row('2', '5000', '2001000'), enabled: false }]);
            await status(page, /Selected account 2 is disabled.*Avg download speed 1\.0 MB\/s\./);
            await click(page, rosterColumnX.downloadSpeed, 194);
            await status(page, /Sorted by Avg download speed ascending/);
            await click(page, 320, 222);
            await status(page, /Selected account 1 /);

            await report(5, [row('1', '2006000000', '502000000'), row('2', '5600', '2001000')]);
            await status(page, /Traffic usage 2\.5 GB/);
            await click(page, 320, 222);
            await status(page, /Selected account 2 .*Avg upload speed 150 B\/s\. Avg download speed 0 B\/s\./);
            await preview.rosterFrame(subscription, { event: 'state', state: 'stale', message: 'Fixture outage.' });
            await status(page, /Stale · 3 users/);
            await status(page, unavailable);
            assert.equal(preview.actions.length, 1);
            assert.equal(preview.rosterActions.length, 1);
        } finally {
            await page.close();
        }
    });
}

test('discards broken chunks, retains a complete stale roster, and scopes data to visible subscriptions', async () => {
    const page = await workspace.browser.newPage({ viewport: coreDesktop });
    try {
        const { preview, scope, entry, data } = await openRosterFixture(page, 'live');
        const first = (await preview.rosterAction(0)).subscription;
        const alice = { id: '42', name: 'Alice', enabled: true };
        await preview.rosterFrame(first, { event: 'begin', attempt: '1', sequence: '1', total: 2 });
        await preview.rosterFrame(first, { event: 'chunk', attempt: '1', index: 0, rows: [alice] });
        await status(page, /Loading 1 of 2/);
        await preview.rosterFrame(first, { event: 'chunk', attempt: '1', index: 2,
            rows: [{ id: '43', enabled: true }], removed: [] });
        assert.deepEqual(await preview.rosterAction(1), { action: 'users_roster_refresh', subscription: first, resync: true });
        await preview.rosterFrame(first, { event: 'end', attempt: '1', chunks: 2 });
        await status(page, /Loading users/);
        await preview.roster(first, [alice], { attempt: '2', sequence: '8' });
        await status(page, /Live · 1 users/);
        await preview.rosterFrame(first, { event: 'state', state: 'stale', message: 'Core probe failed.' });
        await status(page, /Core probe failed.*Stale · 1 users.*Showing stale accounts/);
        await preview.rosterFrame(first, { event: 'state', state: 'ready' });
        await status(page, /Live · 1 users/);

        const visibility = state => page.evaluate(state => {
            Object.defineProperty(document, 'visibilityState', { configurable: true, value: state });
            document.dispatchEvent(new Event('visibilitychange'));
        }, state);
        await visibility('hidden');
        assert.deepEqual(await preview.rosterAction(2), { action: 'users_roster_unsubscribe', subscription: first });
        await preview.roster(first, [{ ...alice, enabled: false }], { sequence: '9' });
        await visibility('visible');
        const second = await preview.rosterAction(3);
        assert.equal(second.action, 'users_roster_subscribe');
        assert.notEqual(second.subscription, first);
        await status(page, /Refreshing accounts/);
        await click(page, 320, 222);
        await status(page, /Refreshing accounts.*Selected account 42 is enabled/);
        await click(page, rosterColumnX.enable, 226);
        await click(page, rosterColumnX.options, 226);
        await click(page, rosterColumnX.options + 40, 226 + editOptionOffset);
        assert.equal(preview.actions.length, 1, 'Cached rows cannot toggle accounts or open account details.');

        const bob = { id: '43', name: 'Bob', enabled: true };
        await preview.roster(first, [bob], { sequence: '10' });
        await preview.rosterFrame(second.subscription, { event: 'begin', attempt: '1', sequence: '1', total: 2 });
        await preview.rosterFrame(second.subscription, { event: 'chunk', attempt: '1', index: 0,
            rows: [{ ...alice, enabled: false }], removed: [] });
        const partial = 'Received a workspace snapshot during the roster replacement.';
        data.logs.push({ source: 'panel', ts: '09:41:04', level: 'info', message: partial });
        await preview.broadcast();
        await status(page, `Latest log: ${partial}`);
        await status(page, /Refreshing accounts.*Selected account 42 is enabled/);
        await preview.rosterFrame(second.subscription, { event: 'chunk', attempt: '1', index: 1,
            rows: [bob], removed: [] });
        await preview.rosterFrame(second.subscription, { event: 'end', attempt: '1', chunks: 2 });
        await status(page, /Live · 2 users.*Selected account 42 is disabled/);

        await visibility('hidden');
        assert.deepEqual(await preview.rosterAction(4), { action: 'users_roster_unsubscribe',
            subscription: second.subscription });
        entry.users_access.staff = { source: 'live', operations: ['list-users'], run_id: 'restarted',
            database_generation: 'replacement' };
        await preview.broadcast();
        await status(page, /The node's database changed/);
        await visibility('visible');
        const restarted = await preview.rosterAction(5);
        assert.deepEqual(restarted, { action: 'users_roster_subscribe', ...scope, run_id: 'restarted',
            database_generation: 'replacement', subscription: restarted.subscription });
        await status(page, /Loading users/);
        assert.doesNotMatch(await page.locator('#canvas').getAttribute('aria-label'), /2 users|Selected account 42/);
        await preview.rosterFrame(second.subscription, { event: 'state', state: 'error', message: 'Old subscription' });
        await preview.roster(restarted.subscription, [alice]);
        await status(page, /Live · 1 users/);
        assert.doesNotMatch(await page.locator('#canvas').getAttribute('aria-label'), /Old subscription/);

        await visibility('hidden');
        assert.deepEqual(await preview.rosterAction(6), { action: 'users_roster_unsubscribe',
            subscription: restarted.subscription });
        entry.users_access.staff.operations = ['status'];
        await preview.broadcast();
        await status(page, /check database status/);
        await visibility('visible');
        await settleCanvas(page);
        assert.doesNotMatch(await page.locator('#canvas').getAttribute('aria-label'), /1 users|Alice/);
        await click(page, 260, 160);
        const databaseStatus = await preview.action(1);
        assertRequest(databaseStatus.request, { action: 'get_live_config_user_status', ...scope, run_id: 'restarted' });
        databaseStatus.reply({ result: { status: { database_loaded: true, user_count: '1' } } });
        await status(page, /Database status\./);
        assert.equal(preview.rosterActions.length, 7);

        data.server.core.state = 'stopping';
        await preview.broadcast();
        await status(page, /WaterWall is stopping/);
        assert.equal(preview.rosterActions.length, 7);
        data.server.core.state = 'stopped';
        entry.active = false;
        entry.users_access.staff = { source: 'offline', run_id: 'saved-run', database_generation: 'replacement' };
        await preview.broadcast();
        const saved = await preview.rosterAction(7);
        assert.equal(saved.source, 'offline');
        await preview.roster(saved.subscription, []);
        await status(page, /Saved · 0 users/);
    } finally {
        await page.close();
    }
});

test('uses saved detail before editing and blocks a draft when its roster row is removed', async () => {
    const page = await workspace.browser.newPage({ viewport: coreDesktop, reducedMotion: 'reduce' });
    try {
        const { preview, scope } = await openRosterFixture(page);
        const { subscription } = await preview.rosterAction(0);
        const row = { id: '41', name: 'Saved account', enabled: true };
        await preview.roster(subscription, []);
        await status(page, /Saved · 0 users/);
        await click(page, 642, 137);
        assert.deepEqual(await preview.rosterAction(1), { action: 'users_roster_refresh', subscription, resync: false });
        await preview.roster(subscription, [row], { sequence: '2' });
        await status(page, /Saved · 1 users/);

        await click(page, 642, 137);
        assert.deepEqual(await preview.rosterAction(2), { action: 'users_roster_refresh', subscription, resync: false });
        await status(page, /Refreshing accounts/);
        await click(page, rosterColumnX.enable, 226);
        assert.equal(preview.actions.length, 1, 'Refresh leaves the saved rows read-only until revalidated.');
        await preview.rosterFrame(subscription, { event: 'state', state: 'ready' });
        await status(page, /Saved · 1 users/);

        await openOfflineEditor(page, 226, 0);
        const detail = await preview.action(1);
        assertRequest(detail.request, { action: 'get_config_user', ...scope, user_id: row.id, include_password: true, include_revision: true });
        await status(page, /Loading account details/);
        assert.doesNotMatch(await page.locator('#canvas').getAttribute('aria-label'), /Edit user/);
        detail.reply({ result: { user: { ...row, email: 'provided-only-by-detail@example.invalid' } } });
        await status(page, /Edit user\. Account section/);
        await preview.roster(subscription, [], { sequence: '3', base_sequence: '2', total: 0, removed: [row.id] });
        await status(page, /This account was removed\. Its draft can no longer be saved/);
        await saveUser(page);
        assert.equal(preview.actions.length, 2);
        assert.equal(preview.rosterActions.length, 3);
    } finally {
        await page.close();
    }
});

test('keeps a saved account draft through a conflict and writes only after explicit review', async () => {
    const page = await workspace.browser.newPage({ viewport: coreDesktop, reducedMotion: 'reduce' });
    try {
        const { preview, scope } = await openRosterFixture(page);
        const { subscription } = await preview.rosterAction(0);
        const user = { id: '41', name: 'Initial account', enabled: true };
        const first = 'ce'.repeat(24);
        const second = 'cf'.repeat(24);
        await preview.roster(subscription, [user]);
        await status(page, /Saved · 1 users/);
        await openOfflineEditor(page);
        const lookup = { action: 'get_config_user', ...scope, user_id: user.id,
            include_password: true, include_revision: true };
        const detail = await preview.action(1);
        assertRequest(detail.request, lookup);
        detail.reply({ result: { user, password: 'stored-original', if_match: first } });
        await status(page, /Edit user\. Account section/);
        await replaceText(page, ...accountName, 'My draft');
        await saveUser(page);
        const mutation = { action: 'edit_config_user', ...scope, user_id: user.id, roster: true,
            user: { name: 'My draft' } };
        const edit = await preview.action(2);
        assertRequest(edit.request, { ...mutation, if_match: first });
        edit.reply({ ok: false, result: { user_id: user.id, outcome: 'conflict' } });
        const refresh = await preview.action(3);
        assertRequest(refresh.request, lookup);
        const current = { ...user, enabled: false, name: 'Concurrent edit' };
        refresh.reply({ result: { user: current, password: 'updated-elsewhere', if_match: second } });
        await status(page, /Review current account details before saving.*Name changed/);
        await saveUser(page);
        assert.equal(preview.actions.length, 4, 'A stale draft cannot be immediately resubmitted.');
        const buttons = await verticalRuns(page, 862, 30, 365, [69, 64, 79], 12);
        const [top, bottom] = buttons.at(-1);
        await click(page, 930, (top + bottom) / 2);
        await saveUser(page);
        const reviewed = await preview.action(4);
        assertRequest(reviewed.request, { ...mutation, if_match: second });
        reviewed.reply({ result: { user_id: user.id } });
    } finally {
        await page.close();
    }
});

test('resets saved traffic for the selected user only after confirmation', async () => {
    const page = await workspace.browser.newPage({ viewport: coreDesktop });
    try {
        const { preview, scope } = await openRosterFixture(page);
        const { subscription } = await preview.rosterAction(0);
        const row = { id: '41', name: 'Saved account', enabled: true, stats: { traffic: { up: '40', down: '52' } } };
        await preview.roster(subscription, [row]);
        await status(page, /Saved · 1 users/);

        await openOfflineEditor(page, 226, 1);
        await status(page, /Reset traffic\..*Reset charged upload and download to zero for account 41\?/);
        assert.equal(preview.actions.length, 1, 'Opening confirmation sends no mutation.');
        await click(page, rosterColumnX.enable, 226);
        await status(page, /Reset traffic\./);
        assert.equal(preview.actions.length, 1, 'The popup blocks roster actions behind it.');
        await chooseUserConfirmation(page, 'No');
        await page.waitForFunction(() => !document.getElementById('panel-controls').inert, null, { timeout });
        await status(page, /Selected account 41 is enabled.*Traffic usage 92 B/);
        assert.doesNotMatch(await page.locator('#canvas').getAttribute('aria-label'), /Reset traffic\./);
        assert.equal(preview.actions.length, 1, 'No keeps the previous counters.');

        await openOfflineEditor(page, 226, 1);
        await status(page, /Reset traffic\./);
        await chooseUserConfirmation(page, 'Yes');
        const reset = await preview.action(1);
        assertRequest(reset.request, { action: 'reset_config_user_traffic', ...scope, user_id: row.id, roster: true });
        reset.reply({ result: { user_id: row.id } });
        await preview.roster(subscription, [{ ...row, stats: { traffic: { up: '0', down: '0' } } }],
            { sequence: '2', base_sequence: '1' });
        await status(page, /Selected account 41 is enabled.*Traffic usage 0 B/);
        assert.equal(preview.actions.length, 2);

        await openOfflineEditor(page, 226, 1);
        await status(page, /Reset traffic\./);
        await preview.roster(subscription, [], { sequence: '3', base_sequence: '2', removed: [row.id], total: 0 });
        await status(page, /Reset traffic\..*This account was removed\./);
        await confirmDialog(page, (x, y) => click(page, x, y), 420);
        await status(page, /Reset traffic\..*This account was removed\./);
        assert.equal(preview.actions.length, 2, 'The popup cannot reset an account removed while it was open.');
    } finally {
        await page.close();
    }
});

test('disables reset traffic while WaterWall is running with every management permission', async () => {
    const page = await workspace.browser.newPage({ viewport: coreDesktop });
    try {
        const { preview, scope } = await openRosterFixture(page, 'live');
        const { subscription } = await preview.rosterAction(0);
        const row = { id: '41', name: 'Live account', enabled: true, stats: { traffic: { up: '40', down: '52' } } };
        await preview.roster(subscription, [row]);
        await status(page, /Live · 1 users/);

        await click(page, rosterColumnX.options, 226);
        await click(page, rosterColumnX.options + 40, 226 + editOptionOffset + 2 * rowOptionHeight);
        assert.doesNotMatch(await page.locator('#canvas').getAttribute('aria-label'), /Reset traffic\./);
        assert.equal(await page.locator('#panel-controls').evaluate(controls => controls.inert), false);
        assert.equal(preview.actions.length, 1);
        // A disabled menu item keeps Options open. Account details still works in the same popup.
        await click(page, rosterColumnX.options + 40, 226 + editOptionOffset);
        const details = await preview.action(1);
        assertRequest(details.request, { action: 'get_live_config_user', ...scope, user_id: row.id });
    } finally {
        await page.close();
    }
});

test('keeps oversized rows identifiable and deletes them by ID after confirmation', async () => {
    const page = await workspace.browser.newPage({ viewport: coreDesktop });
    try {
        const { preview, scope } = await openRosterFixture(page);
        const { subscription } = await preview.rosterAction(0);
        const oversized = { id: '41', enabled: true, oversized: true };
        const neighbor = { id: '42', name: 'Neighbor', enabled: false };
        await preview.roster(subscription, [oversized, neighbor]);
        await status(page, /Saved · 2 users/);
        await openOfflineEditor(page, 226, 0);
        assert.equal(preview.actions.length, 1, 'An oversized roster row has no edit action.');
        await page.keyboard.press('Escape');
        await settleCanvas(page);
        const openDeletion = async () => {
            await click(page, rosterColumnX.options, 226);
            await click(page, rosterColumnX.options + 40, 226 + deleteOptionOffset);
            await status(page, /Delete user\..*Delete account 41 from staff\?/);
        };
        await openDeletion();
        assert.equal(preview.actions.length, 1, 'The option opens confirmation before sending a write.');
        await chooseUserConfirmation(page, 'No');
        await page.waitForFunction(() => !document.getElementById('panel-controls').inert, null, { timeout });
        await status(page, /Saved · 2 users/);
        assert.doesNotMatch(await page.locator('#canvas').getAttribute('aria-label'), /Delete user\./);
        assert.equal(preview.actions.length, 1, 'No keeps the account in the roster.');

        await openDeletion();
        await page.keyboard.press('Escape');
        await page.waitForFunction(() => !document.getElementById('panel-controls').inert, null, { timeout });
        assert.equal(preview.actions.length, 1, 'Escape cancels the popup.');

        await openDeletion();
        await chooseUserConfirmation(page, 'Yes');
        const deletion = await preview.action(1);
        assertRequest(deletion.request, { action: 'delete_config_user', ...scope, user_id: oversized.id, roster: true });
        deletion.reply({ result: { user_id: oversized.id } });
        await preview.roster(subscription, [], { sequence: '2', base_sequence: '1', total: 1, removed: [oversized.id] });
        await status(page, /Saved · 1 users/);
        await click(page, 320, 222);
        await status(page, /Selected account 42 is disabled/);
    } finally {
        await page.close();
    }
});

test('discards pending saved details when a database binding changes', async () => {
    const page = await workspace.browser.newPage({ viewport: coreDesktop });
    try {
        const { preview, scope, entry } = await openRosterFixture(page);
        const first = await preview.rosterAction(0);
        const row = { id: '41', name: 'Original account', enabled: true };
        await preview.roster(first.subscription, [row]);
        await status(page, /Saved · 1 users/);
        await openOfflineEditor(page, 226, 0);
        const obsolete = await preview.action(1);
        assertRequest(obsolete.request, { action: 'get_config_user', ...scope, user_id: row.id, include_password: true, include_revision: true });
        entry.users_access.staff = { source: 'offline', run_id: 'new-run', database_generation: 'new-db' };
        await preview.broadcast();
        assert.equal((await preview.rosterAction(1)).action, 'users_roster_unsubscribe');
        const next = await preview.rosterAction(2);
        assert.equal(next.database_generation, 'new-db');
        await preview.roster(next.subscription, [{ ...row, enabled: false, name: 'New account' }]);
        obsolete.reply({ result: { user: row, password: 'fixture-obsolete-credential' } });
        await status(page, /database changed\. Open the account again\..*1 users/);
        assert.doesNotMatch(await page.locator('#canvas').getAttribute('aria-label'), /Edit user|Selected account/);
        await click(page, 320, 226);
        await status(page, /Selected account 41 is disabled/);
    } finally {
        await page.close();
    }
});

test('sorts relative and absolute expiry using exact remaining time and saturates large durations', async () => {
    const page = await workspace.browser.newPage({ viewport: coreDesktop });
    try {
        const { preview } = await openRosterFixture(page, 'live');
        const { subscription } = await preview.rosterAction(0);
        const wall = 1795000000000n;
        const accounting = 1794000000000n;
        const day = 86400000n;
        const maximum = '18446744073709551615';
        const row = (id, absolute, relative, first) => ({ id: String(id), enabled: true,
            time: { 'expire-at-ms': absolute, 'expire-after-first-usage-ms': relative, 'first-usage-at-ms': first } });
        await preview.roster(subscription, [
            row(1, '0', '0', '0'),
            row(2, String(wall + day), String(3n * day), '0'),
            row(3, '0', String(3n * day), '0'),
            row(4, String(wall - day), '0', '0'),
            row(5, null, null, null),
            row(6, String(wall + 4n * day), String(3n * day), String(accounting - day / 2n)),
            row(7, String(wall + 5n * day / 2n), String(2n * day), String(accounting + day)),
            row(8, '0', String(2n * day), String(accounting)),
            row(9, '0', String(2n * day), String(accounting + day)),
            row(10, '0', maximum, maximum),
        ], { host_time: String(wall), accounting_time: String(accounting) });
        await status(page, /Live · 10 users/);
        await click(page, rosterColumnX.daysLeft, 194);
        await status(page, /Sorted by Days Left ascending/);
        for (const [index, [id, expiry]] of [[4, 'Expired'], [2, '1 day'], [8, '2 days'], [6, '3 days'],
            [7, '3 days'], [9, '3 days'], [10, '213503982335 days'], [3, 'Awaiting first use'],
            [1, 'Unlimited'], [5, 'Unavailable']].entries()) {
            await click(page, 320, 222 + 38 * index);
            await status(page, new RegExp(`Selected account ${id} .*Days Left ${expiry}`));
        }
        await preview.roster(subscription, [row(9, '0', String(2n * day), String(accounting + day))],
            { sequence: '2', host_time: String(wall), accounting_time: null });
        await status(page, /Live · 1 users/);
        await click(page, 320, 222);
        await status(page, /Selected account 9 .*Days Left Unavailable/);
        assert.equal(preview.actions.length, 1);
    } finally {
        await page.close();
    }
});

test('recovers a missing saved file through a single fresh subscribe', async () => {
    const page = await workspace.browser.newPage({ viewport: coreDesktop });
    try {
        const { preview, scope } = await openRosterFixture(page);
        const lost = await preview.rosterAction(0);
        await preview.roster(lost.subscription, [{ id: '42', name: 'Old saved account', enabled: true }]);
        await status(page, /Saved · 1 users\./);
        await preview.rosterFrame(lost.subscription, { event: 'state', state: 'lost',
            cause: 'identity', message: 'The saved file is missing.' });
        await status(page, /The saved file is missing\./);
        assert.deepEqual(await preview.rosterAction(1),
            { action: 'users_roster_unsubscribe', subscription: lost.subscription });
        await click(page, 497, 160);
        const fresh = await preview.rosterAction(2);
        assert.deepEqual(fresh, { action: 'users_roster_subscribe', ...scope, database_generation: 'staff-db',
            subscription: fresh.subscription });
        assert.notEqual(fresh.subscription, lost.subscription);
        await preview.roster(lost.subscription, [{ id: '1', enabled: true }, { id: '2', enabled: true }],
            { sequence: '2' });
        await preview.roster(fresh.subscription, [{ id: '42', name: 'Current saved account', enabled: true }]);
        await status(page, /Saved · 1 users\./);
        assert.equal(preview.rosterActions.length, 3);
    } finally {
        await page.close();
    }
});

for (const recovery of ['same binding', 'replacement binding']) {
    test(`retains the saved tab and draft during a configuration read error with ${recovery}`, async () => {
        const page = await workspace.browser.newPage({ viewport: coreDesktop, reducedMotion: 'reduce',
            permissions: ['clipboard-read', 'clipboard-write'] });
        try {
            const { preview, entry, scope } = await openRosterFixture(page);
            const lost = await preview.rosterAction(0);
            const account = { id: '42', name: 'Original name', enabled: true };
            await preview.roster(lost.subscription, [account]);
            await status(page, /Saved · 1 users\./);
            await openOfflineEditor(page);
            const opened = await preview.action(1);
            assertRequest(opened.request,
                { action: 'get_config_user', ...scope, user_id: account.id, include_password: true, include_revision: true });
            opened.reply({ result: { user: account, password: 'fixture-original-credential' } });
            await status(page, /Edit user\. Account section\./);
            await click(page, ...passwordVisibility);
            await replaceText(page, ...accountName, 'Saved document draft');

            // The other active viewer discovers the partially written config during refresh.
            const error = 'Could not read the saved configuration.';
            entry.users_access.staff.binding_error = error;
            await preview.broadcast();
            await preview.rosterFrame(lost.subscription, { event: 'state', state: 'lost',
                cause: 'config_unverified', message: error });
            await status(page, /Could not read the saved configuration.*Edit user\. Account section\./);
            assert.deepEqual(await preview.rosterAction(1),
                { action: 'users_roster_unsubscribe', subscription: lost.subscription });
            await page.keyboard.press('Enter');
            assert.equal(preview.actions.length, 2, 'The invalid graph cannot authorize a write or detail read.');
            assert.ok(await page.getByRole('tab', { name: 'staff', exact: true }).count());

            await click(page, 881, 57);
            const retry = await preview.rosterAction(2);
            assert.deepEqual(retry, { action: 'users_roster_subscribe', ...scope, database_generation: 'staff-db',
                subscription: retry.subscription });
            delete entry.users_access.staff.binding_error;
            if (recovery === 'replacement binding') {
                Object.assign(entry.users_access.staff,
                    { run_id: 'replacement-run', database_generation: 'replacement-database' });
                await preview.broadcast();
                await status(page, /node's database changed/);
                await preview.roster(retry.subscription, [account]);
                await click(page, 896, coreDesktop.height - 32);
                assert.doesNotMatch(await page.locator('#canvas').getAttribute('aria-label'), /Edit user/);
                assert.equal(preview.actions.length, 2);
                return;
            }
            await preview.broadcast();
            await preview.roster(retry.subscription, [account]);
            const review = await preview.action(2);
            assertRequest(review.request,
                { action: 'get_config_user', ...scope, user_id: account.id, include_password: true, include_revision: true });
            const currentPassword = 'fixture-current-credential';
            review.reply({ result: { user: account, password: currentPassword } });
            await status(page, /Review current account details before saving/);
            const [reviewButton] = await verticalRuns(page, 865, 27, 207, [69, 64, 79], 6);
            assert.ok(reviewButton, 'The verified draft offers account review.');
            await click(page, 971, (reviewButton[0] + reviewButton[1]) / 2);
            await page.waitForFunction(() => !document.querySelector('#canvas').ariaLabel.includes(
                'Review current account details before saving.'));
            await copyUserField(page, ...accountPassword);
            await settleCanvas(page);
            assert.equal(await page.evaluate(() => navigator.clipboard.readText()), '',
                'The restored password stays masked until Show is clicked.');
            await click(page, ...passwordVisibility);
            assert.equal(await readUserField(page, ...accountPassword), currentPassword);
            await saveUser(page);
            const saved = await preview.action(3);
            assertRequest(saved.request, { action: 'edit_config_user', ...scope, user_id: account.id, roster: true,
                user: { name: 'Saved document draft' } });
            saved.reply({ result: { user_id: account.id } });
            await status(page, /Saved · 1 users\./);
            assert.equal(preview.rosterActions.length, 3);
        } finally {
            await page.close();
        }
    });
}

test('keeps the active Add user field visible above the phone keyboard', async () => {
    const page = await workspace.browser.newPage({ viewport: { ...portrait, height: 710 }, isMobile: true, hasTouch: true,
        reducedMotion: 'reduce', userAgent: 'Mozilla/5.0 (Linux; Android 15; Pixel 8) AppleWebKit/537.36 ' +
            '(KHTML, like Gecko) Chrome/141.0.0.0 Mobile Safari/537.36' });
    const keyboard = page.locator('#wave-keyboard');
    const key = name => keyboard.getByRole('button', { name, exact: true });
    const tap = async (x, y) => {
        await page.touchscreen.tap(x, y);
        await settleCanvas(page);
    };
    try {
        const { preview, scope } = await openRosterFixture(page);
        const { subscription } = await preview.rosterAction(0);
        await preview.roster(subscription, []);
        await status(page, /Saved · 0 users/);
        await tap(69, 370);
        await status(page, /Add user\. Account section\./);
        await settleCanvas(page);

        await tap(100, 598);
        await page.waitForFunction(() => window.scrollY > 0);
        for (const letter of 'wave') {
            await key(letter).tap();
        }
        await settleCanvas(page);
        const input = page.locator('#wave-text-input');
        assert.ok(await input.evaluate(field => field === document.activeElement));
        const caretY = Math.round((await input.boundingBox()).y);
        assert.ok(caretY + 22 < (await keyboard.boundingBox()).y);
        const [fieldBorder] = await verticalRuns(page, 250, caretY - 12, caretY, [138, 132, 149]);
        assert.ok(fieldBorder, 'The focused Notes field stays inside the visible drawer body.');

        await key('Hide keyboard').tap();
        await keyboard.waitFor({ state: 'hidden' });
        await settleCanvas(page);
        await tap(70, await drawerActionY(page, compactDrawerActionX));
        const created = await preview.action(1);
        const { password } = created.request.user;
        assert.match(password, /^[A-Za-z0-9]{10}$/);
        assertRequest(created.request, { action: 'create_config_user', ...scope, roster: true,
            user: { notes: 'wave', password, enabled: true } });
        created.reply({ result: { user_id: '1' } });
        await preview.roster(subscription, [{ id: '1', enabled: true }], { sequence: '2' });
        await status(page, /Saved · 1 users/);
    } finally {
        await page.close();
    }
});

test('previews exact IDs before one saved batch and reports skipped accounts', async () => {
    const page = await workspace.browser.newPage({ viewport: coreDesktop });
    const press = name => page.getByRole('button', { name, exact: true }).press('Enter', { timeout });
    try {
        const { preview, scope } = await openRosterFixture(page);
        const { subscription } = await preview.rosterAction(0);
        const ids = ['9007199254740993', '18446744073709551615'];
        const rows = [...ids.map(id => ({ id, enabled: true })), { id: '2', enabled: false }];
        await preview.roster(subscription, rows);
        await status(page, /Saved · 3 users/);
        await press('Select accounts');
        await press('Select filtered');
        await status(page, /3 selected/);
        await press('Disable selected');
        await status(page, /Disable 2 of 3 selected accounts/);
        await press('Back to selection');
        await status(page, /3 selected/);
        assert.equal(preview.actions.length, 1, 'Backing out of preview does not edit users.');
        await press('Disable selected');
        await status(page, /Disable 2 of 3 selected accounts/);
        await preview.roster(subscription, [{ id: '1', enabled: true }], {
            sequence: '2', base_sequence: '1', total: 4,
        });
        await press('Confirm disable');
        const batch = await preview.action(1);
        assertRequest(batch.request, { action: 'set_config_users_enabled', ...scope, roster: true,
            enabled: false, user_ids: ids });
        batch.reply({ result: { outcomes: [
            { user_id: ids[0], outcome: 'applied' }, { user_id: ids[1], outcome: 'missing' },
        ] } });
        await status(page, /1 applied · 1 unchanged · 1 to review/);
        await press('Done');
        await status(page, /Saved · 4 users/);
        assert.equal(preview.actions.length, 2);
    } finally {
        await page.close();
    }
});

test('bulk live changes use fresh tokens in sequence and stop after an unknown outcome', async () => {
    const page = await workspace.browser.newPage({ viewport: coreDesktop });
    const press = name => page.getByRole('button', { name, exact: true }).press('Enter', { timeout });
    try {
        const { preview, scope, entry } = await openRosterFixture(page, 'live');
        const { subscription } = await preview.rosterAction(0);
        const rows = ['1', '2', '3', '4'].map(id => ({ id, enabled: false }));
        await preview.roster(subscription, rows);
        await status(page, /Live · 4 users/);
        await press('Select accounts');
        await press('Select filtered');
        await status(page, /4 selected/);
        await press('Enable selected');
        await status(page, /Enable 4 of 4 selected accounts/);
        await press('Confirm enable');
        let index = 1;
        for (const [i, outcome] of ['conflict', 'applied', 'unknown'].entries()) {
            const user = rows[i];
            const token = ('a' + i).repeat(24);
            const read = await preview.action(index++);
            assertRequest(read.request, { action: 'get_live_config_user', ...scope, user_id: user.id });
            read.reply({ result: { user, if_match: token } });
            const edit = await preview.action(index++);
            assertRequest(edit.request, { action: 'edit_live_config_user', ...scope, user_id: user.id,
                if_match: token, user: { enabled: true } });
            edit.reply({ ok: outcome === 'applied', result: { user_id: user.id, outcome } });
        }
        await status(page, /1 applied · 0 unchanged · 3 to review/);
        assert.equal(preview.actions.length, index, 'No retries or further writes after an uncertain change.');

        await press('Done');
        await press('Select accounts');
        await press('Select account 4');
        await status(page, /1 selected/);
        await press('Enable selected');
        await press('Confirm enable');
        const stopped = await preview.action(index++);
        await press('Stop after current request');
        stopped.reply({ result: { user: rows[3], if_match: 'bb'.repeat(24) } });
        await status(page, /0 applied · 0 unchanged · 1 to review/);
        assert.equal(preview.actions.length, index, 'A stopped lookup cannot start another write.');

        await press('Done');
        await press('Select accounts');
        await press('Select account 4');
        await status(page, /1 selected/);
        await press('Enable selected');
        await press('Confirm enable');
        const lookup = await preview.action(index++);
        entry.users_access.staff.run_id = 'next-run';
        await preview.broadcast();
        await status(page, /Loading users/);
        lookup.reply({ result: { user: rows[3], if_match: 'aa'.repeat(24) } });
        await settleCanvas(page);
        assert.equal(preview.actions.length, index, 'A reply from another run cannot authorize a change.');
    } finally {
        await page.close();
    }
});
