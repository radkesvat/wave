const assert = require('node:assert/strict');
const { readFile } = require('node:fs/promises');
const { join } = require('node:path');
const { test } = require('node:test');
const { chromium } = require('playwright-core');
const { authFixture, fixtureSession, openPreview, requestPreview } = require('../backend/auth_fixture.cjs');
const { desktop, openView } = require('./workspace_fixture.cjs');

test('public User Stats opens private links without leaking the bearer and renders partial data on mobile', async t => {
    const markup = await readFile(join(__dirname, '../../backend/user_stats_page.html'), 'utf8');
    const nonce = 'test-fixture-nonce';
    const requests = [];
    const path = '/customer/usage';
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
    await page.goto(`${origin}${path}#example-bearer-link`);
    await post;
    await page.locator('#message').getByText('Loading your stats…').waitFor();
    assert.equal(page.url(), `${origin}${path}`);
    sendStats();
    await page.getByText('Account disabled').waitFor();
    const request = requests.find(request => request.method === 'POST');
    assert.equal(request.url, `${origin}${path}`);
    assert.equal(request.headers.origin, origin);
    assert.equal(request.headers.referer, undefined);
    assert.equal(request.headers.cookie, undefined);
    assert.deepEqual(JSON.parse(request.body), { token: 'example-bearer-link' });
    assert.equal(await page.locator('#usage-total').getAttribute('title'), '18,446,744,073,709,551,615 bytes');
    assert.equal(await page.locator('#usage-download').textContent(), '0 B');
    assert.equal(await page.locator('#quota-upload').textContent(), 'Unavailable');
    assert.equal(await page.locator('#quota-download').textContent(), 'Unlimited');
    assert.equal(await page.locator('#quota-total').textContent(), '1 TiB');
    assert.equal(await page.locator('.month .value').textContent(), 'Unavailable');
    await page.getByText('Saved WaterWall snapshot').waitFor();
    assert.equal(await page.getByRole('status').textContent(), 'Stats updated.');
    assert.ok(await page.evaluate(() => document.documentElement.scrollWidth <= window.innerWidth));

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

test('Chromium manages and redeems links through an isolated native Wave backend', {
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
    const { id } = created.data.server.core.configs.find(config => config.name === name);
    const { result: { config, revision } } = await perform('get_core_config', { id });
    config.nodes = ['First roster', 'Second roster'].map(name => ({ name, type: 'AuthenticationServer' }));
    await perform('save_core_config', { id, revision, config });
    await perform('create_config_user', { config_id: id, node: 'Second roster',
        user: { id: '90', name: 'Fixture browser account', password: 'synthetic account password' } });

    const browser = await chromium.launch({ args: ['--enable-unsafe-swiftshader'] });
    t.after(() => browser.close());
    const adminContext = await browser.newContext({ viewport: desktop });
    const separator = cookie.indexOf('=');
    await adminContext.addCookies([{ name: cookie.slice(0, separator), value: cookie.slice(separator + 1), url: fixture.origin }]);
    await adminContext.grantPermissions(['clipboard-read', 'clipboard-write'], { origin: fixture.origin });
    const admin = await adminContext.newPage();
    await admin.goto(`${fixture.origin}${fixture.basePath}/`);
    await openView(admin, 'Settings');
    await admin.getByRole('tab', { name: 'Panel', exact: true }).focus();
    await admin.keyboard.press('End');
    const settings = admin.getByRole('tabpanel', { name: 'User Stats' });
    const node = settings.getByLabel('AuthenticationServer node');
    const path = settings.getByLabel('Public base path');
    await path.fill('/stats/first-browser');
    await settings.getByRole('button', { name: 'Save stats path' }).click();
    await settings.getByText('No users found.').waitFor();
    await node.selectOption({ label: `${name} / Second roster` });
    assert.equal(await path.inputValue(), '');
    await path.fill('/Stats/Second-Browser/');
    await path.press('Enter');
    await settings.getByLabel('User roster').selectOption('90');
    assert.equal(await path.inputValue(), '/stats/second-browser');
    await settings.getByRole('button', { name: 'Verify account' }).click();
    await settings.getByText(/Fixture browser account.*Created/).waitFor();
    await settings.getByRole('button', { name: 'Issue link for this account' }).click();
    await settings.getByRole('button', { name: 'Copy private link' }).click();
    await settings.getByText('Private link copied.').waitFor();
    const link = await admin.evaluate(() => navigator.clipboard.readText());
    assert.equal(new URL(link).pathname, '/stats/second-browser');

    const accountContext = await browser.newContext({ viewport: { width: 390, height: 844 } });
    const account = await accountContext.newPage();
    await account.goto(link);
    await account.getByText('Saved WaterWall snapshot').waitFor();
    assert.equal(new URL(account.url()).hash, '');
    assert.equal(await account.locator('.month .value').textContent(), 'Unavailable');

    await settings.getByLabel('Account with an active link').selectOption('90');
    await settings.getByRole('button', { name: 'Revoke link' }).click();
    await settings.getByText(/revoked the User Stats link|private link revoked/i).waitFor();
    await account.bringToFront();
    await account.getByRole('button', { name: 'Refresh stats' }).press('Enter');
    await account.locator('#message').getByText('This link is unavailable. Ask your administrator for a current link.').waitFor();
});
