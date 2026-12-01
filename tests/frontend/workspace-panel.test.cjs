const assert = require('node:assert/strict');
const { EventEmitter, once } = require('node:events');
const { test } = require('node:test');
const { brotliCompressSync } = require('node:zlib');
const { chromium } = require('playwright-core');
const {
    setupWorkspace,
    desktop,
    coreDesktop,
    portrait,
    donationSlotHeight,
    timeout,
    fixture,
    tlsFixture,
    status,
    expectLoggedOnce,
    openView,
    settleCanvas,
    click,
    selectPanelTheme,
    waitForTheme,
    acknowledgeThemeSave,
    replaceText,
    assertRequest,
    verticalRuns,
    horizontalRuns,
    dialogFrame,
    confirmDialog,
    graphCanvasBounds,
    waitForServerStatus,
} = require('./workspace_fixture.cjs');

const workspace = setupWorkspace();
const { mockPreview } = workspace;
const buttonFace = [69, 64, 79];
const disabledButtonFace = [8, 12, 16];

function tlsInputRows(page) {
    return verticalRuns(page, 220, 170, 374, [13, 11, 14], 20);
}

async function tlsApplyRow(page, afterFields) {
    const [row] = await verticalRuns(page, 220, afterFields, 515, [69, 64, 79], 18);
    assert.ok(row, 'Expected the TLS Apply changes button.');
    return Math.floor((row[0] + row[1]) / 2);
}

async function lifecycleButton(page, action) {
    const [title] = await verticalRuns(page, 510, 250, 650, [43, 39, 48], 14);
    assert.ok(title, 'Expected the Panel Controls title.');
    const x = action === 'stop' ? 675 : 510;
    await click(page, x, title[1] + (action === 'restart' ? 84 : 47));
}

async function versionControls(page) {
    await page.mouse.move(0, 0);
    await settleCanvas(page);
    const [title] = await verticalRuns(page, 510, 250, 650, [43, 39, 48], 14);
    assert.ok(title, 'Expected the Panel Controls title.');
    const [picker] = await verticalRuns(page, 590, title[1], title[1] + 230, [13, 11, 14], 20);
    assert.ok(picker, 'Expected a target core version picker.');
    const [check] = await verticalRuns(page, 490, picker[1], picker[1] + 45, buttonFace, 20);
    assert.ok(check, 'Expected the Check for updates button in Panel Controls.');
    const checkY = (check[0] + check[1]) / 2;
    const pickerY = (picker[0] + picker[1]) / 2;
    return { pickerY, pickerBottom: picker[1], checkY, changeY: checkY + (checkY - pickerY) };
}

test('changes reboot resume from Panel settings without taking space from Server Status', async () => {
    const page = await workspace.browser.newPage({ viewport: desktop });
    const data = fixture('running');
    const outcome = 'Wave resumed WaterWall after the host booted at 2026-11-30 07:42 UTC.';
    const resume = { enabled: false, status: 'resumed', message: outcome, booted_at: '2026-11-30T07:42:00Z' };
    const preview = await mockPreview(page, data);
    const controlsTitle = () => verticalRuns(page, 510, 230, 650, [43, 39, 48], 14);
    try {
        await page.goto(workspace.url);
        await status(page, /Panel Controls\. WaterWall core running\. Target core version 1\.6\.0\./);
        const titleRows = await controlsTitle();
        assert.ok(titleRows.length, 'Expected the Panel Controls title.');
        data.server.core.reboot_resume = resume;
        data.server.cpu_percent = 27;
        await preview.broadcast();
        await status(page, /CPU 27\.0%/);
        const description = await page.locator('#canvas').getAttribute('aria-label');
        assert.doesNotMatch(description, /Resume WaterWall after reboot/);
        assert.match(description, /Server Information\..*Core version 1\.6\.0\..*Panel Controls\./);
        assert.equal(description.match(/Core version 1\.6\.0\./g).length, 1);
        assert.deepEqual(await controlsTitle(), titleRows, 'Reboot settings do not take space in Panel Controls.');

        await openView(page, 'Settings');
        await status(page, /Panel tab\..*WaterWall startup\. Resume WaterWall after reboot off\./);
        await status(page, outcome);
        const [tlsOutline] = await horizontalRuns(page, 101, 200, 550, [61, 58, 67], 250);
        assert.ok(tlsOutline, 'Expected the TLS card.');
        const [tlsCard, startupCard] = await verticalRuns(page, tlsOutline[1] - 2, 100, 400, [31, 27, 34], 20);
        assert.ok(tlsCard && startupCard, 'Expected WaterWall startup in the TLS column.');
        // The pane interiors are separated by the 5 px card spacing and two 1 px borders.
        assert.equal(startupCard[0] - tlsCard[1], 7, 'WaterWall startup sits immediately below TLS.');
        const [startupOutline] = await horizontalRuns(page, startupCard[0] - 1, 200, 550, [61, 58, 67], 250);
        assert.deepEqual(startupOutline, tlsOutline, 'The cards align at both edges.');

        const switchX = 247;
        const [switchRow] = await verticalRuns(page, switchX, startupCard[0], startupCard[1], [43, 39, 48], 14);
        assert.ok(switchRow, 'Expected the WaterWall startup switch.');
        const toggleResume = () => click(page, switchX, (switchRow[0] + switchRow[1]) / 2);

        await toggleResume();
        const enable = await preview.action(0);
        assertRequest(enable.request, { action: 'set_core_reboot_resume', enabled: true });
        await status(page, /Resume WaterWall after reboot off\..*Operation in progress/);
        await toggleResume();
        assert.equal(preview.actions.length, 1, 'A pending preference change cannot be submitted twice.');
        enable.reply({ ok: false, feedback: 'Wave could not save the reboot setting.' });
        await status(page, /Resume WaterWall after reboot off\..*Wave could not save the reboot setting\./);
        await status(page, outcome);

        await toggleResume();
        const retry = await preview.action(1);
        assertRequest(retry.request, { action: 'set_core_reboot_resume', enabled: true });
        await openView(page, 'Server Status');
        resume.enabled = true;
        retry.reply();
        await openView(page, 'Settings');
        await status(page, /Resume WaterWall after reboot on\./);
        await status(page, outcome);

        await toggleResume();
        const disable = await preview.action(2);
        assertRequest(disable.request, { action: 'set_core_reboot_resume', enabled: false });
        resume.enabled = false;
        disable.reply();
        await status(page, /Resume WaterWall after reboot off\./);
        assert.equal(preview.actions.length, 3);
    } finally {
        await page.close();
    }
});

test('opens the authenticated workspace, updates host metrics, and navigates the sidebar', async () => {
    const panelVersion = process.env.WAVE_EXPECT_PANEL_VERSION;
    assert.ok(panelVersion, 'Set WAVE_EXPECT_PANEL_VERSION or run through a Wave frontend CTest preset.');
    const page = await workspace.browser.newPage({ viewport: desktop });
    const data = fixture();
    delete data.server.version;
    const firstSnapshot = Promise.withResolvers();
    const preview = await mockPreview(page, data, firstSnapshot.promise);
    try {
        assert.equal((await page.goto(workspace.url)).status(), 200);
        await status(page, /Wave Server Status.*Loading panel data/);
        firstSnapshot.resolve();
        await waitForServerStatus(page);

        await openView(page, 'Server Status');
        await status(page, /CPU 25\.0%\. Memory 4\.0 \/ 16\.0 GiB.*Upload 2\.0 MiB\/s\. Download 6\.0 MiB\/s/);
        await status(page, `Panel version ${panelVersion}.`);
        await status(page, /Core version 1\.6\.0\./);
        await status(page, /Server Information\..*Host sent 13\.4 GB\. Host received 59\.9 GB\./);
        const links = page.getByRole('navigation', { name: 'Wave' }).getByRole('link');
        const expectLinks = async names => {
            await page.waitForFunction(names => JSON.stringify(
                Array.from(document.querySelectorAll('#navigation a'), link => link.textContent)
            ) === JSON.stringify(names), names, { timeout });
            assert.deepEqual(await links.allTextContents(), names);
        };
        const configs = data.server.core.configs;
        const archive = { id: 2, name: 'Archive', enabled: false, active: false };
        configs.push(archive);
        await preview.broadcast();
        await expectLinks(['Server Status', 'Default', 'Archive', 'Console', 'Settings', 'About']);
        await page.getByRole('link', { name: 'Default' }).focus();
        configs.reverse();
        await preview.broadcast();
        await expectLinks(['Server Status', 'Archive', 'Default', 'Console', 'Settings', 'About']);
        assert.equal(await page.evaluate(() => document.activeElement.textContent), 'Default');
        configs.shift();
        await preview.broadcast();
        await expectLinks(['Server Status', 'Default', 'Console', 'Settings', 'About']);
        Object.assign(data.server, {
            cpu_percent: null, cpu_history: [25, null],
            upload_rate: 0.5 / 1024, download_rate: 1.5 / 1024,
            upload_history: [0.5 / 1024], download_history: [1.5 / 1024],
        });
        await preview.broadcast();
        await status(page, /CPU Unavailable.*Upload 0\.5 KiB\/s\. Download 1\.5 KiB\/s/);

        await click(page, 80, 115);
        const opened = await preview.action(0);
        assertRequest(opened.request, { action: 'get_core_config', id: 1 });
        opened.reply({ result: { config: { name: 'Default', nodes: [] }, revision: 'saved', editable: false } });
        await status(page, /^Wave Config Default\..*0 nodes\./);
        assert.equal(await page.getByRole('navigation', { name: 'Wave' }).getAttribute('aria-description'),
            'no donation');
        await click(page, 174, 760);
        await status(page, /^Wave About\./);
        await click(page, 80, desktop.height - 103 - donationSlotHeight);
        await status(page, /^Wave Console\./);
        const aboutY = desktop.height - 35 - donationSlotHeight;
        await click(page, 176, aboutY);
        await status(page, /^Wave About\./);
        const shortHeight = 500;
        await page.setViewportSize({ ...desktop, height: shortHeight });
        await settleCanvas(page);
        await click(page, 80, shortHeight - 103 - donationSlotHeight);
        await status(page, /^Wave Console\./);
        await click(page, 80, shortHeight - 69 - donationSlotHeight);
        await status(page, /^Wave Settings\./);
        await click(page, 80, shortHeight - 35 - donationSlotHeight);
        await status(page, /^Wave About\./);
    } finally {
        firstSnapshot.resolve();
        await page.close();
    }
});

async function metricsCardHeader(page, chart) {
    await page.mouse.move(0, 0);
    await settleCanvas(page);
    const narrow = page.viewportSize().width === portrait.width;
    const scanX = narrow ? 92 : chart === 'CPU' ? 260 : 900;
    const rows = await verticalRuns(page, scanX, narrow ? 270 : 60, narrow ? 500 : 550, [43, 39, 48], 14);
    const row = rows[chart === 'Host Network' ? 1 : 0];
    assert.ok(row, `Expected the ${chart} card header.`);
    const right = narrow ? 369 : chart === 'CPU' ? 716 : 1246;
    return { top: row[0], bottom: row[1], right };
}

async function chooseMetricsRange(page, chart, label, touch = false) {
    const header = await metricsCardHeader(page, chart);
    const activate = touch ? (x, y) => page.touchscreen.tap(x, y) : (x, y) => click(page, x, y);
    await activate(header.right - 32, (header.top + header.bottom) / 2);
    await status(page, new RegExp(`${chart} range menu\\. Live\\. Last 24 hours\\. Last 7 days\\. Last 30 days\\. Custom range\\.`));
    const description = await page.locator('#canvas').getAttribute('aria-label');
    const menuStart = description.indexOf(`${chart} range menu.`) + `${chart} range menu.`.length;
    const available = description.slice(menuStart).split('.').map(text => text.trim());
    const choices = [
        'Live', 'Last 24 hours', 'Last 7 days', 'Last 30 days', 'Custom range',
        'Inspect samples', 'Refresh', 'Reset zoom', 'Reset zoom (unavailable)',
    ].filter(option => available.includes(option));
    assert.deepEqual(available.slice(0, choices.length), choices, 'The menu lists options in visual order.');
    assert.ok(!available.includes('Zoom in') && !available.includes('Zoom out'),
        'The range menu leaves zooming to the mouse.');
    const index = choices.indexOf(label);
    assert.ok(index >= 0, `Expected ${label} in the ${chart} range menu.`);
    const historyIndex = choices.indexOf('Inspect samples');
    const separators = (historyIndex >= 0 && index >= historyIndex ? 6 : 0)
        + (label.startsWith('Reset zoom') ? 6 : 0);
    await activate(header.right - 50, header.bottom + 15 + index * 29 + separators);
}

async function metricsRangeDialogBounds(page) {
    const [outline] = await verticalRuns(page, (desktop.width - 510) / 2, 230, 570, [138, 132, 149], 100);
    assert.ok(outline, 'Expected the date range dialog border.');
    return outline;
}

async function metricsRangeInputs(page) {
    const [top, bottom] = await metricsRangeDialogBounds(page);
    const rows = await verticalRuns(page, 745, top + 20, bottom - 40, [13, 11, 14], 18);
    assert.equal(rows.length, 2, 'The range dialog has two date fields.');
    return rows.map(([first, last]) => (first + last) / 2);
}

async function submitMetricsRange(page) {
    const [, bottom] = await metricsRangeDialogBounds(page);
    await click(page, 840, bottom - 25);
}

const customMetricsDialog = /Custom metrics range\. From \(days ago\)\. To \(days ago\)\. Use 0 for now\./;

async function customMetricsInputRow(page) {
    const { top, bottom } = await dialogFrame(page, 300);
    const x = page.viewportSize().width / 2 - 133;
    const [field] = await verticalRuns(page, x, top + 45, bottom - 50, [13, 11, 14], 15);
    assert.ok(field, 'Expected a days-ago field.');
    return (field[0] + field[1]) / 2;
}

async function submitCustomMetricsRange(page, activate = (x, y) => click(page, x, y)) {
    const { bottom } = await dialogFrame(page, 300);
    await activate(page.viewportSize().width / 2 + 105, bottom - 25);
}

async function observeMetricsHistory(page) {
    const calls = [];
    const events = new EventEmitter();
    const endpoint = new URL('metrics/history', workspace.url).pathname;
    await page.route(url => url.pathname === endpoint, route => {
        calls.push(route);
        events.emit('history');
    });
    async function historyCall(index, expected) {
        const signal = AbortSignal.timeout(timeout);
        while (index >= calls.length) {
            await once(events, 'history', { signal }).catch(error => {
                throw new Error(`Expected metrics history request ${index + 1}; got ${calls.length}.`, { cause: error });
            });
        }
        const route = calls[index];
        const request = route.request();
        assert.equal(request.method(), 'GET');
        if (expected) {
            assert.deepEqual(Object.fromEntries(new URL(request.url()).searchParams),
                Object.fromEntries(Object.entries(expected).map(([key, value]) => [key, String(value)])));
        }
        return route;
    }
    return { calls, historyCall };
}

test('views dated host metrics and inspects a raw range using local date inputs', async () => {
    const page = await workspace.browser.newPage({ viewport: desktop, timezoneId: 'America/New_York' });
    const now = Date.UTC(2026, 1, 1, 12);
    const day = 24 * 60 * 60 * 1000;
    await page.clock.setFixedTime(new Date(now));
    const data = fixture();
    Object.assign(data.server, {
        metrics_recording: true,
        metrics_last_sample_ms: now - 500,
        history_times_ms: [now - 1500, now - 1000, now - 500],
        history_breaks: [true, false, false],
    });
    await mockPreview(page, data);
    const { calls, historyCall } = await observeMetricsHistory(page);
    const point = (start_ms, end_ms, count, continuous) => ({
        start_ms, end_ms, count, continuous, break_before: true,
        cpu_percent: {
            min: count === 1 ? 25 : 10,
            max: count === 1 ? 25 : 40,
            avg: count === 1 ? 25 : 25.123456789,
            count,
        },
        memory_used_gib: null, upload_rate: null, download_rate: null,
    });

    try {
        await page.goto(workspace.url);
        await status(page, /CPU\. Metrics range: Live\./);
        assert.equal(calls.length, 0);
        await chooseMetricsRange(page, 'CPU', 'Last 30 days');
        const month = { from_ms: now - 30 * day, to_ms: now, buckets: 720 };
        const historical = await historyCall(0, month);
        await status(page, /CPU\. Metrics range: 30d\..*Loading metrics history\./);
        const first = month.from_ms + day;
        const beforeGap = month.from_ms + 15 * day;
        const afterGap = beforeGap + 9 * 60 * 60 * 1000;
        const last = month.to_ms - day;
        await historical.fulfill({ json: {
            from_ms: month.from_ms, to_ms: month.to_ms, resolution_ms: 60 * 60 * 1000,
            points: [point(first, first + 2000, 4, false), point(beforeGap - 500, beforeGap, 2, true),
                point(afterGap, afterGap + 500, 2, true), point(last, last + 500, 2, true)],
        } });
        await status(page, /CPU\. Metrics range: 30d\..*Jan 02 07:00 to Feb 01 07:00 \(local time\).*Lines show means, shaded bands show minima and maxima, and breaks show missing data/);
        await page.mouse.move(253, 180);
        await status(page, /This interval contains gaps in recording\. CPU mean 25\.12%\. Min 10%\. Max 40%\./);
        await page.mouse.move(400, 165);
        await status(page, /No samples were recorded here\./);
        assert.deepEqual(await horizontalRuns(page, 182, 300, 655, [243, 129, 74], 12), [],
            'The chart does not draw a line across a recorded gap.');

        const grid = await horizontalRuns(page, 165, 229, 715, [61, 58, 67]);
        assert.ok(grid.length >= 2, 'Expected visible CPU grid lines to locate the recording gap.');
        const plotLeft = grid[0][0];
        const plotRight = grid.at(-1)[0];
        const timeX = (time, range) => Math.round(
            plotLeft + (plotRight - plotLeft) * (time - range.from_ms) / (range.to_ms - range.from_ms));
        const gapX = timeX((beforeGap + afterGap) / 2, month);
        await page.mouse.move(gapX, 165);
        await status(page, /Jan 17, \d{2}:\d{2}:\d{2} No samples were recorded here\./);
        await click(page, gapX, 165);
        await page.mouse.move(0, 0);
        await settleCanvas(page);
        assert.deepEqual(await horizontalRuns(page, 165, gapX - 6, gapX + 6, [81, 165, 246]), [[gapX, gapX + 1]],
            'The selected time stays in the narrow gap between recorded points.');

        await page.mouse.move(253, 180);
        await settleCanvas(page);
        await click(page, 253, 180);
        await chooseMetricsRange(page, 'CPU', 'Inspect samples');
        await status(page, /Inspect samples\. From \(local time\)\. To \(local time\)/);
        await submitMetricsRange(page);
        const selected = first + 1000;
        const inspect = { from_ms: selected - 5 * 60 * 1000, to_ms: selected + 5 * 60 * 1000, buckets: 1200, raw: 1 };
        const raw = await historyCall(1, inspect);
        const halfSecond = selected + 500;
        await raw.fulfill({ json: {
            from_ms: inspect.from_ms, to_ms: inspect.to_ms, resolution_ms: 500,
            points: [point(halfSecond, halfSecond, 1, true)],
        } });
        await status(page, /CPU\. Metrics range: Raw samples\..*Points show recorded samples\. Breaks show missing data/);
        await page.mouse.move(timeX(halfSecond, inspect), 165);
        await status(page, /Jan 03, 07:00:01\.5(?!\d).*CPU 25%\./);

        await chooseMetricsRange(page, 'CPU', 'Reset zoom');
        await status(page, /CPU\. Metrics range: Live\./);
        assert.equal(calls.length, 2, 'Resetting an unzoomed raw range returns to Live without requesting the archive.');

        await chooseMetricsRange(page, 'CPU', 'Custom range');
        await status(page, customMetricsDialog);
        await submitCustomMetricsRange(page);
        const custom = { from_ms: now - 7 * day, to_ms: now, buckets: 720 };
        const dated = await historyCall(2, custom);
        await dated.fulfill({ json: { from_ms: custom.from_ms, to_ms: custom.to_ms,
            resolution_ms: Math.ceil(7 * day / custom.buckets), points: [] } });
        await status(page, /CPU\. Metrics range: Custom\..*Jan 25 07:00 to Feb 01 07:00 \(local time\).*No metrics were recorded in this range/);

        await page.mouse.move(timeX(now - 7 * day / 2, custom), 165);
        await settleCanvas(page);
        await page.mouse.wheel(0, -75);
        const zoom = await historyCall(3);
        const params = new URL(zoom.request().url()).searchParams;
        const from = Number(params.get('from_ms'));
        const to = Number(params.get('to_ms'));
        assert.ok(from > custom.from_ms && to < custom.to_ms && from < to,
            'Scrolling up requests a smaller interval within the custom range.');
        await status(page, /CPU\. Metrics range: Custom\. Zoomed range\./);
        await chooseMetricsRange(page, 'CPU', 'Reset zoom');
        await status(page, /CPU\. Metrics range: Live\./);
        assert.doesNotMatch(await page.locator('#canvas').getAttribute('aria-label'), /Zoomed range\./);
        assert.equal(calls.length, 4, 'Resetting a zoomed custom range returns to Live without requesting the archive.');
    } finally {
        await page.close();
    }
});

test('zooms and pans the CPU chart with the mouse while other chart ranges stay independent', async () => {
    const page = await workspace.browser.newPage({ viewport: desktop });
    const now = Date.UTC(2026, 1, 1, 12);
    const day = 24 * 60 * 60 * 1000;
    await page.clock.setFixedTime(new Date(now));
    const data = fixture();
    Object.assign(data.server, {
        metrics_recording: true,
        metrics_last_sample_ms: now - 500,
        history_times_ms: [now - 1500, now - 1000, now - 500],
        history_breaks: [true, false, false],
    });
    await mockPreview(page, data);
    const { calls, historyCall } = await observeMetricsHistory(page);
    const month = { from_ms: now - 30 * day, to_ms: now, buckets: 720 };
    const week = { from_ms: now - 7 * day, to_ms: now, buckets: 720 };
    const lastDay = { from_ms: now - day, to_ms: now, buckets: 720 };
    const respond = (route, range, points = []) => route.fulfill({ json: {
        from_ms: range.from_ms, to_ms: range.to_ms, resolution_ms: day, points,
    } });
    const queryOf = route => Object.fromEntries([...new URL(route.request().url()).searchParams]
        .map(([name, value]) => [name, Number(value)]));
    const point = time => ({
        start_ms: time, end_ms: time, count: 1, continuous: true, break_before: false,
        cpu_percent: { min: 44, max: 44, avg: 44, count: 1 },
        memory_used_gib: null, upload_rate: null, download_rate: null,
    });

    try {
        await page.goto(workspace.url);
        await status(page, /CPU\. Metrics range: Live\..*Memory\. Metrics range: Live\..*Host Network\. Metrics range: Live\./);
        const headers = [await metricsCardHeader(page, 'CPU'), await metricsCardHeader(page, 'Host Network')];
        await chooseMetricsRange(page, 'CPU', 'Last 30 days');
        const cpu = await historyCall(0, month);
        await chooseMetricsRange(page, 'Memory', 'Last 7 days');
        const memory = await historyCall(1, week);
        await respond(memory, week);
        await status(page, /CPU\. Metrics range: 30d\..*Loading metrics history\..*Memory\. Metrics range: 7d\..*No metrics were recorded in this range\..*Host Network\. Metrics range: Live\./);
        await respond(cpu, month, [point(month.from_ms + day), point(month.to_ms - day)]);
        await status(page, /CPU\. Metrics range: 30d\..*Lines show means.*Memory\. Metrics range: 7d\./);
        assert.deepEqual([await metricsCardHeader(page, 'CPU'), await metricsCardHeader(page, 'Host Network')], headers,
            'Changing ranges does not move the chart headers.');

        const y = headers[0].bottom + 85;
        await page.mouse.move(345, y);
        await settleCanvas(page);
        await page.mouse.down();
        await settleCanvas(page);
        await page.mouse.move(600, y, { steps: 8 });
        await page.mouse.up();
        const zoom = await historyCall(2);
        const zoomed = queryOf(zoom);
        assert.equal(zoomed.buckets, 720);
        assert.ok(zoomed.from_ms > month.from_ms && zoomed.to_ms < month.to_ms && zoomed.from_ms < zoomed.to_ms,
            'A drag queries only the selected subrange.');
        await respond(zoom, zoomed);
        await status(page, /CPU\. Metrics range: 30d\..*Zoomed range\..*Memory\. Metrics range: 7d\./);

        await page.mouse.move(468, y);
        await settleCanvas(page);
        await page.mouse.down({ button: 'right' });
        await settleCanvas(page);
        await page.mouse.move(528, y + 34);
        await settleCanvas(page);
        await page.mouse.up({ button: 'right' });
        const pan = await historyCall(3);
        const panned = queryOf(pan);
        assert.ok(panned.from_ms < zoomed.from_ms && panned.to_ms < zoomed.to_ms,
            'Right-button drag moves the visible time window earlier.');
        assert.equal(panned.to_ms - panned.from_ms, zoomed.to_ms - zoomed.from_ms,
            'Panning preserves the width of the time window.');
        await respond(pan, panned);
        const emptyCpu = /CPU\. Metrics range: 30d\. Zoomed range\. [^.]+\(local time\)\. No metrics were recorded/;
        await status(page, emptyCpu);

        await page.mouse.move(468, y);
        await page.mouse.wheel(0, 75);
        const wheelOut = await historyCall(4);
        const widened = queryOf(wheelOut);
        assert.ok(widened.from_ms < panned.from_ms && widened.to_ms > panned.to_ms,
            'Scrolling down widens the time window around the pointer.');
        await respond(wheelOut, widened);
        await status(page, emptyCpu);
        await page.mouse.dblclick(468, y, { delay: 30 });
        await status(page, /CPU\. Metrics range: 30d\..*Lines show means.*Memory\. Metrics range: 7d\./);
        assert.doesNotMatch(await page.locator('#canvas').getAttribute('aria-label'), /Zoomed range\./);
        assert.equal(calls.length, 5, 'Double-click restores the cached preset data.');

        await page.mouse.wheel(0, -75);
        const wheel = await historyCall(5);
        const narrowed = queryOf(wheel);
        assert.ok(narrowed.from_ms > month.from_ms && narrowed.to_ms < month.to_ms && narrowed.from_ms < narrowed.to_ms,
            'Scrolling up narrows the active chart around the pointer.');
        await respond(wheel, narrowed);
        await status(page, /CPU\. Metrics range: 30d\..*Zoomed range\..*Memory\. Metrics range: 7d\./);
        await chooseMetricsRange(page, 'CPU', 'Reset zoom');
        await status(page, /CPU\. Metrics range: 30d\..*Lines show means.*Memory\. Metrics range: 7d\./);
        assert.doesNotMatch(await page.locator('#canvas').getAttribute('aria-label'), /Zoomed range\./);
        assert.equal(calls.length, 6, 'The range menu restores the same cached preset data.');

        await chooseMetricsRange(page, 'Host Network', 'Last 24 hours');
        const network = await historyCall(6, lastDay);
        const tinyRate = 0.005 / 1024;
        const networkPoint = time => ({
            ...point(time),
            cpu_percent: null,
            upload_rate: { min: tinyRate, max: tinyRate, avg: tinyRate, count: 1 },
            download_rate: { min: 0, max: 0, avg: 0, count: 1 },
        });
        await respond(network, lastDay, [
            networkPoint(lastDay.from_ms + day / 4),
            networkPoint(lastDay.to_ms - day / 4),
        ]);
        await status(page, /CPU\. Metrics range: 30d\..*Memory\. Metrics range: 7d\..*Host Network\. Metrics range: 24h\./);
        await page.mouse.move(headers[1].right - 235, headers[1].bottom + 75);
        await status(page, /Upload <0\.01 KiB\/s\. Download 0 KiB\/s\./);
    } finally {
        await page.close();
    }
});

test('keeps detailed readings visible while loading a wider zoomed range', async () => {
    const page = await workspace.browser.newPage({ viewport: desktop });
    const now = Date.UTC(2026, 1, 1, 12);
    const day = 24 * 60 * 60 * 1000;
    const minute = 60 * 1000;
    const range = { from_ms: now - day, to_ms: now, buckets: 720 };
    const time = now - day / 2 + minute;
    const mixed = { start_ms: time - 55 * 1000, end_ms: time + 55 * 1000, count: 5,
        continuous: false, break_before: true,
        cpu_percent: { min: 12, max: 87, avg: 49, count: 5 },
        memory_used_gib: null, upload_rate: null, download_rate: null };
    const reading = (time, value, break_before = false) => ({
        ...mixed, start_ms: time, end_ms: time, count: 1, continuous: true, break_before,
        cpu_percent: { min: value, max: value, avg: value, count: 1 },
    });
    const respond = (route, interval, resolution, points) => route.fulfill({ json: {
        from_ms: interval.from_ms, to_ms: interval.to_ms, resolution_ms: resolution, points,
    } });
    const queryOf = route => Object.fromEntries([...new URL(route.request().url()).searchParams]
        .map(([name, value]) => [name, Number(value)]));
    await page.clock.setFixedTime(new Date(now));
    const data = fixture();
    Object.assign(data.server, {
        metrics_recording: true,
        metrics_last_sample_ms: now - 500,
        history_times_ms: [now - 1500, now - 1000, now - 500],
        history_breaks: [true, false, false],
    });
    await mockPreview(page, data);
    const { historyCall } = await observeMetricsHistory(page);

    try {
        await page.goto(workspace.url);
        await status(page, /CPU\. Metrics range: Live\./);
        const y = 165;
        const grid = await horizontalRuns(page, y, 229, 715, [61, 58, 67]);
        assert.ok(grid.length >= 2, 'Expected visible CPU grid lines.');
        const left = grid[0][0];
        const right = grid.at(-1)[0];
        const plotX = interval => Math.round(
            left + (right - left) * (time - interval.from_ms) / (interval.to_ms - interval.from_ms));
        const assertUntinted = async () => {
            await page.mouse.move(0, 0);
            await settleCanvas(page);
            assert.ok((await horizontalRuns(page, y, left + 18, right - 18, [13, 11, 14], 60)).length,
                'The plot body keeps its normal background instead of taking the gap color.');
        };
        await chooseMetricsRange(page, 'CPU', 'Last 24 hours');
        await respond(await historyCall(0, range), range, 2 * minute, [mixed]);
        await status(page, /CPU\. Metrics range: 24h\..*Lines show means/);

        // Zoom to less than one aggregate's width while only summary data is available.
        let zoomed = range;
        for (let index = 1; index <= 2; index++) {
            const x = plotX(zoomed);
            await page.mouse.move(x - 7, y);
            await settleCanvas(page);
            await page.mouse.down();
            await settleCanvas(page);
            await page.mouse.move(x + 7, y, { steps: 4 });
            await page.mouse.up();
            const request = await historyCall(index);
            zoomed = queryOf(request);
            if (index === 1) {
                await respond(request, zoomed, 2 * minute, [mixed]);
                await status(page, /CPU\. Metrics range: 24h\. Zoomed range\..*Lines show means/);
            }
        }
        assert.ok(zoomed.from_ms > mixed.start_ms && zoomed.to_ms < mixed.end_ms,
            'The cached aggregate contains the entire visible interval.');
        await assertUntinted();

        const samples = [reading(time - 500, 48, true), reading(time, 61), reading(time + 500, 87)];
        await respond(await historyCall(2), zoomed, 500, samples);
        await status(page, /CPU\. Metrics range: 24h\. Zoomed range\..*Points show recorded samples/);
        const x = plotX(zoomed);
        await page.mouse.move(x, y);
        await status(page, /CPU 61%\./);
        await page.mouse.wheel(0, 75);
        const wider = await historyCall(3);
        const widest = queryOf(wider);
        assert.ok(widest.from_ms < zoomed.from_ms && widest.to_ms > zoomed.to_ms,
            'Wheel zoom expands the detailed interval.');
        assert.ok(widest.from_ms > mixed.start_ms && widest.to_ms < mixed.end_ms,
            'The coarse aggregate still covers the expanded interval.');
        await status(page, /CPU\. Metrics range: 24h\. Zoomed range\..*Loading metrics history\./);
        await assertUntinted();
        await page.mouse.move(plotX(widest), y);
        await status(page, /CPU 61%\./);
        await page.mouse.move(right - 10, y);
        await status(page, /Loading readings for this time\./);

        await respond(wider, widest, 500, samples);
        await status(page, /CPU\. Metrics range: 24h\. Zoomed range\..*Points show recorded samples/);
    } finally {
        await page.close();
    }
});

test('redraws archive zoom while finer readings load and reuses loaded raw samples', async () => {
    const page = await workspace.browser.newPage({ viewport: desktop, timezoneId: 'UTC' });
    const now = Date.UTC(2026, 1, 1, 12);
    const day = 24 * 60 * 60 * 1000;
    const range = { from_ms: now - day, to_ms: now, buckets: 720 };
    const data = fixture();
    Object.assign(data.server, {
        metrics_recording: true,
        metrics_last_sample_ms: now - 500,
        history_times_ms: [now - 1500, now - 1000, now - 500],
        history_breaks: [true, false, false],
    });
    const queryOf = route => Object.fromEntries([...new URL(route.request().url()).searchParams]
        .map(([name, value]) => [name, Number(value)]));
    const point = (start, end, count, value) => ({
        start_ms: start, end_ms: end, count, continuous: true, break_before: false,
        cpu_percent: { min: value, max: value, avg: value, count },
        memory_used_gib: null, upload_rate: null, download_rate: null,
    });
    const respond = (route, interval, resolution, points) => route.fulfill({ json: {
        from_ms: interval.from_ms, to_ms: interval.to_ms, resolution_ms: resolution, points,
    } });
    const respondWithSummary = (route, interval) => {
        const resolution = Math.ceil((interval.to_ms - interval.from_ms) / interval.buckets);
        const start = Math.round((interval.from_ms + interval.to_ms) / 2);
        const count = Math.floor(resolution / 500);
        return respond(route, interval, resolution, [point(start, start + (count - 1) * 500, count, 44)]);
    };
    const zoomLabel = /CPU\. Metrics range: 24h\. Zoomed range\. (.*?) \(local time\)\./;
    const waitForNewRange = async previous => {
        const result = await page.waitForFunction(([pattern, last]) => {
            const label = document.querySelector('#canvas').getAttribute('aria-label');
            const range = label.match(new RegExp(pattern))?.[1];
            return range && range !== last ? range : null;
        }, [zoomLabel.source, previous], { timeout });
        return result.jsonValue();
    };
    const timeLabel = ms => {
        const date = new Date(ms);
        const day = date.toLocaleDateString('en-US', { month: 'short', day: '2-digit', timeZone: 'UTC' });
        return `${day} ${date.toISOString().slice(11, 16)}`;
    };
    await page.clock.setFixedTime(new Date(now));
    await mockPreview(page, data);
    const { calls, historyCall } = await observeMetricsHistory(page);
    const endpoint = new URL('metrics/history', workspace.url).pathname;
    const expectNoHistoryRequest = () => assert.rejects(
        page.waitForRequest(request => new URL(request.url()).pathname === endpoint, { timeout: 500 }),
        { name: 'TimeoutError' });

    try {
        await page.goto(workspace.url);
        await status(page, /CPU\. Metrics range: Live\./);
        const y = 165;
        const grid = await horizontalRuns(page, y, 229, 715, [61, 58, 67]);
        assert.ok(grid.length >= 2, 'Expected visible CPU grid lines.');
        const left = grid[0][0];
        const right = grid.at(-1)[0];
        const x = Math.round((left + right) / 2);
        const select = async width => {
            await page.mouse.move(x - width / 2, y);
            await settleCanvas(page);
            await page.mouse.down();
            await settleCanvas(page);
            await page.mouse.move(x + width / 2, y, { steps: 4 });
            await page.mouse.up();
        };
        await chooseMetricsRange(page, 'CPU', 'Last 24 hours');
        await respondWithSummary(await historyCall(0, range), range);
        await status(page, /CPU\. Metrics range: 24h\..*Lines show means/);
        await select(20);
        const firstSelection = await historyCall(1);
        await respondWithSummary(firstSelection, queryOf(firstSelection));
        await status(page, /CPU\. Metrics range: 24h\. Zoomed range\..*Lines show means/);
        let visible = await waitForNewRange('');
        await page.mouse.move(x, y);
        await settleCanvas(page);
        await page.mouse.wheel(0, -75);
        const pending = await historyCall(2);
        visible = await waitForNewRange(visible);
        for (let i = 0; i < 2; i++) {
            await page.mouse.wheel(0, -75);
            visible = await waitForNewRange(visible);
        }
        await select(40);
        visible = await waitForNewRange(visible);
        await expectNoHistoryRequest();
        assert.equal(calls.length, 3, 'Wheel and box zoom keep the in-flight request active.');

        const pendingRange = queryOf(pending);
        await respondWithSummary(pending, pendingRange);
        const latest = await historyCall(3);
        const latestRange = queryOf(latest);
        assert.equal(visible, `${timeLabel(latestRange.from_ms)} to ${timeLabel(latestRange.to_ms)}`,
            'The next request uses the viewport after the latest gesture.');
        assert.equal(latestRange.buckets, 1200, 'The viewport is short enough to load individual samples.');
        const span = latestRange.to_ms - latestRange.from_ms;
        assert.ok(span <= 600_000, 'The requested range can be returned at raw resolution.');
        const time = Math.round(latestRange.from_ms + span * (x - left) / (right - left));
        await respond(latest, latestRange, 500, [point(time, time, 1, 61)]);
        await status(page, /CPU\. Metrics range: 24h\. Zoomed range\..*Points show recorded samples/);
        await page.mouse.move(x, y);
        await status(page, /CPU 61%\./);
        // Zoom off center to verify the cached reading moves with the time axis.
        await page.mouse.move(x + 100, y);
        await settleCanvas(page);
        await page.mouse.wheel(0, -75);
        await waitForNewRange(visible);
        await page.mouse.move(x - 10, y);
        await status(page, /CPU 61%\./);
        await expectNoHistoryRequest();
        assert.equal(calls.length, 4, 'Further zoom uses the loaded samples.');
    } finally {
        await page.close();
    }
});

test('zooms frozen Live samples locally when the archive is unavailable', async () => {
    const page = await workspace.browser.newPage({ viewport: desktop });
    const now = Date.UTC(2026, 1, 1, 12);
    await page.clock.setFixedTime(new Date(now));
    const data = fixture();
    const times = Array.from({ length: 7 }, (_, index) => now - (7 - index) * 500);
    Object.assign(data.server, {
        metrics_recording: false,
        metrics_last_sample_ms: times.at(-1),
        metrics_last_recorded_ms: null,
        history_times_ms: times,
        history_breaks: [true, false, false, false, false, false, false],
        cpu_percent: 16,
        cpu_history: [10, 11, 12, 35, 14, 15, 16],
    });
    const preview = await mockPreview(page, data);
    const endpoint = new URL('metrics/history', workspace.url).pathname;
    let requests = 0;
    await page.route(url => url.pathname === endpoint, route => {
        ++requests;
        return route.fulfill({ status: 503, json: { error: 'The archive is unavailable.' } });
    });
    try {
        await page.goto(workspace.url);
        await status(page, /CPU\. Metrics range: Live\..*Metrics history recording is paused/);
        await page.mouse.move(469, 165);
        await settleCanvas(page);
        await page.mouse.wheel(0, -75);
        await status(page, /CPU\. Metrics range: Live\. Zoomed range\..*Points show recorded samples/);
        await status(page, /CPU 35%\./);

        Object.assign(data.server, {
            metrics_last_sample_ms: now,
            history_times_ms: times.map(time => time + 500),
            cpu_percent: 86,
            cpu_history: [80, 81, 82, 83, 84, 85, 86],
        });
        await preview.broadcast();
        await status(page, /CPU 86\.0%.*CPU 35%\.|CPU 35%\..*CPU 86\.0%/);
        await assert.rejects(page.waitForRequest(request => new URL(request.url()).pathname === endpoint,
            { timeout: 500 }), { name: 'TimeoutError' });
        await chooseMetricsRange(page, 'CPU', 'Reset zoom');
        await status(page, /CPU\. Metrics range: Live\. Metrics history recording is paused/);
        await page.mouse.move(700, 165);
        await status(page, /CPU 86%\./);
        assert.equal(requests, 0, 'Live zoom and reset use local samples.');
    } finally {
        await page.close();
    }
});

test('zooming with the wheel keeps the panel in place on a short desktop', async () => {
    const page = await workspace.browser.newPage({ viewport: { ...desktop, height: 500 } });
    const now = Date.UTC(2026, 1, 1, 12);
    await page.clock.setFixedTime(new Date(now));
    const data = fixture();
    Object.assign(data.server, {
        metrics_recording: true,
        metrics_last_sample_ms: now - 500,
        history_times_ms: [now - 2500, now - 2000, now - 1500, now - 1000, now - 500],
        history_breaks: [true, false, false, false, false],
    });
    await mockPreview(page, data);
    const headerRows = () => verticalRuns(page, 260, 60, 140, [43, 39, 48], 14);
    try {
        await page.goto(workspace.url);
        await status(page, /CPU\. Metrics range: Live/);
        const headers = await headerRows();
        assert.ok(headers.length, 'Expected a visible CPU header.');
        await page.mouse.move(0, 0);
        await settleCanvas(page);
        const wheelOnChart = deltaY => page.locator('#canvas').dispatchEvent('wheel', {
            clientX: 440, clientY: 157, deltaY, bubbles: true, cancelable: true,
        });
        await wheelOnChart(-75);
        await status(page, /CPU\. Metrics range: Live\. Zoomed range/);
        await page.mouse.move(180, 40);
        await settleCanvas(page);
        await wheelOnChart(75);
        await settleCanvas(page);
        assert.deepEqual(await headerRows(), headers, 'The same wheel event does not also scroll the panel.');
    } finally {
        await page.close();
    }
});

test('preserves exact sample times and selects custom day offsets across a clock change', async () => {
    const page = await workspace.browser.newPage({ viewport: desktop, timezoneId: 'America/New_York' });
    const now = Date.UTC(2026, 10, 1, 6, 5, 0, 789);
    await page.clock.setFixedTime(new Date(now));
    const data = fixture();
    Object.assign(data.server, {
        metrics_recording: true,
        metrics_last_sample_ms: now - 500,
        history_times_ms: [now - 500],
        history_breaks: [true],
    });
    await mockPreview(page, data);
    const queries = [];
    const endpoint = new URL('metrics/history', workspace.url).pathname;
    await page.route(url => url.pathname === endpoint, route => {
        const query = Object.fromEntries([...new URL(route.request().url()).searchParams]
            .map(([name, value]) => [name, Number(value)]));
        queries.push(query);
        if (query.raw === 1) {
            return route.fulfill({ status: 422, json: {
                error: 'Too many readings. Choose a shorter range to inspect individual samples.',
            } });
        }
        return route.fulfill({ json: {
            from_ms: query.from_ms, to_ms: query.to_ms, resolution_ms: 500, points: [],
        } });
    });

    try {
        await page.goto(workspace.url);
        await status(page, /CPU\. Metrics range: Live\./);
        await chooseMetricsRange(page, 'CPU', 'Last 30 days');
        await status(page, /CPU\. Metrics range: 30d\..*No metrics were recorded in this range/);
        const presetEnd = queries[0].to_ms;
        assert.notEqual(presetEnd % 1000, 0, 'The preset ends on a fractional second.');
        await chooseMetricsRange(page, 'CPU', 'Inspect samples');
        await status(page, /Inspect samples\. From \(local time\)\. To \(local time\)/);
        await replaceText(page, 650, (await metricsRangeInputs(page))[0], '2026-11-01 01:02');
        await submitMetricsRange(page);
        await status(page, /This local time occurs twice\. Add -04:00 or -05:00 after the time\./);
        await replaceText(page, 650, (await metricsRangeInputs(page))[0], '2026-03-08 02:15 -05:00');
        await submitMetricsRange(page);
        await status(page, /Enter a valid local date and time for each field/);
        assert.equal(queries.length, 1, 'Raw inspection rejects ambiguous and skipped local times.');
        const milliseconds = String(presetEnd % 1000).padStart(3, '0');
        await replaceText(page, 650, (await metricsRangeInputs(page))[0], `2026-11-01 01:55:00.${milliseconds} -04:00`);
        await submitMetricsRange(page);
        await status(page, /CPU\. Metrics range: Raw samples\..*Nov 01 01:55 -04:00 to Nov 01 01:05 -05:00.*Choose a shorter range/);
        const rawRange = { from_ms: presetEnd - 10 * 60 * 1000, to_ms: presetEnd, buckets: 1200, raw: 1 };
        assert.deepEqual(queries[1], rawRange);

        await page.mouse.move(469, 165);
        await settleCanvas(page);
        await page.mouse.wheel(0, -75);
        await status(page, /CPU\. Metrics range: Raw samples\. Zoomed range\..*Choose a shorter range/);
        const zoomedRaw = queries[2];
        assert.equal(zoomedRaw.raw, 1);
        assert.ok(zoomedRaw.from_ms > rawRange.from_ms && zoomedRaw.to_ms < rawRange.to_ms,
            'Scrolling up requests a smaller interval within the raw range.');
        await chooseMetricsRange(page, 'CPU', 'Reset zoom');
        await status(page, /CPU\. Metrics range: Live\./);
        assert.doesNotMatch(await page.locator('#canvas').getAttribute('aria-label'), /Zoomed range\./);
        assert.equal(queries.length, 3, 'Resetting a zoomed raw range returns to Live without requesting the archive.');

        const day = 24 * 60 * 60 * 1000;
        const later = Math.floor(now / 1000) * 1000 + 6 * day;
        await page.clock.setFixedTime(new Date(later));
        await chooseMetricsRange(page, 'CPU', 'Custom range');
        await status(page, customMetricsDialog);
        const setDays = async (side, value) => {
            await replaceText(page, desktop.width / 2 + (side === 'from' ? -133 : 35),
                await customMetricsInputRow(page), value);
        };
        await setDays('from', '31');
        await submitCustomMetricsRange(page);
        await status(page, /Enter a number from 0 to 30/);
        await setDays('from', '5');
        await setDays('to', '5');
        await submitCustomMetricsRange(page);
        await status(page, /From must be more days ago than To\./);
        assert.equal(queries.length, 3, 'Invalid day offsets do not request history.');

        await setDays('from', '10');
        await submitCustomMetricsRange(page);
        await status(page, /CPU\. Metrics range: Custom\..*Oct 28 02:05 -04:00 to Nov 02 01:05 -05:00.*No metrics were recorded/);
        assert.deepEqual(queries[3], { from_ms: later - 10 * day, to_ms: later - 5 * day, buckets: 720 });
    } finally {
        await page.close();
    }
});

test('opens history controls on a narrow touchscreen and retries an archive error', async () => {
    const page = await workspace.browser.newPage({ viewport: portrait, hasTouch: true, isMobile: true });
    const now = Date.UTC(2026, 1, 1, 12);
    await page.clock.setFixedTime(new Date(now));
    const data = fixture();
    Object.assign(data.server, {
        metrics_recording: true,
        metrics_last_sample_ms: now - 500,
        history_times_ms: [now - 1500, now - 1000, now - 500],
        history_breaks: [true, false, false],
    });
    await mockPreview(page, data);
    const queries = [];
    const endpoint = new URL('metrics/history', workspace.url).pathname;
    await page.route(url => url.pathname === endpoint, route => {
        const query = Object.fromEntries(new URL(route.request().url()).searchParams);
        queries.push(query);
        if (queries.length === 1) {
            return route.fulfill({ status: 503, json: { error: 'The shared archive is unavailable.' } });
        }
        return route.fulfill({ json: {
            from_ms: Number(query.from_ms), to_ms: Number(query.to_ms), resolution_ms: 500, points: [],
        } });
    });
    try {
        await page.goto(workspace.url);
        await status(page, /CPU\. Metrics range: Live\./);
        await chooseMetricsRange(page, 'CPU', 'Last 7 days', true);
        await status(page, /CPU\. Metrics range: 7d\..*The shared archive is unavailable\./);
        await chooseMetricsRange(page, 'CPU', 'Refresh', true);
        await status(page, /CPU\. Metrics range: 7d\..*No metrics were recorded in this range\./);
        const week = { from_ms: String(now - 7 * 24 * 60 * 60 * 1000), to_ms: String(now), buckets: '720' };
        assert.deepEqual(queries, [week, week]);
        await chooseMetricsRange(page, 'CPU', 'Custom range', true);
        await status(page, customMetricsDialog);
        const tap = (x, y) => page.touchscreen.tap(x, y);
        await tap(portrait.width / 2 - 21, await customMetricsInputRow(page));
        await submitCustomMetricsRange(page, tap);
        await status(page, /CPU\. Metrics range: Custom\..*No metrics were recorded in this range/);
        assert.deepEqual(queries[2], { ...week, from_ms: String(now - 8 * 24 * 60 * 60 * 1000) });
        await chooseMetricsRange(page, 'CPU', 'Inspect samples', true);
        await status(page, /Inspect samples\. From \(local time\)\. To \(local time\)/);
        const { bottom } = await dialogFrame(page, 300);
        await tap(portrait.width / 2, bottom - 25);
        await chooseMetricsRange(page, 'CPU', 'Reset zoom', true);
        await status(page, /CPU\. Metrics range: Live\./);
        assert.equal(queries.length, 3, 'Resetting an unzoomed custom range returns to Live without requesting the archive.');
    } finally {
        await page.close();
    }
});

for (const [reason, corrupt] of [
    ['the declared length exceeds the limit', frame => {
        frame.writeUInt32BE(16 * 1024 * 1024 + 1);
        return frame;
    }],
    ['the compressed stream is truncated', frame => frame.subarray(0, -1)],
]) {
    test(`decodes Brotli workspace snapshots and falls back to HTTP when ${reason}`, async () => {
        const page = await workspace.browser.newPage({ viewport: desktop });
        const data = fixture();
        const preview = await mockPreview(page, data);
        const snapshot = cpu => ({ type: 'snapshot', data: { ...data, server: { ...data.server, cpu_percent: cpu } } });
        let httpPolls = 0;
        await page.route(url => url.pathname.endsWith('/api/workspace'), route => {
            ++httpPolls;
            return route.fulfill({ json: { ...snapshot(42), workspace_id: 'fallback-workspace', users_roster: false } });
        });
        try {
            await page.goto(workspace.url);
            await waitForServerStatus(page);

            const json = Buffer.from(JSON.stringify(snapshot(75)));
            const length = Buffer.alloc(4);
            length.writeUInt32BE(json.length);
            const frame = Buffer.concat([length, brotliCompressSync(json)]);
            await preview.sendBinary(frame);
            await status(page, /Wave Server Status.*CPU 75\.0%/);
            assert.equal(httpPolls, 0);

            await preview.sendBinary(corrupt(frame));
            await status(page, /Wave Server Status.*CPU 42\.0%/);
            assert.ok(httpPolls > 0);
        } finally {
            await page.close();
        }
    });
}

test('saves donation choices by mouse and touch and shows the 30-day reminder', async () => {
    const page = await workspace.browser.newPage({ viewport: desktop, hasTouch: true });
    const data = fixture();
    const preview = await mockPreview(page, data);
    const responseWidth = 420;
    const pickerWidth = 737;
    const choices = /Did you donate to the project in the past 30 days\? No donation\. 1 USD\. 3 USD\. 5 USD\. 10 USD\. 15 USD\. 30 USD\. 50\+ USD\./;
    const inlineChoices = page.getByRole('img', { name: choices });
    const picker = page.getByRole('img', { name: /Change answer.*Cancel\./ });
    const reminder = page.getByRole('img', { name: /The sidebar badge will remind you in 30 days\./ });
    const modal = page.getByRole('img', { name: /Donation response/ });
    const nextReminder = page.getByRole('img', { name: /Next reminder/ });
    const clickAt = (x, y) => click(page, x, y);
    const tapAt = async (x, y) => {
        await page.touchscreen.tap(x, y);
        await settleCanvas(page);
    };
    const expectBadge = text => page.waitForFunction(text =>
        document.getElementById('navigation').getAttribute('aria-description') === text, text, { timeout });
    const dialogBody = dialogWidth => {
        const { width } = page.viewportSize();
        const outerWidth = Math.min(dialogWidth, width - 24);
        const left = Math.floor((width - outerWidth) / 2) + 12;
        return { left, right: left + outerWidth - 24 };
    };
    const expectSummary = async (label, date) => {
        await status(page, `Saved answer is ${label}.${date ? ` Next reminder ${date} (UTC).` : ''} Change answer.`);
        assert.equal(await inlineChoices.count(), 0, 'A current answer hides the inline options.');
        assert.equal(await nextReminder.count(), date ? 1 : 0);
    };
    const choiceGrid = async ({ left, right, top, bottom }) => {
        const rows = await verticalRuns(page, left + 5, top, bottom, buttonFace, 48);
        const cells = [];
        for (const [rowTop, rowBottom] of rows) {
            const columns = await horizontalRuns(page, rowTop + 3, left, right, buttonFace, 56);
            cells.push(...columns.map(([start, end]) => [Math.floor((start + end) / 2),
                Math.floor((rowTop + rowBottom) / 2)]));
        }
        assert.equal(cells.length, 8, 'All eight donation buttons are visible.');
        return { cells, rows };
    };
    const openChangeAnswer = async (activate, left, scanTop) => {
        const [button] = await verticalRuns(page, left, scanTop, 580, buttonFace, 26);
        assert.ok(button, 'Change answer is available below the summary.');
        await activate(left, Math.floor((button[0] + button[1]) / 2));
        await picker.waitFor({ timeout });
        await status(page, choices);
        await page.mouse.move(0, 0);
        await settleCanvas(page);
    };
    const modalChoices = async (touch = false) => {
        const { top, bottom } = await dialogFrame(page, 30);
        const { width } = page.viewportSize();
        if (touch) {
            // Move the last touch from the opening button onto the noninteractive title bar.
            await tapAt(Math.floor(width / 2), top + 12);
        }
        return choiceGrid({ ...dialogBody(pickerWidth), top: top + 35, bottom: bottom - 45 });
    };
    const activateDonateLink = async (left, top, bottom) => {
        await status(page, /Donate link\./);
        const description = await page.locator('#canvas').getAttribute('aria-label');
        assert.equal(description.split('Donate link.').length, 2, 'The donation link is announced once.');
        const openedBefore = await page.evaluate(() => window.openedLinks.length);
        await clickAt(left + 16, Math.floor((top + bottom) / 2));
        const opened = await page.evaluate(() => window.openedLinks);
        assert.deepEqual(opened.slice(openedBefore), [
            ['https://radkesvat-support.vercel.app/#support', '_blank', 'noopener,noreferrer'],
        ]);
    };
    const respond = async ({ key, label, position, activate = clickAt, answeredAt = '2027-01-15T13:00:00Z',
        remindAt = '2027-02-14T13:00:00Z', date = '27/02/14' }) => {
        const isDonation = key !== 'no';
        const index = preview.actions.length;
        await activate(...position);
        const request = await preview.action(index);
        assertRequest(request.request, { action: 'apply_donation', answer: key });
        await modal.waitFor({ timeout });
        assert.equal(await picker.count(), 0, 'The donation response replaces the choice dialog.');
        await status(page, isDonation ? /Thank you for supporting the project!/ : /The project is free\. No problem\./);
        await status(page, /Operation in progress\./);
        assert.equal(await reminder.count(), 0);
        data.settings.donation = {
            answer: key, answered_at: answeredAt, reminder_due: false,
            ...(isDonation ? { next_reminder_at: remindAt } : {}),
        };
        request.reply();
        await status(page, `Saved answer is ${label}.`);
        if (isDonation) {
            await reminder.waitFor({ timeout });
        } else {
            assert.equal(await reminder.count(), 0);
            const { top } = await dialogFrame(page, 30);
            const { left } = dialogBody(responseWidth);
            await activateDonateLink(left + 64, top + 53, top + 78);
        }
        await confirmDialog(page, activate, responseWidth, 30);
        await modal.waitFor({ state: 'hidden', timeout });
        await expectBadge(isDonation ? 'Donator' : 'no donation');
        await expectSummary(label, isDonation ? date : undefined);
    };

    try {
        await page.addInitScript(() => {
            window.openedLinks = [];
            window.open = (...args) => {
                window.openedLinks.push(args);
                return null;
            };
        });
        await page.goto(workspace.url);
        await waitForServerStatus(page);
        await expectBadge('no donation');
        await openView(page, 'About');
        await status(page, choices);
        assert.equal(preview.actions.length, 0, 'Opening About leaves the question unanswered.');

        const inline = await choiceGrid({ left: 198, right: 1256, top: 113, bottom: 415 });
        const lastRow = inline.rows.at(-1)[1];
        await activateDonateLink(198, lastRow, lastRow + 30);
        await respond({ key: '1', label: '1 USD', position: inline.cells[1], answeredAt: '2026-12-31T23:30:00Z',
            remindAt: '2027-01-30T23:30:00Z', date: '27/01/30' });
        await openChangeAnswer(clickAt, 203, 113);
        const desktopPicker = await modalChoices();
        await confirmDialog(page, clickAt, pickerWidth, 30);
        await picker.waitFor({ state: 'hidden', timeout });
        await expectSummary('1 USD', '27/01/30');
        assert.equal(preview.actions.length, 1, 'Cancel preserves the saved answer.');

        await page.reload();
        await waitForServerStatus(page);
        await expectBadge('Donator');
        await openView(page, 'About');
        await expectSummary('1 USD', '27/01/30');
        assert.equal(preview.actions.length, 1, 'Reloading restores the saved answer.');

        await openChangeAnswer(clickAt, 203, 113);
        await respond({ key: 'no', label: 'No donation', position: desktopPicker.cells[0] });

        await page.setViewportSize(portrait);
        await settleCanvas(page);
        await openChangeAnswer(tapAt, 25, 245 + donationSlotHeight);
        const touchPicker = await modalChoices(true);
        await respond({ key: '50_plus', label: '50+ USD', position: touchPicker.cells[7], activate: tapAt });

        delete data.settings.donation.next_reminder_at;
        data.settings.donation.reminder_due = true;
        await preview.broadcast();
        await expectBadge('donation?');
        await status(page, choices);
        await status(page, 'Last answer was 50+ USD.');
        assert.equal(await nextReminder.count(), 0);
        assert.equal(preview.actions.length, 3, 'The reminder does not submit an answer.');
    } finally {
        await page.close();
    }
});

test('shows the Tools demo section only when enabled in the build', async () => {
    const page = await workspace.browser.newPage({ viewport: desktop });
    const showDemos = process.env.WAVE_EXPECT_UI_DEMOS === '1';
    try {
        await mockPreview(page, fixture());
        await page.goto(workspace.url);
        await waitForServerStatus(page);
        await openView(page, 'About');
        await page.getByRole('button', { name: 'Tools', exact: true }).focus();
        await page.keyboard.press('Enter');
        await page.locator('#tools[aria-expanded="true"]').waitFor({ timeout });
        await settleCanvas(page);

        const demoRows = await verticalRuns(page, 340, 127, 167, [43, 39, 48], 20);
        assert.equal(demoRows.length > 0, showDemos);
    } finally {
        await page.close();
    }
});

test('opens the Mini keyboard from desktop Tools and copies the composed text', async () => {
    const page = await workspace.browser.newPage({ viewport: desktop, permissions: ['clipboard-read', 'clipboard-write'] });
    try {
        await mockPreview(page, fixture());
        await page.goto(workspace.url);
        await waitForServerStatus(page);
        const keyboard = page.locator('#wave-keyboard');
        assert.equal(await keyboard.isVisible(), false);
        await page.getByRole('button', { name: 'Tools', exact: true }).focus();
        await page.keyboard.press('Enter');
        await page.locator('#tools[aria-expanded="true"]').waitFor({ timeout });
        await click(page, 230, 103);
        await keyboard.waitFor({ timeout });
        assert.equal(await page.locator('#wave-text-input').evaluate(input => input === document.activeElement), true);

        for (const name of ['Shift', 'W', 'a']) {
            await keyboard.getByRole('button', { name, exact: true }).click({ timeout });
        }
        await page.evaluate(() => navigator.clipboard.writeText(''));
        const frame = await dialogFrame(page);
        const [leftEdge] = await horizontalRuns(page, frame.top + 10, 0, desktop.width, [138, 132, 149]);
        assert.ok(leftEdge, 'The scratch dialog has a visible border.');
        const copyX = leftEdge[0] + 18;
        const [copy] = await verticalRuns(page, copyX, frame.top + 40, frame.bottom - 45, buttonFace, 20);
        assert.ok(copy, 'The scratch dialog keeps its Copy button.');
        await page.mouse.move(copyX, (copy[0] + copy[1]) / 2);
        await page.mouse.down();
        await settleCanvas(page);
        await page.mouse.up();
        await page.waitForFunction(async () => await navigator.clipboard.readText() === 'Wa', undefined, { timeout });
    } finally {
        await page.close();
    }
});

test('applies the Light theme to the canvas and Console and restores it on reload', async () => {
    const page = await workspace.browser.newPage({ viewport: desktop });
    const data = fixture();
    const preview = await mockPreview(page, data);
    try {
        await page.goto(workspace.url);
        await waitForServerStatus(page);
        await waitForTheme(page, '080c10');
        await selectPanelTheme(page, 'Light');
        await acknowledgeThemeSave(preview, data, 0, 'light');
        await waitForTheme(page, 'f0f2f7');
        await settleCanvas(page);
        assert.deepEqual(await verticalRuns(page, 11, 68, 86, [249, 250, 253]), [[68, 86]],
            'Light mode recolors the canvas sidebar.');
        assert.equal(await page.evaluate(() => getComputedStyle(document.documentElement).colorScheme), 'light');
        await click(page, 130, 24);
        await openView(page, 'Console');
        const terminal = page.locator('#wave-console');
        await terminal.waitFor({ state: 'visible', timeout });
        assert.equal(await terminal.evaluate(element => getComputedStyle(element).backgroundColor), 'rgb(249, 250, 253)');

        await page.reload();
        await waitForServerStatus(page);
        await waitForTheme(page, 'f0f2f7');
        assert.equal(preview.actions.length, 1, 'Reload restores the saved theme without sending another save.');
    } finally {
        await page.close();
    }
});

test('keeps the latest theme visible and saves it after a delayed acknowledgement', async () => {
    const page = await workspace.browser.newPage({ viewport: desktop });
    const data = fixture();
    data.settings.theme = 'default';
    const preview = await mockPreview(page, data);
    try {
        await page.goto(workspace.url);
        await waitForServerStatus(page);
        await selectPanelTheme(page, 'Light');
        await waitForTheme(page, 'f0f2f7');
        const firstSave = await preview.action(0);
        const firstId = assertRequest(firstSave.request, { action: 'apply_theme', theme: 'light' });

        await selectPanelTheme(page, 'Darker');
        await waitForTheme(page, '08090b');
        data.server.cpu_percent = 41;
        await preview.broadcast();
        await status(page, /CPU 41\.0%/);
        assert.equal((await page.locator('meta[name="theme-color"]').getAttribute('content')).toLowerCase(), '#08090b',
            'A snapshot with the previous saved theme leaves the latest selection visible.');

        await selectPanelTheme(page, 'Default');
        await waitForTheme(page, '080c10');
        await settleCanvas(page);
        assert.equal(preview.actions.length, 1, 'Only one theme save is sent while its reply is pending.');
        await page.evaluate(() => {
            const meta = document.querySelector('meta[name="theme-color"]');
            window.themeColors = [meta.content];
            const observer = new MutationObserver(records => {
                window.themeColors.push(...records.map(record => record.oldValue), meta.content);
            });
            observer.observe(meta, { attributeFilter: ['content'], attributeOldValue: true });
        });

        data.settings.theme = 'light';
        firstSave.reply();
        const latestSave = await preview.action(1);
        const latestId = assertRequest(latestSave.request, { action: 'apply_theme', theme: 'default' });
        assert.ok(latestId > firstId);
        data.settings.theme = 'default';
        latestSave.reply();
        await settleCanvas(page);
        const visibleColors = await page.evaluate(() => [...new Set(window.themeColors.map(color => color.toLowerCase()))]);
        assert.deepEqual(visibleColors, ['#080c10'], 'The old Light acknowledgement never replaces Default on screen.');
        assert.equal(preview.actions.length, 2, 'Only the first and newest selections are saved.');
    } finally {
        await page.close();
    }
});

test('scrolls stacked Server Status inside the desktop workspace and uses page scrolling on compact screens', async () => {
    const classicBrowser = await chromium.launch({
        args: ['--enable-unsafe-swiftshader'],
        ignoreDefaultArgs: ['--hide-scrollbars'],
    });
    try {
        const page = await classicBrowser.newPage({ viewport: coreDesktop });
        await mockPreview(page, fixture());
        await page.goto(workspace.url);
        await waitForServerStatus(page);
        await page.waitForFunction(() => document.documentElement.classList.contains('classic-scrollbars'),
            undefined, { timeout });
        await settleCanvas(page);
        const divider = [61, 58, 67];
        assert.deepEqual(await horizontalRuns(page, 58, 188, 1270, divider, 20), [],
            'The Server Status pane has no visible outer border.');
        assert.deepEqual(await horizontalRuns(page, 67, 188, 1270, divider, 20), [[208, 714], [744, 1250]],
            'The CPU and Memory card outlines retain their positions and widths.');

        const canvas = page.locator('#canvas');
        const expectFullWidth = async ({ width, height }) => {
            await page.waitForFunction(({ width, height }) => document.documentElement.scrollHeight === height &&
                document.querySelector('#canvas').getBoundingClientRect().width === width, { width, height }, { timeout });
        };
        const columns = { width: 890, height: 800 };
        const stacked = { ...columns, width: 860 };
        await page.setViewportSize(stacked);
        await expectFullWidth(stacked);
        await settleCanvas(page);
        const chartBands = () => verticalRuns(page, 215, 60, 550, [43, 39, 48], 14);
        const initialBands = await chartBands();
        assert.ok(initialBands.length, 'Expected the stacked card title bands.');
        await page.mouse.move(420, 350);
        await page.mouse.wheel(0, 450);
        await settleCanvas(page);
        assert.notDeepEqual(await chartBands(), initialBands, 'Wheel scrolling moves the stacked cards.');
        assert.equal(await page.evaluate(() => scrollY), 0, 'The desktop document stays in place.');

        await page.setViewportSize({ ...columns, width: 700 });
        await page.waitForFunction(() => document.documentElement.scrollHeight > innerHeight &&
            document.documentElement.clientWidth < innerWidth, undefined, { timeout });
        await settleCanvas(page);
        const { width, scrollWidth } = await page.evaluate(() => ({
            width: document.documentElement.clientWidth,
            scrollWidth: document.documentElement.scrollWidth,
        }));
        assert.equal((await canvas.boundingBox()).width, width);
        assert.equal(scrollWidth, width);
        await page.mouse.move(420, 350);
        await page.mouse.wheel(0, 450);
        await page.waitForFunction(() => scrollY > 0, undefined, { timeout });

        await page.setViewportSize(columns);
        await page.waitForFunction(() => scrollY === 0 && document.documentElement.scrollHeight === innerHeight,
            undefined, { timeout });
        await expectFullWidth(columns);
    } finally {
        await classicBrowser.close();
    }
});

test('filters Logs by source for display, search, and clipboard copy', async () => {
    const page = await workspace.browser.newPage({ viewport: desktop, permissions: ['clipboard-read', 'clipboard-write'] });
    const toolbarY = 613;
    const filters = [
        ['panel', 'Panel', 307], ['core', 'Core', 378], ['dns', 'DNS', 444],
        ['network', 'Network', 536], ['internal', 'Internal', 625],
    ];
    const data = fixture();
    data.logs = filters.map(([source], index) => ({
        source, ts: '09:41:02', level: 'warning', message: `Fixture log ${index + 1}`,
    }));
    const lines = data.logs.map(({ ts, level, message }, index) => `${ts} [${filters[index][1]}] [${level}] ${message}`);
    const copy = async () => {
        await page.evaluate(() => navigator.clipboard.writeText(''));
        await click(page, 813, toolbarY);
        await page.waitForFunction(async () => (await navigator.clipboard.readText()).length > 0, null, { timeout });
        return (await page.evaluate(() => navigator.clipboard.readText())).trimEnd().split('\n');
    };
    await mockPreview(page, data);
    try {
        await page.goto(workspace.url);
        await openView(page, 'About');
        await status(page, /5 log entries\./);
        await settleCanvas(page);
        const divider = [61, 58, 67];
        assert.deepEqual(await verticalRuns(page, 1150, 620, 790, divider), [[632, 633], [785, 786], [789, 790]],
            'The Logs frame has one-pixel strokes and the same bottom inset as the charts.');
        assert.deepEqual(await horizontalRuns(page, 632, 184, 1272, divider, 10), [[193, 1265]],
            'The Logs frame has the same side inset as the charts.');
        assert.deepEqual(await horizontalRuns(page, 785, 184, 1272, divider, 10), [[202, 1256]],
            'The Logs frame rounds both bottom corners.');
        await page.mouse.move(1084, toolbarY + 6);
        await status(page, /Use spaces to require all terms, commas to match alternatives/);
        await page.mouse.move(0, 0);
        await click(page, 663, toolbarY);
        await page.mouse.move(794, toolbarY + 23);
        await status(page, /Follow new entries while you are at the bottom of Logs/);
        await page.keyboard.press('Escape');
        assert.deepEqual(await copy(), lines);
        for (const [index, [, , x]] of filters.entries()) {
            await click(page, x, toolbarY);
            await status(page, /4 log entries\./);
            assert.deepEqual(await copy(), lines.filter((_, row) => row !== index));
            await click(page, x, toolbarY);
        }
        await replaceText(page, 921, toolbarY, 'dns');
        await status(page, /1 log entr(?:y|ies)\. Latest log: Fixture log 3/);
        assert.deepEqual(await copy(), [lines[2]]);
        await click(page, 411, toolbarY); // The DNS label also toggles its checkbox.
        await status(page, /0 log entries\./);
    } finally {
        await page.close();
    }
});

test('installs, retries, starts, restarts, and stops WaterWall from Server Status', async () => {
    const page = await workspace.browser.newPage({ viewport: coreDesktop });
    const data = fixture('missing');
    const core = data.server.core;
    const preview = await mockPreview(page, data);
    const press = action => lifecycleButton(page, action);
    const progress = /Operation in progress\./;
    const progressIndicator = page.getByRole('img', { name: progress });
    try {
        await page.goto(workspace.url);
        await openView(page, 'Server Status');
        await status(page, /WaterWall core missing\. Target core version 1\.6\.0\./);

        await press('install');
        const install = await preview.action(0);
        const firstId = assertRequest(install.request, { action: 'install_core' });
        await progressIndicator.waitFor({ timeout });
        await press('install');
        assert.equal(preview.actions.length, 1, 'An install waiting for acknowledgement cannot be sent twice.');
        core.state = 'installing';
        install.reply({ feedback: 'Installing WaterWall.', feedback_in_logs_only: true, level: 'info' });
        await status(page, /WaterWall core installing.*Operation in progress\./);
        await expectLoggedOnce(page, 'Installing WaterWall.');
        await press('install');
        assert.equal(preview.actions.length, 1, 'Installation cannot restart while in progress.');
        core.state = 'missing';
        const installationError = 'The WaterWall archive failed its SHA-256 check.';
        core.error = installationError + '\nCheck the installation logs.'.repeat(24);
        data.logs.push({ source: 'panel', ts: '09:41:04', level: 'error', message: core.error });
        await preview.broadcast();
        await status(page, /WaterWall core missing\. Target core version/);
        await expectLoggedOnce(page, installationError);
        await progressIndicator.waitFor({ state: 'hidden', timeout });

        await press('install');
        const retry = await preview.action(1);
        assert.notEqual(assertRequest(retry.request, { action: 'install_core' }), firstId);
        delete core.error;
        core.state = 'stopped';
        retry.reply();
        await status(page, /WaterWall core stopped/);
        await press('restart');
        assert.equal(await page.locator('#panel-controls').evaluate(controls => controls.inert), false);
        await press('start');
        const start = await preview.action(2);
        assertRequest(start.request, { action: 'start_core' });
        await progressIndicator.waitFor({ timeout });
        core.state = 'starting';
        start.reply();
        await status(page, /WaterWall core starting.*Operation in progress\./);
        core.state = 'running';
        await preview.broadcast();
        await status(page, /WaterWall core running/);
        await progressIndicator.waitFor({ state: 'hidden', timeout });

        await press('restart');
        await status(page, /Confirm restart\./);
        assert.equal(preview.actions.length, 3, 'Opening the confirmation leaves WaterWall running.');
        await click(page, 670, (await dialogFrame(page)).bottom - 25);
        await page.waitForFunction(() => !document.getElementById('panel-controls').inert);
        assert.equal(preview.actions.length, 3, 'Cancelling does not restart WaterWall.');

        await press('restart');
        await status(page, /Confirm restart\./);
        await confirmDialog(page, (x, y) => click(page, x, y));
        const interrupted = await preview.action(3);
        assertRequest(interrupted.request, { action: 'restart_core' });
        await status(page, /Confirm restart\..*Operation in progress\./);
        await preview.disconnect();
        await status(page, /Preview disconnected\. Showing last reported values\./);
        await page.waitForFunction(() => !document.getElementById('panel-controls').inert);
        await progressIndicator.waitFor({ state: 'hidden', timeout });
        const transportError = 'Request to restart core: The connection closed before Wave confirmed the request.';
        await expectLoggedOnce(page, transportError);
        await status(page, /4 log entries\. Latest log: Request to restart core/);

        const reconnected = 'Preview fixture reconnected.';
        data.logs.push({ source: 'panel', ts: '09:41:05', level: 'success', message: reconnected });
        const reconnectRows = await verticalRuns(page, 510, 400, 820, [69, 64, 79], 20);
        assert.ok(reconnectRows.length, 'Expected the Reconnect control.');
        const [top, bottom] = reconnectRows.at(-1);
        await click(page, 510, (top + bottom) / 2);
        await expectLoggedOnce(page, reconnected);
        await status(page, /5 log entries\. Latest log: Preview fixture reconnected\./);

        await press('restart');
        await status(page, /Confirm restart\./);
        await confirmDialog(page, (x, y) => click(page, x, y));
        const restart = await preview.action(4);
        assertRequest(restart.request, { action: 'restart_core' });
        await status(page, /Confirm restart\..*Operation in progress\./);
        core.state = 'stopping';
        restart.reply();
        await status(page, /WaterWall core stopping.*Confirm restart\..*Operation in progress\./);
        core.state = 'starting';
        await preview.broadcast();
        await status(page, /WaterWall core starting.*Confirm restart\..*Operation in progress\./);
        assert.equal(await page.locator('#panel-controls').evaluate(controls => controls.inert), true);
        assert.equal(preview.actions.length, 5, 'Restart remains one operation across both transitional states.');
        core.state = 'running';
        await preview.broadcast();
        await status(page, /WaterWall core running/);
        await page.waitForFunction(() => !document.getElementById('panel-controls').inert);
        await progressIndicator.waitFor({ state: 'hidden', timeout });

        await press('stop');
        await status(page, /Confirm stop/);
        assert.equal(preview.actions.length, 5, 'Opening the confirmation leaves WaterWall running.');
        await confirmDialog(page, (x, y) => click(page, x, y));
        const stop = await preview.action(5);
        assertRequest(stop.request, { action: 'stop_core' });
        await status(page, /Confirm stop\..*Operation in progress\./);
        core.state = 'stopped';
        stop.reply();
        await status(page, /WaterWall core stopped/);
        await page.waitForFunction(() => !document.getElementById('panel-controls').inert);
        await progressIndicator.waitFor({ state: 'hidden', timeout });

        const clearLogs = () => click(page, 753, 849);
        await clearLogs();
        const cleared = await preview.action(6);
        assertRequest(cleared.request, { action: 'clear_logs' });
        await status(page, /5 log entries\. Latest log: Preview fixture reconnected\..*Operation in progress\./);
        await clearLogs();
        assert.equal(preview.actions.length, 7, 'Clear sends one request while waiting for acknowledgement.');
        data.logs = [];
        cleared.reply({ feedback: 'Logs cleared.' });
        await status(page, /0 log entries\./);
        await progressIndicator.waitFor({ state: 'hidden', timeout });
    } finally {
        await page.close();
    }
});

test('shows a wrapped config startup error in Panel Controls', async () => {
    const page = await workspace.browser.newPage({ viewport: portrait, hasTouch: true, isMobile: true });
    const data = fixture('stopped');
    const core = data.server.core;
    const preview = await mockPreview(page, data);
    const message = 'Config "Imported home gateway" contains WaterWall variables or JSON comments. ' +
        'Resolve the variables and remove the comments, then try again.';
    try {
        await page.goto(workspace.url);
        await waitForServerStatus(page);
        await settleCanvas(page);
        const height = await page.locator('#canvas').evaluate(canvas => canvas.clientHeight);

        core.startup_error = message;
        await preview.broadcast();
        await status(page, `Panel Controls. WaterWall core stopped. ${message}`);
        await page.waitForFunction(previous => document.getElementById('canvas').clientHeight > previous + 20,
            height, { timeout });

        delete core.startup_error;
        core.state = 'starting';
        await preview.broadcast();
        await status(page, /Panel Controls\. WaterWall core starting\. Target core version/);
        await page.waitForFunction(previous => document.getElementById('canvas').clientHeight === previous,
            height, { timeout });
    } finally {
        await page.close();
    }
});

test('confirms core start with unsaved config drafts and waits for successful saves', async () => {
    const page = await workspace.browser.newPage({ viewport: coreDesktop });
    const data = fixture('stopped');
    const [enabled] = data.server.core.configs;
    enabled.active = false;
    const disabled = { id: 2, name: 'Lab', enabled: false, active: false };
    data.server.core.configs.push(disabled);
    const preview = await mockPreview(page, data);
    const dialogWidth = 500;
    const controls = page.locator('#panel-controls');
    let nextAction = 0;
    const openConfig = async name => {
        await page.getByRole('link', { name, exact: true }).press('Enter');
        await status(page, new RegExp(`^Wave Config ${name}\\.`));
    };
    const editDraft = async ({ id, name }) => {
        const node = { name: 'sink', type: 'BlackHole', settings: {}, 'panel-settings': { x: 26, y: 26 } };
        await openConfig(name);
        const load = await preview.action(nextAction++);
        assertRequest(load.request, { action: 'get_core_config', id });
        load.reply({ result: { config: { name, nodes: [node] }, revision: `loaded-${id}`, editable: true } });
        await status(page, /Nodes tab\. Nodes\. 1 node\./);
        const { left, top } = await graphCanvasBounds(page);
        await page.mouse.move(left + 100, top + 55);
        await page.mouse.down();
        await settleCanvas(page);
        await page.mouse.move(left + 136, top + 79);
        await settleCanvas(page);
        await page.mouse.up();
        await status(page, /Unsaved changes\./);
        return { name, nodes: [{ ...node, 'panel-settings': { x: 62, y: 50 } }] };
    };
    const openStart = async names => {
        await openView(page, 'Server Status');
        await lifecycleButton(page, 'start');
        await status(page, names);
        assert.equal(preview.actions.length, nextAction, 'Opening the dialog sends no request.');
    };
    const dialogButtons = async color => {
        await page.mouse.move(0, 0);
        const y = (await dialogFrame(page)).bottom - 15;
        const left = (coreDesktop.width - dialogWidth) / 2;
        const buttons = await horizontalRuns(page, y, left, left + dialogWidth, color, 40);
        return { buttons, y };
    };
    const choose = async index => {
        const { buttons, y } = await dialogButtons(buttonFace);
        assert.equal(buttons.length, 3, 'Expected the three start confirmation choices.');
        await click(page, (buttons[index][0] + buttons[index][1]) / 2, y);
    };
    const saveAndStart = () => confirmDialog(page, (x, y) => click(page, x, y), dialogWidth);
    const expectSave = async (id, config) => {
        const save = await preview.action(nextAction++);
        assertRequest(save.request, { action: 'save_core_config', id, revision: `loaded-${id}`, config });
        await status(page, /Operation in progress\./);
        assert.equal(preview.actions.length, nextAction, 'Wave waits for this save before continuing.');
        return save;
    };
    const bothDrafts = /Configs 'Default', 'Lab' have unsaved changes\./;
    try {
        await page.goto(workspace.url);
        const firstDraft = await editDraft(enabled);
        await openStart(/Config 'Default' has unsaved changes\./);
        await choose(0); // Cancel
        await page.waitForFunction(() => !document.getElementById('panel-controls').inert);
        assert.equal(preview.actions.length, nextAction, 'Cancel keeps the draft and the core stopped.');

        const secondDraft = await editDraft(disabled);
        await openStart(bothDrafts);
        await choose(1); // Start with saved configs
        const skipped = await preview.action(nextAction++);
        assertRequest(skipped.request, { action: 'start_core' });
        skipped.reply();
        await page.getByRole('img', { name: /Operation in progress\./ }).waitFor({ state: 'hidden', timeout });

        await openStart(bothDrafts);
        await saveAndStart();
        const firstSave = await expectSave(enabled.id, firstDraft);
        const { buttons: disabledActions } = await dialogButtons(disabledButtonFace);
        assert.equal(disabledActions.length, 3, 'All three dialog actions show their disabled face while saving.');
        firstSave.reply({ result: { config: firstDraft, revision: 'saved-default' } });
        const secondSave = await expectSave(disabled.id, secondDraft);
        secondSave.reply({ ok: false, feedback: 'Could not save the config file.', feedback_in_logs_only: true });
        await status(page, /Could not save config 'Lab'\. Check Logs before retrying\./);
        await expectLoggedOnce(page, 'Could not save the config file.');
        assert.equal(await controls.evaluate(node => node.inert), true, 'A failed save keeps the dialog open.');
        assert.equal(preview.actions.length, nextAction, 'A failed save does not start the core.');

        await saveAndStart();
        const retry = await expectSave(disabled.id, secondDraft);
        retry.reply({ result: { config: secondDraft, revision: 'saved-lab' } });
        const started = await preview.action(nextAction++);
        assertRequest(started.request, { action: 'start_core' });
        data.server.core.state = 'running';
        enabled.active = true;
        started.reply();
        await status(page, /WaterWall core running\./);
        await openConfig(disabled.name);
        assert.doesNotMatch(await page.locator('#canvas').getAttribute('aria-label'), /Unsaved changes\./);
        assert.equal(preview.actions.length, nextAction, 'Starting and saving settle the existing draft.');
    } finally {
        await page.close();
    }
});

test('checks for WaterWall releases and switches core versions only after stopping', async () => {
    const page = await workspace.browser.newPage({ viewport: coreDesktop });
    const data = fixture();
    data.server.version = '9.4.2';
    const { core, panel } = data.server;
    const preview = await mockPreview(page, data);
    const newVersion = '1.6.1';
    const initialRevision = 1;
    const updatedRevision = 2;
    try {
        await page.goto(workspace.url);
        await openView(page, 'Server Status');
        await status(page, /WaterWall core running\. Target core version 1\.6\.0\./);
        await preview.broadcast({ schematic_revision: initialRevision });
        const running = await versionControls(page);
        await click(page, 525, running.checkY);
        const checking = await preview.action(0);
        assertRequest(checking.request, { action: 'check_updates', schematic_revision: initialRevision });
        data.server.checking_updates = true;
        core.checking_updates = true;
        panel.checking_updates = true;
        checking.reply();
        await status(page, /Checking for updates\..*Operation in progress\./);
        await click(page, 525, running.checkY);
        assert.equal(preview.actions.length, 1, 'The check stays disabled while discovery runs.');

        Object.assign(core, {
            checking_updates: false, latest_version: newVersion, update_available: true,
            available_versions: [...core.available_versions, newVersion],
        });
        panel.checking_updates = false;
        panel.update_check_generation++;
        data.server.checking_updates = false;
        await preview.broadcast();
        await page.getByRole('img', { name: /Checking for updates\./ }).waitFor({ state: 'hidden', timeout });
        await click(page, 590, running.pickerY);
        await click(page, 590, running.pickerBottom + 58);
        await status(page, /Target core version 1\.6\.1\..*Stop WaterWall before changing its version\./);
        await click(page, 525, running.changeY);
        assert.equal(preview.actions.length, 1, 'Running WaterWall blocks an update.');
        assert.equal(await page.locator('#panel-controls').evaluate(controls => controls.inert), false);

        await lifecycleButton(page, 'stop');
        await status(page, /Confirm stop\./);
        await confirmDialog(page, (x, y) => click(page, x, y));
        const stop = await preview.action(1);
        assertRequest(stop.request, { action: 'stop_core', schematic_revision: initialRevision });
        core.state = 'stopped';
        stop.reply();
        await status(page, /WaterWall core stopped\./);
        await page.waitForFunction(() => !document.getElementById('panel-controls').inert);
        const stopped = await versionControls(page);
        await click(page, 525, stopped.changeY);
        await status(page, /Confirm core version change to 1\.6\.1\./);
        assert.equal(preview.actions.length, 2, 'Choosing a version waits for confirmation.');
        await confirmDialog(page, (x, y) => click(page, x, y));
        const update = await preview.action(2);
        assertRequest(update.request, { action: 'update_core', version: newVersion, schematic_revision: initialRevision });
        core.update_target = newVersion;
        update.reply();
        await status(page, /Updating core to 1\.6\.1\..*Confirm core version change to 1\.6\.1\..*Operation in progress\./);
        assert.equal(await page.locator('#panel-controls').evaluate(controls => controls.inert), true);

        delete core.update_target;
        const failure = 'The WaterWall archive failed verification.';
        core.update_error = failure;
        data.logs.push({ source: 'panel', ts: '09:41:04', level: 'error', message: failure });
        await preview.broadcast();
        await expectLoggedOnce(page, failure);
        await status(page, /Server Information\..*Core version 1\.6\.0\..*Panel Controls\..*Target core version 1\.6\.1\./);
        await page.waitForFunction(() => !document.getElementById('panel-controls').inert);

        const failed = await versionControls(page);
        await click(page, 525, failed.changeY);
        await status(page, /Confirm core version change to 1\.6\.1\./);
        await confirmDialog(page, (x, y) => click(page, x, y));
        const retry = await preview.action(3);
        assertRequest(retry.request, { action: 'update_core', version: newVersion, schematic_revision: initialRevision });
        core.update_target = newVersion;
        delete core.update_error;
        retry.reply();
        await status(page, /Updating core to 1\.6\.1\./);

        core.version = newVersion;
        core.update_available = false;
        delete core.update_target;
        await preview.broadcast({
            schematic_revision: updatedRevision, schematic: { ...workspace.waterwallSchematic, version: newVersion },
        });
        await status(page, /WaterWall core stopped\. Target core version 1\.6\.1\./);
        await status(page, /Server Information\..*Core version 1\.6\.1\. Latest core 1\.6\.1\./);
        assert.doesNotMatch(await page.locator('#canvas').getAttribute('aria-label'), /Core update available\./);
        await page.waitForFunction(() => !document.getElementById('panel-controls').inert);
        await page.getByRole('img', { name: /Operation in progress\./ }).waitFor({ state: 'hidden', timeout });
        assert.equal(preview.actions.length, 4, 'Switching versions leaves the core stopped.');
        await lifecycleButton(page, 'start');
        const start = await preview.action(4);
        assertRequest(start.request, { action: 'start_core', schematic_revision: updatedRevision });
    } finally {
        await page.close();
    }
});

test('checks both versions from Panel Controls and opens the panel update guide', async () => {
    const page = await workspace.browser.newPage({ viewport: coreDesktop });
    const data = fixture('stopped');
    data.server.version = '9.4.2';
    const { core, panel } = data.server;
    Object.assign(panel, { update_check_generation: 1, latest_version: '9.4.3', update_available: true });
    const preview = await mockPreview(page, data);
    const buttonX = 525;
    const busy = page.getByRole('img', { name: /Checking for updates\./ });
    const modal = page.getByRole('img', { name: /Panel update available\. Wave .* is available\./ });
    const startCheck = async (index, checkY) => {
        await click(page, buttonX, checkY);
        const check = await preview.action(index);
        assertRequest(check.request, { action: 'check_updates' });
        data.server.checking_updates = true;
        panel.checking_updates = true;
        core.checking_updates = true;
        delete panel.update_check_error;
        check.reply();
        await busy.waitFor({ timeout });
    };
    const finishPanelCheck = async () => {
        panel.checking_updates = false;
        panel.update_check_generation++;
        await preview.broadcast();
    };
    const finishCoreCheck = async () => {
        core.checking_updates = false;
        data.server.checking_updates = false;
        await preview.broadcast();
        await busy.waitFor({ state: 'hidden', timeout });
    };
    try {
        await page.addInitScript(() => {
            window.openedLinks = [];
            window.open = (...args) => {
                window.openedLinks.push(args);
                return null;
            };
        });
        await page.goto(workspace.url);
        await openView(page, 'Server Status');
        await status(page, /Server Information\. Panel version 9\.4\.2\. Latest panel 9\.4\.3\. Panel update available\. Core version 1\.6\.0\. Latest core 1\.6\.0\./);
        await status(page, /Check for updates\. Change core version\./);
        assert.equal(await modal.count(), 0, 'A check from an earlier session does not open a dialog.');
        const { checkY } = await versionControls(page);

        // Another browser started this combined check, and its panel worker already finished.
        data.server.checking_updates = true;
        core.checking_updates = true;
        await preview.broadcast();
        await busy.waitFor({ timeout });
        await click(page, buttonX, checkY);
        const scanTop = Math.floor(checkY) - 10;
        const scanBottom = scanTop + 20;
        assert.deepEqual(await verticalRuns(page, 490, scanTop, scanBottom, disabledButtonFace),
            [[scanTop, scanBottom]], 'The pending check has a muted face even under the pointer.');
        assert.equal(preview.actions.length, 0, 'The shared check stays disabled while its core worker finishes.');
        await finishCoreCheck();
        assert.equal((await versionControls(page)).checkY, checkY, 'The enabled face returns when the check finishes.');
        assert.equal(await modal.count(), 0, 'Another browser’s combined check does not open a dialog here.');

        await startCheck(0, checkY);
        await click(page, buttonX, checkY);
        assert.equal(preview.actions.length, 1, 'The button stays disabled while the check is running.');
        Object.assign(panel, { latest_version: '9.4.1', update_available: false });
        await finishPanelCheck();
        await status(page, /Latest panel 9\.4\.1\. Core version 1\.6\.0\. Latest core 1\.6\.0\./);
        await busy.waitFor({ timeout });

        Object.assign(core, { latest_version: '1.6.1', update_available: true, available_versions: ['1.6.1', '1.6.0'] });
        await finishCoreCheck();
        await status(page, /Latest core 1\.6\.1\. Core update available\./);
        assert.equal(await modal.count(), 0, 'A newer core alone does not open the panel update dialog.');

        await startCheck(1, checkY);
        const failure = 'Could not fetch the latest Wave tag from GitHub.';
        panel.update_check_error = failure;
        data.logs.push({ source: 'panel', ts: '09:41:03', level: 'error', message: failure });
        await finishPanelCheck();
        await finishCoreCheck();
        await expectLoggedOnce(page, failure);
        assert.equal(await modal.count(), 0, 'A failed check does not open a dialog.');

        await startCheck(2, checkY);
        Object.assign(panel, { latest_version: '9.5.0', update_available: true });
        await finishPanelCheck();
        await status(page, /Latest panel 9\.5\.0\. Panel update available\..*Latest core 1\.6\.1\. Core update available\./);
        assert.equal(await modal.count(), 0, 'The dialog waits until the combined check finishes.');

        await page.getByRole('link', { name: 'Default', exact: true }).focus();
        await page.keyboard.press('Enter');
        const opened = await preview.action(3);
        assertRequest(opened.request, { action: 'get_core_config', id: 1 });
        opened.reply({ result: { config: { name: 'Default', nodes: [] }, revision: 'saved', editable: true } });
        await status(page, /^Wave Config Default\..*0 nodes\./);
        await finishCoreCheck();
        await modal.waitFor({ timeout });
        const description = await page.locator('#canvas').getAttribute('aria-label');
        assert.match(description, /^Wave Config Default\..*0 nodes\..*Panel update available\. Wave 9\.5\.0 is available\. Use the build and deployment guide to install this version\. Close\. Open build guide\.$/);
        assert.equal(description.split('Open build guide').length - 1, 1);
        await confirmDialog(page, (x, y) => click(page, x, y));
        assert.deepEqual(await page.evaluate(() => window.openedLinks), [
            ['https://github.com/radkesvat/wave/blob/main/doc/building.md#native-backend', '_blank', 'noopener,noreferrer'],
        ]);
        await click(page, 614, (await dialogFrame(page)).bottom - 25);
        await modal.waitFor({ state: 'hidden', timeout });
        assert.equal(preview.actions.length, 4, 'Opening the build guide issues no installation request.');
    } finally {
        await page.close();
    }
});

test('opens and dismisses settings field help by mouse, keyboard, and touch', async () => {
    const page = await workspace.browser.newPage({ viewport: desktop, hasTouch: true });
    const data = fixture();
    data.settings.tls = tlsFixture();
    const preview = await mockPreview(page, data);
    const description = /Enter the lowercase DNS hostname that the certificate covers\./;
    const help = page.getByRole('img', { name: description });
    try {
        await page.goto(workspace.url);
        await openView(page, 'Settings');
        await status(page, /TLS settings\. Enable TLS on\./);
        await settleCanvas(page);
        assert.doesNotMatch(await page.locator('#canvas').getAttribute('aria-label'), description);
        const [domain] = await tlsInputRows(page);
        assert.ok(domain, 'Expected the TLS Domain input.');
        const [domainTop, domainBottom] = domain;
        const marker = { x: 280, y: domainTop - 12 };

        await page.mouse.move(marker.x, marker.y);
        await help.waitFor({ timeout });
        await page.mouse.move(0, 0);
        await help.waitFor({ state: 'hidden', timeout });

        await click(page, 325, Math.floor((domainTop + domainBottom) / 2));
        await page.locator('#wave-text-input').waitFor({ state: 'visible', timeout });
        await page.mouse.move(0, 0);
        await page.keyboard.press('Shift+Tab');
        await help.waitFor({ timeout });
        await page.keyboard.press('Tab');
        await help.waitFor({ state: 'hidden', timeout });

        await page.touchscreen.tap(marker.x, marker.y);
        await help.waitFor({ timeout });
        await page.mouse.move(0, 0);
        await settleCanvas(page);
        assert.match(await page.locator('#canvas').getAttribute('aria-label'), description,
            'The tapped popup stays open when the pointer leaves.');
        await page.touchscreen.tap(900, 108);
        await help.waitFor({ state: 'hidden', timeout });
        assert.equal(preview.actions.length, 0, 'Reading field help leaves the settings draft idle.');
    } finally {
        await page.close();
    }
});

test('manages separate User Stats paths and private links using accessible Settings controls', async () => {
    const page = await workspace.browser.newPage({ viewport: desktop });
    const preview = await mockPreview(page, fixture());
    const first = { config_id: 1, config_name: 'Default', node: 'first', node_id: '1'.repeat(32), base_path: '/stats/first' };
    const second = { config_id: 1, config_name: 'Default', node: 'second', node_id: '', base_path: '' };
    const target = { config_id: 1, node: 'second', node_id: '2'.repeat(32) };
    const secret = `${'a'.repeat(32)}.${'b'.repeat(64)}`;
    const localLink = `/stats/second#${secret}`;
    const absoluteLink = new URL(localLink, workspace.url).href;
    let next = 0;
    async function respond(action, fields, reply) {
        const call = await preview.action(next++);
        assertRequest(call.request, { action, ...fields });
        call.reply(reply);
    }
    await page.addInitScript(() => {
        window.copiedStatsLink = '';
        window.rejectClipboard = false;
        Object.defineProperty(navigator, 'clipboard', { value: {
            async writeText(text) {
                if (window.rejectClipboard) throw new DOMException('Denied', 'NotAllowedError');
                window.copiedStatsLink = text;
            },
        } });
    });
    try {
        await page.goto(workspace.url);
        await openView(page, 'Settings');
        const tabs = page.getByRole('tablist', { name: 'Settings tabs' });
        await tabs.getByRole('tab', { name: 'Panel' }).focus();
        await page.keyboard.press('End');
        const statsTab = tabs.getByRole('tab', { name: 'User Stats', selected: true });
        const region = page.getByRole('tabpanel', { name: 'User Stats' });
        async function openTools() {
            await page.getByRole('button', { name: 'Tools', exact: true }).focus();
            await page.keyboard.press('Enter');
            await page.locator('#tools[aria-expanded="true"]').waitFor({ timeout });
            await region.waitFor({ state: 'hidden', timeout });
        }
        async function closeTools() {
            await page.keyboard.press('Escape');
            await page.locator('#tools[aria-expanded="false"]').waitFor({ timeout });
            await region.waitFor({ timeout });
        }
        await respond('user_stats_list', {}, { result: { nodes: [first, second] } });
        await respond('user_stats_users', { config_id: 1, node: 'first', node_id: first.node_id },
            { result: { users: [], source: 'saved' } });
        await respond('user_stats_grants', { config_id: 1, node: 'first', node_id: first.node_id },
            { result: { grants: [] } });
        const nodes = region.getByLabel('AuthenticationServer node');
        await region.locator('#stats-node:enabled').waitFor({ timeout });
        assert.ok(await statsTab.evaluate(tab => document.activeElement === tab),
            'End selects and focuses the User Stats tab.');
        await page.keyboard.press('Tab');
        assert.ok(await nodes.evaluate(select => document.activeElement === select),
            'Tab enters the User Stats form.');
        await page.keyboard.press('Shift+Tab');
        assert.ok(await statsTab.evaluate(tab => document.activeElement === tab),
            'Shift+Tab returns to the User Stats tab.');
        await page.locator('#canvas').focus();
        await page.keyboard.press('Tab');
        assert.ok(await nodes.evaluate(select => document.activeElement === select),
            'Tab reaches the User Stats form if the canvas already has focus.');
        const [selectedNode] = await nodes.selectOption({ label: 'Default / second' });
        const path = region.getByLabel('Public base path');
        assert.equal(await path.inputValue(), '');
        await path.fill('/STATS/SECOND/');
        await openTools();
        await closeTools();
        assert.equal(await nodes.inputValue(), selectedNode, 'Tools preserves the selected second node.');
        assert.equal(await path.inputValue(), '/STATS/SECOND/', 'Tools preserves the unsaved path.');
        assert.equal(preview.actions.length, next, 'Closing Tools does not reload User Stats nodes.');
        await path.press('Enter');
        await respond('user_stats_set_path', { config_id: 1, node: 'second', node_id: '',
            previous_base_path: '', base_path: '/STATS/SECOND/' }, { feedback: 'Saved the User Stats path.' });
        await respond('user_stats_list', {}, { result: { nodes: [first,
            { ...second, node_id: target.node_id, base_path: '/stats/second' }] } });
        await respond('user_stats_users', target,
            { result: { users: [{ id: '70', username: 'Old fixture name' }], source: 'saved' } });
        await respond('user_stats_grants', target, { result: { grants: [{ id: '70' }] } });
        assert.equal(await path.inputValue(), '/stats/second');
        await region.getByLabel('User roster').selectOption('70');
        const verify = region.getByRole('button', { name: 'Verify account' });
        const cancel = region.getByRole('button', { name: 'Cancel', exact: true });
        const revoke = region.getByRole('button', { name: 'Revoke link' });
        const scopeControls = [nodes, region.getByLabel('User roster'), region.getByLabel('Account ID'), revoke, verify,
            ...['Refresh nodes', 'Save stats path'].map(name => region.getByRole('button', { name }))];
        async function verifyAccount() {
            await verify.click();
            await respond('user_stats_confirm_link', { ...target, user_id: '70' }, { result: {
                confirmation: 'opaque-fixture-confirmation', user_id: '70', username: 'Verified fixture name',
                created_at: '1800000000000',
            } });
        }
        async function startIssue() {
            await region.getByRole('button', { name: 'Issue link for this account' }).click();
            const issuing = await preview.action(next++);
            assertRequest(issuing.request, { action: 'user_stats_issue_link', ...target,
                user_id: '70', confirmation: 'opaque-fixture-confirmation' });
            assert.equal(await cancel.isDisabled(), true, 'Cancel must preserve the pending replacement link.');
            await region.getByText('Issuing private link…', { exact: true }).waitFor({ timeout });
            for (const control of scopeControls) {
                assert.equal(await control.isDisabled(), true, `${control} is disabled while issuing.`);
            }
            return issuing;
        }
        async function assertScopeEnabled() {
            await revoke.waitFor({ timeout });
            for (const control of scopeControls) {
                assert.equal(await control.isEnabled(), true, `${control} is enabled when the issue request ends.`);
            }
        }
        await verifyAccount();
        await region.getByText('The current account name differs from the roster selection.').waitFor();
        assert.match(await region.locator('#stats-confirm-identity').textContent(), /ID 70.*Verified fixture name.*Created/);
        assert.equal(await page.evaluate(() => document.activeElement.id), 'stats-confirm-heading');

        const failedIssue = await startIssue();
        failedIssue.reply({ ok: false, feedback: 'Could not issue the replacement link.' });
        await region.getByText('Could not issue the replacement link.').waitFor({ timeout });
        await assertScopeEnabled();
        await verifyAccount();
        const issuing = await startIssue();
        await openTools();
        issuing.reply({ result: { link: localLink } });
        await respond('user_stats_grants', target, { result: { grants: [{ id: '70' }] } });
        assert.equal(await region.isVisible(), false, 'The reply keeps the form covered by Tools.');
        assert.equal(await page.evaluate(() => document.getElementById('wave-user-stats').contains(document.activeElement)),
            false, 'The reply does not move focus into the covered form.');
        await closeTools();
        const copy = region.getByRole('button', { name: 'Copy private link' });
        await copy.waitFor({ timeout });
        await assertScopeEnabled();
        await copy.press('Enter');
        await region.getByText('Private link copied.').waitFor();
        assert.equal(await page.evaluate(() => window.copiedStatsLink), absoluteLink);
        const manual = region.getByRole('textbox', { name: 'Private link', exact: true });
        assert.equal(await manual.isVisible(), false);
        await page.evaluate(() => { window.rejectClipboard = true; });
        await copy.click();
        await region.getByText('Clipboard unavailable. Reveal the private link to copy it manually.').waitFor();
        await region.getByRole('button', { name: 'Reveal private link' }).click();
        assert.equal(await manual.inputValue(), absoluteLink);
        assert.equal(await manual.evaluate(input => input.selectionEnd - input.selectionStart), absoluteLink.length);
        await page.evaluate(() => {
            Object.defineProperty(document, 'hidden', { value: true, configurable: true });
            document.dispatchEvent(new Event('visibilitychange'));
            delete document.hidden;
        });
        assert.equal(await manual.isVisible(), false);
        assert.equal(await region.locator('#stats-private-url').inputValue(), '');
        await region.getByRole('button', { name: 'Refresh users' }).click();
        await respond('user_stats_users', target, { ok: false, feedback: 'List Users is unavailable.' });
        await region.getByText('List Users is unavailable.').waitFor();
        await region.getByLabel('Account with an active link').selectOption('70');
        await region.getByRole('button', { name: 'Revoke link' }).click();
        await respond('user_stats_revoke_link', { ...target, user_id: '70' }, { feedback: 'Private link revoked.' });
        await respond('user_stats_grants', target, { result: { grants: [] } });
        await region.getByText('Private link revoked.').waitFor();
        await statsTab.focus();
        await page.keyboard.press('ArrowLeft');
        await status(page, /Core tab\./);
        assert.equal(await region.isVisible(), false);
        await page.keyboard.press('Tab');
        assert.equal(await page.evaluate(() => document.activeElement.id), 'canvas', 'Tab reaches the canvas in Core settings.');
        assert.equal(preview.actions.length, next);
    } finally {
        await page.close();
    }
});

test('loads the latest User Stats node while previous reads are pending', async () => {
    const page = await workspace.browser.newPage({ viewport: desktop });
    const data = fixture();
    const preview = await mockPreview(page, data);
    const profiles = ['first', 'second', 'third'].map((node, index) => ({
        config_id: 1, config_name: 'Default', node, node_id: String(index + 1).repeat(32), base_path: `/stats/${node}`,
    }));
    let next = 0;
    async function readsFor({ config_id, node, node_id }) {
        const users = await preview.action(next++);
        assertRequest(users.request, { action: 'user_stats_users', config_id, node, node_id });
        const grants = await preview.action(next++);
        assertRequest(grants.request, { action: 'user_stats_grants', config_id, node, node_id });
        return { users, grants };
    }
    function replyWithAccount({ users, grants }, id, username) {
        users.reply({ result: { users: [{ id, username }], source: 'saved' } });
        grants.reply({ result: { grants: [{ id }] } });
    }

    try {
        await page.goto(workspace.url);
        await openView(page, 'Settings');
        await page.getByRole('tablist', { name: 'Settings tabs' }).getByRole('tab', { name: 'Panel' }).focus();
        await page.keyboard.press('End');
        const list = await preview.action(next++);
        assertRequest(list.request, { action: 'user_stats_list' });
        list.reply({ result: { nodes: profiles } });
        const region = page.getByRole('tabpanel', { name: 'User Stats' });
        const nodes = region.getByLabel('AuthenticationServer node');

        const first = await readsFor(profiles[0]);
        await nodes.selectOption({ label: 'Default / second' });
        const second = await readsFor(profiles[1]);
        await nodes.selectOption({ label: 'Default / third' });
        const third = await readsFor(profiles[2]);
        replyWithAccount(third, '300', 'Current account');
        const roster = region.getByLabel('User roster');
        const grant = region.getByLabel('Account with an active link');
        await roster.waitFor({ timeout });
        await grant.waitFor({ timeout });

        replyWithAccount(second, '200', 'Previous account');
        replyWithAccount(first, '100', 'First account');
        data.logs.push({ source: 'panel', ts: '09:41:03', level: 'info', message: 'Delayed fixture replies delivered.' });
        await preview.broadcast();
        await status(page, /Latest log: Delayed fixture replies delivered\./);

        assert.equal(await region.getByLabel('Public base path').inputValue(), '/stats/third');
        assert.deepEqual(await roster.locator('option').allTextContents(), ['Choose a user', 'ID 300 — Current account']);
        assert.deepEqual(await grant.locator('option').allTextContents(), ['ID 300']);
    } finally {
        await page.close();
    }
});

test('reloads the first live User Stats page once after a stale cursor', async () => {
    const page = await workspace.browser.newPage({ viewport: desktop });
    const preview = await mockPreview(page, fixture());
    const target = { config_id: 1, node: 'live', node_id: '1'.repeat(32) };
    const stale = {
        ok: false, feedback: 'The WaterWall user list changed. Reloading from the first page.', result: { reset_cursor: true },
    };
    let next = 0;
    async function respond(action, fields, reply) {
        const request = await preview.action(next++);
        assertRequest(request.request, { action, ...fields });
        request.reply(reply);
    }

    try {
        await page.goto(workspace.url);
        await openView(page, 'Settings');
        await page.getByRole('tablist', { name: 'Settings tabs' }).getByRole('tab', { name: 'Panel' }).focus();
        await page.keyboard.press('End');
        const region = page.getByRole('tabpanel', { name: 'User Stats' });
        await respond('user_stats_list', {}, { result: { nodes: [{ ...target, config_name: 'Default', base_path: '/stats/live' }] } });
        await respond('user_stats_users', target, { result: {
            users: [{ id: '70', username: 'Initial account' }], source: 'live', next_cursor: 'stale-cursor',
        } });
        await respond('user_stats_grants', target, { result: { grants: [] } });

        const nextPage = region.getByRole('button', { name: 'Next page' });
        const previousPage = region.getByRole('button', { name: 'Previous page' });
        const roster = region.getByLabel('User roster');
        await nextPage.click();
        await respond('user_stats_users', { ...target, cursor: 'stale-cursor' }, stale);
        await respond('user_stats_users', target, { result: {
            users: [{ id: '80', username: 'Updated account' }], source: 'live', next_cursor: 'updated-cursor',
        } });
        await roster.locator('option[value="80"]').waitFor({ state: 'attached', timeout });
        assert.deepEqual(await roster.locator('option').allTextContents(), ['Choose a user', 'ID 80 — Updated account']);
        assert.equal(await previousPage.isVisible(), false);
        assert.equal(preview.actions.length, next, 'A stale page sends one first-page retry.');

        await nextPage.click();
        await respond('user_stats_users', { ...target, cursor: 'updated-cursor' }, stale);
        await respond('user_stats_users', target, { ...stale, feedback: 'The live User Stats list is still unavailable.' });
        await region.getByText('The live User Stats list is still unavailable.', { exact: true }).waitFor({ timeout });
        assert.equal(await region.getByRole('button', { name: 'Refresh users' }).isEnabled(), true);
        assert.equal(preview.actions.length, next, 'A failed first-page retry stops automatic reloads.');
    } finally {
        await page.close();
    }
});

test('validates and saves WaterWall form settings alongside a separate Panel TLS draft', async () => {
    const page = await workspace.browser.newPage({ viewport: desktop });
    const data = fixture();
    data.settings.tls = tlsFixture();
    const preview = await mockPreview(page, data);
    const editWorkers = text => replaceText(page, 320, 228, text);
    const saveCore = () => click(page, 267, 557);
    try {
        await page.goto(workspace.url);
        await openView(page, 'Settings');
        await status(page, /TLS settings\. Enable TLS on\./);
        const fields = await tlsInputRows(page);
        assert.equal(fields.length, 3, 'Expected all enabled TLS fields.');
        const [domainTop, domainBottom] = fields[0];
        const tls = { enabled: true, domain: 'updated.example.invalid',
            certificate_chain: data.settings.tls.certificate_chain, private_key: data.settings.tls.private_key };
        await replaceText(page, 325, Math.floor((domainTop + domainBottom) / 2), tls.domain);
        await click(page, 281, 82);
        await status(page, /Core tab\. WaterWall core settings\. Runtime\. Version 1\.6\.0/);
        const runtimeScrolls = () => Boolean(Module._wave_scroll_window_at(620, 375));
        assert.equal(await page.evaluate(runtimeScrolls), false, 'The collapsed Runtime form fits its pane.');
        await click(page, 420, 469);
        await page.waitForFunction(runtimeScrolls, undefined, { timeout });
        await click(page, 420, 469);
        await page.waitForFunction(() => !Module._wave_scroll_window_at(620, 375), undefined, { timeout });

        await editWorkers('1.5');
        await status(page, /Worker threads.*whole number/);
        await saveCore();
        assert.equal(preview.actions.length, 0, 'An invalid worker count blocks save.');
        await click(page, 386, 557);
        await status(page, /Runtime\. Version 1\.6\.0\. \d+ log entr/);
        await saveCore();
        assert.equal(preview.actions.length, 0, 'Revert clears the rejected draft.');

        await editWorkers('4');
        await click(page, 369, 157);
        await status(page, /WaterWall core settings\. DNS/);
        const servers = '192.0.2.53,2001:db8::53';
        await replaceText(page, 840, 228, servers);
        const core = { misc: { workers: 4 }, dns: { servers } };
        await click(page, 223, 82);
        await status(page, /TLS settings\. Enable TLS on\./);
        await click(page, 245, await tlsApplyRow(page, fields.at(-1)[1]));
        await status(page, /Apply TLS settings\./);
        await confirmDialog(page, (x, y) => click(page, x, y), 370);
        const panelSave = await preview.action(0);
        assertRequest(panelSave.request, { action: 'apply_tls_settings', settings: tls, activate: true });
        data.settings.tls = { ...tls, supported: true, restart_required: true };
        const feedback = 'Saved panel TLS settings. Restart Wave to apply them.';
        panelSave.reply({ feedback, feedback_in_logs_only: true });
        await page.waitForFunction(() => !document.getElementById('panel-controls').inert);
        await status(page, /Restart Wave to apply the saved TLS settings\./);
        await expectLoggedOnce(page, feedback);

        await click(page, 281, 82);
        await status(page, /Core tab/);
        await saveCore();
        const coreSave = await preview.action(1);
        assertRequest(coreSave.request, { action: 'apply_core_settings', settings: core });
        data.core_settings = core;
        coreSave.reply({ feedback: 'Saved core settings for the next launch.', feedback_in_logs_only: true });
        await status(page, /Core tab.*Latest log: Saved core settings/);

        data.core_settings_notice = 'Unsupported WaterWall core setting: log.level.';
        await preview.broadcast();
        await status(page, /Unsupported WaterWall core setting: log\.level/);
        await saveCore();
        const review = await preview.action(2);
        assertRequest(review.request, { action: 'apply_core_settings', settings: core });
        delete data.core_settings_notice;
        review.reply({ feedback: 'Saved core settings for the next launch.', feedback_in_logs_only: true });
        await status(page, /DNS\. Version 1\.6\.0\. 4 log entries\. Latest log: Saved core settings/);
    } finally {
        await page.close();
    }
});

test('locks disabled TLS fields and saves the change after confirmation', async () => {
    const page = await workspace.browser.newPage({ viewport: desktop });
    const data = fixture();
    data.settings.tls = tlsFixture();
    const preview = await mockPreview(page, data);
    const enabled = /TLS settings\. Enable TLS on\./;
    const disabled = /TLS settings\. Enable TLS off\. Certificate fields locked\./;
    const restart = /Restart Wave to apply the saved TLS settings\./;
    const input = page.locator('#wave-text-input');
    try {
        await page.goto(workspace.url);
        await openView(page, 'Settings');
        await status(page, enabled);
        const fields = await tlsInputRows(page);
        assert.equal(fields.length, 3);
        const [domainTop, domainBottom] = fields[0];
        const domainY = Math.floor((domainTop + domainBottom) / 2);
        const toggle = () => click(page, 226, domainTop - 40);
        const applyY = () => tlsApplyRow(page, fields.at(-1)[1]);
        const expectLockedFields = async () => {
            await status(page, disabled);
            await click(page, 325, domainY);
            assert.ok(await input.isHidden(), 'A disabled TLS field cannot take input.');
        };
        const confirmDisable = async index => {
            await click(page, 245, await applyY());
            await status(page, /Apply TLS settings\./);
            assert.equal(preview.actions.length, index, 'Applying waits for confirmation.');
            await confirmDialog(page, (x, y) => click(page, x, y), 370);
            const changed = await preview.action(index);
            assertRequest(changed.request, { action: 'apply_tls_settings', settings: { enabled: false } });
            await status(page, /Apply TLS settings\..*Operation in progress\./);
            return changed;
        };

        await toggle();
        await expectLockedFields();
        await click(page, 365, await applyY());
        await status(page, enabled);
        await click(page, 325, domainY);
        await input.waitFor({ state: 'visible', timeout });

        await toggle();
        const rejected = await confirmDisable(0);
        const error = 'Cannot write wave-db.json.';
        rejected.reply({ ok: false, feedback: error, feedback_in_logs_only: true });
        await expectLoggedOnce(page, error);
        await page.waitForFunction(() => !document.getElementById('panel-controls').inert);
        assert.doesNotMatch(await page.locator('#canvas').getAttribute('aria-label'), restart);

        const saved = await confirmDisable(1);
        data.settings.tls = { ...data.settings.tls, enabled: false, restart_required: true };
        saved.reply({ feedback: 'Saved panel TLS settings. Restart Wave to apply them.', feedback_in_logs_only: true });
        await status(page, restart);
        await page.reload();
        await waitForServerStatus(page);
        await openView(page, 'Settings');
        await expectLockedFields();
        await status(page, restart);
        assert.equal(preview.actions.length, 2, 'Reloading restores the saved setting without resubmitting it.');
    } finally {
        await page.close();
    }
});

test('enables TLS and opens the HTTPS panel after the listener responds', async () => {
    const page = await workspace.browser.newPage({ viewport: desktop });
    const data = fixture();
    const { supported, restart_required, ...tls } = tlsFixture();
    data.settings.tls = { ...tls, enabled: false, supported, restart_required };
    const preview = await mockPreview(page, data);
    const https = new URL(workspace.url);
    https.protocol = 'https:';
    https.hostname = tls.domain;
    const httpsUrl = https.href;
    const probeGate = Promise.withResolvers();
    let probes = 0;
    await page.route(`${https.origin}/**`, async route => {
        if (route.request().isNavigationRequest()) {
            await route.fulfill({ contentType: 'text/html', body: '<title>HTTPS Wave fixture</title>' });
        } else {
            ++probes;
            await probeGate.promise;
            await route.fulfill({ status: 200 });
        }
    });
    try {
        await page.goto(workspace.url);
        await openView(page, 'Settings');
        await status(page, /TLS settings\. Enable TLS off\./);
        await click(page, 226, 148);
        await status(page, /TLS settings\. Enable TLS on\./);
        const fields = await tlsInputRows(page);
        assert.equal(fields.length, 3);
        const confirm = async index => {
            await click(page, 245, await tlsApplyRow(page, fields.at(-1)[1]));
            await status(page, /Apply TLS settings\./);
            assert.equal(preview.actions.length, index, 'The listener restarts only after confirmation.');
            await confirmDialog(page, (x, y) => click(page, x, y), 370);
            const action = await preview.action(index);
            assertRequest(action.request, { action: 'apply_tls_settings', settings: tls, activate: true });
            return action;
        };

        const rejected = await confirm(0);
        const error = 'The TLS private key does not match the leaf certificate.';
        rejected.reply({ ok: false, feedback: error, feedback_in_logs_only: true });
        await expectLoggedOnce(page, error);
        await page.waitForFunction(() => !document.getElementById('panel-controls').inert);
        assert.equal(page.url(), workspace.url);
        assert.equal(probes, 0, 'A rejected TLS configuration leaves the current listener in use.');

        const saved = await confirm(1);
        const probe = page.waitForRequest(request => !request.isNavigationRequest() &&
            new URL(request.url()).origin === https.origin, { timeout });
        saved.reply({ result: { https_url: httpsUrl } });
        await probe;
        const transition = page.locator('#startup');
        await transition.waitFor({ timeout });
        assert.equal(await transition.textContent(), 'Switching Wave to HTTPS…');
        assert.equal(page.url(), workspace.url, 'Wave waits for the HTTPS listener before navigating.');
        probeGate.resolve();
        await page.waitForURL(httpsUrl, { timeout });
        assert.equal(await page.title(), 'HTTPS Wave fixture');
    } finally {
        probeGate.resolve();
        await page.close();
    }
});

test('validates and applies the panel port, then waits for the new listener', async () => {
    const page = await workspace.browser.newPage({ viewport: coreDesktop });
    const data = fixture();
    const target = new URL(workspace.url);
    data.settings.panel_port = Number(target.port);
    data.settings.tls = { ...tlsFixture(), enabled: false };
    const port = data.settings.panel_port === 40455 ? 40456 : 40455;
    target.port = port;
    const preview = await mockPreview(page, data);
    const probeGate = Promise.withResolvers();
    let probes = 0;
    await page.route(`${target.origin}/**`, async route => {
        if (route.request().isNavigationRequest()) {
            await route.fulfill({ contentType: 'text/html', body: '<title>New Wave port fixture</title>' });
        } else {
            ++probes;
            await probeGate.promise;
            await route.fulfill({ status: 200 });
        }
    });
    try {
        await page.goto(workspace.url);
        await openView(page, 'Settings');
        await status(page, `Panel port. Current port ${data.settings.panel_port}.`);
        const inputs = await verticalRuns(page, 1080, 145, 410, [13, 11, 14], 20);
        assert.equal(inputs.length, 2, 'Expected the panel port input directly below session expiry.');
        const [, input] = inputs;
        const enterPort = text => replaceText(page, 1080, (input[0] + input[1]) / 2, text);
        const save = () => click(page, 985, input[1] + 19);
        await enterPort('65536');
        await status(page, /Enter a whole number from 1 to 65535 for the panel port\./);
        await save();
        assert.equal(preview.actions.length, 0);

        await enterPort(String(port));
        const confirm = async index => {
            await save();
            await status(page, /Change panel port\./);
            assert.equal(preview.actions.length, index, 'Changing ports requires confirmation.');
            await confirmDialog(page, (x, y) => click(page, x, y), 370);
            const action = await preview.action(index);
            assertRequest(action.request, { action: 'apply_panel_port', port });
            return action;
        };
        const rejected = await confirm(0);
        const feedback = `Could not bind the panel listener to port ${port}.`;
        rejected.reply({ ok: false, feedback, feedback_in_logs_only: true });
        await expectLoggedOnce(page, feedback);
        await page.waitForFunction(() => !document.getElementById('panel-controls').inert);
        assert.equal(probes, 0);
        assert.equal(page.url(), workspace.url);

        const accepted = await confirm(1);
        const probe = page.waitForRequest(request => !request.isNavigationRequest() &&
            request.url() === new URL('sign-in', target).href, { timeout });
        accepted.reply({ result: { port, base_path: target.pathname.slice(0, -1) } });
        await probe;
        await page.locator('#startup').waitFor({ timeout });
        assert.equal(await page.locator('#startup').textContent(), 'Restarting Wave…');
        assert.equal(page.url(), workspace.url);
        probeGate.resolve();
        await page.waitForURL(target.href, { timeout });
        assert.equal(await page.title(), 'New Wave port fixture');
    } finally {
        probeGate.resolve();
        await page.close();
    }
});

test('edits and saves session expiry from Panel Settings', async () => {
    const page = await workspace.browser.newPage({ viewport: coreDesktop });
    const data = fixture();
    const preview = await mockPreview(page, data);
    try {
        await page.goto(workspace.url);
        await openView(page, 'Settings');
        await status(page, /Panel tab.*Session expiry 3 days\./);

        const [expiry] = await verticalRuns(page, 1080, 150, 193, [13, 11, 14], 20);
        assert.ok(expiry, 'Expected the session expiry input.');
        const editExpiry = value => replaceText(page, 1080, (expiry[0] + expiry[1]) / 2, value);
        const saveExpiry = () => click(page, 985, expiry[1] + 19);

        for (const invalid of ['1.5', '1e2']) {
            await editExpiry(invalid);
            await status(page, /Enter a whole number from 1 to 365 for session expiry\./);
            await saveExpiry();
            assert.equal(preview.actions.length, 0, 'The input requires a whole number written in days.');
        }

        await editExpiry('7');
        await saveExpiry();
        const saved = await preview.action(0);
        assertRequest(saved.request, { action: 'apply_session_settings', session_expiry_days: 7 });
        await status(page, /Operation in progress\./);
        data.settings.session_expiry_days = 7;
        saved.reply({ feedback: 'Saved session expiry for future sign-ins.', feedback_in_logs_only: true });
        await status(page, /Session expiry 7 days\./);
        await expectLoggedOnce(page, 'Saved session expiry for future sign-ins.');
        await saveExpiry();
        assert.equal(preview.actions.length, 1, 'The saved value is no longer a pending edit.');
    } finally {
        await page.close();
    }
});

test('renders a full-screen terminal, forwards keystrokes and resize, and closes on navigation', async () => {
    const viewport = { width: 1920, height: 978 };
    const page = await workspace.browser.newPage({ viewport });
    const preview = await mockPreview(page, fixture());
    const connected = Promise.withResolvers();
    const messages = new EventEmitter();
    const frames = [];
    let connections = 0;
    let closed = false;
    await page.routeWebSocket(workspace.consoleUrl, socket => {
        connections++;
        socket.onMessage(frame => {
            frames.push(frame);
            messages.emit('frame');
        });
        socket.onClose(() => {
            closed = true;
            messages.emit('close');
        });
        connected.resolve(socket);
    });
    const waitForFrame = async predicate => {
        const signal = AbortSignal.timeout(timeout);
        while (!frames.some(predicate)) await once(messages, 'frame', { signal });
        return frames.find(predicate);
    };
    const resize = frame => {
        if (typeof frame !== 'string') return false;
        const message = JSON.parse(frame);
        return message.type === 'resize' && message;
    };
    try {
        await page.goto(workspace.url);
        await waitForServerStatus(page);
        await openView(page, 'Console');
        assert.equal(connections, 0, 'Opening Console does not start a shell on its own.');
        const screenReader = page.getByRole('checkbox', { name: 'Screen reader output' });
        await screenReader.check();
        await page.getByRole('button', { name: 'Open terminal', exact: true }).click({ timeout });
        const initial = resize(await waitForFrame(resize));
        assert.ok(initial.cols >= 80 && initial.rows >= 24);
        const socket = await connected.promise;
        socket.send(JSON.stringify({ type: 'ready' }));
        socket.send(Buffer.from('\x1b[?1049h\x1b[2J\x1b[H\x1b[32mFixture screen 雪\x1b[0m'));

        const terminal = page.locator('#wave-console-terminal');
        const bounds = await terminal.boundingBox();
        assert.ok(bounds && bounds.height >= 400 && bounds.width >= 800, 'The terminal fills the work pane.');
        const renderedText = 'Fixture screen 雪';
        await terminal.locator('.xterm-rows').getByText(renderedText, { exact: true }).waitFor({ timeout });
        await terminal.getByRole('listitem').filter({ hasText: renderedText }).waitFor({ timeout });
        const input = terminal.locator('textarea');
        assert.ok(await input.evaluate(element => element === document.activeElement));
        await page.keyboard.press('ArrowUp');
        await page.keyboard.press('Control+c');
        await waitForFrame(frame => Buffer.isBuffer(frame) && frame.equals(Buffer.from('\x1b[A')));
        await waitForFrame(frame => Buffer.isBuffer(frame) && frame.equals(Buffer.from('\x03')));

        await page.context().grantPermissions(['clipboard-read', 'clipboard-write']);
        await page.evaluate(() => navigator.clipboard.writeText('x'.repeat(1024 * 1024 + 1)));
        const sentInputs = () => frames.filter(Buffer.isBuffer);
        const beforePaste = sentInputs().length;
        await page.keyboard.press('Control+Shift+v');
        const status = page.locator('#wave-console-status');
        await status.getByText(/Split it into pieces/).waitFor({ timeout });
        await page.keyboard.press('Tab');
        await waitForFrame(frame => Buffer.isBuffer(frame) && frame.equals(Buffer.from('\t')));
        assert.equal(sentInputs().length, beforePaste + 1, 'Oversized paste sends no partial input.');
        await status.getByText(/Ctrl\+Shift\+Space/).waitFor({ timeout });
        await page.keyboard.press('Control+Shift+Space');
        const close = page.getByRole('button', { name: 'Close terminal', exact: true });
        assert.ok(await close.evaluate(element => element === document.activeElement));
        assert.equal(closed, false);

        await page.setViewportSize({ width: 1280, height: 840 });
        await waitForFrame(frame => resize(frame)?.cols < initial.cols);
        await openView(page, 'Server Status');
        await page.locator('#wave-console').waitFor({ state: 'hidden', timeout });
        if (!closed) await once(messages, 'close', { signal: AbortSignal.timeout(timeout) });
        assert.equal(preview.actions.length, 0, 'Terminal input bypasses the preview socket.');
    } finally {
        await page.close();
    }
});

test('reserves space for a whole paste until the terminal acknowledges input bytes', async () => {
    const page = await workspace.browser.newPage({ viewport: desktop });
    try {
        await mockPreview(page, fixture());
        const inputs = [];
        let initialResize;
        let socket;
        await page.routeWebSocket(workspace.consoleUrl, route => {
            socket = route;
            route.onMessage(frame => {
                if (typeof frame === 'string') {
                    if (!initialResize) {
                        initialResize = JSON.parse(frame);
                        route.send(JSON.stringify({ type: 'ready', input_window: 5 }));
                    }
                } else {
                    inputs.push(frame.toString());
                    route.send(Buffer.from(`Received ${inputs.length}\r\n`));
                }
            });
        });
        await page.goto(workspace.url);
        await waitForServerStatus(page);
        await openView(page, 'Console');
        await page.getByRole('button', { name: 'Open terminal', exact: true }).click({ timeout });
        const status = page.locator('#wave-console-status');
        await status.getByText(/Connected to host shell/).waitFor({ timeout });
        assert.equal(initialResize.input_ack, true);
        await page.context().grantPermissions(['clipboard-read', 'clipboard-write']);
        await page.evaluate(() => navigator.clipboard.writeText('雪'));
        const output = page.locator('#wave-console-terminal');
        await page.keyboard.press('Control+Shift+v');
        await output.getByText('Received 1', { exact: true }).waitFor({ timeout });
        await page.keyboard.press('Control+Shift+v');
        await status.getByText(/queue is full/).waitFor({ timeout });

        socket.send(JSON.stringify({ type: 'input_ack', bytes: 1 }));
        socket.send(Buffer.from('One byte consumed\r\n'));
        await output.getByText('One byte consumed', { exact: true }).waitFor({ timeout });
        await page.keyboard.press('Control+Shift+v');
        await output.getByText('Received 2', { exact: true }).waitFor({ timeout });
        assert.deepEqual(inputs, ['雪', '雪']);
        await status.getByText(/Connected to host shell/).waitFor({ timeout });
        socket.send(JSON.stringify({ type: 'input_ack', bytes: 6 }));
        await status.getByText(/Invalid terminal input acknowledgement/).waitFor({ timeout });
        await page.getByRole('button', { name: 'Open terminal', exact: true }).waitFor({ timeout });
    } finally {
        await page.close();
    }
});
