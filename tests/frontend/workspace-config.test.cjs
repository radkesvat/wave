const assert = require('node:assert/strict');
const { readFile } = require('node:fs/promises');
const { test } = require('node:test');
const {
    setupWorkspace,
    desktop,
    coreDesktop,
    portrait,
    donationSlotHeight,
    timeout,
    fixture,
    status,
    expectLoggedOnce,
    openView,
    settleCanvas,
    click,
    replaceText,
    assertRequest,
    verticalRuns,
    horizontalRuns,
    dialogFrame,
    confirmDialog,
    graphToolbar,
    graphMenuItem,
    graphCanvasBounds,
    graphCanvasTop,
    waitForServerStatus,
} = require('./workspace_fixture.cjs');

const workspace = setupWorkspace();
const { mockPreview } = workspace;

async function saveGraphChanges(page) {
    const [top, bottom] = await graphToolbar(page);
    await click(page, 214, (top + bottom) / 2);
}

async function libraryFrame(page) {
    await status(page, /Node library\./);
    return dialogFrame(page, 0);
}

async function nodeWindowBounds(page) {
    const { top, bottom } = await dialogFrame(page, 0);
    const [outline] = await horizontalRuns(page, top, 0, page.viewportSize().width, [138, 132, 149], 60);
    assert.ok(outline, 'Expected the top border of the node dialog.');
    return { top, bottom, left: outline[0], right: outline[1] };
}

async function nameNode(page, value) {
    const { top, bottom } = await dialogFrame(page, 0);
    const x = page.viewportSize().width < 500 ? 215 : 380;
    const [name] = await verticalRuns(page, x, top + 90, bottom - 50, [13, 11, 14], 18);
    assert.ok(name, 'Node details includes the name field.');
    await replaceText(page, x, (name[0] + name[1]) / 2, value);
}

async function backToNodeLibrary(page) {
    const { left, right, bottom } = await nodeWindowBounds(page);
    const buttons = await horizontalRuns(page, bottom - 10, left, right, [138, 132, 149], 24);
    assert.equal(buttons.length, 3, 'Cancel, Back and the primary action share one footer row.');
    const [cancel, back, primary] = buttons;
    assert.ok(cancel[0] - left < 25, 'Cancel sits at the left edge of the footer.');
    assert.ok(right - primary[1] < 25, 'The primary action sits at the right edge.');
    assert.ok(primary[0] - back[1] < 25, 'Back is adjacent to the primary action.');
    await click(page, (back[0] + back[1]) / 2, bottom - 25);
    await status(page, /Node library\./);
}

async function nodeSettingsTab(page, tab) {
    const active = new RegExp(`${tab} view\\.`);
    if (active.test(await page.locator('#canvas').getAttribute('aria-label'))) return;
    const { top } = await dialogFrame(page, 0);
    await click(page, tab === 'Fields' ? 493 : 592, top + 97);
    await status(page, active);
}

async function nodeJsonField(page) {
    const { top, bottom } = await dialogFrame(page, 0);
    const x = 995;
    const [raw] = await verticalRuns(page, x, top + 125, bottom - 55, [13, 11, 14], 50);
    assert.ok(raw, 'The JSON tab contains the multiline settings editor.');
    return { x, y: (raw[0] + raw[1]) / 2 };
}

async function replaceNodeJson(page, value) {
    const { x, y } = await nodeJsonField(page);
    await replaceText(page, x, y, value);
}

async function readNodeSettings(page) {
    await nodeSettingsTab(page, 'Settings JSON');
    await page.evaluate(() => navigator.clipboard.writeText(''));
    const field = await nodeJsonField(page);
    await click(page, field.x, field.y);
    await page.locator('#wave-text-input').waitFor({ state: 'visible', timeout });
    await page.keyboard.press('Control+a');
    await settleCanvas(page);
    await page.keyboard.press('Control+c');
    await page.waitForFunction(async () => (await navigator.clipboard.readText()).length > 0);
    return JSON.parse(await page.evaluate(() => navigator.clipboard.readText()));
}

function submitNodeSettings(page) {
    return confirmDialog(page, (x, y) => click(page, x, y), 860, 0);
}

async function cancelNodeDialog(page) {
    const { left, bottom } = await nodeWindowBounds(page);
    await click(page, left + 40, bottom - 25);
    await page.waitForFunction(() => !document.getElementById('panel-controls').inert);
}

async function returnToNodeSettings(page) {
    await libraryFrame(page);
    const { left, right, bottom } = await nodeWindowBounds(page);
    const buttons = await horizontalRuns(page, bottom - 10, left, right, [138, 132, 149], 24);
    assert.equal(buttons.length, 2, 'The edit library has Cancel and Back to settings actions.');
    const [cancel, back] = buttons;
    assert.ok(cancel[0] - left < 25, 'Cancel sits at the left edge of the footer.');
    assert.ok(right - back[1] < 25, 'Back to settings sits at the right edge of the footer.');
    await click(page, (back[0] + back[1]) / 2, bottom - 25);
}

async function chooseBlackHole(page) {
    const { top } = await libraryFrame(page);
    await replaceText(page, 833, top + 48, 'blackhole');
    await status(page, /Search results\. 1 type\./);
    await click(page, 710, top + 126);
    await status(page, /Editing type BlackHole\./);
}

async function chooseTcpEndpoint(page, role) {
    const { top } = await libraryFrame(page);
    await status(page, /Connections\./);
    await click(page, role === 'Listener' ? 922 : 1003, top + 126);
    await status(page, new RegExp(`Editing type Tcp${role}\\.`));
}

async function chooseCompactSpeedTestServer(page) {
    const { top, bottom } = await libraryFrame(page);
    const [, category] = await verticalRuns(page, 251, top + 40, bottom - 50, [13, 11, 14], 18);
    assert.ok(category, 'The compact category picker appears below search.');
    const diagnostics = /Node library\. Diagnostics\./;
    if (!diagnostics.test(await page.locator('#canvas').getAttribute('aria-label'))) {
        await click(page, 251, (category[0] + category[1]) / 2);
        const [menu] = await verticalRuns(page, 251, category[1], bottom - 45, [43, 39, 48], 100);
        assert.ok(menu, 'The compact menu lists every category.');
        await click(page, 100, menu[1] - 16); // Diagnostics, the last category in the bundled schematic.
        await status(page, diagnostics);
    }
    const [server] = await verticalRuns(page, 175, category[1] + 8, bottom - 50, [43, 39, 48], 22);
    assert.ok(server, 'The Speed test family offers a Server role.');
    await click(page, 175, (server[0] + server[1]) / 2);
    await status(page, /Editing type SpeedTestServer\./);
}

function graphCenter({ left, top, right, bottom }) {
    return { x: (left + right) / 2, y: (top + bottom) / 2 };
}

function assertNodePosition(position, { x, y }) {
    // The graph uses floats while the browser test computes its expected position with doubles.
    const tolerance = 1 + 0.0001;
    assert.ok(Math.abs(position.x - x) <= tolerance && Math.abs(position.y - y) <= tolerance,
        `Expected node coordinates near (${x}, ${y}), got (${position.x}, ${position.y}).`);
}

async function openConfigJsonEditor(page) {
    await graphMenuItem(page, 'config', 0);
    await status(page, /Edit configuration JSON\./);
    await page.locator('#wave-json-editor .cm-content').waitFor({ timeout });
}

async function selectConfigJsonText(page) {
    const editor = page.locator('#wave-json-editor');
    const text = editor.locator('.cm-content');
    if (!await text.isVisible()) {
        await editor.getByRole('button', { name: 'text', exact: true }).click({ timeout });
    }
    await text.click({ timeout });
    await page.keyboard.press('Control+a');
}

async function pasteConfigJson(page, value) {
    await page.evaluate(value => navigator.clipboard.writeText(value), value);
    await selectConfigJsonText(page);
    await page.keyboard.press('Control+v');
    await settleCanvas(page);
    await confirmDialog(page, (x, y) => click(page, x, y), 740);
}

async function clickDraftControl(page, x) {
    const [top] = await graphToolbar(page, 900, 120, 225);
    await click(page, x, top - 26);
}

test('persists draft edits, reviews and confirms the shared restart, and offers recovery on reconnect',
    async () => {
        const data = fixture('running');
        const name = 'Main gateway';
        const otherNames = ['Internal guard', 'Backup ingress'];
        data.server.core.configs = [name, ...otherNames, 'Disabled profile'].map((configName, index) => ({
            id: index + 1, name: configName, enabled: index < 3, active: index < 3,
        }));
        const row = data.server.core.configs[0];
        const running = {
            name,
            nodes: [
                { name: 'listener', type: 'TcpListener', next: 'main', settings: { port: 8443, address: '127.0.0.1' },
                    'panel-settings': { x: 100, y: 100 } },
                { name: 'main', type: 'TlsServer', next: 'router',
                    settings: { 'fallback-node-name': 'primary', 'private-key': 'previous fixture key' },
                    'panel-settings': { x: 200, y: 200 } },
                { name: 'router', type: 'Router', next: 'primary', 'panel-settings': { x: 400, y: 105 } },
                { name: 'primary', type: 'BlackHole', 'panel-settings': { x: 440, y: 25 } },
                { name: 'backup', type: 'BlackHole', 'panel-settings': { x: 440, y: 180 } },
            ],
        };
        const changed = {
            ...running,
            nodes: [
                { ...running.nodes[0], settings: { ...running.nodes[0].settings, port: 9443 },
                    'panel-settings': { x: 110, y: 120 } },
                { ...running.nodes[1], settings: { 'fallback-node-name': 'backup', 'private-key': 'new fixture key' },
                    'panel-settings': { x: 210, y: 220 } },
                { ...running.nodes[2], next: 'backup' },
                ...running.nodes.slice(3),
            ],
        };
        const descriptor = (draft = null) => ({ config: running, revision: 'running-revision', editable: false, draft });
        const saved = (config, revision) => ({ config, revision, base_revision: 'running-revision' });
        const newPage = () => workspace.browser.newPage({
            viewport: desktop, permissions: ['clipboard-read', 'clipboard-write'],
        });
        const open = async (page, result) => {
            const preview = await mockPreview(page, data);
            await page.goto(workspace.url);
            await page.getByRole('link', { name, exact: true }).focus();
            await page.keyboard.press('Enter');
            const load = await preview.action(0);
            assertRequest(load.request, { action: 'get_core_config', id: row.id });
            load.reply({ result });
            return preview;
        };
        const first = await newPage();
        try {
            const preview = await open(first, descriptor());
            await status(first, /Running version\. Running and Draft version switch\./);
            await clickDraftControl(first, 242);
            await settleCanvas(first);
            await status(first, /Running version\./);
            assert.equal(preview.actions.length, 1, 'Selecting the Running half leaves the active graph as it is.');
            await clickDraftControl(first, 312);
            const create = await preview.action(1);
            assertRequest(create.request, {
                action: 'save_core_config_draft', id: row.id, config: running, base_revision: 'running-revision',
                revision: null,
            });
            await status(first, /Running version.*Creating draft.*Operation in progress/);
            await clickDraftControl(first, 312);
            await settleCanvas(first);
            assert.equal(preview.actions.length, 2, 'The Draft half sends one request while creation is pending.');
            row.has_draft = true;
            create.reply({ result: descriptor(saved(running, 'first-draft')) });
            await status(first, /Draft version.*Draft saved/);
            const [top, bottom] = await graphToolbar(first, 600, 120, 225);
            // The running-draft toolbar supplies Save draft above the graph menus.
            await click(first, 268, (top + bottom) / 2);
            await click(first, 268, bottom + 18);
            await status(first, /Edit configuration JSON\./);
            await pasteConfigJson(first, JSON.stringify(changed.nodes));
            const save = await preview.action(2);
            const saveRequest = {
                action: 'save_core_config_draft', id: row.id, config: changed, base_revision: 'running-revision',
                revision: 'first-draft',
            };
            assertRequest(save.request, saveRequest);
            await status(first, /Draft version.*Saving draft.*Operation in progress/);
            await clickDraftControl(first, 242);
            await settleCanvas(first);
            await status(first, /Draft version.*Saving draft.*Operation in progress/);
            save.reply({ ok: false, feedback: 'Could not save the draft.' });
            await status(first, /Draft version.*Unsaved draft changes.*Could not save the draft/);
            await status(first, /Save or discard draft changes to switch versions\./);
            await clickDraftControl(first, 242);
            await settleCanvas(first);
            await status(first, /Draft version.*Unsaved draft changes.*Could not save the draft/);
            assert.equal(preview.actions.length, 3, 'An unsuccessful save keeps the draft open until a retry.');

            await clickDraftControl(first, 405);
            const retry = await preview.action(3);
            assertRequest(retry.request, saveRequest);
            const edited = descriptor(saved(changed, 'edited-draft'));
            retry.reply({ result: edited });
            await status(first, /Draft version.*Review and apply\..*Draft saved/);
            await clickDraftControl(first, 242);
            await status(first, /Running version.*Draft available/);
            assert.doesNotMatch(await first.locator('#canvas').getAttribute('aria-label'), /Review and apply\./);
            assert.equal(preview.actions.length, 4);

            const [menuTop, menuBottom] = await graphToolbar(first, 600, 120, 225);
            await click(first, 268, (menuTop + menuBottom) / 2);
            await click(first, 268, menuBottom + 64);
            const reload = await preview.action(4);
            assertRequest(reload.request, { action: 'get_core_config', id: row.id });
            reload.reply({ result: edited });
            await status(first, /Draft version.*Draft saved/);

            // A second finger cancels the gesture, but the node already moved and must autosave.
            const { left, top: graphTop } = await graphCanvasBounds(first);
            const touch = { pointerType: 'touch', pointerId: 1, isPrimary: true,
                clientX: left + 150, clientY: graphTop + 140 };
            const canvas = first.locator('#canvas');
            await canvas.dispatchEvent('pointerdown', touch);
            await canvas.dispatchEvent('pointermove', { ...touch, clientX: touch.clientX + 30 });
            await status(first, /Unsaved draft changes/);
            assert.equal(preview.actions.length, 5, 'The drag is still in progress.');
            await canvas.dispatchEvent('pointerdown', { ...touch, pointerId: 2, isPrimary: false });
            await canvas.dispatchEvent('pointerup', touch);
            const autosave = await preview.action(5);
            assert.equal(autosave.request.action, 'save_core_config_draft');
            assert.deepEqual(autosave.request.config.nodes[0]['panel-settings'], { x: 140, y: 120 });
            autosave.reply({ result: descriptor(saved(autosave.request.config, 'moved-draft')) });
            await status(first, /Draft version.*Draft saved/);
        } finally {
            await first.close();
        }

        const reopened = await newPage();
        try {
            const preview = await open(reopened, descriptor(saved(changed, 'edited-draft')));
            await status(reopened, /Draft version.*Draft saved/);
            const graphTopBeforeApply = await graphCanvasTop(reopened);
            await clickDraftControl(reopened, 518);
            const plan = {
                token: 'review-plan',
                affected_configs: [name, ...otherNames],
                checks: [
                    { id: 'references', label: 'Graph references', status: 'passed' },
                    { id: 'waterwall', label: 'WaterWall startup checks', status: 'pending' },
                ],
            };
            const replyToCheck = async (index, result = plan) => {
                const check = await preview.action(index);
                assertRequest(check.request,
                    { action: 'preflight_core_config_draft', id: row.id, revision: 'edited-draft' });
                check.reply({ result });
                await status(reopened, /Pending · WaterWall startup checks/);
            };
            await replyToCheck(1);
            await status(reopened, /Review draft/);
            await status(reopened, /Listen port on TcpListener.*listener.*changed from 8443 to 9443/);
            await status(reopened, /TlsServer.*main.*now sends its fallback to.*backup/);
            await status(reopened, /Default next node on Router “router” changed from “primary” to “backup”\./);
            await status(reopened, /Layout changes collapsed\. 2 nodes moved on the canvas/);
            const described = await reopened.locator('#canvas').getAttribute('aria-label');
            assert.match(described, /interrupts these configurations\. Main gateway\. Internal guard\. Backup ingress\./);
            assert.match(described, /Passed · Graph references/);
            assert.match(described, /Pending · WaterWall startup checks/);
            assert.doesNotMatch(described, /Disabled profile|previous fixture key|new fixture key|listener” moved|main” moved/);
            assert.equal(preview.actions.length, 2, 'Opening and reading the review cannot restart the core.');
            const { top } = await dialogFrame(reopened);
            await click(reopened, 404, top + 165);
            await status(reopened, /Layout changes expanded.*listener” moved on the canvas/);
            await click(reopened, 610, (await dialogFrame(reopened)).bottom - 25);
            await reopened.getByRole('img', { name: /Review draft\./ }).waitFor({ state: 'hidden', timeout });
            assert.equal(preview.actions.length, 2, 'Canceling the review does not send an apply request.');

            await clickDraftControl(reopened, 518);
            await replyToCheck(2, { ...plan, token: null, checks: [
                ...plan.checks,
                { id: 'dependencies', label: 'Known WaterWall file dependencies', status: 'failed',
                    message: 'Missing missing-geoip.mmdb.' },
            ] });
            await status(reopened, /Failed · Known WaterWall file dependencies.*missing-geoip\.mmdb/);
            await confirmDialog(reopened, (x, y) => click(reopened, x, y), 640);
            await settleCanvas(reopened);
            assert.equal(preview.actions.length, 3, 'A failed preflight keeps Apply and restart disabled.');
            await click(reopened, 734, (await dialogFrame(reopened)).bottom - 25);
            await replyToCheck(3);
            await confirmDialog(reopened, (x, y) => click(reopened, x, y), 640);
            const apply = await preview.action(4);
            assertRequest(apply.request, { action: 'apply_core_config_draft', id: row.id, token: 'review-plan' });
            data.server.core.draft_apply = { id: row.id, state: 'restarting' };
            const progress = 'Restarting WaterWall to apply the draft for ' + name + '.';
            apply.reply({ feedback: progress, feedback_in_logs_only: true, level: 'info' });
            await expectLoggedOnce(reopened, progress);
            const duringRestart = await preview.action(5);
            assertRequest(duringRestart.request, { action: 'get_core_config', id: row.id });
            duringRestart.reply({ result: descriptor(saved(changed, 'edited-draft')) });
            await settleCanvas(reopened);
            assert.doesNotMatch(await reopened.locator('#canvas').getAttribute('aria-label'),
                /Restarting WaterWall and checking startup/);
            assert.equal(await graphCanvasTop(reopened), graphTopBeforeApply,
                'Restart progress must not shift the graph.');

            delete data.server.core.draft_apply;
            delete row.has_draft;
            data.server.core.run_revision = 2;
            const success = 'WaterWall is running the applied draft for ' + name + '.';
            data.logs.push({ source: 'panel', ts: '09:41:04', level: 'success', message: success });
            await preview.broadcast();
            const afterApply = await preview.action(6);
            assertRequest(afterApply.request, { action: 'get_core_config', id: row.id });
            afterApply.reply({ result: { config: changed, revision: 'applied-revision', editable: false, draft: null } });
            await status(reopened, /Running version\. Running and Draft version switch\./);
            await expectLoggedOnce(reopened, success);
            await settleCanvas(reopened);
            assert.doesNotMatch(await reopened.locator('#canvas').getAttribute('aria-label'),
                /Draft applied\. WaterWall stayed running after restart/);
            assert.equal(await graphCanvasTop(reopened), graphTopBeforeApply,
                'A successful apply must not add vertical space above the graph.');
        } finally {
            await reopened.close();
        }

        data.server.core.state = 'stopped';
        for (const config of data.server.core.configs) config.active = false;
        // Open a separate failed-draft scenario after the successful apply above.
        row.has_draft = true;
        const startupFailure = 'WaterWall exited during draft startup.';
        data.server.core.draft_apply = { id: row.id, state: 'recovery_available', error: startupFailure };
        const recovering = await newPage();
        try {
            const preview = await mockPreview(recovering, data);
            await recovering.goto(workspace.url);
            await status(recovering, /Configuration recovery available for Main gateway\. Open failed draft\./);
            const buttonLeft = 181;
            const [openDraft] = await verticalRuns(recovering, buttonLeft, 70, 130, [69, 64, 79], 20);
            assert.ok(openDraft, 'Expected the Open failed draft button.');
            await click(recovering, buttonLeft, (openDraft[0] + openDraft[1]) / 2);
            const load = await preview.action(0);
            assertRequest(load.request, { action: 'get_core_config', id: row.id });
            load.reply({ result: descriptor(saved(changed, 'edited-draft')) });
            await status(recovering, /WaterWall exited during draft startup\. Return to previous configuration/);
            const [top] = await graphToolbar(recovering, 600, 120, 285);
            await click(recovering, 339, top - 67);
            await recovering.waitForFunction(() => document.getElementById('panel-controls').inert);
            assert.equal(preview.actions.length, 1, 'Opening the recovery dialog waits for confirmation.');
            await confirmDialog(recovering, (x, y) => click(recovering, x, y), 610);
            const recover = await preview.action(1);
            assertRequest(recover.request, { action: 'recover_core_config_draft', id: row.id });
            data.server.core.draft_apply.state = 'recovering';
            recover.reply({ feedback: 'Starting WaterWall.', feedback_in_logs_only: true, level: 'info' });
            await expectLoggedOnce(recovering, 'Starting WaterWall.');
            await settleCanvas(recovering);
            assert.doesNotMatch(await recovering.locator('#canvas').getAttribute('aria-label'),
                /Returning to the previous configuration\./);
        } finally {
            await recovering.close();
        }
    });

test('offers Save layout for an active draft only after the backend confirms a layout change', async () => {
    const page = await workspace.browser.newPage({ viewport: desktop });
    const data = fixture('running');
    const [row] = data.server.core.configs;
    row.has_draft = true;
    const sink = { name: 'Sink', type: 'BlackHole' };
    const running = { name: row.name, nodes: [sink] };
    const moved = { ...running, nodes: [{ ...sink, 'panel-settings': { x: 65, y: 29 } }] };
    const preview = await mockPreview(page, data);
    try {
        await page.goto(workspace.url);
        await page.getByRole('link', { name: row.name, exact: true }).focus();
        await page.keyboard.press('Enter');
        const initial = await preview.action(0);
        initial.reply({ result: { config: running, revision: 'running-revision', editable: false,
            draft: { config: moved, base_revision: 'running-revision', revision: 'moved' } } });
        await status(page, /Draft version.*Running and Draft version switch.*Draft saved/);
        await clickDraftControl(page, 518);
        const preflight = await preview.action(1);
        assertRequest(preflight.request, { action: 'preflight_core_config_draft', id: row.id, revision: 'moved' });
        assert.doesNotMatch(await page.locator('#canvas').getAttribute('aria-label'), /Save layout/);
        preflight.reply({ result: { apply_mode: 'layout', token: 'positions', affected_configs: [], checks: [] } });
        await status(page, /1 node moved on the canvas.*without restarting WaterWall.*Save layout\./);
        await confirmDialog(page, (x, y) => click(page, x, y), 640);
        const apply = await preview.action(2);
        assertRequest(apply.request, { action: 'apply_core_config_draft', id: row.id, token: 'positions' });
        delete row.has_draft;
        apply.reply();
        const refresh = await preview.action(3);
        assertRequest(refresh.request, { action: 'get_core_config', id: row.id });
        refresh.reply({ result: { config: moved, revision: 'saved-layout', editable: false, draft: null } });
        await status(page, /Running version\. Running and Draft version switch\./);
        assert.equal(preview.actions.length, 4);
    } finally {
        await page.close();
    }
});

test('reviews and applies a pending draft after the core stops without restarting it', async () => {
    const page = await workspace.browser.newPage({ viewport: desktop });
    const data = fixture('running');
    const [row] = data.server.core.configs;
    row.has_draft = true;
    // The Apply button must stay enabled even when signed/unsigned JSON equality would hide the edit.
    const running = { name: row.name, nodes: [{ name: 'Running sink', type: 'BlackHole' }], sequence: 18446744073709551615n };
    const changed = { ...running, sequence: -1 };
    const baseline = { config: running, revision: 'running-revision', editable: false,
        draft: { config: changed, base_revision: 'running-revision', revision: 'current-draft' } };
    const preview = await mockPreview(page, data);
    try {
        await page.goto(workspace.url);
        await page.getByRole('link', { name: row.name, exact: true }).focus();
        await page.keyboard.press('Enter');
        const initial = await preview.action(0);
        assertRequest(initial.request, { action: 'get_core_config', id: row.id });
        initial.reply({ result: baseline });
        await status(page, /Draft version.*Running and Draft version switch.*Draft saved/);

        data.server.core.configs.push({ id: 2, name: 'New config', active: false, enabled: false });
        row.active = false;
        data.server.core.state = 'stopped';
        await preview.broadcast();
        const refreshed = await preview.action(1);
        assertRequest(refreshed.request, { action: 'get_core_config', id: row.id });
        refreshed.reply({ result: { ...baseline, editable: true } });
        await status(page, /Draft version.*Saved and Draft version switch.*Draft saved/);
        await clickDraftControl(page, 518);
        const preflight = await preview.action(2);
        assertRequest(preflight.request, {
            action: 'preflight_core_config_draft', id: row.id, revision: 'current-draft',
        });
        preflight.reply({ result: { apply_mode: 'save', token: 'save-only-token', affected_configs: [],
            checks: [{ id: 'inactive', label: 'Configuration can be saved without restarting WaterWall', status: 'passed' }] } });
        await status(page, /Applying this draft saves the configuration without starting or restarting WaterWall\. Apply draft\./);
        await status(page, /Configuration setting “sequence” changed/);
        assert.doesNotMatch(await page.locator('#canvas').getAttribute('aria-label'), /interrupts these configurations/);
        await confirmDialog(page, (x, y) => click(page, x, y), 640);
        const apply = await preview.action(3);
        assertRequest(apply.request, { action: 'apply_core_config_draft', id: row.id, token: 'save-only-token' });
        delete row.has_draft;
        const feedback = 'Applied the draft for ' + row.name + ' without restarting WaterWall.';
        apply.reply({ feedback, feedback_in_logs_only: true, level: 'success' });
        const afterApply = await preview.action(4);
        assertRequest(afterApply.request, { action: 'get_core_config', id: row.id });
        afterApply.reply({ result: { config: changed, revision: 'applied', editable: true, draft: null } });
        await page.getByRole('img', { name: /Review draft\./ }).waitFor({ state: 'hidden', timeout });
        await expectLoggedOnce(page, feedback);
        await page.waitForFunction(() => {
            const description = document.getElementById('canvas').getAttribute('aria-label');
            return /Nodes\. 1 node\./.test(description) &&
                !/Draft available|Operation in progress/.test(description);
        }, undefined, { timeout });
        assert.equal(preview.actions.length, 5);
    } finally {
        await page.close();
    }
});

test('switches graph versions and discards a draft only after confirmation', async () => {
    const page = await workspace.browser.newPage({ viewport: desktop });
    const data = fixture('running');
    const [row] = data.server.core.configs;
    row.has_draft = true;
    const running = { name: row.name, nodes: [{ name: 'Running sink', type: 'BlackHole' }] };
    const draft = { ...running, nodes: [...running.nodes, { name: 'Draft sink', type: 'BlackHole' }] };
    const baseline = { config: running, revision: 'running-revision', editable: false };
    const preview = await mockPreview(page, data);
    const openDiscard = async x => {
        await clickDraftControl(page, x);
        await status(page, /Discard draft\. Delete this draft and all of its changes\?/);
        assert.equal(preview.actions.length, 1, 'Opening the confirmation keeps the saved draft.');
    };
    const selectVersion = async draftSelected => {
        await clickDraftControl(page, draftSelected ? 312 : 242);
        await settleCanvas(page);
        const description = draftSelected ? /2 nodes\. Draft version.*Review and apply\..*Discard draft/
            : /1 node\. Running version.*Discard draft/;
        await status(page, description);
        if (!draftSelected) {
            assert.doesNotMatch(await page.locator('#canvas').getAttribute('aria-label'), /Review and apply\./);
        }
    };
    try {
        await page.goto(workspace.url);
        await page.getByRole('link', { name: row.name, exact: true }).focus();
        await page.keyboard.press('Enter');
        const initial = await preview.action(0);
        assertRequest(initial.request, { action: 'get_core_config', id: row.id });
        initial.reply({ result: {
            ...baseline,
            draft: { config: draft, base_revision: baseline.revision, revision: 'current-draft' },
        } });
        await status(page, /2 nodes\. Draft version.*Discard draft/);
        await selectVersion(false);

        await openDiscard(405);
        await click(page, 694, (await dialogFrame(page)).bottom - 25);
        await page.waitForFunction(() => !document.getElementById('panel-controls').inert);
        await status(page, /1 node\. Running version.*Draft available/);
        assert.equal(preview.actions.length, 1, 'Canceling the confirmation keeps the saved draft.');

        await selectVersion(true);
        await selectVersion(true);
        await selectVersion(false);
        await selectVersion(false);
        await selectVersion(true);
        assert.equal(preview.actions.length, 1, 'Switching versions does not contact the server.');
        await openDiscard(634);
        await confirmDialog(page, (x, y) => click(page, x, y), 470);
        const discard = await preview.action(1);
        assertRequest(discard.request, { action: 'discard_core_config_draft', id: row.id, revision: 'current-draft' });
        delete row.has_draft;
        discard.reply();
        const refresh = await preview.action(2);
        assertRequest(refresh.request, { action: 'get_core_config', id: row.id });
        refresh.reply({ result: { ...baseline, draft: null } });
        await status(page, /1 node\. Running version\. Running and Draft version switch\./);
        await page.waitForFunction(() => !document.getElementById('panel-controls').inert);
        await page.getByRole('img', { name: /Operation in progress/ }).waitFor({ state: 'hidden', timeout });
        assert.equal(preview.actions.length, 3, 'Discarding a draft sends no restart action.');

        await clickDraftControl(page, 312);
        const recreate = await preview.action(3);
        assertRequest(recreate.request, {
            action: 'save_core_config_draft', id: row.id, config: running, base_revision: baseline.revision, revision: null,
        });
        row.has_draft = true;
        recreate.reply({ result: {
            ...baseline, draft: { config: running, base_revision: baseline.revision, revision: 'new-draft' },
        } });
        await status(page, /1 node\. Draft version.*Draft saved/);
    } finally {
        await page.close();
    }
});

test('blocks duplicate config reloads and preserves unsaved changes on failure', async () => {
    const page = await workspace.browser.newPage({ viewport: desktop, permissions: ['clipboard-read', 'clipboard-write'] });
    const data = fixture('stopped');
    const config = { name: 'Reload fixture', nodes: [{ name: 'saved', type: 'BlackHole', settings: {} }] };
    data.server.core.configs = [{ id: 7, name: config.name, enabled: false, active: false }];
    const preview = await mockPreview(page, data);
    const confirmReload = () => confirmDialog(page, (x, y) => click(page, x, y), 460);
    try {
        await page.goto(workspace.url);
        await page.getByRole('link', { name: config.name, exact: true }).focus();
        await page.keyboard.press('Enter');
        const initial = await preview.action(0);
        assertRequest(initial.request, { action: 'get_core_config', id: 7 });
        initial.reply({ result: { config, revision: 'saved', editable: true } });
        await status(page, /Nodes tab\. Nodes\. 1 node\./);

        await openConfigJsonEditor(page);
        await pasteConfigJson(page, JSON.stringify([...config.nodes, { name: 'draft', type: 'BlackHole' }]));
        await status(page, /2 nodes\..*Unsaved changes\./);
        await graphMenuItem(page, 'config', 2);
        await status(page, /Reload configuration\./);
        await confirmReload();
        const reload = await preview.action(1);
        assertRequest(reload.request, { action: 'get_core_config', id: 7 });
        await status(page, /Reload configuration\..*Operation in progress\./);
        await confirmReload();
        assert.equal(preview.actions.length, 2, 'A pending reload cannot be submitted twice.');

        reload.reply({ ok: false, feedback: 'The saved config could not be read.' });
        await status(page, /2 nodes\..*Unsaved changes\..*The saved config could not be read\./);
        await page.waitForFunction(() => !document.getElementById('panel-controls').inert);
        await graphMenuItem(page, 'config', 2);
        await status(page, /Reload configuration\./);
        await confirmReload();
        const retry = await preview.action(2);
        assertRequest(retry.request, { action: 'get_core_config', id: 7 });
        retry.reply({ result: { config, revision: 'saved', editable: true } });
        await status(page, /Nodes tab\. Nodes\. 1 node\./);
        await page.waitForFunction(() => !document.getElementById('panel-controls').inert);
        assert.doesNotMatch(await page.locator('#canvas').getAttribute('aria-label'), /Unsaved changes|Operation in progress/);
    } finally {
        await page.close();
    }
});

test('selecting the API starter grants live user management with a single checkbox', async () => {
    const page = await workspace.browser.newPage({ viewport: desktop });
    const data = fixture();
    const preview = await mockPreview(page, data);
    try {
        await page.goto(workspace.url);
        await waitForServerStatus(page);
        const name = 'Starter fixture';
        await click(page, 130, 24);
        await page.locator('#menu[aria-expanded="true"]').waitFor({ timeout });
        await click(page, 164, 59);
        await status(page, /Create new config\. Add API and authentication database nodes unchecked\./);
        const { top } = await dialogFrame(page);
        await replaceText(page, 640, top + 69, name);
        const [checkbox] = await verticalRuns(page, 474, top + 87, top + 137, [13, 11, 14], 15);
        assert.ok(checkbox, 'Expected the unchecked starter nodes option.');
        await click(page, 474, (checkbox[0] + checkbox[1]) / 2);
        await status(page, /Add API and authentication database nodes checked\. Grants Wave all live user-management permissions for this config\./);
        assert.doesNotMatch(await page.locator('#canvas').getAttribute('aria-label'), /Allow live user management/);
        await confirmDialog(page, (x, y) => click(page, x, y));

        const created = await preview.action(0);
        assertRequest(created.request, {
            action: 'create_core_config', name, add_auth_nodes: true, allow_live_user_management: true,
        });
        data.server.core.configs.push({
            id: 2, name, enabled: false, active: false, auth_nodes: ['AuthenticationServer'], live_users: true,
        });
        created.reply({ feedback: `Created config ${name} (disabled).`, feedback_in_logs_only: true });
        await page.getByRole('link', { name, exact: true }).waitFor({ timeout });
    } finally {
        await page.close();
    }
});

test('clears the starter selection when another release lacks a management grant slot', async () => {
    const page = await workspace.browser.newPage({ viewport: desktop });
    const data = fixture('stopped');
    const preview = await mockPreview(page, data);
    try {
        await page.goto(workspace.url);
        await waitForServerStatus(page);
        await preview.broadcast({ schematic_revision: 1 });
        await click(page, 130, 24);
        await page.locator('#menu[aria-expanded="true"]').waitFor({ timeout });
        await click(page, 164, 59);
        await status(page, /Create new config\. Add API and authentication database nodes unchecked\./);
        const { top } = await dialogFrame(page);
        const name = 'Starterless fixture';
        await replaceText(page, 640, top + 69, name);
        const [checkbox] = await verticalRuns(page, 474, top + 87, top + 137, [13, 11, 14], 15);
        assert.ok(checkbox, 'Expected the starter checkbox.');
        await click(page, 474, (checkbox[0] + checkbox[1]) / 2);
        await status(page, /Add API and authentication database nodes checked\./);

        const schematic = structuredClone(workspace.waterwallSchematic);
        schematic.version = '1.6.1';
        delete schematic.config.users_starter.management_operations_slot;
        data.server.core.version = schematic.version;
        await preview.broadcast({ schematic, schematic_revision: 2 });
        await status(page, /Create new config\.(?! Add API and authentication database nodes)/);

        data.server.core.version = workspace.waterwallSchematic.version;
        await preview.broadcast({ schematic: workspace.waterwallSchematic, schematic_revision: 3 });
        await status(page, /Add API and authentication database nodes unchecked\./);

        await confirmDialog(page, (x, y) => click(page, x, y));
        const created = await preview.action(0);
        assertRequest(created.request, { action: 'create_core_config', name, schematic_revision: 3 });
        const id = 2;
        data.server.core.configs.push({ id, name, enabled: false, active: false });
        created.reply();
        await page.waitForFunction(() => !document.getElementById('panel-controls').inert);
        await page.getByRole('link', { name, exact: true }).focus();
        await page.keyboard.press('Enter');
        const opened = await preview.action(1);
        assertRequest(opened.request, { action: 'get_core_config', id, schematic_revision: 3 });
        opened.reply({ result: { config: { name, nodes: [] }, revision: 'empty', editable: true } });
        await status(page, /Nodes tab\. Nodes\. 0 nodes\./);
    } finally {
        await page.close();
    }
});

test('uses the sidebar and creates, toggles, and deletes a config on touch', async () => {
    const page = await workspace.browser.newPage({ viewport: portrait, hasTouch: true, isMobile: true });
    const data = fixture();
    const preview = await mockPreview(page, data);
    let nextAction = 0;
    const tap = async (x, y) => {
        await page.touchscreen.tap(x, y);
        await settleCanvas(page);
    };
    const menuItem = async y => {
        await tap(130, 24);
        await page.locator('#menu[aria-expanded="true"]').waitFor({ timeout });
        await tap(164, y);
    };
    const configHeaderY = 269 + donationSlotHeight;
    const toggleConfig = () => tap(282, configHeaderY);
    const deleteConfig = () => tap(340, configHeaderY);
    try {
        await page.goto(workspace.url);
        await waitForServerStatus(page);
        const { width } = await page.locator('#canvas').boundingBox();
        await tap(Math.floor(width) - 14, 227);
        await status(page, /^Wave About\./);

        const footerY = 170;
        await tap(60, footerY);
        await status(page, /^Wave Console\./);
        await tap(185, footerY);
        await status(page, /^Wave Settings\./);
        const rightEdge = Math.floor(width) - 12;
        await tap(rightEdge, footerY);
        await status(page, /^Wave About\./);
        const scanX = Math.floor(width) - 40;
        const [footerDivider] = await verticalRuns(page, scanX, footerY - 20, footerY, [61, 58, 67]);
        assert.ok(footerDivider, 'Expected the divider above the compact footer.');
        assert.deepEqual(await verticalRuns(page, scanX, footerDivider[1], footerY, [8, 12, 16]),
            [[footerDivider[1], footerY]], 'The compact About highlight reaches the footer divider.');
        await menuItem(59);
        await status(page, /Create new config\. Add API and authentication database nodes unchecked\./);
        await tap(80, (await dialogFrame(page)).top + 69);
        await page.locator('#wave-text-input').waitFor({ state: 'visible', timeout });
        await page.keyboard.insertText('Lab');
        await settleCanvas(page);
        await confirmDialog(page, tap);
        const created = await preview.action(nextAction++);
        assertRequest(created.request, { action: 'create_core_config', name: 'Lab' });
        const config = { id: 2, name: 'Lab', enabled: false, active: false };
        data.server.core.configs.push(config);
        created.reply({ feedback: 'Created config Lab (disabled).', feedback_in_logs_only: true });
        await page.waitForFunction(() => !document.getElementById('panel-controls').inert);

        const labLink = page.getByRole('link', { name: 'Lab', exact: true });
        await labLink.waitFor({ timeout });
        // The second config row occupies the old footer position.
        await tap(80, footerY);
        const loaded = await preview.action(nextAction++);
        assertRequest(loaded.request, { action: 'get_core_config', id: 2 });
        loaded.reply({ result: { config: { name: 'Lab', nodes: [] }, revision: 'loaded', editable: true } });
        await status(page, /^Wave Config Lab\..*0 nodes\./);
        const toggleStates = [true, false, true];
        for (const enabled of toggleStates) {
            await toggleConfig();
            const changed = await preview.action(nextAction++);
            assertRequest(changed.request, { action: 'set_core_config_enabled', id: 2, enabled });
            await status(page, /Operation in progress\./);
            config.enabled = enabled;
            const feedback = `${enabled ? 'Enabled' : 'Disabled'} config Lab.`;
            changed.reply({ feedback, feedback_in_logs_only: true });
            await expectLoggedOnce(page, feedback);
        }

        await toggleConfig();
        const rejected = await preview.action(nextAction++);
        assertRequest(rejected.request, { action: 'set_core_config_enabled', id: 2, enabled: false });
        const rejection = 'Stop WaterWall before changing this config.';
        rejected.reply({ ok: false, feedback: rejection, feedback_in_logs_only: true });
        await expectLoggedOnce(page, rejection);

        await deleteConfig();
        await status(page, /Confirm deletion of Lab and its config\.json file\./);
        await tap(220, (await dialogFrame(page)).bottom - 25);
        await page.waitForFunction(() => !document.getElementById('panel-controls').inert);
        assert.equal(await labLink.getAttribute('aria-current'), 'page');
        assert.equal(preview.actions.length, nextAction, 'Cancelling leaves the config in place.');

        await deleteConfig();
        await status(page, /Confirm deletion of Lab and its config\.json file\./);
        await confirmDialog(page, tap);
        const removed = await preview.action(nextAction++);
        assertRequest(removed.request, { action: 'remove_core_config', id: 2 });
        data.server.core.configs = data.server.core.configs.filter(entry => entry.id !== config.id);
        removed.reply({ feedback: 'Removed config Lab.', feedback_in_logs_only: true });
        await waitForServerStatus(page);
        await labLink.waitFor({ state: 'detached', timeout });
    } finally {
        await page.close();
    }
});

async function backupButtonsRow(page) {
    await settleCanvas(page);
    const rows = await verticalRuns(page, 510, 400, 820, [69, 64, 79], 20);
    assert.ok(rows.length, 'Expected the Backup control.');
    const [top, bottom] = rows.at(-1);
    return Math.floor((top + bottom) / 2);
}

async function chooseBackupFile(page, buffer) {
    const choosing = page.waitForEvent('filechooser', { timeout });
    await click(page, 560, (await dialogFrame(page)).top + 80);
    await (await choosing).setFiles({ name: 'wave-backup.zip', mimeType: 'application/zip', buffer });
}

test('downloads a backup ZIP, cancels uploads, and retries a busy restore with the same proposal', async () => {
    const page = await workspace.browser.newPage({ viewport: coreDesktop });
    const data = fixture('stopped');
    const archive = Buffer.from('504b0506000000000000000000000000000000000000', 'hex');
    const uploadUrl = new URL('api/backup/prepare', workspace.url).href;
    const applyUrl = new URL('api/backup/apply', workspace.url).href;
    const applyGate = Promise.withResolvers();
    let applyRequests = 0;
    let completedUploads = 0;
    let holdUpload = true;
    const heldUploads = [];
    const preview = await mockPreview(page, data);
    await page.route(new URL('api/backup', workspace.url).href, route =>
        route.fulfill({ status: 200, contentType: 'application/zip', body: archive }));
    await page.route(uploadUrl, route => {
        if (!route.request().postDataBuffer()?.equals(archive)) {
            return route.fulfill({ status: 400, json: { ok: false, error: 'The backup ZIP is invalid.' } });
        }
        if (holdUpload) {
            heldUploads.push(route);
            return;
        }
        completedUploads++;
        return route.fulfill({ status: 200, json: {
            ok: true,
            token: 'fixture-restore-token',
            current_waterwall_version: '1.6.0',
            waterwall_version: '1.7.0',
            configs: [{ name: 'Standby', enabled: true }, { name: 'New config', enabled: false }],
            replaced_configs: ['Standby'],
            removed_configs: ['Old config'],
            missing_dependencies: ['Install WaterWall 1.7.0 before starting the core.'],
            compatibility_warnings: ['Review the retained draft before enabling it.'],
        } });
    });
    await page.route(applyUrl, async route => {
        applyRequests++;
        if (applyRequests === 1) {
            await applyGate.promise;
            return route.fulfill({ status: 409, json: {
                ok: false, retryable: true, error: 'Wait for the WaterWall release check to finish before restoring.',
            } });
        }
        await route.fulfill({ status: 200, json: { ok: true } });
        data.server.core.version = '1.7.0';
        await preview.broadcast({});
    });
    try {
        await page.goto(workspace.url);
        await openView(page, 'Server Status');
        await status(page, /WaterWall core stopped/);
        const rowY = await backupButtonsRow(page);
        const downloading = page.waitForEvent('download', { timeout });
        await click(page, 510, rowY);
        const download = await downloading;
        assert.equal(download.suggestedFilename(), 'wave-backup.zip');
        assert.deepEqual(await readFile(await download.path()), archive);
        await status(page, /Downloaded the Wave workspace backup/);

        const openRestore = async () => {
            await click(page, 675, rowY);
            await status(page, /Restore backup/);
        };
        for (const cancel of [
            async () => click(page, 670, (await dialogFrame(page)).bottom - 25),
            async () => page.keyboard.press('Escape'),
        ]) {
            await openRestore();
            const stalled = page.waitForRequest(uploadUrl, { timeout });
            await chooseBackupFile(page, archive);
            await stalled;
            await status(page, /Restore backup\.[\s\S]*Operation in progress\./);
            const aborted = page.waitForEvent('requestfailed', {
                timeout, predicate: request => request.url() === uploadUrl,
            });
            await cancel();
            await aborted;
            await page.waitForFunction(() => !document.getElementById('panel-controls').inert);
        }
        holdUpload = false;
        await openRestore();
        await chooseBackupFile(page, Buffer.from('Invalid ZIP'));
        await status(page, /The backup ZIP is invalid\./);
        const uploading = page.waitForRequest(uploadUrl, { timeout });
        await chooseBackupFile(page, archive);
        const upload = await uploading;
        assert.equal(upload.method(), 'POST');
        assert.equal(upload.headers()['content-type'], 'application/zip');
        assert.equal(upload.headers()['x-wave-csrf'], '1');
        await status(page, /WaterWall will change from 1\.6\.0 to 1\.7\.0\./);
        await status(page, /Replace Standby \(enabled\)\. Add New config \(disabled\)\. Remove Old config\./);
        await status(page, /Install WaterWall 1\.7\.0 before starting the core\./);
        await status(page, /Review the retained draft before enabling it\./);
        assert.equal(applyRequests, 0, 'Selecting a file waits for confirmation.');
        const applying = page.waitForRequest(applyUrl, { timeout });
        await confirmDialog(page, (x, y) => click(page, x, y));
        const apply = await applying;
        assert.equal(apply.method(), 'POST');
        assert.equal(apply.headers()['content-type'], 'application/json');
        assert.equal(apply.headers()['x-wave-csrf'], '1');
        assert.deepEqual(apply.postDataJSON(), { token: 'fixture-restore-token' });
        await status(page, /Restore backup\.[\s\S]*Operation in progress\./);
        data.server.core.checking_updates = true;
        await preview.broadcast({});
        applyGate.resolve();
        await status(page, /Wait for the WaterWall release check to finish before restoring\./);
        await status(page, /Replace Standby \(enabled\)/);
        data.server.core.checking_updates = false;
        await preview.broadcast({});
        const retrying = page.waitForRequest(applyUrl, { timeout });
        await confirmDialog(page, (x, y) => click(page, x, y));
        assert.deepEqual((await retrying).postDataJSON(), apply.postDataJSON());
        await status(page, /Core version 1\.7\.0/);
        await page.waitForFunction(() => !document.getElementById('panel-controls').inert);
        assert.equal(completedUploads, 1, 'Retry uses the same proposal without another upload.');
    } finally {
        applyGate.resolve();
        await Promise.all(heldUploads.map(route => route.abort().catch(() => {})));
        await page.close();
    }
});

test('reports an unconfirmed restore outcome when Apply times out', async () => {
    const page = await workspace.browser.newPage({ viewport: coreDesktop });
    const data = fixture('stopped');
    const applyUrl = new URL('api/backup/apply', workspace.url).href;
    await mockPreview(page, data);
    await page.clock.install();
    await page.route(new URL('api/backup/prepare', workspace.url).href, route => route.fulfill({
        status: 200, json: { ok: true, token: 'fixture-restore-token', current_waterwall_version: '1.6.0',
            waterwall_version: '1.6.0', configs: [], replaced_configs: [], removed_configs: [] },
    }));
    await page.route(applyUrl, () => {});
    try {
        await page.goto(workspace.url);
        await waitForServerStatus(page);
        await click(page, 675, await backupButtonsRow(page));
        await status(page, /Restore backup/);
        await chooseBackupFile(page, Buffer.from('Backup ZIP'));
        await status(page, /This backup contains no configs/);
        const stalled = page.waitForRequest(applyUrl, { timeout });
        await confirmDialog(page, (x, y) => click(page, x, y));
        await stalled;
        await page.clock.fastForward(31_000);
        await status(page, /The restore outcome is unconfirmed\. Check the workspace before trying again\./);
        assert.doesNotMatch(await page.locator('#canvas').getAttribute('aria-label'), /Operation in progress/);
        await page.keyboard.press('Escape');
        await page.waitForFunction(() => !document.getElementById('panel-controls').inert);
    } finally {
        await page.close();
    }
});

test('previews restored panel settings and opens sign-in at the restored base path', async () => {
    const page = await workspace.browser.newPage({ viewport: coreDesktop });
    const data = fixture('stopped');
    const basePath = '/restored/wave';
    const restoredUrl = new URL(`${basePath}/`, workspace.url);
    const signInUrl = new URL('sign-in', restoredUrl);
    const applyUrl = new URL('api/backup/apply', workspace.url).href;
    await mockPreview(page, data);
    await page.route(new URL('api/backup/prepare', workspace.url).href, route => route.fulfill({
        status: 200, json: {
            ok: true, token: 'panel-restore-token', current_waterwall_version: '1.6.0', waterwall_version: '1.6.0',
            wave_version: '0.0.1-beta', panel_settings: { base_path: basePath, administrator: 'restored-admin',
                restart_required: true },
            configs: [], replaced_configs: [], removed_configs: [],
        },
    }));
    await page.route(applyUrl, route => route.fulfill({ status: 200, json: { ok: true, base_path: basePath } }));
    await page.route(restoredUrl.href, route => route.fulfill({ status: 303, headers: { location: signInUrl.href } }));
    try {
        await page.goto(workspace.url);
        await waitForServerStatus(page);
        await click(page, 675, await backupButtonsRow(page));
        await status(page, /Restore backup/);
        await chooseBackupFile(page, Buffer.from('Backup ZIP'));
        await status(page, /Created by Wave 0\.0\.1-beta\./);
        await status(page, /Panel base path \/restored\/wave\. Administrator restored-admin\./);
        await status(page, /Restoring replaces panel settings and administrator credentials\./);
        await status(page, /All active Wave sessions will be signed out\./);
        await status(page, /Wave will restart the panel to apply the restored listener and TLS settings\./);
        assert.equal(page.url(), workspace.url, 'The preview keeps the current panel open until confirmation.');
        const applying = page.waitForRequest(applyUrl, { timeout });
        const navigating = page.waitForRequest(restoredUrl.href, { timeout });
        await confirmDialog(page, (x, y) => click(page, x, y));
        assert.deepEqual((await applying).postDataJSON(), { token: 'panel-restore-token' });
        assert.ok((await navigating).isNavigationRequest());
        await page.waitForURL(signInUrl.href, { timeout });
    } finally {
        await page.close();
    }
});

test('waits for the restored panel listener and opens its new address after Apply', async () => {
    const page = await workspace.browser.newPage({ viewport: coreDesktop });
    const preview = await mockPreview(page, fixture('stopped'));
    const basePath = '/restored/wave';
    const restart = { protocol: 'https:', hostname: 'restored.example.test', port: 2443 };
    const target = `https://${restart.hostname}:${restart.port}${basePath}/`;
    const applyGate = Promise.withResolvers();
    const probeGate = Promise.withResolvers();
    const applyUrl = new URL('api/backup/apply', workspace.url).href;
    await page.route(new URL('api/backup/prepare', workspace.url).href, route => route.fulfill({
        status: 200, json: {
            ok: true, token: 'panel-restore-token', current_waterwall_version: '1.6.0', waterwall_version: '1.6.0',
            wave_version: '0.0.1-beta', panel_settings: { base_path: basePath, administrator: 'restored-admin',
                restart_required: true },
            configs: [], replaced_configs: [], removed_configs: [],
        },
    }));
    await page.route(applyUrl, async route => {
        await applyGate.promise;
        await route.fulfill({ status: 200, json: { ok: true, base_path: basePath, restart } });
    });
    await page.route(target + 'sign-in', async route => {
        await probeGate.promise;
        await route.fulfill({ status: 200 });
    });
    await page.route(target, route => route.fulfill({ contentType: 'text/html', body: '<title>Restored panel</title>' }));
    try {
        await page.goto(workspace.url);
        await waitForServerStatus(page);
        await click(page, 675, await backupButtonsRow(page));
        await status(page, /Restore backup/);
        await chooseBackupFile(page, Buffer.from('Backup ZIP'));
        await status(page, /Wave will restart the panel/);
        const applying = page.waitForRequest(applyUrl, { timeout });
        await confirmDialog(page, (x, y) => click(page, x, y));
        await applying;
        preview.notifyBasePath(basePath);
        await preview.disconnectBoth();
        await settleCanvas(page);
        assert.equal(page.url(), workspace.url, 'The applying tab waits for the restored listener address.');
        assert.ok(await page.evaluate(() => Module.backupRequestPending('apply')),
            'Revoking the previous session does not interrupt Apply.');

        const probing = page.waitForRequest(target + 'sign-in', { timeout });
        applyGate.resolve();
        assert.equal((await probing).isNavigationRequest(), false);
        const transition = page.locator('#startup');
        await transition.waitFor({ timeout });
        assert.equal(await transition.textContent(), 'Restarting Wave…');
        assert.equal(page.url(), workspace.url, 'The browser waits for the restored listener to respond.');
        probeGate.resolve();
        await page.waitForURL(target, { timeout });
        assert.equal(await page.title(), 'Restored panel');
    } finally {
        applyGate.resolve();
        probeGate.resolve();
        await page.close();
    }
});

test('restores an open config by name and returns to Server Status when its ID is reused', async () => {
    const page = await workspace.browser.newPage({ viewport: desktop });
    const data = fixture('stopped');
    const profile = data.server.core.configs[0];
    profile.active = false;
    const preview = await mockPreview(page, data);
    try {
        await page.goto(workspace.url);
        await waitForServerStatus(page);
        await preview.broadcast({ schematic_revision: 1 });
        await settleCanvas(page);
        await page.getByRole('link', { name: profile.name, exact: true }).focus();
        await page.keyboard.press('Enter');
        const beforeRestore = await preview.action(0);
        assertRequest(beforeRestore.request, { action: 'get_core_config', id: profile.id, schematic_revision: 1 });
        const config = { name: profile.name, nodes: [] };
        beforeRestore.reply({ result: { config, revision: 'original', editable: true } });
        await status(page, /Nodes tab\. Nodes\. 0 nodes\./);

        const newId = profile.id + 1;
        data.server.core.configs = [
            { ...profile, name: 'Reused ID' },
            { ...profile, id: newId },
        ];
        await preview.broadcast({ schematic_revision: 2, schematic: workspace.waterwallSchematic });
        const refreshed = await preview.action(1);
        assertRequest(refreshed.request, { action: 'get_core_config', id: newId, schematic_revision: 2 });
        const nodes = [{ name: 'restored', type: 'BlackHole', settings: {} }];
        refreshed.reply({ result: { config: { ...config, nodes }, revision: 'restored', editable: true } });
        await status(page, /Nodes tab\. Nodes\. 1 node\./);

        data.server.core.configs = [{ ...profile, id: newId, name: 'Different config' }];
        await preview.broadcast({ schematic_revision: 3, schematic: workspace.waterwallSchematic });
        await waitForServerStatus(page);
        assert.equal(preview.actions.length, 2, 'The unrelated config reusing the selected ID stays closed.');
    } finally {
        await page.close();
    }
});

test('requires a WaterWall schematic before opening the node editor', async () => {
    const page = await workspace.browser.newPage({ viewport: desktop });
    const data = fixture('stopped');
    const config = { id: 7, name: 'No schematic', enabled: false, active: false };
    data.server.core.configs = [config];
    const preview = await mockPreview(page, data, Promise.resolve(), null);
    try {
        await page.goto(workspace.url);
        await page.getByRole('link', { name: config.name, exact: true }).focus();
        await page.keyboard.press('Enter');
        await status(page, /The WaterWall schematic is unavailable\./);
        assert.equal(preview.actions.length, 0, 'The config is not opened without a schematic.');
    } finally {
        await page.close();
    }
});

test('renders new node types and settings from the workspace schematic', async () => {
    const page = await workspace.browser.newPage({ viewport: desktop, reducedMotion: 'reduce' });
    const data = fixture('stopped');
    const config = { name: 'Schematic fixture', nodes: [] };
    data.server.core.configs = [{ id: 7, name: config.name, enabled: false, active: false }];
    const schematic = structuredClone(workspace.waterwallSchematic);
    schematic.version = '1.6.1';
    const type = 'B###custom';
    // Both names are valid in a schematic, and share ImGui's label-ID delimiter and suffix.
    schematic.nodes['A###custom'] = schematic.nodes.BlackHole;
    const field = { key: 'recipe', label: 'Recipe', kind: 'text', hint: 'Chosen by the active schematic.' };
    const extraFields = Array.from({ length: 8 }, (_, index) => ({
        key: `extra-${index}`, label: `Extra field ${index + 1}`, kind: 'text',
    }));
    schematic.nodes[type] = {
        ...schematic.nodes.BlackHole,
        ports: { previous: true, next: false, dual_ended: false },
        fields: [field, ...extraFields],
    };
    const preview = await mockPreview(page, data, Promise.resolve(), schematic);
    try {
        await page.goto(workspace.url);
        await page.getByRole('link', { name: config.name, exact: true }).focus();
        await page.keyboard.press('Enter');
        const loaded = await preview.action(0);
        assertRequest(loaded.request, { action: 'get_core_config', id: 7 });
        loaded.reply({ result: { config, revision: 'initial', editable: true } });
        await status(page, /Schematic fixture\. Nodes tab\. Nodes\. 0 nodes\./);

        await graphMenuItem(page, 'nodes', 0);
        await libraryFrame(page);
        await page.setViewportSize({ width: 1760, height: 960 });
        const wideLibrary = await nodeWindowBounds(page);
        const railX = wideLibrary.left + 25;
        const scanTop = wideLibrary.bottom - 90;
        const scanBottom = wideLibrary.bottom - 40;
        const divider = [61, 58, 67];
        const [rail] = await verticalRuns(page, railX, scanTop, scanBottom, [26, 23, 28], 10);
        const [footer] = await verticalRuns(page, railX, scanTop, scanBottom, divider);
        assert.ok(rail && footer, 'Expected the category rail and footer divider.');
        assert.equal(footer[0] - rail[1], 7, 'The library reaches the standard footer spacing on a wide screen.');
        await page.setViewportSize(desktop);
        const library = await nodeWindowBounds(page);
        await replaceText(page, 833, library.top + 48, 'no-such-fixture');
        await status(page, /Node library\. Search results\. 0 types\./);
        await click(page, 270, library.top + 417); // Other, below the seven bundled categories.
        await status(page, /Node library\. Other\. 2 types\./);
        await click(page, 710, library.top + 126);
        await status(page, /Editing type A###custom\./);
        await backToNodeLibrary(page);
        await status(page, /Node library\. Other\. 2 types\./);
        await click(page, 710, (await libraryFrame(page)).top + 193);
        await status(page, /Editing type B###custom\./);
        const form = await nodeWindowBounds(page);
        assert.deepEqual(form, library, 'The library and node settings keep the same desktop frame.');
        const inset = [13, 11, 14];
        const scanX = form.right - 95;
        const [strip] = await verticalRuns(page, scanX, form.top + 60, form.top + 125, inset, 20);
        assert.ok(strip, 'The settings pane has a tab strip.');
        assert.deepEqual(await verticalRuns(page, scanX, form.top + 60, strip[0] + 1, divider), [],
            'The tab strip has an open top edge.');
        const scrollY = strip[1] + 35;
        const [paneRight] = await horizontalRuns(page, scrollY, form.right - 30, form.right, divider);
        const track = (await horizontalRuns(page, scrollY, form.right - 30, form.right, inset)).at(-1);
        assert.ok(paneRight && track, 'The overflowing fields have a scrollbar and a right border.');
        assert.deepEqual(await verticalRuns(page, paneRight[0], strip[0] + 7, strip[1], divider), [],
            'The outer right border begins below the tab strip.');
        assert.equal(track[1], paneRight[0], 'The scrollbar track meets the pane border.');
        const [paneBottom] = await verticalRuns(page, scanX, form.bottom - 65, form.bottom - 44, divider);
        assert.ok(paneBottom, 'The fields retain their bottom border.');
        await nameNode(page, 'alternate');
        const [input] = await verticalRuns(page, 820, form.top + 125, form.bottom - 45, [13, 11, 14], 18);
        assert.ok(input, 'The schematic supplies an editable setting for the new node type.');
        await page.mouse.move(522, input[0] - 13);
        await status(page, /recipe\s+Chosen by the active schematic\./);
        await replaceText(page, 640, (input[0] + input[1]) / 2, 'fixture value');
        await submitNodeSettings(page);
        await status(page, /Selected alternate\. Type B###custom\./);
        await saveGraphChanges(page);
        const saved = await preview.action(1);
        assert.equal(saved.request.revision, 'initial');
        assert.deepEqual(saved.request.config.nodes.map(({ name, type, settings }) => ({ name, type, settings })),
            [{ name: 'alternate', type, settings: { recipe: 'fixture value' } }]);
    } finally {
        await page.close();
    }
});

test('edits a WaterWall node graph and reopens the saved JSON', async () => {
    const page = await workspace.browser.newPage({ viewport: desktop, permissions: ['clipboard-read', 'clipboard-write'] });
    const data = fixture('stopped');
    const config = {
        name: 'Lab graph', author: 'Wave fixture', 'config-version': 1,
        nodes: [{ name: 'inlet', type: 'TcpListener', settings: { address: '127.0.0.1', port: 2046 } }],
    };
    data.server.core.configs = [{ id: 7, name: config.name, enabled: false, active: false }];
    const preview = await mockPreview(page, data);
    const activate = (x, y) => click(page, x, y);
    const menuItem = (menu, row) => graphMenuItem(page, menu, row);
    const graphTop = () => graphCanvasTop(page);
    const paste = value => pasteConfigJson(page, value);
    try {
        await page.addInitScript(() => {
            window.openedLinks = [];
            window.open = (...args) => {
                window.openedLinks.push(args);
                return null;
            };
        });
        await page.goto(workspace.url);
        await page.getByRole('link', { name: config.name, exact: true }).focus();
        await page.keyboard.press('Enter');
        const loaded = await preview.action(0);
        assertRequest(loaded.request, { action: 'get_core_config', id: 7 });
        loaded.reply({ result: { config, revision: 'loaded', editable: true } });
        await status(page, /Wave Config Lab graph. Nodes tab. Nodes. 1 node\./);

        const canvas = await graphCanvasBounds(page);
        await saveGraphChanges(page);
        assert.equal(preview.actions.length, 1, 'Save stays idle while the graph is clean.');

        const center = graphCenter(canvas);
        await menuItem('nodes', 0);
        await cancelNodeDialog(page);
        assert.doesNotMatch(await page.locator('#canvas').getAttribute('aria-label'), /Unsaved changes/);

        await menuItem('nodes', 0);
        await chooseTcpEndpoint(page, 'Connector');
        await nameNode(page, 'discard pending node');
        await backToNodeLibrary(page);
        await cancelNodeDialog(page);
        await status(page, /Nodes tab\. Nodes\. 1 node\./);
        assert.doesNotMatch(await page.locator('#canvas').getAttribute('aria-label'), /Unsaved changes/);

        await menuItem('nodes', 0);
        await chooseTcpEndpoint(page, 'Connector');
        await nameNode(page, 'outlet');
        await nodeSettingsTab(page, 'Settings JSON');
        const connectorSettings = { address: '127.0.0.1', port: 8443 };
        await replaceNodeJson(page, JSON.stringify(connectorSettings));
        await backToNodeLibrary(page);
        await chooseTcpEndpoint(page, 'Connector');
        await status(page, /Add node\. Editing type TcpConnector\. Custom JSON enabled\. Settings JSON view\./);
        assert.deepEqual(await readNodeSettings(page), connectorSettings);
        const { top: settingsTop, right: settingsRight } = await nodeWindowBounds(page);
        const bookX = settingsRight - 40;
        const bookY = settingsTop + 54;
        await page.mouse.move(bookX, bookY);
        await status(page, /Read the docs/);
        await click(page, bookX, bookY);
        assert.deepEqual(await page.evaluate(() => window.openedLinks), [
            ['https://radkesvat.github.io/WaterWall-Docs/docs/noderefs/TcpConnector', '_blank', 'noopener,noreferrer'],
        ]);
        await status(page, /Add node\. Editing type TcpConnector\. Custom JSON enabled\. Settings JSON view\./);

        await backToNodeLibrary(page);
        await chooseBlackHole(page);
        const newTypeView = await page.locator('#canvas').getAttribute('aria-label');
        assert.deepEqual(await readNodeSettings(page), {});
        assert.match(newTypeView, /Editing type BlackHole\. Fields view\./);
        await replaceNodeJson(page, '{"mode":"passive"}');
        await submitNodeSettings(page);
        await status(page, /2 nodes. Selected outlet. Type BlackHole/);

        await page.mouse.dblclick(center.x, center.y, { delay: 40 });
        await settleCanvas(page);
        await status(page, /Edit node\..*Custom JSON enabled\./);
        await status(page, /Settings JSON view\./);
        await backToNodeLibrary(page);
        await returnToNodeSettings(page);
        await status(page, /Edit node\. Editing type BlackHole\. Custom JSON enabled\. Settings JSON view\./);
        await nameNode(page, 'discard');
        await replaceNodeJson(page, '{"port":1,"port":2}');
        await submitNodeSettings(page);
        await status(page, /Edit node\..*duplicate JSON object key\./);
        await replaceNodeJson(page, '{"value":"\\u0000"}');
        await submitNodeSettings(page);
        await status(page, /Edit node\..*cannot contain a NUL character\./);
        await replaceNodeJson(page, '{"mode":"active"}');
        await submitNodeSettings(page);
        await status(page, /Selected discard. Type BlackHole/);

        const canvasTop = await graphTop();
        await page.mouse.move(300, canvasTop + 55);
        await page.mouse.down();
        await settleCanvas(page);
        await page.mouse.move(364, canvasTop + 93);
        await settleCanvas(page);
        await page.mouse.up();
        await settleCanvas(page);
        await status(page, /Selected inlet. Type TcpListener/);
        await click(page, canvas.left + 26 + 148 + 64, canvasTop + 93);
        await click(page, center.x, center.y);
        await status(page, /Selected inlet. Type TcpListener. Next discard\./);

        await openConfigJsonEditor(page);
        await page.evaluate(() => navigator.clipboard.writeText(''));
        await selectConfigJsonText(page);
        await page.keyboard.press('Control+c');
        await page.waitForFunction(async () => (await navigator.clipboard.readText()).length > 0);
        const draft = JSON.parse(await page.evaluate(() => navigator.clipboard.readText()));
        const [inlet, discard] = draft.nodes;
        assert.ok(inlet['panel-settings'].x > 26 && inlet['panel-settings'].y > 26,
            'The JSON editor includes unsaved canvas coordinates.');
        const { x, y } = discard['panel-settings'];
        assert.deepEqual(draft, {
            ...config,
            nodes: [
                { ...config.nodes[0], next: 'discard', 'panel-settings': inlet['panel-settings'] },
                { name: 'discard', type: 'BlackHole', settings: { mode: 'active' },
                    'panel-settings': { x, y, 'custom-json': true } },
            ],
        });

        await paste('{');
        await status(page, /2 nodes\. Selected inlet\. Type TcpListener\. Next discard\..*Enter valid JSON\./);
        await paste('{"name":"Missing nodes"}');
        await status(page, /2 nodes\. Selected inlet\. Type TcpListener\. Next discard\..*with a nodes array\./);
        await paste(JSON.stringify([
            { ...inlet, next: 'middle' }, discard, { name: 'middle', type: 'LoggerTunnel', next: 'discard' },
        ], null, 2));
        await status(page, /3 nodes\..*Unsaved changes\./);

        const authNode = {
            name: 'accounts', type: 'AuthenticationServer',
            settings: { 'file-save-rate-ms': 15000 }, 'panel-settings': { x: 240, y: 180 },
        };
        const savedInlet = { ...inlet, next: authNode.name, settings: { ...inlet.settings, port: 2047 } };
        const pastedAuth = {
            ...authNode, settings: { ...authNode.settings, 'db-path': '../other/users.json' },
            'panel-settings': {
                ...authNode['panel-settings'],
                'user-stats': { enabled: false, 'base-path': '/imported' },
                'user-share': { syntax: 'fixture://{id}', variables: [] },
            },
        };
        const branchNodes = target => [
            { name: target, type: 'HalfDuplexServer', next: 'accounts', 'panel-settings': { x: 700, y: 50 } },
            { name: 'downlink', type: 'BlackHole', 'panel-settings': { x: 700, y: 145 } },
            {
                name: 'splitter', type: 'PacketSplitStream', settings: { up: target, down: 'downlink' },
                'panel-settings': { x: 300, y: 24 },
            },
            {
                name: 'split client', type: 'HalfDuplexClient', settings: { upload: target, download: 'downlink' },
                'panel-settings': { x: 300, y: 112 },
            },
            {
                name: 'paired server', type: 'HalfDuplexServer', settings: { pair: target },
                'panel-settings': { x: 510, y: 155 },
            },
            {
                name: 'router', type: 'Router', next: 'accounts',
                settings: { rules: [{ 'destination-port': 8443, target }] }, 'panel-settings': { x: 300, y: 236 },
            },
            {
                name: 'sniffer', type: 'SniffRouter', next: 'accounts', settings: { routes: [
                    { domain: 'first.example.invalid', next: target },
                    { domain: 'legacy.example.invalid', target },
                ] }, 'panel-settings': { x: 300, y: 324 },
            },
        ];
        await openConfigJsonEditor(page);
        await paste(JSON.stringify({
            name: 'Different profile', author: 'Imported', 'config-version': 8,
            nodes: [savedInlet, pastedAuth, ...branchNodes('uplink')],
        }, null, 2));
        await status(page, /9 nodes\..*Unsaved changes\./);
        assert.equal(preview.actions.length, 1, 'Applying JSON changes only the draft.');

        const branchTop = await graphTop();
        await click(page, 530, branchTop + 52);
        await status(page, /Selected splitter\. Type PacketSplitStream\..*Up uplink\..*Down downlink\./);

        await click(page, 930, branchTop + 76);
        await status(page, /Selected uplink\. Type HalfDuplexServer\./);
        await menuItem('nodes', 1);
        await status(page, /Edit node\./);
        await nameNode(page, 'upstream');
        await submitNodeSettings(page);
        await status(page, /Selected upstream\. Type HalfDuplexServer\./);
        assert.equal(preview.actions.length, 1, 'Renaming updates references in the draft.');

        await saveGraphChanges(page);
        const saved = await preview.action(1);
        const nodes = [savedInlet, authNode, ...branchNodes('upstream')];
        const imported = { name: 'Different profile', author: 'Imported', 'config-version': 8 };
        assertRequest(saved.request, { action: 'save_core_config', id: 7, revision: 'loaded', config: { ...imported, nodes } });
        const document = {
            ...imported,
            nodes: [savedInlet, {
                ...authNode,
                settings: { ...authNode.settings, 'db-path': 'configs/Lab graph/auth-0123456789abcdef0123456789abcdef.json' },
            }, ...branchNodes('upstream')],
        };
        Object.assign(data.server.core.configs[0], { name: document.name, storage_id: config.name });
        saved.reply({ feedback: 'Saved Different profile.', feedback_in_logs_only: true,
            result: { config: {
                ...document,
                nodes: document.nodes.map(node => node.type !== 'AuthenticationServer' ? node : {
                    ...node,
                    'panel-settings': { ...node['panel-settings'], 'user-stats': {
                        'base-path': '/statistics/fixture', 'node-id': '6b3f62bea9ec47fb96aa14b323ffde49',
                    } },
                }),
            }, revision: 'saved', editable: true } });
        await status(page, /Wave Config Different profile\..*Latest log: Saved Different profile\./);
        await saveGraphChanges(page);
        assert.equal(preview.actions.length, 2, 'Save becomes idle again after acknowledgement.');

        await menuItem('config', 1);
        await status(page, /Saved configuration JSON\./);
        const viewer = page.locator('#wave-json-editor');
        const text = viewer.locator('.cm-content');
        const level2 = viewer.getByRole('button', { name: 'Level 2', exact: true });
        const level3 = viewer.getByRole('button', { name: 'Level 3', exact: true });
        const level4 = viewer.getByRole('button', { name: 'Level 4', exact: true });
        const nodesLine = text.locator('.cm-line').filter({ hasText: /^\s*"nodes": \[/ });
        const nodesFold = nodesLine.locator('.cm-foldPlaceholder');
        const inletLine = text.locator('.cm-line').filter({ hasText: /^\s*"name": "inlet"/ });
        const settingsFold = text.locator('.cm-line:has(.cm-foldPlaceholder)')
            .filter({ hasText: /^\s*"settings": \{/ }).first();
        await text.waitFor({ timeout });
        assert.doesNotMatch(await text.textContent(), /user-stats|statistics\/fixture/);
        await level2.click({ timeout });
        await nodesFold.waitFor({ timeout });
        await level3.click({ timeout });
        await nodesLine.waitFor({ timeout });
        await nodesFold.waitFor({ state: 'hidden', timeout });
        await text.locator('.cm-line:has(.cm-foldPlaceholder)')
            .filter({ hasText: /^\s*\{/ }).first().waitFor({ timeout });
        await inletLine.waitFor({ state: 'hidden', timeout });
        await level4.click({ timeout });
        await inletLine.waitFor({ timeout });
        await settingsFold.waitFor({ timeout });
        await level2.click({ timeout });
        await nodesFold.waitFor({ timeout });

        await page.evaluate(() => navigator.clipboard.writeText(''));
        await confirmDialog(page, activate, 740);
        await page.waitForFunction(async () => (await navigator.clipboard.readText()).length > 0);
        assert.deepEqual(JSON.parse(await page.evaluate(() => navigator.clipboard.readText())), document);

        await viewer.getByRole('button', { name: 'tree', exact: true }).click({ timeout });
        const inletValue = viewer.locator('.jse-value').getByText('inlet', { exact: true });
        const nodesArray = viewer.locator('.jse-json-node[data-path="%2Fnodes"]');
        const firstNode = viewer.locator('.jse-json-node[data-path="%2Fnodes%2F0"]');
        const firstNodeSettings = viewer.locator('.jse-json-node[data-path="%2Fnodes%2F0%2Fsettings"]');
        await level2.click({ timeout });
        await nodesArray.waitFor({ timeout });
        assert.doesNotMatch(await nodesArray.getAttribute('class'), /\bjse-expanded\b/);
        await level3.click({ timeout });
        await firstNode.waitFor({ timeout });
        assert.match(await nodesArray.getAttribute('class'), /\bjse-expanded\b/);
        assert.doesNotMatch(await firstNode.getAttribute('class'), /\bjse-expanded\b/);
        await level4.click({ timeout });
        await firstNodeSettings.waitFor({ timeout });
        assert.match(await firstNode.getAttribute('class'), /\bjse-expanded\b/);
        assert.doesNotMatch(await firstNodeSettings.getAttribute('class'), /\bjse-expanded\b/);
        await level2.click({ timeout });
        await firstNode.waitFor({ state: 'hidden', timeout });
        await viewer.getByTitle('Expand all', { exact: true }).click({ timeout });
        await inletValue.dblclick({ timeout });
        assert.equal(await viewer.getByRole('textbox', { name: 'Edit value', exact: true }).count(), 0,
            'Tree mode displays saved values without allowing edits.');

        await page.evaluate(() => navigator.clipboard.writeText(''));
        await selectConfigJsonText(page);
        assert.equal(await viewer.locator('.cm-content').isEditable(), false, 'The saved text is read-only.');
        await page.keyboard.press('Control+c');
        await page.waitForFunction(async () => (await navigator.clipboard.readText()).length > 0);
        assert.deepEqual(JSON.parse(await page.evaluate(() => navigator.clipboard.readText())), document,
            'Text mode makes the full saved JSON selectable.');
    } finally {
        await page.close();
    }
});

test('keeps unchanged and reverted JSON clean with managed settings and missing node coordinates', async () => {
    const name = 'JSON metadata fixture';
    const node = {
        name: 'accounts', type: 'AuthenticationServer',
        settings: { 'db-path': `configs/${name}/auth-0123456789abcdef0123456789abcdef.json` },
        'panel-settings': { x: 60 }, // Older files can omit one or both automatic coordinates.
    };
    const config = { name, nodes: [{ ...node, 'panel-settings': { ...node['panel-settings'], 'user-stats': {
        'base-path': '/statistics/fixture', 'node-id': '6b3f62bea9ec47fb96aa14b323ffde49',
    } } }] };
    for (const persistent of [false, true]) {
        const page = await workspace.browser.newPage({ viewport: desktop, permissions: ['clipboard-read', 'clipboard-write'] });
        const data = fixture(persistent ? 'running' : 'stopped');
        data.server.core.configs = [{ id: 7, name, enabled: persistent, active: persistent, has_draft: persistent }];
        const preview = await mockPreview(page, data);
        const editor = page.locator('#wave-json-editor');
        try {
            await page.goto(workspace.url);
            await page.getByRole('link', { name, exact: true }).focus();
            await page.keyboard.press('Enter');
            const loaded = await preview.action(0);
            loaded.reply({ result: { config, revision: 'saved', editable: !persistent,
                draft: persistent ? { config, revision: 'draft', base_revision: 'saved' } : null } });
            if (persistent) {
                await status(page, /Draft version.*Draft saved\./);
                const [top, bottom] = await graphToolbar(page, 600, 120, 225);
                await click(page, 268, (top + bottom) / 2);
                await click(page, 268, bottom + 18);
                await status(page, /Edit configuration JSON\./);
                await editor.locator('.cm-content').waitFor({ timeout });
            } else {
                await status(page, /Nodes tab\. Nodes\. 1 node\./);
                await openConfigJsonEditor(page);
            }
            await confirmDialog(page, (x, y) => click(page, x, y), 740);
            await editor.waitFor({ state: 'hidden', timeout });
            await settleCanvas(page);
            assert.doesNotMatch(await page.locator('#canvas').getAttribute('aria-label'), /Unsaved|Saving draft/);
            assert.equal(preview.actions.length, 1, 'Applying untouched JSON sends no save.');

            if (!persistent) {
                await openConfigJsonEditor(page);
                await pasteConfigJson(page, JSON.stringify([{ ...node, name: 'renamed accounts' }]));
                await status(page, /Unsaved changes\./);
                await openConfigJsonEditor(page);
                await pasteConfigJson(page, JSON.stringify([node]));
                await editor.waitFor({ state: 'hidden', timeout });
                await settleCanvas(page);
                assert.doesNotMatch(await page.locator('#canvas').getAttribute('aria-label'), /Unsaved changes/);
                assert.equal(preview.actions.length, 1, 'Reverting the edit returns to the saved graph.');
            }
        } finally {
            await page.close();
        }
    }
});

test('edits config values in the JSON tree without rounding large integers', async () => {
    const page = await workspace.browser.newPage({ viewport: desktop, permissions: ['clipboard-read', 'clipboard-write'] });
    const data = fixture('stopped');
    const config = { name: 'JSON editor fixture', nodes: [{ name: 'before', type: 'BlackHole', settings: { bytes: -1 } }] };
    data.server.core.configs = [{ id: 7, name: config.name, enabled: false, active: false }];
    const preview = await mockPreview(page, data);
    const editor = page.locator('#wave-json-editor');
    try {
        await page.goto(workspace.url);
        await page.getByRole('link', { name: config.name, exact: true }).focus();
        await page.keyboard.press('Enter');
        const loaded = await preview.action(0);
        loaded.reply({ result: { config, revision: 'loaded', editable: true } });
        await status(page, /Nodes tab\. Nodes\. 1 node\./);

        await openConfigJsonEditor(page);
        await pasteConfigJson(page, '[{"name":"before","type":"BlackHole","settings":{"bytes":18446744073709551615}}]');
        await editor.waitFor({ state: 'hidden', timeout });
        await status(page, /1 node\..*Unsaved changes\./);
        await openConfigJsonEditor(page);
        await editor.locator('.cm-content').getByText('18446744073709551615', { exact: true }).waitFor({ timeout });
        await editor.getByRole('button', { name: 'tree', exact: true }).click({ timeout });
        await editor.locator('.jse-value').getByText('before', { exact: true }).dblclick({ timeout });
        const value = editor.getByRole('textbox', { name: 'Edit value', exact: true });
        await value.fill('after', { timeout });
        await value.press('Enter', { timeout });
        await editor.getByText('after', { exact: true }).waitFor({ timeout });
        await confirmDialog(page, (x, y) => click(page, x, y), 740);
        await editor.waitFor({ state: 'hidden', timeout });
        await status(page, /1 node\..*Unsaved changes\./);
        assert.equal(preview.actions.length, 1, 'Applying the tree edit updates the draft.');

        await saveGraphChanges(page);
        const saved = await preview.action(1);
        assert.equal(saved.request.action, 'save_core_config');
        assert.equal(saved.request.config.nodes[0].name, 'after');
        assert.match(saved.raw, /"bytes":18446744073709551615[,}]/,
            'The original unsigned 64-bit integer survives Text to Tree, Apply nodes, and Save.');
    } finally {
        await page.close();
    }
});

test('uses the graph context menu and centers new nodes after panning and zooming', async () => {
    const page = await workspace.browser.newPage({ viewport: desktop });
    const data = fixture('stopped');
    const seed = { name: 'seed', type: 'BlackHole', 'panel-settings': { x: 60, y: 50 } };
    const config = { name: 'Menu fixture', nodes: [seed] };
    data.server.core.configs = [{ id: 17, name: config.name, enabled: false, active: false }];
    const preview = await mockPreview(page, data);
    const activate = (x, y) => click(page, x, y);
    const empty = { x: 520, y: 320 };
    const openContext = async ({ x, y }) => {
        await page.mouse.click(x, y, { button: 'right', delay: 40 });
        await settleCanvas(page);
    };
    const contextItem = ({ x, y }, item) => {
        const row = { add: 18, save: 41, fit: 64, edit: 93, remove: 116 }[item];
        return click(page, x + 36, y + row);
    };
    try {
        await page.goto(workspace.url);
        await page.getByRole('link', { name: config.name, exact: true }).focus();
        await page.keyboard.press('Enter');
        const loaded = await preview.action(0);
        assertRequest(loaded.request, { action: 'get_core_config', id: 17 });
        loaded.reply({ result: { config, revision: 'loaded', editable: true } });
        await status(page, /Wave Config Menu fixture\. Nodes tab\. Nodes\. 1 node\./);
        const canvas = await graphCanvasBounds(page);
        const center = graphCenter(canvas);
        await page.evaluate(() => {
            document.addEventListener('contextmenu', event => {
                document.getElementById('canvas').dataset.contextMenuPrevented = String(event.defaultPrevented);
            }, { once: true });
        });
        await openContext(empty);
        assert.equal(await page.locator('#canvas').getAttribute('data-context-menu-prevented'), 'true');
        await contextItem(empty, 'save');
        assert.equal(preview.actions.length, 1, 'A clean graph sends no save request.');
        await page.keyboard.press('Escape');
        await settleCanvas(page);

        const pan = { x: 105, y: 40 };
        await page.mouse.move(empty.x, empty.y);
        await page.mouse.down();
        await settleCanvas(page);
        await page.mouse.move(empty.x + pan.x, empty.y + pan.y);
        await settleCanvas(page);
        await page.mouse.up();
        const anchor = { x: 550, y: 300 };
        const scale = 1.25;
        await page.mouse.move(anchor.x, anchor.y);
        await page.mouse.wheel(0, -75);
        await settleCanvas(page);

        await openContext(empty);
        await contextItem(empty, 'add');
        await chooseBlackHole(page);
        await nameNode(page, 'new node');
        await submitNodeSettings(page);
        await status(page, /2 nodes\. Selected new node\. Type BlackHole\./);

        const seedCenter = {
            x: anchor.x + (canvas.left + pan.x + seed['panel-settings'].x + 74 - anchor.x) * scale,
            y: anchor.y + (canvas.top + pan.y + seed['panel-settings'].y + 29 - anchor.y) * scale,
        };
        await click(page, seedCenter.x, seedCenter.y);
        await status(page, /Selected seed\./);
        await openContext(center);
        await contextItem(center, 'edit');
        await status(page, /Selected new node\. Type BlackHole\. Edit node\./);
        await nameNode(page, 'centered');
        await submitNodeSettings(page);
        await status(page, /Selected centered\. Type BlackHole\./);

        await openContext(empty);
        await contextItem(empty, 'save');
        const saved = await preview.action(1);
        const position = saved.request.config.nodes[1]['panel-settings'];
        assertNodePosition(position, {
            x: (center.x - anchor.x) / scale + anchor.x - canvas.left - pan.x - 74,
            y: (center.y - anchor.y) / scale + anchor.y - canvas.top - pan.y - 29,
        });
        const savedConfig = { ...config, nodes: [seed, { name: 'centered', type: 'BlackHole', settings: {},
            'panel-settings': position }] };
        assertRequest(saved.request, { action: 'save_core_config', id: 17, revision: 'loaded', config: savedConfig });
        saved.reply({ result: { config: savedConfig, revision: 'saved', editable: true } });
        await page.waitForFunction(() => !document.getElementById('canvas').ariaLabel.includes('Unsaved changes'));

        await openContext(empty);
        await contextItem(empty, 'fit');
        const fittedSeed = { x: canvas.left + 24 + 74, y: canvas.top + 24 + 29 };
        await click(page, fittedSeed.x, fittedSeed.y);
        await status(page, /Selected seed\./);
        const fittedNode = {
            x: fittedSeed.x + position.x - seed['panel-settings'].x,
            y: fittedSeed.y + position.y - seed['panel-settings'].y,
        };
        await openContext(fittedNode);
        await contextItem(fittedNode, 'remove');
        await status(page, /Selected centered\. Type BlackHole\. Delete node\./);
        await confirmDialog(page, activate, 460);
        await status(page, /1 node\. Unsaved changes\./);
        assert.equal(preview.actions.length, 2, 'Fit and Delete send no request.');
    } finally {
        await page.close();
    }
});

test('centers a new node in the visible compact graph after the draft status appears', async () => {
    const viewport = { ...portrait, width: 320 };
    const page = await workspace.browser.newPage({ viewport });
    const data = fixture('stopped');
    const config = { name: 'Compact graph', nodes: [] };
    data.server.core.configs = [{ id: 18, name: config.name, enabled: false, active: false }];
    const preview = await mockPreview(page, data);
    const graphBounds = () => graphCanvasBounds(page, viewport.width / 2, 320, 480);
    try {
        await page.goto(workspace.url);
        await page.locator('#menu').focus();
        await page.keyboard.press('Enter');
        await page.getByRole('link', { name: config.name, exact: true }).focus();
        await page.keyboard.press('Enter');
        const loaded = await preview.action(0);
        assertRequest(loaded.request, { action: 'get_core_config', id: 18 });
        loaded.reply({ result: { config, revision: 'loaded', editable: true } });
        await status(page, /Wave Config Compact graph\. Nodes tab\. Nodes\. 0 nodes\./);
        await page.keyboard.press('Escape');
        await settleCanvas(page);

        await page.mouse.click(100, 472 + donationSlotHeight, { button: 'right', delay: 40 });
        await settleCanvas(page);
        await click(page, 132, 490 + donationSlotHeight);
        await libraryFrame(page);
        const library = await nodeWindowBounds(page);
        await chooseCompactSpeedTestServer(page);
        const form = await nodeWindowBounds(page);
        assert.deepEqual(form, library, 'The compact dialog stays in place after choosing a role.');
        await nameNode(page, 'Compact center');
        await backToNodeLibrary(page);
        await chooseCompactSpeedTestServer(page);
        await submitNodeSettings(page);
        await status(page, /Selected Compact center\. Type SpeedTestServer\. Unsaved changes\./);
        await settleCanvas(page);

        const { left: graphLeft, top, right, bottom } = await graphBounds();
        const center = graphCenter({ left: graphLeft, top, right, bottom });
        const [toolbarTop, toolbarBottom] = await graphToolbar(page, viewport.width - 20,
            285 + donationSlotHeight, 375 + donationSlotHeight);
        await click(page, graphLeft + 25, (toolbarTop + toolbarBottom) / 2);
        const saved = await preview.action(1);
        const position = saved.request.config.nodes[0]['panel-settings'];
        assertNodePosition(position, { x: center.x - graphLeft - 74, y: center.y - top - 29 });
        assertRequest(saved.request, { action: 'save_core_config', id: 18, revision: 'loaded', config: {
            ...config, nodes: [{ name: 'Compact center', type: 'SpeedTestServer', settings: {}, 'panel-settings': position }],
        } });
    } finally {
        await page.close();
    }
});

async function openRouterFields(page, settings) {
    const data = fixture('stopped');
    const config = { name: 'Routing fixture', nodes: [
        { name: 'router', type: 'Router', settings, 'panel-settings': { x: 28, y: 42 } },
        { name: 'sink', type: 'BlackHole', 'panel-settings': { x: 260, y: 42 } },
    ] };
    data.server.core.configs = [{ id: 8, name: config.name, enabled: false, active: false }];
    const preview = await mockPreview(page, data);
    await page.goto(workspace.url);
    await page.getByRole('link', { name: config.name, exact: true }).focus();
    await page.keyboard.press('Enter');
    const loaded = await preview.action(0);
    loaded.reply({ result: { config, revision: 'routing', editable: true } });
    await status(page, /Routing fixture\. Nodes tab\. Nodes\. 2 nodes\./);
    await page.mouse.dblclick(270, (await graphCanvasTop(page)) + 70, { delay: 40 });
    await status(page, /Editing type Router\. Fields view\./);
    return { top: (await dialogFrame(page)).top, preview, config };
}

test('edits individual sniffing modes and retains explicit empty and unset list values', async () => {
    const page = await workspace.browser.newPage({ viewport: desktop, permissions: ['clipboard-read', 'clipboard-write'] });
    try {
        const { top, preview, config } = await openRouterFields(page, { sniffing: ['http', 'tls', 'quic'], other: 'keep' });
        const [, sniffing] = await verticalRuns(page, 800, top + 125, top + 220, [43, 39, 48], 24);
        assert.ok(sniffing, 'Expected the Sniffing modes group below Routing rules.');
        await click(page, 505, (sniffing[0] + sniffing[1]) / 2);
        const rows = () => verticalRuns(page, 800, top + 155, top + 475, [13, 11, 14], 18);
        const remove = async index => {
            const row = (await rows())[index];
            assert.ok(row, 'Expected a sniffing-mode row with an adjacent remove control.');
            const y = (row[0] + row[1]) / 2;
            const [input] = await horizontalRuns(page, Math.floor(y), 800, 1045, [13, 11, 14], 50);
            assert.ok(input, 'Expected the sniffing-mode input to the left of the remove control.');
            const removeX = input[1] + 20;
            await page.mouse.move(removeX, y);
            await status(page, new RegExp(`Remove entry ${index + 1} from Sniffing modes`));
            await click(page, removeX, y);
        };
        await remove(1);
        const [, last] = await rows();
        await click(page, 545, last[1] + 20); // Add an entry and type directly into it.
        await page.locator('#wave-text-input').waitFor({ state: 'visible', timeout });
        await page.keyboard.insertText('http3');
        await settleCanvas(page);
        assert.deepEqual(await readNodeSettings(page), { sniffing: ['http', 'quic', 'http3'], other: 'keep' });

        await nodeSettingsTab(page, 'Fields');
        for (let i = 0; i < 3; i++) {
            await remove(0);
        }
        assert.deepEqual(await readNodeSettings(page), { sniffing: [], other: 'keep' });
        await nodeSettingsTab(page, 'Fields');
        const options = sniffing[1] + 30;
        await click(page, 980, options);
        await click(page, 1010, options + 18); // Unset field
        assert.deepEqual(await readNodeSettings(page), { other: 'keep' });
        await nodeSettingsTab(page, 'Fields');
        await click(page, 980, options);
        await click(page, 1010, options + 18); // Set empty list
        await submitNodeSettings(page);
        await status(page, /Selected router\. Type Router\..*Unsaved changes\./);
        await saveGraphChanges(page);
        const saved = await preview.action(1);
        assertRequest(saved.request, { action: 'save_core_config', id: 8, revision: 'routing', config: {
            ...config, nodes: [{ ...config.nodes[0], settings: { sniffing: [], other: 'keep' } }, config.nodes[1]],
        } });
    } finally {
        await page.close();
    }
});

test('keeps an invalid routing rule draft with its entry when an earlier rule is removed', async () => {
    const page = await workspace.browser.newPage({ viewport: desktop });
    const first = { target: 'sink', 'source-port': 443 };
    const second = { target: 'sink', 'source-port': 80, imported: 'keep' };
    try {
        const { top, preview, config } = await openRouterFields(page, { rules: [first, second] });
        const [routingRules] = await verticalRuns(page, 800, top + 125, top + 205, [43, 39, 48], 24);
        assert.ok(routingRules, 'Expected a routing rules header.');
        await click(page, 505, (routingRules[0] + routingRules[1]) / 2);
        const firstHeader = routingRules[1] + 29;
        await click(page, 530, firstHeader); // Collapse the first entry.
        await click(page, 530, firstHeader + 45); // Open the second entry.
        const sourcePort = async () => {
            const rows = await verticalRuns(page, 800, firstHeader + 38, top + 487, [13, 11, 14], 18);
            assert.ok(rows[2], 'Expected the rule target, source IPs, and source port controls.');
            return (rows[2][0] + rows[2][1]) / 2;
        };
        const secondPortError = /Editing type Router\..*Invalid setting rules\/1\/source-port\. Enter a valid value\./;
        const firstPortError = /Editing type Router\..*Invalid setting rules\/0\/source-port\. Enter a valid value\./;
        await replaceText(page, 800, await sourcePort(), 'invalid');
        await status(page, secondPortError);
        await submitNodeSettings(page);
        await status(page, secondPortError);
        const [rulesHeading] = await horizontalRuns(page, routingRules[0] + 2, 800, 1058, [43, 39, 48], 100);
        assert.ok(rulesHeading, 'Expected the right edge of the expanded Routing rules group.');
        await click(page, rulesHeading[1] - 28, firstHeader); // Remove the earlier rule.
        await status(page, firstPortError);
        await submitNodeSettings(page);
        await status(page, firstPortError);
        await replaceText(page, 800, await sourcePort(), '8443');
        await status(page, /Editing type Router\. Fields view\.(?!.*Invalid setting)/);
        await submitNodeSettings(page);
        await status(page, /Selected router\. Type Router\..*Unsaved changes\./);
        await saveGraphChanges(page);
        const saved = await preview.action(1);
        assertRequest(saved.request, { action: 'save_core_config', id: 8, revision: 'routing', config: {
            ...config, nodes: [{ ...config.nodes[0], settings: { rules: [{ ...second, 'source-port': 8443 }] } },
                config.nodes[1]],
        } });
    } finally {
        await page.close();
    }
});

test('switches an existing node to clean settings and preserves its original on cancel', async () => {
    const page = await workspace.browser.newPage({ viewport: desktop, permissions: ['clipboard-read', 'clipboard-write'] });
    const data = fixture('stopped');
    const position = { x: 28, y: 42 };
    const listener = {
        name: 'edge', type: 'UdpListener', next: 'sink',
        settings: { address: '127.0.0.1', port: 8080, 'imported-extra': true },
        'panel-settings': { ...position, 'custom-json': true },
    };
    const sink = { name: 'sink', type: 'BlackHole', 'panel-settings': { x: 290, y: 42 } };
    const config = { name: 'Type switch', nodes: [listener, sink] };
    data.server.core.configs = [{ id: 8, name: config.name, enabled: false, active: false }];
    const preview = await mockPreview(page, data);
    const openListener = async () => {
        await page.mouse.dblclick(270, (await graphCanvasTop(page)) + 70, { delay: 40 });
        await status(page, /Edit node\. Editing type UdpListener\. Custom JSON enabled\. Settings JSON view\./);
    };
    try {
        await page.goto(workspace.url);
        await page.getByRole('link', { name: config.name, exact: true }).focus();
        await page.keyboard.press('Enter');
        const loaded = await preview.action(0);
        loaded.reply({ result: { config, revision: 'original', editable: true } });
        await status(page, /Type switch\. Nodes tab\. Nodes\. 2 nodes\./);

        await openListener();
        await nameNode(page, 'pending rename');
        const pending = { ...listener.settings, port: 9000 };
        await replaceNodeJson(page, JSON.stringify(pending));
        await backToNodeLibrary(page);
        await returnToNodeSettings(page);
        await status(page, /Editing type UdpListener\. Custom JSON enabled\. Settings JSON view\./);
        assert.deepEqual(await readNodeSettings(page), pending, 'Back to settings preserves the pending edit.');
        await backToNodeLibrary(page);
        await cancelNodeDialog(page);
        await status(page, /Selected edge\. Type UdpListener\. Next sink\./);
        await saveGraphChanges(page);
        assert.equal(preview.actions.length, 1, 'Cancel from the edit library leaves the graph clean.');

        await openListener();
        assert.deepEqual(await readNodeSettings(page), listener.settings);
        await replaceNodeJson(page, '{}');
        await backToNodeLibrary(page);
        await chooseTcpEndpoint(page, 'Listener');
        await status(page, /Editing type TcpListener\. Fields view\./);
        assert.deepEqual(await readNodeSettings(page), {});
        for (let i = 0; i < 3; i++) {
            await page.keyboard.press('Control+z');
        }
        assert.deepEqual(await readNodeSettings(page), {}, 'Undo cannot restore the other type’s JSON.');
        await cancelNodeDialog(page);
        await saveGraphChanges(page);
        assert.equal(preview.actions.length, 1, 'Cancel keeps the saved listener and the graph clean.');

        await openListener();
        assert.deepEqual(await readNodeSettings(page), listener.settings);
        await replaceNodeJson(page, '{');
        await backToNodeLibrary(page);
        await chooseTcpEndpoint(page, 'Listener');
        await submitNodeSettings(page);
        await status(page, /address is required\./);
        const { top, bottom } = await dialogFrame(page, 0);
        const [address, port] = await verticalRuns(page, 820, top + 125, bottom - 50, [13, 11, 14], 18);
        await replaceText(page, 820, (address[0] + address[1]) / 2, '127.0.0.2');
        await replaceText(page, 820, (port[0] + port[1]) / 2, '8443');
        await submitNodeSettings(page);
        await status(page, /Selected edge\. Type TcpListener\. Next sink\. Unsaved changes\./);
        await saveGraphChanges(page);
        const saved = await preview.action(1);
        assertRequest(saved.request, { action: 'save_core_config', id: 8, revision: 'original', config: {
            ...config, nodes: [
                { name: 'edge', type: 'TcpListener', next: 'sink', settings: { address: '127.0.0.2', port: 8443 },
                    'panel-settings': position }, sink,
            ],
        } });
    } finally {
        await page.close();
    }
});

test('opens legacy non-object node settings in JSON and saves the repaired object', async () => {
    const page = await workspace.browser.newPage({ viewport: desktop });
    const data = fixture('stopped');
    const listener = { name: 'legacy', type: 'TcpListener', settings: [], 'panel-settings': { x: 28, y: 42 } };
    const config = { name: 'Legacy listener', nodes: [listener] };
    data.server.core.configs = [{ id: 8, name: config.name, enabled: false, active: false }];
    const preview = await mockPreview(page, data);
    try {
        await page.goto(workspace.url);
        await page.getByRole('link', { name: config.name, exact: true }).focus();
        await page.keyboard.press('Enter');
        const loaded = await preview.action(0);
        loaded.reply({ result: { config, revision: 'legacy', editable: true } });
        await status(page, /Legacy listener\. Nodes tab\. Nodes\. 1 node\./);
        await click(page, 270, (await graphCanvasTop(page)) + 70);
        await graphMenuItem(page, 'nodes', 1);
        await status(page, /Edit node\. Editing type TcpListener\. Settings JSON view\..*Node settings must be a JSON object\./);
        await nodeSettingsTab(page, 'Fields');
        await submitNodeSettings(page);
        await status(page, /Edit node\. Editing type TcpListener\. Fields view\..*Node settings must be a JSON object\./);
        await nodeSettingsTab(page, 'Settings JSON');

        const settings = { address: '127.0.0.1', port: 2046 };
        await replaceNodeJson(page, JSON.stringify(settings));
        await status(page, /Editing type TcpListener\. Custom JSON enabled\. Settings JSON view\.(?!.*Node settings must)/);
        await submitNodeSettings(page);
        await status(page, /Selected legacy\. Type TcpListener\. Unsaved changes\./);
        await saveGraphChanges(page);
        const saved = await preview.action(1);
        assertRequest(saved.request, { action: 'save_core_config', id: 8, revision: 'legacy', config: {
            ...config, nodes: [{ ...listener, settings, 'panel-settings': { ...listener['panel-settings'], 'custom-json': true } }],
        } });
    } finally {
        await page.close();
    }
});

async function openFixtureNodeSettings(page, type, settings, schematic, view = "Fields") {
    const data = fixture('stopped');
    const config = { name: 'Node settings fixture', nodes: [
        { name: 'connector', type, settings, 'panel-settings': { x: 28, y: 42 } },
    ] };
    data.server.core.version = schematic.version;
    data.server.core.available_versions = [schematic.version];
    data.server.core.configs = [{ id: 8, name: config.name, enabled: false, active: false }];
    const preview = await mockPreview(page, data, undefined, schematic);
    await page.goto(workspace.url);
    await page.getByRole('link', { name: config.name, exact: true }).focus();
    await page.keyboard.press('Enter');
    const loaded = await preview.action(0);
    loaded.reply({ result: { config, revision: 'connector', editable: true } });
    await status(page, /Node settings fixture\. Nodes tab\. Nodes\. 1 node\./);
    await page.mouse.dblclick(270, (await graphCanvasTop(page)) + 70, { delay: 40 });
    await status(page, new RegExp('Editing type ' + type + '\\. ' + view + ' view\\.'));
    return { preview, config };
}

test('groups SpeedLimit option aliases without rewriting imported settings', async () => {
    const page = await workspace.browser.newPage({ viewport: coreDesktop, permissions: ['clipboard-read', 'clipboard-write'] });
    try {
        const schematic = structuredClone(workspace.waterwallSchematic);
        // Existing cached 1.6.0 schematics inherit the reviewed alias presentation metadata.
        delete schematic.nodes.SpeedLimit.fields.find(field => field.key === 'limit-mode').choice_aliases;
        const original = { 'limit-mode': 'per-line', 'work-mode': 'pause', 'bytes-per-sec': 1024 };
        const { preview, config } = await openFixtureNodeSettings(page, 'SpeedLimit', original, schematic);
        const inputs = async () => {
            const { top, bottom } = await dialogFrame(page, 0);
            return verticalRuns(page, 820, top + 125, bottom - 50, [13, 11, 14], 18);
        };
        let [scope, , rateInput] = await inputs();
        const [left, right] = (await horizontalRuns(page, rateInput[0] + 5, 400, 1100, [13, 11, 14], 100))
            .find(([start, end]) => start <= 820 && end > 820);
        await page.mouse.move(right - 10, (scope[0] + scope[1]) / 2);
        await status(page, /Aliases: per-line/);
        assert.deepEqual(await readNodeSettings(page), original, 'Inspecting alias help leaves the imported spelling intact.');
        await nodeSettingsTab(page, 'Fields');

        [scope] = await inputs();
        await click(page, 820, (scope[0] + scope[1]) / 2);
        await page.mouse.move(right - 44, scope[1] + 64);
        await status(page, /Aliases: all-lines/);
        await click(page, right - 44, scope[1] + 64);
        await page.mouse.move(8, 8);
        await status(page, /Aliases: all-lines/);
        await page.keyboard.press('Escape');
        await page.keyboard.press('Escape');
        assert.deepEqual(await readNodeSettings(page), original, 'Clicking another option’s help does not select it.');
        await nodeSettingsTab(page, 'Fields');

        const chooseScope = async offset => {
            [scope] = await inputs();
            await click(page, 820, (scope[0] + scope[1]) / 2);
            await click(page, left + 20, scope[1] + offset);
        };
        await chooseScope(42); // Unset, per-connection.
        assert.deepEqual(await readNodeSettings(page), original, 'Selecting the current meaning does not rewrite an alias.');
        await nodeSettingsTab(page, 'Fields');
        const [, , rate] = await inputs();
        await replaceText(page, 820, (rate[0] + rate[1]) / 2, '2048');
        assert.deepEqual(await readNodeSettings(page), { ...original, 'bytes-per-sec': 2048 },
            'Editing a different field preserves the exact imported alias.');
        await nodeSettingsTab(page, 'Fields');

        await chooseScope(64); // all-connections, with per-line omitted from the menu.
        assert.equal((await readNodeSettings(page))['limit-mode'], 'all-connections');
        await nodeSettingsTab(page, 'Fields');
        await chooseScope(87); // per-worker, with all-lines also omitted.
        assert.equal((await readNodeSettings(page))['limit-mode'], 'per-worker');
        await nodeSettingsTab(page, 'Fields');
        await chooseScope(42);
        const changed = { ...original, 'limit-mode': 'per-connection', 'bytes-per-sec': 2048 };
        assert.deepEqual(await readNodeSettings(page), changed, 'Changing meaning writes only the canonical option.');
        await submitNodeSettings(page);
        await status(page, /Selected connector\. Type SpeedLimit\. Unsaved changes\./);
        await saveGraphChanges(page);
        const save = await preview.action(1);
        assertRequest(save.request, { action: 'save_core_config', id: 8, revision: 'connector', config: {
            ...config, nodes: [{ ...config.nodes[0], settings: changed }],
        } });
    } finally {
        await page.close();
    }
});

test('groups aliases in nested choices and text and port shortcuts', async () => {
    const page = await workspace.browser.newPage({ viewport: coreDesktop, permissions: ['clipboard-read', 'clipboard-write'] });
    try {
        const schematic = structuredClone(workspace.waterwallSchematic);
        schematic.nodes.BlackHole.fields = [{
            key: 'profile', kind: 'object', label: 'Alias fixture', children: [
                { key: 'mode', kind: 'choice', label: 'Mode', choices: ['passive', 'drop', 'active', 'close'],
                    choice_aliases: { passive: ['drop'], active: ['close'] }, case_insensitive: true, default: 'DROP' },
                { key: 'address', kind: 'text', label: 'Address', choices: ['original', 'original-alias', 'other'],
                    choice_aliases: { original: ['original-alias'] } },
                { key: 'port', kind: 'port', label: 'Port', choices: ['random', 'RANDOM', 'old-port'],
                    legacy_choices: ['old-port'],
                    choice_aliases: { random: ['RANDOM'] }, default: 'RANDOM', minimum: 0, maximum: 65535 },
                { key: 'count', kind: 'integer', label: 'Count' },
            ],
        }];
        const original = { profile: { mode: 'dRoP', address: 'original-alias', port: 'RANDOM', count: 3 } };
        const { preview, config } = await openFixtureNodeSettings(page, 'BlackHole', original, schematic);
        const { top, bottom } = await dialogFrame(page, 0);
        const [group] = await verticalRuns(page, 820, top + 125, bottom - 50, [43, 39, 48], 24);
        assert.ok(group, 'Expected the nested settings group.');
        await click(page, 820, (group[0] + group[1]) / 2);
        const inputs = () => verticalRuns(page, 820, top + 125, bottom - 50, [13, 11, 14], 18);
        const shortcuts = async (input, following, count) => {
            // Sample above the typed text so quotes don't split the input's background.
            const [left, right] = (await horizontalRuns(page, input[0] + 2, 400, 1100, [13, 11, 14], 100))
                .find(([start, end]) => start <= 820 && end > 820);
            const [row] = await verticalRuns(page, left + 6, input[1], following[0], [69, 64, 79], 5);
            assert.ok(row, 'Expected canonical shortcut buttons below the input.');
            const buttons = await horizontalRuns(page, row[0], left, right, [69, 64, 79], 25);
            assert.equal(buttons.length, count, 'Aliases do not create extra shortcut buttons.');
            return buttons.map(([start, end]) => ({ x: (start + end) / 2, y: (row[0] + row[1]) / 2 }));
        };
        let [mode, address, port, count] = await inputs();
        const [left, right] = (await horizontalRuns(page, address[0] + 5, 400, 1100, [13, 11, 14], 100))
            .find(([start, end]) => start <= 820 && end > 820);
        await page.mouse.move(right - 10, (mode[0] + mode[1]) / 2);
        await status(page, /Aliases: drop/);
        await page.mouse.move(8, 8);
        await settleCanvas(page);
        const textButtons = await shortcuts(address, port, 2);
        await click(page, textButtons[0].x, textButtons[0].y);
        const [portButton] = await shortcuts(port, count, 1);
        await click(page, portButton.x, portButton.y);
        await replaceText(page, 820, (count[0] + count[1]) / 2, '4');
        const retained = { profile: { ...original.profile, count: 4 } };
        assert.deepEqual(await readNodeSettings(page), retained,
            'Nested edits and the selected shortcuts preserve case variants and aliases.');
        await nodeSettingsTab(page, 'Fields');

        [mode, address, port, count] = await inputs();
        await replaceText(page, 820, (port[0] + port[1]) / 2, 'invalid-port');
        await status(page, /Invalid setting profile\/port\./);
        await replaceText(page, 820, (port[0] + port[1]) / 2, '"old-port"');
        await status(page, /Invalid setting profile\/port\. Edit this compatibility value in Settings JSON\./);
        const [repairPort] = await shortcuts(port, count, 1);
        await click(page, repairPort.x, repairPort.y);
        await status(page, /Editing type BlackHole\. Fields view\.(?!.*Invalid setting)/);
        assert.deepEqual(await readNodeSettings(page), retained,
            'The selected shortcut clears invalid input without rewriting a saved alias.');
        await nodeSettingsTab(page, 'Fields');
        [mode, address, port, count] = await inputs();
        await click(page, 820, (mode[0] + mode[1]) / 2);
        const defaultHint = await horizontalRuns(page, mode[1] + 42, left + 60, left + 160, [171, 167, 186]);
        assert.ok(defaultHint.length, 'The canonical choice carries the default hint even when the default is an alias.');
        await click(page, left + 20, mode[1] + 19); // Unset keeps the default implicit.
        const omitted = { profile: { ...retained.profile } };
        delete omitted.profile.mode;
        assert.deepEqual(await readNodeSettings(page), omitted);
        await nodeSettingsTab(page, 'Fields');
        [mode, address, port, count] = await inputs();
        await click(page, 820, (mode[0] + mode[1]) / 2);
        await click(page, left + 20, mode[1] + 42); // Explicit canonical passive.
        const [, otherAddress] = await shortcuts(address, port, 2);
        await click(page, otherAddress.x, otherAddress.y);
        await replaceText(page, 820, (port[0] + port[1]) / 2, '443');
        const [randomPort] = await shortcuts(port, count, 1);
        await click(page, randomPort.x, randomPort.y);
        const changed = { profile: { mode: 'passive', address: 'other', port: 'random', count: 4 } };
        assert.deepEqual(await readNodeSettings(page), changed);
        await submitNodeSettings(page);
        await status(page, /Selected connector\. Type BlackHole\. Unsaved changes\./);
        await saveGraphChanges(page);
        const save = await preview.action(1);
        assertRequest(save.request, { action: 'save_core_config', id: 8, revision: 'connector', config: {
            ...config, nodes: [{ ...config.nodes[0], settings: changed }],
        } });
    } finally {
        await page.close();
    }
});

async function addressShortcutButtons(page, input, nextInput) {
    // Locate the small shortcut row between this input and the following port input.
    const [left, right] = (await horizontalRuns(page, input[0] + 5, 310, 1160, [13, 11, 14], 100))
        .find(([start, end]) => start <= 820 && end > 820);
    const [row] = await verticalRuns(page, left + 6, input[1], nextInput[0], [69, 64, 79], 5);
    assert.ok(row, 'Expected text shortcut buttons directly below the address input.');
    const y = row[0] + 2;
    const buttons = await horizontalRuns(page, y, left, right, [69, 64, 79], 35);
    assert.equal(buttons.length, 2, 'Expected separate source and destination context address buttons.');
    return buttons.map(([start, end]) => ({ x: (start + end) / 2, y: (row[0] + row[1]) / 2 }));
}

for (const version of ['1.6.0', '1.6.2']) {
    for (const type of ['TcpConnector', 'UdpConnector']) {
        test('edits direct ' + type + ' destinations despite cached legacy metadata on ' + version, async () => {
            const page = await workspace.browser.newPage({ viewport: coreDesktop, permissions: ['clipboard-read', 'clipboard-write'] });
            const schematic = version === '1.6.0' ? structuredClone(workspace.waterwallSchematic)
                : JSON.parse(await readFile(require('node:path').join(__dirname, '../../backend/schematics/waterwall-1.6.2.json'), 'utf8'),
                    (_key, value, context) => Number.isInteger(value) && !Number.isSafeInteger(value) && /^-?\d+$/.test(context.source)
                        ? BigInt(context.source) : value);
            for (const key of ['address', 'port']) {
                // Older cached schematics explicitly hid these essential endpoint controls.
                schematic.nodes[type].fields.find(field => field.key === key).legacy = true;
            }
            try {
                const original = { address: 'example.org', port: 443, interface: 'eth0',
                    'imported-extra': { keep: [1, true, 'unchanged'] } };
                const { preview, config } = await openFixtureNodeSettings(page, type, original, schematic);
                const { top, bottom } = await dialogFrame(page, 0);
                const [address, port] = await verticalRuns(page, 820, top + 125, bottom - 50, [13, 11, 14], 18);
                assert.ok(address && port, 'The direct destination address and port inputs are visible.');
                await addressShortcutButtons(page, address, port);
                await replaceText(page, 820, (address[0] + address[1]) / 2, '192.0.2.50');
                await replaceText(page, 820, (port[0] + port[1]) / 2, '8443');
                const changed = { ...original, address: '192.0.2.50', port: 8443 };
                assert.deepEqual(await readNodeSettings(page), changed,
                    'Direct edits preserve unrelated settings and do not create a weighted destination list.');
                await submitNodeSettings(page);
                await status(page, /Selected connector\. Type .*Unsaved changes\./);
                await saveGraphChanges(page);
                const save = await preview.action(1);
                assertRequest(save.request, { action: 'save_core_config', id: 8, revision: 'connector', config: {
                    ...config, nodes: [{ ...config.nodes[0], settings: changed }],
                } });
            } finally {
                await page.close();
            }
        });
    }

    test('inserts connector address shortcuts without restricting typed text on ' + version, async () => {
        const page = await workspace.browser.newPage({ viewport: desktop, permissions: ['clipboard-read', 'clipboard-write'] });
        const schematic = version === '1.6.0' ? structuredClone(workspace.waterwallSchematic)
            : JSON.parse(await readFile(require('node:path').join(__dirname, '../../backend/schematics/waterwall-1.6.2.json'), 'utf8'),
                (_key, value, context) => Number.isInteger(value) && !Number.isSafeInteger(value) && /^-?\d+$/.test(context.source)
                    ? BigInt(context.source) : value);
        const type = 'TcpUdpConnector';
        if (version === '1.6.0') {
            // Existing caches of the bundled release do not yet have text choices.
            delete schematic.nodes[type].fields.find(field => field.key === 'address').choices;
        }
        try {
            const original = { address: 'example.org', port: 443, 'imported-extra': true };
            const { preview, config } = await openFixtureNodeSettings(page, type, original, schematic);
            const inputs = async () => {
                const { top, bottom } = await dialogFrame(page, 0);
                return verticalRuns(page, 820, top + 125, bottom - 50, [13, 11, 14], 18);
            };
            const choose = async index => {
                const [address, port] = await inputs();
                const buttons = await addressShortcutButtons(page, address, port);
                await click(page, buttons[index].x, buttons[index].y);
            };
            await choose(0);
            assert.deepEqual(await readNodeSettings(page), { ...original, address: 'src_context->address' });
            await nodeSettingsTab(page, 'Fields');
            await choose(1);
            assert.deepEqual(await readNodeSettings(page), { ...original, address: 'dest_context->address' });
            await nodeSettingsTab(page, 'Fields');
            const [address] = await inputs();
            await replaceText(page, 820, (address[0] + address[1]) / 2, '192.0.2.50');
            assert.deepEqual(await readNodeSettings(page), { ...original, address: '192.0.2.50' });
            await nodeSettingsTab(page, 'Fields');
            await choose(1);
            await submitNodeSettings(page);
            await status(page, /Selected connector\. Type .*Unsaved changes\./);
            await saveGraphChanges(page);
            const save = await preview.action(1);
            assertRequest(save.request, { action: 'save_core_config', id: 8, revision: 'connector', config: {
                ...config, nodes: [{ ...config.nodes[0], settings: { ...original, address: 'dest_context->address' } }],
            } });
        } finally {
            await page.close();
        }
    });
}

test('keeps listener endpoint fields editable despite cached legacy metadata', async () => {
    const page = await workspace.browser.newPage({ viewport: coreDesktop, permissions: ['clipboard-read', 'clipboard-write'] });
    try {
        const schematic = JSON.parse(await readFile(require('node:path').join(__dirname, '../../backend/schematics/waterwall-1.6.2.json'), 'utf8'),
            (_key, value, context) => Number.isInteger(value) && !Number.isSafeInteger(value) && /^-?\d+$/.test(context.source)
                ? BigInt(context.source) : value);
        for (const key of ['address', 'port', 'port-range']) {
            schematic.nodes.TcpListener.fields.find(field => field.key === key).legacy = true;
        }
        const original = { address: '127.0.0.1', port: 8080, interface: 'lo', 'imported-extra': { keep: true } };
        const { preview, config } = await openFixtureNodeSettings(page, 'TcpListener', original, schematic);
        const { top, bottom } = await dialogFrame(page, 0);
        const [address, port, range] = await verticalRuns(page, 820, top + 125, bottom - 50, [13, 11, 14], 18);
        assert.ok(address && port && range, 'The listener address, port and port range inputs are visible.');
        await replaceText(page, 820, (address[0] + address[1]) / 2, '0.0.0.0');
        await replaceText(page, 820, (port[0] + port[1]) / 2, '[8080, 8443]');
        assert.deepEqual(await readNodeSettings(page), { ...original, address: '0.0.0.0', port: [8080, 8443] });
        await nodeSettingsTab(page, 'Fields');
        await replaceText(page, 820, (port[0] + port[1]) / 2, '');
        await replaceText(page, 820, (range[0] + range[1]) / 2, '[9000, 9002]');
        const changed = { ...original, address: '0.0.0.0', 'port-range': [9000, 9002] };
        delete changed.port;
        assert.deepEqual(await readNodeSettings(page), changed);
        await submitNodeSettings(page);
        await status(page, /Selected connector\. Type TcpListener\. Unsaved changes\./);
        await saveGraphChanges(page);
        const save = await preview.action(1);
        assertRequest(save.request, { action: 'save_core_config', id: 8, revision: 'connector', config: {
            ...config, nodes: [{ ...config.nodes[0], settings: changed }],
        } });
    } finally {
        await page.close();
    }
});

test('inserts address shortcuts inside a weighted destination without changing other fields', async () => {
    const page = await workspace.browser.newPage({ viewport: coreDesktop, permissions: ['clipboard-read', 'clipboard-write'] });
    try {
        const original = {
            addresses: [{ address: 'example.org', port: 443, weight: 2 }],
            'imported-extra': true,
        };
        const schematic = structuredClone(workspace.waterwallSchematic);
        const destinations = schematic.nodes.UdpConnector.fields.find(field => field.key === 'addresses');
        for (const key of ['address', 'port']) {
            destinations.children.find(field => field.key === key).legacy = true;
        }
        const { preview, config } = await openFixtureNodeSettings(page, 'UdpConnector', original, schematic);
        const { top, bottom } = await dialogFrame(page, 0);
        const [weighted] = await verticalRuns(page, 820, top + 125, bottom - 50, [43, 39, 48], 24);
        assert.ok(weighted, 'Expected Weighted destinations below the direct endpoint fields.');
        await click(page, 820, (weighted[0] + weighted[1]) / 2);
        const [address, nestedPort] = await verticalRuns(page, 820, weighted[1], bottom - 50, [13, 11, 14], 18);
        assert.ok(nestedPort, 'Expected the weighted destination address and port inputs.');
        const buttons = await addressShortcutButtons(page, address, nestedPort);
        await click(page, buttons[1].x, buttons[1].y);
        const changed = { ...original, addresses: [{ ...original.addresses[0], address: 'dest_context->address' }] };
        assert.deepEqual(await readNodeSettings(page), changed);
        await submitNodeSettings(page);
        await status(page, /Selected connector\. Type UdpConnector\. Unsaved changes\./);
        await saveGraphChanges(page);
        const save = await preview.action(1);
        assertRequest(save.request, { action: 'save_core_config', id: 8, revision: 'connector', config: {
            ...config, nodes: [{ ...config.nodes[0], settings: changed }],
        } });
    } finally {
        await page.close();
    }
});

test('excludes a legacy node from the picker and permits only JSON settings edits', async () => {
    const page = await workspace.browser.newPage({ viewport: desktop, permissions: ['clipboard-read', 'clipboard-write'] });
    try {
        // Older bundled schematics must get the same presentation policy.
        const schematic = structuredClone(workspace.waterwallSchematic);
        delete schematic.nodes.UdpStatelessSocket.legacy;
        const original = { 'listen-address': '127.0.0.1', 'listen-port': 8443, verbose: false };
        const { preview, config } = await openFixtureNodeSettings(page, 'UdpStatelessSocket', original, schematic, 'Settings JSON');
        await status(page, /This legacy node is editable only through Settings JSON/);
        const { top } = await dialogFrame(page, 0);
        // The first and only tab must remain JSON; the legacy Fields tab is not available.
        await click(page, 493, top + 97);
        await status(page, /Editing type UdpStatelessSocket\. Settings JSON view\./);
        assert.deepEqual(await readNodeSettings(page), original);
        await backToNodeLibrary(page);
        const library = await libraryFrame(page);
        await replaceText(page, 833, library.top + 48, 'UdpStatelessSocket');
        await status(page, /Search results\. 0 types\./);
        await returnToNodeSettings(page);
        await status(page, /This legacy node is editable only through Settings JSON/);
        const changed = { ...original, 'listen-port': 9443 };
        await replaceNodeJson(page, JSON.stringify(changed));
        await submitNodeSettings(page);
        await status(page, /Selected connector\. Type UdpStatelessSocket\. Unsaved changes\./);
        await saveGraphChanges(page);
        const save = await preview.action(1);
        assertRequest(save.request, { action: 'save_core_config', id: 8, revision: 'connector', config: {
            ...config, nodes: [{ ...config.nodes[0], settings: changed,
                'panel-settings': { ...config.nodes[0]['panel-settings'], 'custom-json': true } }],
        } });
    } finally {
        await page.close();
    }
});

test('hides IpOverrider legacy fields while preserving their values during guided edits', async () => {
    const page = await workspace.browser.newPage({ viewport: coreDesktop, permissions: ['clipboard-read', 'clipboard-write'] });
    try {
        const schematic = structuredClone(workspace.waterwallSchematic);
        const fields = schematic.nodes.IpOverrider.fields;
        for (const field of fields) delete field.legacy; // Exercise old-cache metadata fallback.
        const original = { direction: 'up', mode: 'source-ip', ipv4: '192.0.2.10', chance: 100, only120: false };
        const { preview, config } = await openFixtureNodeSettings(page, 'IpOverrider', original, schematic);
        const { top, bottom } = await dialogFrame(page, 0);
        const inputs = await verticalRuns(page, 820, top + 125, bottom - 50, [13, 11, 14], 18);
        assert.equal(inputs.length, 2, 'Only the current Chance and Preserve final eight IPv6 bits inputs remain; up/down are collapsed.');
        const [chance] = inputs;
        await replaceText(page, 820, (chance[0] + chance[1]) / 2, '75');
        const changed = { ...original, chance: 75 };
        assert.deepEqual(await readNodeSettings(page), changed);
        await submitNodeSettings(page);
        await status(page, /Selected connector\. Type IpOverrider\. Unsaved changes\./);
        await saveGraphChanges(page);
        const save = await preview.action(1);
        assertRequest(save.request, { action: 'save_core_config', id: 8, revision: 'connector', config: {
            ...config, nodes: [{ ...config.nodes[0], settings: changed }],
        } });
    } finally {
        await page.close();
    }
});

test('marks defaults from an older 1.6.0 schematic and preserves imported node settings', async () => {
    const page = await workspace.browser.newPage({ viewport: desktop, permissions: ['clipboard-read', 'clipboard-write'] });
    const data = fixture('stopped');
    const config = { name: 'Resolver fixture', nodes: [] };
    const resolver = {
        name: 'resolver', type: 'DomainResolver', next: 'sink',
        settings: {
            mode: 'chain', strategy: 'prefer-ipv4', servers: ['192.0.2.53'], 'dns-next': 'sink',
            'imported-extra': { values: [true, { marker: 'retained' }] },
        },
        'panel-settings': { x: 28, y: 42, 'imported-metadata': 7 },
        'pannel-settinsg': { marker: 'preserved as imported' },
    };
    const nodes = [
        resolver,
        { name: 'sink', type: 'BlackHole', settings: { mode: 'passive' } },
        { name: 'other', type: 'BlackHole', settings: { mode: 'active' } },
    ];
    data.server.core.configs = [{ id: 10, name: config.name, enabled: false, active: false }];
    const cachedSchematic = structuredClone(workspace.waterwallSchematic);
    const cachedFields = cachedSchematic.nodes.DomainResolver.fields;
    delete cachedFields.find(field => field.key === 'strategy').default;
    delete cachedFields.find(field => field.key === 'verbose').default;
    cachedFields.find(field => field.key === 'resolve').default = false;
    const preview = await mockPreview(page, data, undefined, cachedSchematic);
    const openResolver = async () => {
        await click(page, 270, (await graphCanvasTop(page)) + 70);
        await status(page, /Selected resolver\. Type DomainResolver\./);
        await graphMenuItem(page, 'nodes', 1);
        await status(page, /Edit node\./);
        return dialogFrame(page, 0);
    };
    try {
        await page.goto(workspace.url);
        await page.getByRole('link', { name: config.name, exact: true }).focus();
        await page.keyboard.press('Enter');
        const loaded = await preview.action(0);
        assertRequest(loaded.request, { action: 'get_core_config', id: 10 });
        loaded.reply({ result: { config, revision: 'before-form', editable: true } });
        await status(page, /Wave Config Resolver fixture\. Nodes tab\. Nodes\. 0 nodes\./);
        await openConfigJsonEditor(page);
        await pasteConfigJson(page, JSON.stringify(nodes));
        await status(page, /3 nodes\..*Unsaved changes\./);

        const { top, bottom } = await openResolver();
        const rows = await verticalRuns(page, 820, top + 125, bottom - 45, [13, 11, 14], 18);
        const [resolve, , strategy, , verbose] = rows;
        assert.ok(verbose, 'Expected the Verbose DNS logging dropdown.');
        await click(page, 855, (resolve[0] + resolve[1]) / 2);
        const resolveHint = await horizontalRuns(page, resolve[1] + 64, 535, 595, [171, 167, 186]);
        assert.ok(resolveHint.length, 'The active schematic default takes precedence over the bundled value.');
        await page.keyboard.press('Escape');
        const openStrategy = () => click(page, 855, (strategy[0] + strategy[1]) / 2);
        await openStrategy();
        await click(page, 555, strategy[1] + 19); // Default: core-settings.
        const omittedStrategy = { ...resolver.settings };
        delete omittedStrategy.strategy;
        assert.deepEqual(await readNodeSettings(page), omittedStrategy, 'The default row omits the setting.');
        await nodeSettingsTab(page, 'Fields');
        await openStrategy();
        const defaultHintY = strategy[1] + 42;
        const hint = await horizontalRuns(page, defaultHintY, 567, 627, [171, 167, 186]);
        assert.ok(hint.length, 'The explicit core-settings choice shows a muted default hint.');
        await click(page, 590, defaultHintY); // Click the hint within the explicit core-settings choice.
        const explicitStrategy = { ...resolver.settings, strategy: 'core-settings' };
        assert.deepEqual(await readNodeSettings(page), explicitStrategy, 'The explicit default value stays in JSON.');

        await nodeSettingsTab(page, 'Fields');
        await click(page, 855, (verbose[0] + verbose[1]) / 2);
        const disabledY = verbose[1] + 64;
        const disabledText = await horizontalRuns(page, disabledY, 478, 535, [234, 235, 255]);
        const [disabledHint] = await horizontalRuns(page, disabledY, 535, 595, [171, 167, 186]);
        assert.ok(disabledText.length, 'Disabled uses the normal text color.');
        assert.ok(disabledHint, 'Only the default hint after Disabled is muted.');
        await click(page, disabledHint[0], disabledY);
        const formSettings = { ...explicitStrategy, verbose: false };
        assert.deepEqual(await readNodeSettings(page), formSettings, 'Choosing Disabled writes false explicitly.');
        await submitNodeSettings(page);
        await page.waitForFunction(() => !document.getElementById('panel-controls').inert);

        const { top: customTop } = await openResolver();
        assert.deepEqual(await readNodeSettings(page), formSettings);
        const customSettings = { ...formSettings, strategy: 'only-ipv6', 'dns-next': 'other' };
        await replaceNodeJson(page, JSON.stringify(customSettings));
        await status(page, /Edit node\..*Custom JSON enabled\./);
        await nodeSettingsTab(page, 'Fields');
        const locked = await verticalRuns(page, 820, customTop + 125, bottom - 45, [19, 16, 20], 18);
        assert.ok(locked.length >= 4, 'Custom JSON disables the guided choices and named targets.');
        for (const [row, optionOffset] of [[locked[2], 109], [locked[3], 19]]) {
            await click(page, 855, (row[0] + row[1]) / 2);
            await click(page, 555, row[1] + optionOffset);
        }
        assert.deepEqual(await readNodeSettings(page), customSettings);
        const [, next] = await verticalRuns(page, 380, customTop + 90, bottom - 45, [13, 11, 14], 18);
        assert.ok(next, 'Next stays available on the JSON tab while Custom JSON is enabled.');
        await click(page, 380, (next[0] + next[1]) / 2);
        await click(page, 300, next[1] + 64); // None, sink, other.
        await submitNodeSettings(page);
        await page.waitForFunction(() => !document.getElementById('panel-controls').inert);

        await saveGraphChanges(page);
        const saved = await preview.action(1);
        assertRequest(saved.request, { action: 'save_core_config', id: 10, revision: 'before-form', config: {
            ...config,
            nodes: [
                {
                    ...resolver, next: 'other', settings: customSettings,
                    'panel-settings': { ...resolver['panel-settings'], 'custom-json': true },
                },
                { ...nodes[1], 'panel-settings': { x: 231, y: 26 } },
                { ...nodes[2], 'panel-settings': { x: 26, y: 114 } },
            ],
        } });
        saved.reply();
        const schematic = structuredClone(workspace.waterwallSchematic);
        const strategyField = schematic.nodes.DomainResolver.fields.find(field => field.key === 'strategy');
        strategyField.default = 'unsupported-fixture-choice';
        await preview.broadcast({ schematic });
        await expectLoggedOnce(page, 'Invalid WaterWall schematic. DomainResolver: Invalid default for node field strategy.');
    } finally {
        await page.close();
    }
});

test('saves name-only and complete top-level JSON edits without changing config identity', async () => {
    const page = await workspace.browser.newPage({ viewport: desktop, permissions: ['clipboard-read', 'clipboard-write'] });
    const data = fixture('stopped');
    const storage_id = 'cfg-' + 'a'.repeat(32);
    const config = { name: 'Old name', author: 'Original', 'config-version': 1,
        remove_me: 'obsolete', nodes: [{ name: 'sink', type: 'BlackHole', 'panel-settings': { x: 26, y: 26 } }] };
    const row = { id: 8, name: config.name, storage_id, enabled: false, active: false };
    data.server.core.configs = [row];
    const preview = await mockPreview(page, data);
    try {
        await page.goto(workspace.url);
        await page.getByRole('link', { name: config.name, exact: true }).focus();
        await page.keyboard.press('Enter');
        const loaded = await preview.action(0);
        loaded.reply({ result: { config, revision: 'original', editable: true } });
        await status(page, /Wave Config Old name\. Nodes tab\. Nodes\. 1 node\./);
        await openConfigJsonEditor(page);
        const renamed = { ...config, name: 'New name' };
        await pasteConfigJson(page, JSON.stringify(renamed));
        await status(page, /Wave Config New name\..*Unsaved changes/);
        assert.equal(await page.getByRole('link', { name: 'Old name', exact: true }).count(), 1);
        await saveGraphChanges(page);
        const first = await preview.action(1);
        assertRequest(first.request, { action: 'save_core_config', id: 8, revision: 'original', config: renamed });
        row.name = renamed.name;
        first.reply({ result: { config: renamed, revision: 'renamed', editable: true } });
        await page.getByRole('link', { name: 'New name', exact: true }).waitFor({ timeout });
        await status(page, /Wave Config New name\. Nodes tab\. Nodes\. 1 node\./);

        const complete = { name: 'New name', author: 'Updated', 'config-version': 9,
            'core-minimum-version': 2, commits: [{ message: 'Retain this' }], metadata: { arbitrary: [1, 'value'] },
            nodes: renamed.nodes };
        await openConfigJsonEditor(page);
        await pasteConfigJson(page, JSON.stringify(complete));
        await status(page, /Unsaved changes/);
        await saveGraphChanges(page);
        const second = await preview.action(2);
        assertRequest(second.request, { action: 'save_core_config', id: 8, revision: 'renamed', config: complete });
        second.reply({ result: { config: complete, revision: 'metadata', editable: true } });
        await page.waitForFunction(() => !/Unsaved changes|Operation in progress/.test(
            document.getElementById('canvas').getAttribute('aria-label')));
        // A node-only import retains all top-level settings.
        await openConfigJsonEditor(page);
        await pasteConfigJson(page, JSON.stringify(complete.nodes));
        await page.locator('#wave-json-editor').waitFor({ state: 'hidden', timeout });
        assert.doesNotMatch(await page.locator('#canvas').getAttribute('aria-label'), /Unsaved changes/);
        assert.equal(preview.actions.length, 3);
    } finally {
        await page.close();
    }
});

test('reviews a WaterWall import with variables or comments before saving', async () => {
    const page = await workspace.browser.newPage({ viewport: desktop, permissions: ['clipboard-read', 'clipboard-write'] });
    const data = fixture('stopped');
    const config = {
        name: 'Import fixture', author: 'Saved fixture', 'config-version': 3,
        nodes: [{ name: 'retained', type: 'BlackHole' }],
    };
    data.server.core.configs = [{ id: 8, name: config.name, enabled: false, active: false }];
    const preview = await mockPreview(page, data);
    const activate = (x, y) => click(page, x, y);
    const review = /Resolve and save configuration\..*replaces variables with their values and discards variable definitions and comments\./;
    try {
        await page.goto(workspace.url);
        await page.getByRole('link', { name: config.name, exact: true }).focus();
        await page.keyboard.press('Enter');
        const loaded = await preview.action(0);
        assertRequest(loaded.request, { action: 'get_core_config', id: 8 });
        loaded.reply({ result: { config, revision: 'before-import', editable: true } });
        await status(page, /Wave Config Import fixture\. Nodes tab\. Nodes\. 1 node\./);

        await openConfigJsonEditor(page);
        await pasteConfigJson(page, JSON.stringify([{ name: 'retained draft', type: 'BlackHole' }]));
        await status(page, /1 node\..*Unsaved changes\./);

        await openConfigJsonEditor(page);
        await pasteConfigJson(page, '[// Fixture comment\n{"name":"discarded-a","type":"BlackHole"},'
            + '{"name":"discarded-b","type":"BlackHole"}]');
        await status(page, review);
        await page.locator('#wave-json-editor').waitFor({ state: 'hidden', timeout });
        assert.equal(preview.actions.length, 1, 'The review does not save the import.');
        await activate(683, (await dialogFrame(page)).bottom - 25);
        await page.waitForFunction(() => !document.getElementById('panel-controls').inert);
        await activate(300, 215);
        await status(page, /1 node\. Selected retained draft\. Type BlackHole\..*Unsaved changes\./);
        assert.equal(preview.actions.length, 1, 'Cancel keeps the current graph and sends no save.');

        await openConfigJsonEditor(page);
        await pasteConfigJson(page, '{"nodes":[{"name":$fixture_missing$,"type":"BlackHole"}]}');
        await status(page, /Edit configuration JSON\..*undefined variable\./);
        assert.equal(preview.actions.length, 1, 'An undefined variable does not save the import.');

        await pasteConfigJson(page, String.raw`{
            "name": "Source fixture",
            "author": "Source metadata",
            "commits": [{"message": "Fixture metadata"}],
            "nodes": [
                // The variable tokens are outside JSON strings.
                {"name":"dummy-in","type":"TcpListener","settings":{"address":$fixture_address$,"port":$fixture_port$},"next":$fixture_target$},
                {"name":"dummy-out","type":"BlackHole","settings":{"marker":"literal // $fixture_port$"}}
            ],
            "var\u0069ables": {"fixture_address":"192.0.2.10","fixture_port":31870,"fixture_target":"dummy-out"}
        }`);
        await status(page, review);
        assert.equal(preview.actions.length, 1, 'Variables and comments need explicit confirmation.');
        await confirmDialog(page, activate, 500);
        const saved = await preview.action(1);
        const document = {
            name: 'Source fixture', author: 'Source metadata', commits: [{ message: 'Fixture metadata' }],
            nodes: [
                { name: 'dummy-in', type: 'TcpListener', settings: { address: '192.0.2.10', port: 31870 },
                    next: 'dummy-out', 'panel-settings': { x: 26, y: 26 } },
                { name: 'dummy-out', type: 'BlackHole', settings: { marker: 'literal // $fixture_port$' },
                    'panel-settings': { x: 231, y: 26 } },
            ],
        };
        assertRequest(saved.request, { action: 'save_core_config', id: 8, revision: 'before-import', config: document });
        await status(page, /Wave Config Import fixture\..*1 node\..*Operation in progress\./);
        await page.locator('#wave-json-editor').waitFor({ state: 'hidden', timeout });
        Object.assign(data.server.core.configs[0], { name: document.name, storage_id: config.name });
        saved.reply({ feedback: 'Saved Source fixture.', feedback_in_logs_only: true,
            result: { config: document, revision: 'after-import', editable: true } });
        await status(page, /Wave Config Source fixture\..*2 nodes\..*Latest log: Saved Source fixture\./);
    } finally {
        await page.close();
    }
});

for (const imported of [true, false]) {
    test((imported ? 'persists imported' : 'freezes existing unpositioned') +
        ' node positions before graph connections or deletions change', async () => {
        const page = await workspace.browser.newPage({ viewport: desktop, permissions: ['clipboard-read', 'clipboard-write'] });
        const data = fixture('stopped');
        const nodes = [
            { name: 'inlet', type: 'TcpListener', next: 'middle', settings: { address: '127.0.0.1', port: 8443 } },
            { name: 'middle', type: 'LoggerTunnel', next: 'outlet' },
            { name: 'outlet', type: 'BlackHole' },
            { name: 'second inlet', type: 'TcpListener', next: 'second outlet', settings: { address: '127.0.0.1', port: 9443 } },
            { name: 'second outlet', type: 'BlackHole', 'panel-settings': { x: 290, marker: 'keep' } },
        ];
        const positioned = nodes.map((node, i) => ({
            ...node, 'panel-settings': {
                x: [26, 231, 436, 26, 290][i], y: i < 3 ? 26 : 114, ...node['panel-settings'],
            },
        }));
        const config = { name: 'Stable layout fixture', nodes: imported ? [] : nodes };
        data.server.core.configs = [{ id: 8, name: config.name, enabled: false, active: false }];
        const preview = await mockPreview(page, data);
        const point = async (position, output = false) => {
            const { left, top } = await graphCanvasBounds(page);
            return { x: left + position.x + (output ? 148 : 74), y: top + position.y + 29 };
        };
        const activateNode = async index => {
            const { x, y } = await point(positioned[index]['panel-settings']);
            await click(page, x, y);
            await status(page, new RegExp('Selected ' + nodes[index].name + '\\. Type ' + nodes[index].type));
        };
        let requestIndex = 1;
        let revision = 'loaded';
        try {
            await page.goto(workspace.url);
            await page.getByRole('link', { name: config.name, exact: true }).focus();
            await page.keyboard.press('Enter');
            const loaded = await preview.action(0);
            loaded.reply({ result: { config, revision, editable: true } });
            await status(page, new RegExp('Nodes tab\\. Nodes\\. ' + config.nodes.length + ' nodes\\.'));

            if (imported) {
                await openConfigJsonEditor(page);
                await pasteConfigJson(page, JSON.stringify(nodes));
                await status(page, /5 nodes\..*Unsaved changes/);
                await saveGraphChanges(page);
                const save = await preview.action(requestIndex++);
                assertRequest(save.request, { action: 'save_core_config', id: 8, revision,
                    config: { ...config, nodes: positioned } });
                revision = 'imported';
                save.reply({ result: { config: save.request.config, revision, editable: true } });
                await page.waitForFunction(() => !/Unsaved changes|Operation in progress/.test(
                    document.getElementById('canvas').getAttribute('aria-label')));
            } else {
                // Simply inspecting and applying unchanged JSON must not write an old file.
                await openConfigJsonEditor(page);
                await confirmDialog(page, (x, y) => click(page, x, y), 740);
                await page.locator('#wave-json-editor').waitFor({ state: 'hidden', timeout });
                await settleCanvas(page);
                assert.doesNotMatch(await page.locator('#canvas').getAttribute('aria-label'), /Unsaved changes/);
                assert.equal(preview.actions.length, 1);
            }

            // Deleting the middle of the first chain would previously recalculate the
            // columns and rows of all unpositioned nodes.
            await activateNode(1);
            await graphMenuItem(page, 'nodes', 2);
            await status(page, /Delete node\./);
            await confirmDialog(page, (x, y) => click(page, x, y), 460);
            await status(page, /4 nodes\..*Unsaved changes/);
            for (const index of [0, 2, 3, 4]) await activateNode(index);

            const source = await point(positioned[0]['panel-settings'], true);
            await click(page, source.x, source.y);
            const target = await point(positioned[2]['panel-settings']);
            await click(page, target.x, target.y);
            await status(page, /Selected inlet\. Type TcpListener\. Next outlet\./);
            for (const index of [0, 2, 3, 4]) await activateNode(index);

            await saveGraphChanges(page);
            const save = await preview.action(requestIndex++);
            const finalNodes = [
                { ...positioned[0], next: 'outlet' }, ...positioned.slice(2),
            ];
            const saved = { ...config, nodes: finalNodes };
            assertRequest(save.request, { action: 'save_core_config', id: 8, revision, config: saved });
            save.reply({ result: { config: saved, revision: 'edited', editable: true } });
            await page.waitForFunction(() => !/Unsaved changes|Operation in progress/.test(
                document.getElementById('canvas').getAttribute('aria-label')));
            await graphMenuItem(page, 'config', 2);
            const reload = await preview.action(requestIndex++);
            assertRequest(reload.request, { action: 'get_core_config', id: 8 });
            reload.reply({ result: { config: saved, revision: 'edited', editable: true } });
            await page.waitForFunction(() => !document.getElementById('canvas').getAttribute('aria-label')
                .includes('Operation in progress'));
            for (const index of [0, 2, 3, 4]) await activateNode(index);
        } finally {
            await page.close();
        }
    });
}

test('wires a packet adapter and prevents a downstream adapter from starting a new connection', async () => {
    const page = await workspace.browser.newPage({ viewport: desktop });
    const data = fixture('stopped');
    const nodes = [
        { name: 'tun source', type: 'TunDevice', next: 'raw sink', 'panel-settings': { x: 30, y: 30 } },
        { name: 'raw sink', type: 'RawSocket', 'panel-settings': { x: 270, y: 30 } },
        { name: 'raw idle', type: 'RawSocket', 'panel-settings': { x: 30, y: 130 } },
        { name: 'tun idle', type: 'TunDevice', 'panel-settings': { x: 270, y: 130 } },
    ];
    const config = { name: 'Port fixture', nodes };
    data.server.core.configs = [{ id: 9, name: config.name, enabled: false, active: false }];
    const preview = await mockPreview(page, data);
    const cardWidth = 148;
    try {
        await page.goto(workspace.url);
        await page.getByRole('link', { name: config.name, exact: true }).focus();
        await page.keyboard.press('Enter');
        const loaded = await preview.action(0);
        assertRequest(loaded.request, { action: 'get_core_config', id: 9 });
        loaded.reply({ result: { config, revision: 'loaded', editable: true } });
        await status(page, /Wave Config Port fixture\..*4 nodes\./);

        const { left: graphLeft, top } = await graphCanvasBounds(page);
        await click(page, graphLeft + 30 + cardWidth, top + 130 + 29);
        await click(page, graphLeft + 270 + cardWidth / 2, top + 130 + 29);
        await status(page, /Selected raw idle\. Type RawSocket\. Next tun idle\..*Unsaved changes\./);

        const updatedTop = await graphCanvasTop(page);
        await click(page, graphLeft + 270 + cardWidth, updatedTop + 130 + 29);
        await click(page, graphLeft + 270 + cardWidth / 2, updatedTop + 30 + 29);
        await status(page, /Selected raw sink\. Type RawSocket\..*Unsaved changes\./);
        assert.equal(preview.actions.length, 1, 'Wiring the adapters changes only the draft.');
    } finally {
        await page.close();
    }
});
