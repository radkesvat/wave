const assert = require('node:assert/strict');
const { readFile, writeFile } = require('node:fs/promises');
const { test } = require('node:test');
const { setTimeout: delay } = require('node:timers/promises');
const { chromium } = require('playwright-core');
const { authFixture, fixtureSession, timeout } = require('../backend/auth_fixture.cjs');
const { selectPanelTheme, waitForTheme } = require('./workspace_fixture.cjs');

const viewport = { width: 1280, height: 800 };
const patternSignInDialogWidth = 650;

function waitForStatus(page, name) {
    return page.getByRole('img', { name, exact: true }).waitFor({ timeout });
}

function settleCanvas(page) {
    return page.evaluate(() => new Promise(resolve => requestAnimationFrame(() => requestAnimationFrame(resolve))));
}

async function matchingPixels(page, clip, color) {
    const image = await page.screenshot({ clip, scale: 'css' });
    return page.evaluate(async ({ content, color }) => {
        const bitmap = await createImageBitmap(new Blob([Uint8Array.from(atob(content), c => c.charCodeAt(0))]));
        const canvas = new OffscreenCanvas(bitmap.width, bitmap.height);
        const context = canvas.getContext('2d');
        context.drawImage(bitmap, 0, 0);
        const pixels = context.getImageData(0, 0, bitmap.width, bitmap.height).data;
        const [r, g, b] = color;
        const matches = [];
        for (let i = 0; i < pixels.length; i += 4) {
            if (pixels[i] === r && pixels[i + 1] === g && pixels[i + 2] === b) matches.push(i / 4);
        }
        return matches;
    }, { content: image.toString('base64'), color });
}

async function visibleInputs(page, top, bottom, x = 780) {
    await page.mouse.move(0, 0);
    await settleCanvas(page);
    const pixels = new Set(await matchingPixels(page, { x, y: top, width: 1, height: bottom - top }, [13, 11, 14]));
    const positions = [];
    let start = -1;
    for (let y = 0; y <= bottom - top; y++) {
        const inset = pixels.has(y);
        if (inset && start === -1) start = y;
        if (!inset && start !== -1) {
            if (y - start >= 18 && y - start < 36) positions.push({ x, y: top + Math.floor((y + start) / 2) });
            start = -1;
        }
    }
    return positions;
}

async function entryDialogBottom(page, borderColor = [138, 132, 149]) {
    await settleCanvas(page);
    const { width, height } = page.viewportSize();
    const y = 110;
    const outline = await matchingPixels(page, { x: Math.floor(width / 2), y, width: 1, height: height - y },
        borderColor);
    assert.ok(outline.length >= 2, 'Expected the entry dialog outline.');
    return y + outline.at(-1) + 1;
}

async function patternGrid(page) {
    await settleCanvas(page);
    const clip = { x: 0, y: 80, ...page.viewportSize() };
    clip.height -= clip.y;
    const { width } = clip;
    const pixels = new Set(await matchingPixels(page, clip, [234, 235, 255]));
    const centers = [];
    // Isolate small, solid dots from text and find the evenly spaced 4×4 array.
    while (pixels.size) {
        const [first] = pixels;
        const component = [first];
        pixels.delete(first);
        let left = width;
        let right = 0;
        let top = clip.height;
        let bottom = 0;
        for (const pixel of component) {
            const x = pixel % width;
            const y = Math.floor(pixel / width);
            left = Math.min(left, x);
            right = Math.max(right, x);
            top = Math.min(top, y);
            bottom = Math.max(bottom, y);
            for (const neighbor of [pixel - 1, pixel + 1, pixel - width, pixel + width]) {
                if (pixels.delete(neighbor)) component.push(neighbor);
            }
        }
        const w = right - left + 1;
        const h = bottom - top + 1;
        if (w >= 4 && w <= 10 && h >= 4 && h <= 10 && component.length >= w * h * 0.6) {
            centers.push({ x: (left + right) / 2 + clip.x, y: (top + bottom) / 2 + clip.y });
        }
    }
    const near = (a, b) => Math.abs(a - b) <= 1.5;
    for (const start of centers) {
        for (const end of centers) {
            const step = (end.x - start.x) / 3;
            if (step < 20 || step > 65 || !near(start.y, end.y)) continue;
            const nodes = Array.from({ length: 16 }, (_, i) => centers.find(point =>
                near(point.x, start.x + (i % 4) * step) && near(point.y, start.y + Math.floor(i / 4) * step)));
            if (nodes.every(Boolean)) return nodes;
        }
    }
    assert.fail('Expected sixteen evenly spaced pattern nodes.');
}

async function drawPattern(page, path, { touch, beforeRelease, cancel = false } = {}) {
    const grid = await patternGrid(page);
    const [start, ...points] = path.map(index => grid[index]);
    if (touch) {
        const send = (type, point) => touch.send('Input.dispatchTouchEvent', { type, touchPoints: point ? [point] : [] });
        await send('touchStart', start);
        for (const point of points) await send('touchMove', point);
        await send(cancel ? 'touchCancel' : 'touchEnd');
    } else {
        await page.mouse.move(start.x, start.y);
        await page.mouse.down();
        await settleCanvas(page);
        for (const point of points) {
            await page.mouse.move(point.x, point.y);
            await settleCanvas(page);
        }
        await beforeRelease?.();
        await page.mouse.up();
    }
    await settleCanvas(page);
}

const clickAt = (page, x, y) => page.mouse.click(x, y, { delay: 40 });

async function activatePaintedButton(page, x, top, bottom, last = false) {
    await page.mouse.move(0, 0);
    await settleCanvas(page);
    const pixels = await matchingPixels(page, { x, y: top, width: 1, height: bottom - top }, [69, 64, 79]);
    const runs = [];
    let start = 0;
    for (let i = 1; i <= pixels.length; i++) {
        if (pixels[i] === pixels[i - 1] + 1) continue;
        if (i - start >= 12) runs.push((pixels[start] + pixels[i - 1]) / 2 + top);
        start = i;
    }
    const y = last ? runs.at(-1) : runs[0];
    assert.ok(y, 'Expected an enabled button.');
    await clickAt(page, x, y);
}

async function patternAction(page, x, last = false) {
    const grid = await patternGrid(page);
    const top = Math.ceil(grid.at(-1).y);
    await activatePaintedButton(page, x, top, Math.min(top + 195, page.viewportSize().height), last);
}

async function actionLeftOfInput(page, field) {
    const { width } = page.viewportSize();
    const pixels = new Set(await matchingPixels(page,
        { x: 0, y: field.y + 9, width, height: 1 }, [13, 11, 14]));
    let left = field.x;
    while (pixels.has(left - 1)) left--;
    return left + 5;
}

async function activateEntryAction(page, { fromRight = 42, dialogWidth = 500, borderColor } = {}) {
    const { width } = page.viewportSize();
    const right = (width + Math.min(width - 24, dialogWidth)) / 2 - 12;
    await clickAt(page, right - fromRight, await entryDialogBottom(page, borderColor) - 25);
}

function waitForSignIn(page) {
    return page.waitForResponse(response => response.url().endsWith('/api/auth/sign-in') &&
        response.request().method() === 'POST', { timeout });
}

async function holdFirstAuthRequest(page, endpoint) {
    const gate = Promise.withResolvers();
    let requests = 0;
    await page.route(endpoint, async route => {
        if (++requests === 1) await gate.promise;
        await route.continue();
    });
    return { release: gate.resolve, requests: () => requests };
}

async function fillInput(page, field, text, paste = false) {
    await page.mouse.click(field.x, field.y, { delay: 40 });
    await page.locator('#wave-text-input').waitFor({ state: 'visible', timeout });
    await page.keyboard.press('Control+a');
    await settleCanvas(page);
    if (paste) {
        await page.evaluate(text => navigator.clipboard.writeText(text), text);
        await page.keyboard.press('Control+v');
    } else {
        await page.keyboard.insertText(text);
    }
    await settleCanvas(page);
}

async function submitCredentials(page, { username, password }, pastePassword = false) {
    const fields = await visibleInputs(page, 110, viewport.height - 30);
    assert.equal(fields.length, 2, 'The entry dialog has two visible credential fields.');
    await fillInput(page, fields[0], username);
    await fillInput(page, fields[1], password, pastePassword);
    await page.keyboard.press('Enter');
}

async function showPatternOffer(page, credentials, pastePassword = false) {
    await submitCredentials(page, credentials, pastePassword);
    await waitForStatus(page, /Pattern sign-in offer\..*Draw the same pattern twice to confirm it\./);
}

async function finishSetupWithPassword(page, credentials, pastePassword = false) {
    await showPatternOffer(page, credentials, pastePassword);
    await activateEntryAction(page, { fromRight: 180 });
}

async function submitBasePath(page, value) {
    const [field] = await visibleInputs(page, 110, viewport.height - 30);
    assert.ok(field, 'The base path dialog has a visible field.');
    if (value === undefined) {
        await page.mouse.click(field.x, field.y, { delay: 40 });
        await page.locator('#wave-text-input').waitFor({ state: 'visible', timeout });
    } else {
        await fillInput(page, field, value);
    }
    await page.keyboard.press('Enter');
}

async function phoneAuthFixture(t, viewport, userAgent) {
    assert.ok(process.env.WAVE_SITE_DIR, 'Set WAVE_SITE_DIR to a built Wave frontend.');
    const fixture = await authFixture(t, process.env.WAVE_SITE_DIR, { encrypted: false });
    await fixture.start();
    const panel = fixture.origin + fixture.basePath + '/';
    const credentials = { username: 'ada', password: 'tF6! gmq2Y' };
    const setup = await fetch(panel + 'api/auth/setup', {
        method: 'POST',
        headers: { Origin: fixture.origin, 'X-Wave-CSRF': '1', 'Content-Type': 'application/json' },
        body: JSON.stringify(credentials),
        signal: AbortSignal.timeout(timeout),
    });
    assert.equal(setup.status, 201);

    const browser = await chromium.launch({ args: ['--enable-unsafe-swiftshader'] });
    t.after(() => browser.close());
    const phone = await browser.newPage({ viewport, deviceScaleFactor: 3, isMobile: true, hasTouch: true, userAgent });
    return { panel, credentials, browser, phone };
}

async function waitForShellExit(pid) {
    const deadline = Date.now() + timeout;
    while (Date.now() < deadline) {
        try {
            process.kill(pid, 0);
        } catch (error) {
            assert.equal(error.code, 'ESRCH');
            return;
        }
        await delay(20);
    }
    assert.fail(`Console shell ${pid} is still running after sign-out.`);
}

test('docks the phone keyboard and enters sign-in credentials in the focused fields', async t => {
    const phoneSize = { width: 320, height: 568 };
    const viewportLimit = 4096;
    const { panel, credentials, browser, phone } = await phoneAuthFixture(t, phoneSize,
        'Mozilla/5.0 (iPhone; CPU iPhone OS 18_6 like Mac OS X) AppleWebKit/605.1.15 (KHTML, like Gecko) Version/18.6 Mobile/15E148 Safari/604.1');
    await phone.addInitScript(limit => {
        // Model a GPU where the sign-in buffer fits and the taller workspace buffer exceeds the limit.
        const webgl = WebGL2RenderingContext.prototype;
        const getParameter = webgl.getParameter;
        webgl.getParameter = function (parameter) {
            if (parameter === this.MAX_VIEWPORT_DIMS) return new Int32Array([limit, limit]);
            if (parameter === this.MAX_RENDERBUFFER_SIZE || parameter === this.MAX_TEXTURE_SIZE) return limit;
            return getParameter.call(this, parameter);
        };
        for (const dimension of ['width', 'height']) {
            const canvas = HTMLCanvasElement.prototype;
            const property = Object.getOwnPropertyDescriptor(canvas, dimension);
            Object.defineProperty(canvas, dimension, {
                ...property,
                set(value) { property.set.call(this, this.id === 'canvas' ? Math.min(limit, value) : value); },
            });
        }
    }, viewportLimit);
    const keyboard = phone.locator('#wave-keyboard');
    const input = phone.locator('#wave-text-input');
    const key = name => keyboard.getByRole('button', { name, exact: true });
    const press = name => key(name).tap({ timeout });
    const fields = page => visibleInputs(page, 110, phoneSize.height - 30, phoneSize.width - 45);

    await phone.goto(panel);
    await waitForStatus(phone, 'Sign in to Wave. Welcome.');
    assert.equal(await keyboard.isVisible(), false);
    const tapField = async index => {
        const positions = await fields(phone);
        assert.equal(positions.length, 2);
        await phone.touchscreen.tap(positions[index].x, positions[index].y);
    };
    await tapField(0);
    await keyboard.waitFor({ timeout });
    assert.equal(await input.getAttribute('inputmode'), 'none');
    await settleCanvas(phone);
    const dock = await keyboard.boundingBox();
    assert.ok(dock.y > 0 && Math.abs(dock.y + dock.height - phoneSize.height) <= 1,
        'The phone keyboard reaches the bottom of the viewport.');
    assert.ok(await entryDialogBottom(phone) <= dock.y,
        'The sign-in form and its footer stay above the keyboard.');

    await press('a');
    await press('x');
    await press('Backspace');
    assert.equal(await input.evaluate(element => element === document.activeElement), true);
    await press('Hide keyboard');
    await keyboard.waitFor({ state: 'hidden', timeout });
    await tapField(0);
    await keyboard.waitFor({ timeout });
    await press('d');
    await press('a');
    await press('Return');
    await keyboard.waitFor({ state: 'hidden', timeout });

    await tapField(1);
    for (const name of ['t', 'Shift', 'F', '123', '6', '!', 'ABC', 'Space', 'g', 'm', 'q', '123', '2', 'ABC', 'Shift', 'Y']) {
        await press(name);
    }
    const signIn = phone.waitForResponse('**/api/auth/sign-in', { timeout });
    const bottom = await entryDialogBottom(phone);
    await phone.touchscreen.tap(phoneSize.width - 64, bottom - 29);
    const reply = await signIn;
    assert.deepEqual(reply.request().postDataJSON(), credentials);
    assert.equal(reply.status(), 204);
    await waitForStatus(phone, /Wave Server Status.*CPU/);
    await keyboard.waitFor({ state: 'hidden', timeout });
    await settleCanvas(phone);
    const surface = await phone.locator('#canvas').evaluate(canvas => {
        const { width, height } = canvas.getBoundingClientRect();
        const { drawingBufferWidth, drawingBufferHeight } = canvas.getContext('webgl2');
        return { width, height, dpr: devicePixelRatio, drawingBufferWidth, drawingBufferHeight };
    });
    assert.ok(surface.height * surface.dpr > viewportLimit, 'The full-density workspace exceeds the GPU limit.');
    assert.ok(surface.drawingBufferHeight > 0 && surface.drawingBufferHeight <= viewportLimit,
        'The workspace backing height fits the GPU limit.');
    const scaledWidth = surface.width * surface.drawingBufferHeight / surface.height;
    assert.ok(Math.abs(surface.drawingBufferWidth - scaledWidth) <= 1,
        'Both workspace backing dimensions use the same scale.');
    await phone.touchscreen.tap(130, 25);
    await phone.locator('#menu[aria-expanded="true"]').waitFor({ timeout });
    await phone.touchscreen.tap(130, 25);
    await phone.locator('#menu[aria-expanded="false"]').waitFor({ timeout });
    await phone.touchscreen.tap(142, 146);
    await waitForStatus(phone, /Wave Settings\. Panel tab\./);
    await phone.close();

    const desktop = await browser.newPage({ viewport: phoneSize, hasTouch: true });
    await desktop.goto(panel);
    await waitForStatus(desktop, 'Sign in to Wave. Welcome.');
    const [username] = await fields(desktop);
    await desktop.touchscreen.tap(username.x, username.y);
    await desktop.locator('#wave-text-input').waitFor({ timeout });
    assert.equal(await desktop.locator('#wave-keyboard').isVisible(), false,
        'A narrow desktop browser keeps its regular text input.');
});

test('uses the phone workspace over HTTP while both sockets are unavailable and detects sign-out', async t => {
    const phoneSize = { width: 414, height: 896 };
    const { panel, credentials, phone } = await phoneAuthFixture(t, phoneSize,
        'Mozilla/5.0 (iPhone; CPU iPhone OS 18_6 like Mac OS X) AppleWebKit/605.1.15 (KHTML, like Gecko) CriOS/145.0.0.0 Mobile/15E148 Safari/604.1');
    let monitorAttempts = 0;
    await phone.routeWebSocket('**/ws/panel', () => { ++monitorAttempts; });
    await phone.routeWebSocket(/\/ws\/workspace(?:\?|$)/, socket => socket.close({ code: 1011 }));
    const sessionEndpoint = panel + 'api/session';
    const workspaceEndpoint = panel + 'api/workspace';
    const workspaceRequest = (request, method) =>
        request.url().split('?')[0] === workspaceEndpoint && request.method() === method;
    const workspaceRead = () => phone.waitForResponse(reply => workspaceRequest(reply.request(), 'GET'), { timeout });
    const heldSession = await holdFirstAuthRequest(phone, sessionEndpoint);

    await phone.goto(panel);
    await waitForStatus(phone, 'Sign in to Wave. Welcome.');
    for (const [index, value] of [credentials.username, credentials.password].entries()) {
        const fields = await visibleInputs(phone, 110, phoneSize.height - 30, phoneSize.width - 45);
        assert.equal(fields.length, 2);
        const { x, y } = fields[index];
        await phone.touchscreen.tap(x, y);
        await phone.locator('#wave-text-input').waitFor({ timeout });
        await phone.keyboard.insertText(value);
        await settleCanvas(phone);
    }
    const signIn = phone.waitForResponse('**/api/auth/sign-in', { timeout });
    await phone.locator('#wave-keyboard').getByRole('button', { name: 'Return', exact: true }).tap({ timeout });
    assert.equal((await signIn).status(), 204);

    const initialWorkspace = workspaceRead();
    let identity;
    try {
        await waitForStatus(phone, 'Checking the session…');
        identity = phone.waitForResponse(sessionEndpoint, { timeout });
    } finally {
        heldSession.release();
    }
    const response = await identity;
    assert.equal(monitorAttempts, 1, 'The session socket connected without delivering an identity.');
    assert.equal(response.status(), 200);
    const session = await response.json();
    assert.equal(session.username, credentials.username);
    assert.ok(session.session_id);
    const initial = await initialWorkspace;
    assert.equal(initial.status(), 200);
    assert.equal(await initial.request().headerValue('X-Wave-Session'), session.session_id);
    const snapshot = await initial.json();
    assert.equal(snapshot.type, 'snapshot');
    assert.ok(snapshot.workspace_id);
    assert.equal(snapshot.users_roster, false);
    await waitForStatus(phone, /Wave Server Status.*CPU/);
    await phone.touchscreen.tap(200, 146);
    await waitForStatus(phone, /Wave Settings\. Panel tab\./);

    const saves = [];
    const tap = async (x, y) => {
        await phone.touchscreen.tap(x, y);
        await settleCanvas(phone);
    };
    phone.on('request', request => {
        if (workspaceRequest(request, 'POST')) saves.push(request);
    });
    const savedTheme = phone.waitForResponse(reply => workspaceRequest(reply.request(), 'POST'), { timeout });
    await selectPanelTheme(phone, 'Light', tap);
    const save = await savedTheme;
    assert.equal(save.status(), 200);
    const request = save.request();
    assert.equal(await request.headerValue('X-Wave-CSRF'), '1');
    assert.equal(await request.headerValue('X-Wave-Session'), session.session_id);
    assert.equal(await request.headerValue('X-Wave-Workspace'), snapshot.workspace_id);
    const submission = request.postDataJSON();
    assert.equal(submission.action, 'apply_theme');
    assert.equal(submission.theme, 'light');
    const reply = await save.json();
    assert.equal(reply.request_id, submission.request_id);
    assert.equal(reply.ok, true);
    assert.equal(reply.data.settings.theme, 'light');
    await waitForTheme(phone, 'f0f2f7');
    const refreshed = await workspaceRead();
    assert.equal(refreshed.status(), 200);
    assert.equal((await refreshed.json()).data.settings.theme, 'light');

    // Lose the acknowledgement after the server applies the action. Polling should recover the saved state.
    let savedBeforeDisconnect;
    await phone.route(workspaceEndpoint, async route => {
        savedBeforeDisconnect = await route.fetch();
        await route.abort();
    }, { times: 1 });
    const originalTheme = snapshot.data.settings.theme;
    const recovered = phone.waitForResponse(async reply => reply.ok() && workspaceRequest(reply.request(), 'GET') &&
        (await reply.json()).data.settings.theme === originalTheme, { timeout });
    await selectPanelTheme(phone, 'Default', tap);
    await recovered;
    assert.equal(savedBeforeDisconnect.status(), 200);
    assert.equal((await savedBeforeDisconnect.json()).ok, true);
    await waitForTheme(phone, '080c10');

    const expired = phone.waitForResponse(reply => reply.status() === 401 &&
        (reply.url() === sessionEndpoint || workspaceRequest(reply.request(), 'GET')), { timeout });
    const signedOut = await phone.request.post(panel + 'api/auth/sign-out', {
        headers: { Origin: new URL(panel).origin, 'X-Wave-CSRF': '1' },
        data: {},
    });
    assert.equal(signedOut.status(), 204);
    assert.equal((await expired).status(), 401);
    await waitForStatus(phone, 'Sign in to Wave. Welcome.');
    assert.equal(saves.length, 2, 'Polling never replays even an unconfirmed action.');
});

test('completes remote setup with the installer link after closing the original tab', async t => {
    assert.ok(process.env.WAVE_SITE_DIR, 'Set WAVE_SITE_DIR to a built Wave frontend.');
    const token = 'a'.repeat(64);
    const fixture = await authFixture(t, process.env.WAVE_SITE_DIR,
        { encrypted: false, basePath: null, setupToken: token });
    await fixture.start();

    const browser = await chromium.launch({ args: ['--enable-unsafe-swiftshader'] });
    t.after(() => browser.close());
    const page = await browser.newPage({ viewport });
    const setupLink = fixture.origin + '/#setup=' + token;
    const basePath = '/remote-panel';
    const baseEndpoint = '**/_wave-setup/api/auth/base-path';
    await page.goto(fixture.origin + '/');
    await waitForStatus(page, 'Panel base path. Setup.');
    const denied = page.waitForResponse(baseEndpoint, { timeout });
    await submitBasePath(page, basePath);
    assert.equal((await denied).status(), 403);
    await waitForStatus(page, 'Panel base path. Open the setup URL printed by the installer. Setup.');

    await page.goto(setupLink);
    await waitForStatus(page, 'Panel base path. Setup.');
    assert.equal(new URL(page.url()).hash, '');
    const saved = page.waitForResponse(baseEndpoint, { timeout });
    await submitBasePath(page, basePath);
    const savedResponse = await saved;
    assert.equal(savedResponse.status(), 201);
    assert.equal(await savedResponse.request().headerValue('x-wave-setup-token'), token);
    await waitForStatus(page, 'Set up administrator. Setup.');
    assert.equal(new URL(page.url()).pathname, basePath + '/setup');
    await page.close();

    const resumed = await browser.newPage({ viewport });
    const setupEndpoint = '**/api/auth/setup';
    const credentials = { username: 'installer', password: 'browser installer passphrase! 82K' };
    await resumed.goto(fixture.origin + '/#setup=' + 'b'.repeat(64));
    await waitForStatus(resumed, 'Set up administrator. Setup.');
    const rejected = resumed.waitForResponse(setupEndpoint, { timeout });
    await finishSetupWithPassword(resumed, credentials);
    assert.equal((await rejected).status(), 403);
    await waitForStatus(resumed, 'Set up administrator. Open the setup URL printed by the installer. Setup.');

    await resumed.goto(setupLink);
    await waitForStatus(resumed, 'Set up administrator. Setup.');
    assert.equal(new URL(resumed.url()).hash, '');
    await resumed.reload();
    await waitForStatus(resumed, 'Set up administrator. Setup.');
    const created = resumed.waitForResponse(setupEndpoint, { timeout });
    await finishSetupWithPassword(resumed, credentials);
    const createdResponse = await created;
    assert.equal(createdResponse.status(), 201);
    assert.equal(await createdResponse.request().headerValue('x-wave-setup-token'), token);
    await waitForStatus(resumed, 'Sign in to Wave. Welcome.');
    assert.equal(await resumed.evaluate(() => sessionStorage.getItem('wave.setupToken')), null);
    assert.equal((await resumed.request.get(fixture.origin + '/')).status(), 404);
});

test('sets a panel base path, authenticates an administrator and closes the terminal on sign-out', async t => {
    assert.ok(process.env.WAVE_SITE_DIR, 'Set WAVE_SITE_DIR to a built Wave frontend.');
    const fixture = await authFixture(t, process.env.WAVE_SITE_DIR, { encrypted: false, basePath: null });
    await fixture.start();
    const browser = await chromium.launch({ args: ['--enable-unsafe-swiftshader'] });
    t.after(() => browser.close());
    const context = await browser.newContext({ viewport });
    await context.grantPermissions(['clipboard-read', 'clipboard-write'], { origin: fixture.origin });
    const page = await context.newPage();
    const base = '/control-room/wave';
    const credentials = { username: 'fixture-browser', password: 'fake browser test passphrase 5Vx2m 🔒' };
    const sessionGate = Promise.withResolvers();
    await page.routeWebSocket('**/ws/panel', socket => {
        socket.connectToServer().onMessage(async message => {
            await sessionGate.promise;
            socket.send(message);
        });
    });
    await page.route('**/api/session', async route => {
        await sessionGate.promise;
        await route.continue();
    });

    await page.goto(fixture.origin + '/');
    await waitForStatus(page, 'Panel base path. Setup.');
    assert.equal(new URL(page.url()).pathname, '/_wave-setup/base-path');
    const baseEndpoint = '**/_wave-setup/api/auth/base-path';
    await page.route(baseEndpoint, route => route.fulfill({ status: 400 }), { times: 1 });
    const defaultPath = page.waitForResponse(baseEndpoint, { timeout });
    await submitBasePath(page);
    const rejectedPath = await defaultPath;
    assert.equal(rejectedPath.status(), 400);
    assert.deepEqual(rejectedPath.request().postDataJSON(), { 'panel-base-path': '/panel' });
    await waitForStatus(page, /^Panel base path\.(?! Operation in progress\.)/);
    const chosenPath = page.waitForResponse(baseEndpoint, { timeout });
    await submitBasePath(page, base);
    assert.equal((await chosenPath).status(), 201);
    await waitForStatus(page, 'Set up administrator. Setup.');
    assert.equal(new URL(page.url()).pathname, base + '/setup');
    assert.equal(JSON.parse(await readFile(fixture.database, 'utf8'))['panel-base-path'], base);
    assert.equal((await context.request.get(fixture.origin + base + '/terminal/xterm.js')).status(), 401);
    for (const path of ['/', '/panel', '/api/session', '/_wave-setup/base-path', base + '-other/']) {
        const outside = await context.request.get(fixture.origin + path);
        assert.equal(outside.status(), 404, path);
        assert.match(await outside.text(), /<h1>404 Not Found<\/h1>/);
    }
    const setupEndpoint = '**/api/auth/setup';
    const heldSetup = await holdFirstAuthRequest(page, setupEndpoint);
    let rejectedSetup;
    try {
        await finishSetupWithPassword(page, { ...credentials, password: 'Password1' });
        await waitForStatus(page, 'Set up administrator. Operation in progress. Setup.');
        const bottom = await entryDialogBottom(page);
        await page.mouse.click(820, bottom - 25, { delay: 40 });
        await page.keyboard.press('Enter');
        await settleCanvas(page);
        assert.equal(heldSetup.requests(), 1, 'Setup sends one request while it is pending.');
        rejectedSetup = page.waitForResponse(setupEndpoint, { timeout });
    } finally {
        heldSetup.release();
    }
    assert.equal((await rejectedSetup).status(), 422);
    await waitForStatus(page, 'Set up administrator. Choose a less predictable password. A longer password may help. Setup.');
    const setup = page.waitForRequest(setupEndpoint, { timeout });
    await finishSetupWithPassword(page, credentials, true);
    assert.deepEqual((await setup).postDataJSON(), credentials);

    await waitForStatus(page, 'Sign in to Wave. Welcome.');
    assert.equal(heldSetup.requests(), 2, 'Retrying the rejected setup reaches the backend.');
    const signInEndpoint = '**/api/auth/sign-in';
    const rejectedSignIn = page.waitForResponse(signInEndpoint, { timeout });
    await submitCredentials(page, { ...credentials, password: 'different fixture passphrase 88' });
    assert.equal((await rejectedSignIn).status(), 401);
    // The backend throttles attempts for one second following a rejected sign-in.
    const cooldown = delay(1100);
    await waitForStatus(page, 'Sign in to Wave. The username or password was rejected. Welcome.');
    await cooldown;

    const heldSignIn = await holdFirstAuthRequest(page, signInEndpoint);
    let acceptedSignIn;
    try {
        await submitCredentials(page, credentials);
        await waitForStatus(page, 'Sign in to Wave. Operation in progress. Welcome.');
        acceptedSignIn = page.waitForResponse(signInEndpoint, { timeout });
    } finally {
        heldSignIn.release();
    }
    assert.equal((await acceptedSignIn).status(), 204);
    try {
        await waitForStatus(page, 'Checking the session…');
    } finally {
        sessionGate.resolve();
    }
    const workspace = /Wave Server Status.*CPU/;
    await waitForStatus(page, workspace);
    assert.doesNotMatch(await page.locator('#canvas').getAttribute('aria-label'), /(?:Setup|Welcome)\.$/);
    await page.reload();
    await waitForStatus(page, workspace);

    let shellPid;
    if (process.platform === 'linux') {
        await page.getByRole('link', { name: 'Console', exact: true }).focus();
        await page.keyboard.press('Enter');
        await page.getByRole('button', { name: 'Open terminal', exact: true }).click({ timeout });
        const terminal = page.locator('#wave-console-terminal');
        await page.locator('#wave-console-status').getByText(/Connected to host shell/).waitFor({ timeout });
        await terminal.locator('textarea').focus();
        await page.evaluate(() => navigator.clipboard.writeText(
            'if [ -t 0 ] && [ -t 1 ]; then printf "PTY_%s:%s\\n" OK "$$"; fi'
        ));
        await page.keyboard.press('Control+Shift+v');
        await settleCanvas(page);
        await page.keyboard.press('Enter');
        const pidLine = terminal.locator('.xterm-rows').getByText(/^PTY_OK:\d+$/);
        await pidLine.waitFor({ timeout });
        shellPid = Number((await pidLine.textContent()).split(':')[1]);
        assert.ok(Number.isSafeInteger(shellPid) && shellPid > 0);
    }

    await page.mouse.click(134, 23, { delay: 40 });
    await settleCanvas(page);
    await page.mouse.click(172, 198, { delay: 40 });
    await page.waitForFunction(() => document.getElementById('panel-controls').inert, null, { timeout });
    const signOut = page.waitForResponse('**/api/auth/sign-out', { timeout });
    await page.mouse.click(757, 426, { delay: 40 });
    assert.equal((await signOut).status(), 204);
    await waitForStatus(page, 'Sign in to Wave. Welcome.');
    if (shellPid) await waitForShellExit(shellPid);
    await page.goto(fixture.origin + base + '/');
    await waitForStatus(page, 'Sign in to Wave. Welcome.');

    await fixture.stop();
    const state = JSON.parse(await readFile(fixture.database, 'utf8'));
    delete state['panel-base-path'];
    await writeFile(fixture.database, JSON.stringify(state));
    await fixture.start();
    await page.goto(fixture.origin + '/');
    await waitForStatus(page, 'Sign in to Wave. Welcome.');
    assert.equal(new URL(page.url()).pathname, '/_wave-setup/sign-in');
    await submitCredentials(page, credentials);
    await waitForStatus(page, 'Panel base path. Setup.');
    const recovered = '/recovered/wave';
    await submitBasePath(page, recovered);
    await waitForStatus(page, workspace);
    assert.equal(new URL(page.url()).pathname, recovered + '/');
    assert.equal((await context.request.get(fixture.origin + base + '/')).status(), 404);
    assert.equal(JSON.parse(await readFile(fixture.database, 'utf8'))['panel-base-path'], recovered);
});

const patternGesture = [0, 3, 10, 14, 9, 13];
const alternateGesture = [0, 3, 10, 14, 9, 5];
const encodedPattern = '0123ae9d';

test('uses the saved panel theme for pattern and password sign-in in a fresh browser context', async t => {
    assert.ok(process.env.WAVE_SITE_DIR, 'Set WAVE_SITE_DIR to a built Wave frontend.');
    const fixture = await authFixture(t, process.env.WAVE_SITE_DIR, { encrypted: false });
    await fixture.start();
    const panel = fixture.origin + fixture.basePath + '/';
    const browser = await chromium.launch({ args: ['--enable-unsafe-swiftshader'] });
    t.after(() => browser.close());
    const page = await browser.newPage({ viewport });
    const post = (action, data) => page.request.post(panel + 'api/auth/' + action, {
        headers: { Origin: fixture.origin, 'X-Wave-CSRF': '1' }, data, timeout,
    });
    const credentials = { username: 'fixture-theme', password: 'fixture theme passphrase 4Dk#8' };
    assert.equal((await post('setup', { ...credentials, pattern: encodedPattern })).status(), 201);
    assert.equal((await post('sign-in', credentials)).status(), 204);
    const socket = page.waitForEvent('websocket', {
        predicate: ws => new URL(ws.url()).pathname === fixture.basePath + '/ws/workspace', timeout,
    });
    await page.goto(panel);
    await waitForStatus(page, /Wave Server Status.*CPU/);
    const saved = (await socket).waitForEvent('framereceived', {
        predicate: ({ payload }) => typeof payload === 'string' && JSON.parse(payload).action === 'apply_theme',
        timeout,
    });
    await selectPanelTheme(page, 'Light');
    const reply = JSON.parse((await saved).payload);
    assert.equal(reply.ok, true, reply.feedback);
    assert.equal(reply.data.settings.theme, 'light');

    const visitor = await browser.newPage({ viewport });
    await visitor.goto(panel);
    await waitForStatus(visitor, /^Sign in to Wave\. Pattern sign-in\./);
    await waitForTheme(visitor, 'f0f2f7');
    const borderColor = [104, 113, 137];
    await activateEntryAction(visitor, { dialogWidth: patternSignInDialogWidth, fromRight: 180, borderColor });
    await waitForStatus(visitor, /^Sign in to Wave\.(?! Pattern sign-in\.)/);
    await entryDialogBottom(visitor, borderColor);
});

test('offers optional pattern setup after password and signs in with pattern or fallback', async t => {
    assert.ok(process.env.WAVE_SITE_DIR, 'Set WAVE_SITE_DIR to a built Wave frontend.');
    const fixture = await authFixture(t, process.env.WAVE_SITE_DIR, { encrypted: false });
    await fixture.start();
    const panel = fixture.origin + fixture.basePath + '/';
    const browser = await chromium.launch({ args: ['--enable-unsafe-swiftshader'] });
    t.after(() => browser.close());
    const page = await browser.newPage({ viewport });
    const credentials = { username: 'fixture-pattern', password: 'fixture pattern fallback passphrase q9F#6' };
    const sixDotGesture = [0, 3, 10, 14];
    const pattern = { pattern: '0123ae' };
    const setupEndpoint = '**/api/auth/setup';
    const signInEndpoint = '**/api/auth/sign-in';
    const submissions = [];
    const patternAttempts = [];
    const recordPatternAttempt = request => {
        if (request.method() === 'POST' && request.url().endsWith('/api/auth/sign-in')) {
            const input = request.postDataJSON();
            if (input.pattern) patternAttempts.push(input.pattern);
        }
    };
    page.on('request', recordPatternAttempt);
    page.on('request', request => {
        if (request.url().endsWith('/api/auth/setup')) submissions.push(request.postDataJSON());
    });

    await page.goto(panel);
    await waitForStatus(page, 'Set up administrator. Setup.');
    await showPatternOffer(page, credentials);
    assert.deepEqual(submissions, [], 'Continue displays the optional pattern offer before creating the account.');
    await activateEntryAction(page);
    await waitForStatus(page, /^Set up administrator\. Pattern sign-in\. Draw the same pattern twice to confirm it\./);
    const enrollmentGrid = await patternGrid(page);
    await drawPattern(page, alternateGesture);
    await waitForStatus(page, /Repeat the pattern or use Reset\./);
    await activateEntryAction(page, { fromRight: 200 });
    await waitForStatus(page, /^Set up administrator\. Pattern sign-in\. Draw the same pattern twice to confirm it\./);

    await drawPattern(page, sixDotGesture);
    await waitForStatus(page, /Repeat the pattern or use Reset\./);
    await drawPattern(page, alternateGesture);
    await waitForStatus(page, /Patterns do not match\./);
    await activateEntryAction(page);
    await settleCanvas(page);
    assert.deepEqual(submissions, [], 'A mismatched confirmation never reaches the server.');

    await drawPattern(page, sixDotGesture);
    await waitForStatus(page, /Pattern confirmed\./);
    const setup = page.waitForResponse(setupEndpoint, { timeout });
    await activateEntryAction(page);
    assert.equal((await setup).status(), 201);
    assert.deepEqual(submissions, [{ ...credentials, ...pattern }],
        'Setup keeps the password and fills in skipped nodes along a straight drag.');

    await waitForStatus(page, /^Sign in to Wave\. Pattern sign-in\./);
    assert.deepEqual(await visibleInputs(page, 110, viewport.height - 30, 900), [],
        'The default pattern screen has no username or password input.');
    const signInGrid = await patternGrid(page);
    const enrollmentSpan = enrollmentGrid[3].x - enrollmentGrid[0].x;
    const signInSpan = signInGrid[3].x - signInGrid[0].x;
    assert.ok(Math.abs(enrollmentSpan - 176) <= 2, 'The enrollment grid is 30% larger.');
    assert.ok(Math.abs(signInSpan - enrollmentSpan) <= 1, 'Enrollment and sign-in use the same grid size.');
    await activateEntryAction(page, { dialogWidth: patternSignInDialogWidth, fromRight: 180 });
    await waitForStatus(page, /^Sign in to Wave\.(?! Pattern sign-in\.)/);
    const fields = await visibleInputs(page, 110, viewport.height - 30);
    assert.equal(fields.length, 2, 'The password fallback shows both credential fields.');
    const invalidCredentials = { ...credentials, username: 'invalid fixture name' };
    await fillInput(page, fields[0], invalidCredentials.username);
    await fillInput(page, fields[1], invalidCredentials.password);
    const passwordAttempt = waitForSignIn(page);
    await activateEntryAction(page);
    const passwordRejection = await passwordAttempt;
    assert.equal(passwordRejection.status(), 401);
    assert.deepEqual(passwordRejection.request().postDataJSON(), invalidCredentials);
    await waitForStatus(page, /The username or password was rejected\./);
    await activateEntryAction(page, { fromRight: 145 });
    await waitForStatus(page, /^Sign in to Wave\. Pattern sign-in\./);

    await drawPattern(page, [0, 3]);
    assert.deepEqual(patternAttempts, [], 'An incomplete pattern does not submit.');
    const rejected = waitForSignIn(page);
    await drawPattern(page, alternateGesture, {
        beforeRelease: () => assert.deepEqual(patternAttempts, [], 'Wait for release before signing in.'),
    });
    const rejection = await rejected;
    assert.equal(rejection.status(), 401);
    assert.deepEqual(rejection.request().postDataJSON(), { pattern: '0123ae95' });
    await waitForStatus(page, /pattern was rejected\./i);
    assert.deepEqual(patternAttempts, ['0123ae95']);

    // The backend tests exercise the attempt limit. Drive the browser's lock response without waiting through it.
    const lockPattern = route => route.request().method() === 'POST' ? route.fulfill({ status: 423 }) : route.continue();
    await page.route(signInEndpoint, lockPattern);
    const locked = waitForSignIn(page);
    await drawPattern(page, sixDotGesture);
    assert.equal((await locked).status(), 423);
    await page.unroute(signInEndpoint, lockPattern);
    await waitForStatus(page, /Pattern sign-in is locked\. Use your username and password\./);

    const signedIn = waitForSignIn(page);
    await submitCredentials(page, credentials);
    const response = await signedIn;
    assert.equal(response.status(), 204);
    assert.deepEqual(response.request().postDataJSON(), credentials);
    const workspace = /Wave Server Status.*CPU/;
    await waitForStatus(page, workspace);

    const phone = await browser.newPage({ viewport: { width: 320, height: 568 }, deviceScaleFactor: 2,
        isMobile: true, hasTouch: true });
    const touch = await phone.context().newCDPSession(phone);
    phone.on('request', recordPatternAttempt);
    await phone.goto(panel);
    await waitForStatus(phone, /^Sign in to Wave\. Pattern sign-in\./);
    await drawPattern(phone, sixDotGesture, { touch, cancel: true });
    assert.deepEqual(patternAttempts, ['0123ae95', pattern.pattern], 'A canceled touch does not submit.');
    const phoneSignIn = waitForSignIn(phone);
    await drawPattern(phone, sixDotGesture, { touch });
    const phoneResponse = await phoneSignIn;
    assert.equal(phoneResponse.status(), 204);
    assert.deepEqual(phoneResponse.request().postDataJSON(), pattern);
    await waitForStatus(phone, workspace);
});

test('enables and removes an optional pattern in Panel settings while keeping the password', async t => {
    assert.ok(process.env.WAVE_SITE_DIR, 'Set WAVE_SITE_DIR to a built Wave frontend.');
    const fixture = await authFixture(t, process.env.WAVE_SITE_DIR, { encrypted: false });
    await fixture.start();
    const panel = fixture.origin + fixture.basePath + '/';
    const cookie = await fixtureSession(fixture);
    const equal = cookie.indexOf('=');
    const browser = await chromium.launch({ args: ['--enable-unsafe-swiftshader'] });
    t.after(() => browser.close());
    const context = await browser.newContext({ viewport: { ...viewport, height: 1280 } });
    await context.addCookies([{ name: cookie.slice(0, equal), value: cookie.slice(equal + 1), url: fixture.origin,
        httpOnly: true, sameSite: 'Strict' }]);
    const page = await context.newPage();
    const workspace = /Wave Server Status.*CPU/;
    await page.goto(panel);
    await waitForStatus(page, workspace);
    await page.getByRole('link', { name: 'Settings', exact: true }).focus();
    await page.keyboard.press('Enter');
    await waitForStatus(page, /Panel tab\. Administrator settings.*Pattern sign-in off\./);

    const [, currentPassword, newPassword, patternOptions] = await visibleInputs(page, 110, 700, 850);
    assert.ok(currentPassword && newPassword && patternOptions, 'Expected the password fields and pattern options.');
    assert.equal(patternOptions.y - newPassword.y, newPassword.y - currentPassword.y,
        'The password requirements leave no extra text between fields.');
    const actionX = await actionLeftOfInput(page, currentPassword);
    const hoverHelp = async (field, description) => {
        const hint = page.getByRole('img', { name: description });
        assert.doesNotMatch(await page.locator('#canvas').getAttribute('aria-label'), description);
        await page.mouse.move(actionX + 104, field.y - 28);
        await hint.waitFor({ timeout });
        await page.mouse.move(0, 0);
        await hint.waitFor({ state: 'hidden', timeout });
    };
    await hoverHelp(newPassword, /Use at least 6 characters.*Symbols are optional\./);
    const password = 'fixture core test passphrase 4Kq7v';
    await fillInput(page, currentPassword, password);
    await clickAt(page, patternOptions.x, patternOptions.y);
    await settleCanvas(page);
    await clickAt(page, patternOptions.x, patternOptions.y + 57);
    await waitForStatus(page, /Pattern enrollment\. Draw the same pattern twice to confirm it\./);
    await hoverHelp(patternOptions, /Sign in with your pattern alone.*five pattern attempts per minute.*After 30 consecutive failed attempts/);
    await drawPattern(page, patternGesture);
    await waitForStatus(page, /Repeat the pattern or use Reset\./);
    await drawPattern(page, patternGesture);
    await waitForStatus(page, /Pattern confirmed\./);
    const saved = page.waitForResponse('**/api/auth/admin', { timeout });
    await patternAction(page, actionX, true);
    const update = await saved;
    assert.equal(update.status(), 204);
    assert.deepEqual(update.request().postDataJSON(), { username: 'fixture-admin', current_password: password,
        pattern: encodedPattern });
    await waitForStatus(page, /^Sign in to Wave\. Pattern sign-in\./);

    const signedIn = waitForSignIn(page);
    await drawPattern(page, patternGesture);
    const accepted = await signedIn;
    assert.equal(accepted.status(), 204);
    assert.deepEqual(accepted.request().postDataJSON(), { pattern: encodedPattern });
    await waitForStatus(page, workspace);
    await page.getByRole('link', { name: 'Settings', exact: true }).focus();
    await page.keyboard.press('Enter');
    await waitForStatus(page, /Administrator settings.*Pattern sign-in enabled\./);

    const [, passwordConfirmation, , enabledOptions] = await visibleInputs(page, 110, 700, 850);
    assert.ok(passwordConfirmation && enabledOptions, 'Expected the same password field after activating a pattern.');
    await fillInput(page, passwordConfirmation, password);
    await clickAt(page, enabledOptions.x, enabledOptions.y);
    await settleCanvas(page);
    await clickAt(page, enabledOptions.x, enabledOptions.y + 82);
    await settleCanvas(page);
    const removalX = await actionLeftOfInput(page, passwordConfirmation);
    const removed = page.waitForResponse('**/api/auth/admin', { timeout });
    await activatePaintedButton(page, removalX, enabledOptions.y + 16, enabledOptions.y + 155);
    const removal = await removed;
    assert.equal(removal.status(), 204);
    assert.deepEqual(removal.request().postDataJSON(), { username: 'fixture-admin', current_password: password,
        pattern: null });
    await waitForStatus(page, 'Sign in to Wave. Welcome.');
    await submitCredentials(page, { username: 'fixture-admin', password });
    await waitForStatus(page, workspace);
});

test('changes the panel base path from Settings and moves signed-in tabs', async t => {
    assert.ok(process.env.WAVE_SITE_DIR, 'Set WAVE_SITE_DIR to a built Wave frontend.');
    const initial = '/settings/wave';
    const next = '/operations/panel-v2';
    const fixture = await authFixture(t, process.env.WAVE_SITE_DIR, { encrypted: false, basePath: initial });
    await fixture.start();
    const cookie = await fixtureSession(fixture);
    const separator = cookie.indexOf('=');
    const name = cookie.slice(0, separator);
    const value = cookie.slice(separator + 1);
    const browser = await chromium.launch({ args: ['--enable-unsafe-swiftshader'] });
    t.after(() => browser.close());
    const context = await browser.newContext({ viewport });
    await context.addCookies([{ name, value, url: fixture.origin, httpOnly: true, sameSite: 'Strict' }]);
    const page = await context.newPage();
    const peer = await context.newPage();
    const workspace = /Wave Server Status.*CPU/;
    const open = async tab => {
        await tab.goto(fixture.origin + initial + '/');
        await waitForStatus(tab, workspace);
    };
    await Promise.all([open(page), open(peer)]);
    await page.bringToFront();
    await page.getByRole('link', { name: 'Settings', exact: true }).focus();
    await page.keyboard.press('Enter');
    await waitForStatus(page, /Panel tab.*Panel base path\. Current path \/settings\/wave\./);

    const inputs = await visibleInputs(page, 150, viewport.height - 30, 325);
    const field = inputs.at(-1);
    assert.ok(field, 'Expected the panel base path input below the TLS card.');
    const endpoint = fixture.origin + initial + '/api/auth/base-path';
    const attempts = [];
    page.on('request', request => {
        if (request.url() === endpoint) attempts.push(request.postDataJSON());
    });
    await fillInput(page, field, '/operations//invalid');
    await waitForStatus(page, /Enter a path such as \/panel with a leading slash and no trailing slash\./);
    await page.keyboard.press('Enter');
    await settleCanvas(page);
    assert.deepEqual(attempts, []);

    const response = page.waitForResponse(endpoint, { timeout });
    await fillInput(page, field, next);
    await page.keyboard.press('Enter');
    const saved = await response;
    assert.equal(saved.status(), 201);
    assert.equal(saved.headers().location, next + '/');
    assert.deepEqual(attempts, [{ 'panel-base-path': next }]);
    await Promise.all([page, peer].map(async tab => {
        await tab.waitForURL(fixture.origin + next + '/', { timeout });
        await waitForStatus(tab, workspace);
    }));
    assert.equal((await context.request.get(fixture.origin + initial + '/')).status(), 404);
    assert.equal((await context.cookies(fixture.origin)).find(cookie => cookie.name === name)?.value, value);
    assert.equal(JSON.parse(await readFile(fixture.database, 'utf8'))['panel-base-path'], next);
});
