const assert = require('node:assert/strict');
const { readFile } = require('node:fs/promises');
const { test } = require('node:test');
const {
    assertRequest, click, coreDesktop, fixture, readUserField, replaceText, rosterColumnX, selectConfigTab, setupWorkspace,
    status, timeout,
} = require('./workspace_fixture.cjs');

const workspace = setupWorkspace();
const selector = { config_id: 11, node: 'customers' };
const row = { id: '1', name: 'Roster preview', enabled: true };
const user = { ...row, name: 'Écho' };
const syntax = {
    syntax: 'vless\\://{password}@{domain}:{port}/x=231,y={variable 1}#{name}-{id}',
    variables: [
        { name: 'domain', value: 'edge.example.invalid' },
        { name: 'port', value: '443' },
        { name: 'variable 1', value: '{password}' },
    ],
};

async function openRoster(t, source) {
    const live = source === 'live';
    const page = await workspace.browser.newPage({
        viewport: coreDesktop, reducedMotion: 'reduce', permissions: ['clipboard-read', 'clipboard-write'],
    });
    t.after(() => page.close());
    const data = fixture(live ? 'running' : 'stopped');
    const config = { name: 'Share fixture', nodes: [{ name: selector.node, type: 'AuthenticationServer' }] };
    const access = { source, run_id: 'share-run', database_generation: 'share-db',
        ...(live ? { operations: ['list-users', 'get-user'] } : {}) };
    data.server.core.configs = [{
        id: selector.config_id, name: config.name, enabled: true, active: live, auth_nodes: [selector.node],
        users_access: { [selector.node]: access },
    }];
    const preview = await workspace.mockPreview(page, data);
    await page.goto(workspace.url);
    await page.getByRole('link', { name: config.name, exact: true }).press('Enter');
    const load = await preview.action(0);
    assertRequest(load.request, { action: 'get_core_config', id: selector.config_id });
    load.reply({ result: { config, revision: 'fixture', editable: !live } });
    await selectConfigTab(page, selector.node);
    const { subscription } = await preview.rosterAction(0);
    await preview.roster(subscription, [row]);
    await status(page, /· 1 users/);
    return { page, preview, scope: { ...selector, source, run_id: access.run_id } };
}

async function openShare(t, source, template) {
    const roster = await openRoster(t, source);
    const { page, preview } = roster;
    const rowY = source === 'live' ? 249 : 226;
    await click(page, rosterColumnX.options, rowY);
    // Share is the first menu item.
    await click(page, rosterColumnX.options + 40, rowY + 18);
    await status(page, /Share user\./);
    const loadSyntax = await preview.action(1);
    assertRequest(loadSyntax.request, { action: 'user_share_get_options', ...selector });
    loadSyntax.reply({ result: { template, options: 'saved-share-syntax', editable: source === 'offline' } });
    return roster;
}

async function copyLink(page, expected) {
    const copy = page.getByRole('button', { name: 'Copy link', exact: true });
    await copy.press('Enter', { timeout });
    await page.waitForFunction(async link => (await navigator.clipboard.readText()) === link,
        expected, { timeout });
    return copy;
}

test('saves QR code syntax and named variables from the Users Options drawer', async t => {
    const { page, preview } = await openRoster(t, 'offline');
    const button = page.getByRole('button', { name: 'Node options' });
    const showOptions = async (index, template, options) => {
        await button.press('Enter', { timeout });
        const stats = await preview.action(index);
        assertRequest(stats.request, { action: 'user_stats_get_options', ...selector });
        stats.reply({ result: { options: 'stats-revision', enabled: false, base_path: '/legacy', port: 8443,
            transport_allowed: true } });
        const share = await preview.action(index + 1);
        assertRequest(share.request, { action: 'user_share_get_options', ...selector });
        share.reply({ result: { template, options, editable: true } });
        await status(page, /User options for customers\..*Port 8443\. QR code syntax\. 1 log entries/);
    };
    await showOptions(1, { syntax: '', variables: [] }, 'initial-template');

    const updated = { syntax: 'vless://{password}@edge.example.invalid:443/x={variable 1}',
        variables: [{ name: 'variable 1', value: '231,blue' }] };
    // One variable shares the Add variable button's previous row and shifts Save down.
    const syntaxField = [960, 288];
    const variableName = [915, 344];
    const variableValue = [1050, 344];
    await replaceText(page, ...syntaxField, updated.syntax);
    await click(page, 904, 344);
    await replaceText(page, ...variableName, updated.variables[0].name);
    await replaceText(page, ...variableValue, updated.variables[0].value);
    await click(page, 904, 418);
    const save = await preview.action(3);
    assertRequest(save.request, { action: 'user_share_set_options', ...selector,
        previous_options: 'initial-template', template: updated });
    save.reply({ result: { template: updated, options: 'updated-template', editable: true } });
    await status(page, /Port 8443\. QR code syntax\. 1 log entries/);

    await click(page, 235, 137);
    await status(page, /Saved · 1 users/);
    await showOptions(4, updated, 'updated-template');
    assert.equal(await readUserField(page, ...syntaxField), updated.syntax);
    assert.equal(await readUserField(page, ...variableName), updated.variables[0].name);
    assert.equal(await readUserField(page, ...variableValue), updated.variables[0].value);
});

test('shares the selected saved account as an expanded link and a QR PNG', async t => {
    const { page, preview, scope } = await openShare(t, 'offline', syntax);
    const detail = await preview.action(2);
    assertRequest(detail.request, { action: 'get_config_user', ...scope, user_id: user.id, include_password: true });
    const password = 'FixtureA1z';
    const expected = 'vless://FixtureA1z@edge.example.invalid:443/x=231,y={password}#Écho-1';
    detail.reply({ result: { user, password } });
    await status(page, /QR code ready\./);
    const linkField = page.getByRole('textbox', { name: 'Share link', exact: true });
    const downloadButton = page.getByRole('button', { name: 'Download QR code', exact: true });
    const copyPicture = page.getByRole('button', { name: 'Copy QR code picture', exact: true });
    const copy = page.getByRole('button', { name: 'Copy link', exact: true });

    assert.equal(await linkField.inputValue(), expected);
    const previousLinkField = await linkField.elementHandle({ timeout });
    assert.equal(await previousLinkField.evaluate(input => input.readOnly), true);
    const controlBounds = () => Promise.all(
        [downloadButton, copyPicture, linkField, copy].map(control => control.boundingBox()));
    const initialBounds = await controlBounds();
    const [downloadBounds, pictureBounds, linkBounds, copyBounds] = initialBounds;
    assert.ok(downloadBounds && pictureBounds && linkBounds && copyBounds, 'The Share controls are visible.');
    assert.ok(linkBounds.width > coreDesktop.width * 0.3, 'The link field spans the drawer.');
    for (const button of [downloadBounds, pictureBounds, copyBounds]) {
        assert.ok(Math.abs(button.x - linkBounds.x) <= 1 && Math.abs(button.width - linkBounds.width) <= 1,
            'The buttons and link field share the same width and left edge.');
    }
    assert.ok(downloadBounds.y + downloadBounds.height <= pictureBounds.y, 'Copy QR code picture follows Download.');
    assert.ok(pictureBounds.y + pictureBounds.height <= linkBounds.y, 'The link follows Copy QR code picture.');
    assert.ok(linkBounds.y + linkBounds.height <= copyBounds.y, 'Copy link is below the link field.');

    const downloading = page.waitForEvent('download', { timeout });
    await downloadButton.press('Enter', { timeout });
    const download = await downloading;
    assert.equal(download.suggestedFilename(), 'user-qr.png');
    const png = await readFile(await download.path());
    assert.deepEqual(png.subarray(0, 8), Buffer.from([137, 80, 78, 71, 13, 10, 26, 10]));
    assert.ok(png.readUInt32BE(16) > 100);
    assert.equal(png.readUInt32BE(16), png.readUInt32BE(20));

    await copyPicture.click({ timeout });
    await status(page, /QR code picture copied\./);
    assert.deepEqual(await controlBounds(), initialBounds, 'Picture copy confirmation keeps the controls in place.');
    const pasted = await page.evaluate(async base64 => {
        const type = 'image/png';
        const item = (await navigator.clipboard.read()).find(entry => entry.types.includes(type));
        if (!item) return null;
        const bytes = Uint8Array.from(atob(base64), character => character.charCodeAt(0));
        const [copied, downloaded] = await Promise.all([
            createImageBitmap(await item.getType(type)), createImageBitmap(new Blob([bytes], { type })),
        ]);
        if (copied.width !== downloaded.width || copied.height !== downloaded.height) {
            return { width: copied.width, height: copied.height, matches: false };
        }
        const canvas = new OffscreenCanvas(copied.width, copied.height);
        const context = canvas.getContext('2d', { willReadFrequently: true });
        const pixels = bitmap => {
            context.clearRect(0, 0, canvas.width, canvas.height);
            context.drawImage(bitmap, 0, 0);
            return context.getImageData(0, 0, canvas.width, canvas.height).data;
        };
        const expected = pixels(downloaded);
        return { width: copied.width, height: copied.height,
            matches: pixels(copied).every((channel, index) => channel === expected[index]) };
    }, png.toString('base64'));
    assert.deepEqual(pasted, { width: png.readUInt32BE(16), height: png.readUInt32BE(20), matches: true });

    await page.evaluate(() => {
        navigator.clipboard.write = async () => { throw new DOMException('Denied by fixture', 'NotAllowedError'); };
    });
    await copyPicture.press('Enter', { timeout });
    await status(page, /Could not copy the QR code picture\. Download it instead\./);
    assert.deepEqual(await controlBounds(), initialBounds, 'Picture copy failure keeps the controls in place.');
    await copyLink(page, expected);
    await status(page, /Link copied\./);
    assert.deepEqual(await controlBounds(), initialBounds, 'Link copy confirmation keeps the controls in place.');

    await click(page, 235, 137);
    await copy.waitFor({ state: 'hidden', timeout });
    await linkField.waitFor({ state: 'detached', timeout });
    assert.equal(await previousLinkField.evaluate(input => input.value), '');
    const canvasDescription = await page.locator('#canvas').getAttribute('aria-label');
    assert.doesNotMatch(canvasDescription, /Share user|Add user|FixtureA1z/);
    assert.equal(preview.actions.length, 3, 'Sharing and dismissal use only the template and scoped detail reads.');
});

test('keeps the workspace width stable throughout the Share exit animation', async t => {
    const { page, preview, scope } = await openShare(t, 'offline', syntax);
    const detail = await preview.action(2);
    assertRequest(detail.request, { action: 'get_config_user', ...scope, user_id: user.id, include_password: true });
    detail.reply({ result: { user, password: 'FixtureA1z' } });
    await status(page, /QR code ready\./);
    const close = page.getByRole('button', { name: 'Close user drawer', exact: true });
    await close.waitFor({ timeout });
    await page.emulateMedia({ reducedMotion: 'no-preference' });

    await page.evaluate(() => {
        // Slow the browser clocks used by the UI so even the last few milliseconds of the slide are sampled.
        const slowClock = now => {
            const start = now();
            return () => start + Math.floor((now() - start) / 8);
        };
        performance.now = slowClock(performance.now.bind(performance));
        Date.now = slowClock(Date.now);

        const canvas = document.querySelector('#canvas');
        const root = document.scrollingElement;
        const frames = [];
        window.shareExitFrames = frames;
        const sample = () => {
            const footer = document.querySelector('[aria-label="Close user drawer"]');
            frames.push({ document: root.scrollWidth, canvas: canvas.clientWidth, sliding: !!footer?.disabled });
            if (canvas.ariaLabel.includes('Share user.')) {
                requestAnimationFrame(sample);
            } else {
                window.shareExitDone = true;
            }
        };
        requestAnimationFrame(sample);
    });
    await close.press('Enter', { timeout });
    await page.waitForFunction(() => window.shareExitDone, null, { timeout });
    const frames = await page.evaluate(() => window.shareExitFrames);
    assert.ok(frames.some(frame => frame.sliding), 'The drawer rendered its exit animation.');
    assert.deepEqual(frames.filter(frame => frame.document > frame.canvas), [],
        'The Share drawer fits within the canvas width in every animation frame.');
});

test('explains why a live account with a password placeholder cannot be shared', async t => {
    const { page, preview } = await openShare(t, 'live', syntax);
    await status(page, /WaterWall does not expose saved passwords while running\. Stop it to share with this syntax\./);
    assert.equal(await page.getByRole('button', { name: 'Copy link', exact: true }).count(), 0);
    assert.equal(preview.actions.length, 2, 'The password requirement is known before querying the live account.');
});

test('shares a live account when the syntax only contains a literal password marker', async t => {
    const template = { syntax: 'fixture://\\{password\\}/{id}', variables: [] };
    const { page, preview, scope } = await openShare(t, 'live', template);
    const detail = await preview.action(2);
    assertRequest(detail.request, { action: 'get_live_config_user', ...scope, user_id: user.id });
    detail.reply({ result: { user } });
    await status(page, /QR code ready\./);
    await copyLink(page, 'fixture://{password}/1');
});
