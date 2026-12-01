const assert = require('node:assert/strict');
const { readFile } = require('node:fs/promises');
const { once } = require('node:events');
const { createServer } = require('node:net');
const { join } = require('node:path');
const { test } = require('node:test');
const { chromium } = require('playwright-core');
const { authFixture, fixtureSession, openPreview, requestPreview } = require('../backend/auth_fixture.cjs');
const { click, coreDesktop, expectLoggedOnce, rosterColumnX, selectConfigTab, status: panelStatus } = require('./workspace_fixture.cjs');

test('public User Stats opens private links without leaking the bearer and renders partial data on mobile', async t => {
    const markup = await readFile(join(__dirname, '../../backend/user_stats_page.html'), 'utf8');
    const nonce = 'test-fixture-nonce';
    const requests = [];
    const path = '/customer/usage/9007199254740993';
    const token = `v2.1800000000000.${'a'.repeat(64)}`;
    let sendStats;
    const statsSent = new Promise(resolve => { sendStats = resolve; });
    const result = {
        source: 'saved',
        enabled: false,
        current_month: null,
        traffic: { upload: '18446744073709551615', download: '0' },
        quota: { upload: null, download: '0', total: '1099511627776' }
    };
    let status = 200;
    let responseGate = Promise.resolve();
    const origin = 'http://wave-user-stats.test';
    const browser = await chromium.launch();
    t.after(() => {
        sendStats();
        return browser.close();
    });
    const context = await browser.newContext({ viewport: { width: 390, height: 844 }, isMobile: true });
    await context.addCookies([{ name: 'admin-fixture', value: 'test-cookie', url: origin }]);
    const page = await context.newPage();
    await page.route(`${origin}${path}`, async route => {
        const request = route.request();
        const method = request.method();
        if (method === 'GET') {
            requests.push({ method, url: request.url() });
            await route.fulfill({ status: 200, headers: {
                'Content-Type': 'text/html; charset=utf-8',
                'Content-Security-Policy': `default-src 'none'; script-src 'nonce-${nonce}'; style-src 'nonce-${nonce}'; connect-src 'self'`,
                'Referrer-Policy': 'no-referrer',
                'Cache-Control': 'private, no-store'
            }, body: markup.replaceAll('WAVE_USER_STATS_CSP_NONCE', nonce) });
        } else if (method === 'POST') {
            requests.push({ method, url: request.url(), headers: await request.allHeaders(), body: request.postData() });
            await statsSent;
            await responseGate;
            await route.fulfill({ status, json: status === 200 ? result : {} }).catch(() => {});
        } else {
            await route.fulfill({ status: 405 });
        }
    });
    const unexpected = [];
    page.on('request', request => {
        if (new URL(request.url()).origin !== origin) unexpected.push(request.url());
    });

    await page.goto(`${origin}${path}`);
    await page.locator('#message').getByText('Open the private link from your administrator to view your stats.').waitFor();
    assert.equal(requests.filter(request => request.method === 'POST').length, 0);
    const post = page.waitForRequest(request => request.method() === 'POST');
    const link = `${origin}${path}#${token}`;
    await page.goto(link);
    await post;
    await page.locator('#message').getByText('Loading your stats…').waitFor();
    assert.equal(page.url(), link);
    sendStats();
    await page.getByText('Account disabled').waitFor();
    const request = requests.find(request => request.method === 'POST');
    assert.equal(request.url, `${origin}${path}`);
    assert.equal(request.headers.origin, origin);
    assert.equal(request.headers.referer, undefined);
    assert.equal(request.headers.cookie, undefined);
    assert.deepEqual(JSON.parse(request.body), { token });
    assert.equal(await page.locator('#usage-total').getAttribute('title'), '18,446,744,073,709,551,615 bytes');
    assert.equal(await page.locator('#usage-download').textContent(), '0 B');
    assert.equal(await page.locator('#quota-upload').textContent(), 'Unavailable');
    assert.equal(await page.locator('#quota-download').textContent(), 'Unlimited');
    assert.equal(await page.locator('#quota-total').textContent(), '1 TiB');
    assert.equal(await page.locator('.month .value').textContent(), 'Unavailable');
    await page.getByText('Saved WaterWall snapshot').waitFor();
    assert.equal(await page.getByRole('status').textContent(), 'Stats updated.');
    assert.ok(await page.evaluate(() => document.documentElement.scrollWidth <= window.innerWidth));

    await page.reload();
    await page.getByText('Account disabled').waitFor();
    assert.equal(page.url(), link);
    assert.equal(requests.filter(request => request.method === 'POST').length, 2);

    status = 503;
    const pending = Promise.withResolvers();
    responseGate = pending.promise;
    await page.getByRole('button', { name: 'Refresh stats' }).press('Enter');
    await page.locator('#refresh[aria-disabled=true]').waitFor();
    assert.equal(await page.evaluate(() => document.activeElement.id), 'refresh');
    pending.resolve();
    await page.locator('#message').getByText('Usage data is temporarily unavailable.').waitFor();
    assert.equal(await page.evaluate(() => document.activeElement.id), 'refresh');
    assert.equal(await page.locator('#stats').isVisible(), false);

    const stalled = Promise.withResolvers();
    responseGate = stalled.promise;
    try {
        await page.clock.install();
        const request = page.waitForRequest(request => request.method() === 'POST');
        await page.getByRole('button', { name: 'Try again' }).press('Enter');
        await request;
        await page.clock.fastForward(10_001);
        await page.locator('#message').getByText('Loading stats timed out. Try again.').waitFor();
        assert.equal(await page.evaluate(() => document.activeElement.id), 'refresh');
    } finally {
        stalled.resolve();
        responseGate = Promise.resolve();
    }

    status = 404;
    await page.getByRole('button', { name: 'Try again' }).press('Enter');
    await page.locator('#message').getByText('This link is unavailable. Ask your administrator for a current link.').waitFor();
    assert.equal(await page.locator('#account-status').isVisible(), false);
    assert.equal(await page.locator('#refresh').isVisible(), false);
    assert.equal(await page.evaluate(() => document.activeElement.id), 'heading');
    assert.deepEqual(unexpected, []);
});

test('Chromium enables node stats and opens automatic links on the panel and dedicated ports', {
    skip: !process.env.WAVE_BACKEND || !process.env.WAVE_SITE_DIR ? 'Set WAVE_BACKEND and WAVE_SITE_DIR to test both builds together.' : false,
}, async t => {
    const fixture = await authFixture(t, process.env.WAVE_SITE_DIR, { encrypted: false, managed: true });
    await fixture.start();
    const cookie = await fixtureSession(fixture);
    const { socket } = await openPreview(t, fixture.origin, cookie);
    const perform = async (action, fields) => {
        const reply = await requestPreview(socket, action, fields);
        assert.equal(reply.ok, true, reply.feedback);
        return reply;
    };
    const name = 'Browser Stats profile';
    const created = await perform('create_core_config', { name });
    const { id: configId } = created.data.server.core.configs.find(config => config.name === name);
    const { result: { config, revision } } = await perform('get_core_config', { id: configId });
    config.nodes = ['staff', 'customers'].map(name => ({ name, type: 'AuthenticationServer' }));
    await perform('save_core_config', { id: configId, revision, config });
    const reservation = createServer().listen(0, fixture.bindHost);
    await once(reservation, 'listening');
    const dedicatedPort = reservation.address().port;
    await new Promise((resolve, reject) => reservation.close(error => error ? reject(error) : resolve()));

    const browser = await chromium.launch({ args: ['--enable-unsafe-swiftshader'] });
    t.after(() => browser.close());
    const adminContext = await browser.newContext({ viewport: coreDesktop });
    const separator = cookie.indexOf('=');
    await adminContext.addCookies([{ name: cookie.slice(0, separator), value: cookie.slice(separator + 1), url: fixture.origin }]);
    await adminContext.grantPermissions(['clipboard-read', 'clipboard-write'], { origin: fixture.origin });
    const admin = await adminContext.newPage();
    await admin.goto(`${fixture.origin}${fixture.basePath}/`);
    await admin.getByRole('link', { name, exact: true }).focus();
    await admin.keyboard.press('Enter');
    const panelPort = new URL(fixture.origin).port;
    const openOptions = () => admin.getByRole('button', { name: 'Node options' }).click();
    async function enableStats(node, port) {
        const dialog = admin.getByRole('dialog', { name: `Options for ${node}`, exact: true });
        const form = dialog.getByRole('form', { name: `Per-user stats options for ${node}` });
        const enabled = form.getByRole('checkbox', { name: 'Enable per-user stats' });
        const pathField = form.getByRole('textbox', { name: 'Path' });
        const portField = form.getByRole('textbox', { name: 'Port' });
        await selectConfigTab(admin, node);
        await openOptions();
        await enabled.waitFor();
        assert.equal(await enabled.isChecked(), false);
        assert.equal(await pathField.inputValue(), '');
        assert.equal(await portField.inputValue(), panelPort);
        await enabled.check();
        await pathField.fill(`/${node.toUpperCase()}/`);
        if (String(port) !== panelPort) await portField.fill(String(port));
        await form.getByRole('button', { name: 'Save', exact: true }).click();
        await admin.waitForFunction(({ field, path }) => field.value === path,
            { field: await pathField.elementHandle(), path: `/${node}` });
        assert.equal(await dialog.evaluate(el => el.matches(':modal')), true);
        assert.doesNotMatch(await dialog.innerText(), /saved .*stats options/i);
        assert.equal(await enabled.isChecked(), true);
        assert.equal(await pathField.inputValue(), `/${node}`);
        assert.equal(await portField.inputValue(), String(port));
        await form.getByRole('button', { name: 'Cancel' }).click();
        await dialog.waitFor({ state: 'hidden' });
        await expectLoggedOnce(admin, `Saved User Stats options for ${name} / ${node}.`);
    }
    async function createAccount(node, id, name, enabled = true) {
        await perform('create_config_user', { config_id: configId, node,
            user: { id, name, enabled, password: `synthetic account password ${id}` } });
    }
    async function copyRow(y, node, port, userId) {
        await admin.evaluate(() => navigator.clipboard.writeText(''));
        await click(admin, rosterColumnX.options, y);
        await click(admin, rosterColumnX.options + 40, y + 18 + 4 * 23);
        await admin.waitForFunction(async () => Boolean(await navigator.clipboard.readText()));
        await expectLoggedOnce(admin, 'Stats URL copied.');
        const url = await admin.evaluate(() => navigator.clipboard.readText());
        const link = new URL(url);
        assert.equal(link.port, String(port));
        assert.equal(link.pathname, `/${node}/${userId}`);
        assert.match(link.hash, /^#v2\.[1-9][0-9]*\.[a-f0-9]{64}$/);
        const description = await admin.locator('#canvas').getAttribute('aria-label');
        assert.equal(description.includes(link.hash.slice(1)), false);
        assert.equal(await admin.getByRole('button', { name: 'Dismiss' }).count(), 0);
        return url;
    }

    await enableStats('staff', panelPort);
    await createAccount('staff', '90', 'John');
    await panelStatus(admin, /1 users\./);
    const johnLink = await copyRow(226, 'staff', panelPort, '90');
    assert.equal(await copyRow(226, 'staff', panelPort, '90'), johnLink);
    await createAccount('staff', '91', 'Paul');
    await panelStatus(admin, /2 users\./);
    const paulLink = await copyRow(264, 'staff', panelPort, '91');
    await enableStats('customers', dedicatedPort);
    await createAccount('customers', '90', 'Customer', false);
    await panelStatus(admin, /1 users\./);
    const customerLink = await copyRow(226, 'customers', dedicatedPort, '90');

    const accountContext = await browser.newContext({ viewport: { width: 390, height: 844 } });
    const account = await accountContext.newPage();
    for (const [link, enabled] of [[johnLink, true], [paulLink, true], [customerLink, false]]) {
        await account.goto(link);
        await account.getByText('Saved WaterWall snapshot').waitFor();
        await account.getByText(enabled ? 'Account enabled' : 'Account disabled').waitFor();
        assert.equal(account.url(), link);
        assert.equal(await account.locator('.month .value').textContent(), 'Unavailable');
    }
    await account.reload();
    await account.getByText('Saved WaterWall snapshot').waitFor();
    assert.equal(account.url(), customerLink);
    const changedId = new URL(paulLink);
    changedId.hash = new URL(johnLink).hash;
    await account.goto(changedId.href);
    await account.locator('#message').getByText('This link is unavailable. Ask your administrator for a current link.').waitFor();
});
