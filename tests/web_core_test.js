const assert = require('assert');
const fs = require('fs');
const path = require('path');
const vm = require('vm');

function makeClassList(initial = []) {
    const set = new Set(initial);
    return {
        add: (...cls) => cls.forEach((c) => set.add(c)),
        remove: (...cls) => cls.forEach((c) => set.delete(c)),
        contains: (c) => set.has(c),
        toString: () => Array.from(set).join(' ')
    };
}

function createHarness() {
    const elements = {
        optFps60: { classList: makeClassList() },
        fpsWarning: { classList: makeClassList(['hidden']), innerText: '', className: '' },
        btnSmartConnect: { disabled: false, classList: makeClassList() },
        selectedDeviceText: { innerText: '' },
        win11VcamStatusBadge: { innerText: '', dataset: {} }
    };
    const storage = {};
    let fetchMock = async () => ({ ok: true, json: async () => ({}) });

    const sandbox = {
        window: {},
        document: { getElementById: (id) => elements[id] || null },
        localStorage: {
            getItem: (k) => (k in storage ? storage[k] : null),
            setItem: (k, v) => { storage[k] = String(v); }
        },
        fetch: (...args) => fetchMock(...args),
        setTimeout,
        clearTimeout,
        console
    };
    sandbox.window = sandbox;
    vm.createContext(sandbox);

    const rootDir = path.resolve(__dirname, '..');
    vm.runInContext(fs.readFileSync(path.join(rootDir, 'src/web/translations.js'), 'utf8'), sandbox);
    vm.runInContext(fs.readFileSync(path.join(rootDir, 'src/web/app_core.js'), 'utf8'), sandbox);

    return {
        VcamCore: sandbox.window.VcamCore,
        elements,
        setFetch: (fn) => { fetchMock = fn; }
    };
}

async function run() {
    // 1. applyFpsAvailability: 60 -> Selfie (30) -> Back 1x (restores 60) -> 4K (30)
    {
        const { VcamCore, elements } = createHarness();
        let displayFps = 60;
        let syncCount = 0;

        VcamCore.applyFpsAvailability({
            currentPhoneRes: '1080p',
            currentCameraUnitId: '0',
            activeMaxSensorFps: 60,
            currentPhoneFps: displayFps,
            preferredPhoneFps: 60,
            setPhoneFpsDisplay: (fps) => { displayFps = fps; },
            isRestoringSettings: false,
            activeConnectionMode: 'wifi',
            lastPhoneReportedFps: 60,
            onSyncNeeded: () => { syncCount++; },
            lang: 'ru'
        });
        assert.strictEqual(displayFps, 60);
        assert.strictEqual(elements.fpsWarning.classList.contains('hidden'), true);

        // Switch to Selfie (max 30)
        VcamCore.applyFpsAvailability({
            currentPhoneRes: '1080p',
            currentCameraUnitId: '1',
            activeMaxSensorFps: 30,
            currentPhoneFps: displayFps,
            preferredPhoneFps: 60,
            setPhoneFpsDisplay: (fps) => { displayFps = fps; },
            isRestoringSettings: false,
            activeConnectionMode: 'wifi',
            lastPhoneReportedFps: 30,
            onSyncNeeded: () => { syncCount++; },
            lang: 'ru'
        });
        assert.strictEqual(displayFps, 30);
        assert.strictEqual(elements.optFps60.classList.contains('opacity-40'), true);
        assert.strictEqual(elements.fpsWarning.classList.contains('hidden'), false);
        assert.ok(elements.fpsWarning.innerText.includes('30 FPS'));

        // Switch back to Rear 1x -> restores 60 and triggers sync
        VcamCore.applyFpsAvailability({
            currentPhoneRes: '1080p',
            currentCameraUnitId: '0',
            activeMaxSensorFps: 60,
            currentPhoneFps: displayFps,
            preferredPhoneFps: 60,
            setPhoneFpsDisplay: (fps) => { displayFps = fps; },
            isRestoringSettings: false,
            activeConnectionMode: 'wifi',
            lastPhoneReportedFps: 30,
            onSyncNeeded: () => { syncCount++; },
            lang: 'ru'
        });
        assert.strictEqual(displayFps, 60);
        assert.strictEqual(syncCount, 1);
        assert.strictEqual(elements.optFps60.classList.contains('opacity-40'), false);
        assert.strictEqual(elements.fpsWarning.classList.contains('hidden'), true);

        // 4K locks to 30 even on 60 FPS sensor
        VcamCore.applyFpsAvailability({
            currentPhoneRes: '4k',
            currentCameraUnitId: '0',
            activeMaxSensorFps: 60,
            currentPhoneFps: displayFps,
            preferredPhoneFps: 60,
            setPhoneFpsDisplay: (fps) => { displayFps = fps; },
            lang: 'ru'
        });
        assert.strictEqual(displayFps, 30);
        assert.strictEqual(elements.optFps60.classList.contains('opacity-40'), true);
    }

    // 2. pickTargetDevice: prefers online IP over stale IP
    {
        const { VcamCore } = createHarness();
        const paired = {
            '192.168.1.191': { name: 'samsung SM-A346E', ip: '192.168.1.191', paired: true },
            '192.168.1.107': { name: 'samsung SM-A346E', ip: '192.168.1.107', paired: true }
        };
        const online = [{ id: '1', name: 'samsung SM-A346E', ip: '192.168.1.107', port: 8080 }];
        const chosen = VcamCore.pickTargetDevice(paired['192.168.1.191'], online, paired);
        assert.strictEqual(chosen.ip, '192.168.1.107');

        const offlineChosen = VcamCore.pickTargetDevice(null, [], paired);
        assert.strictEqual(offlineChosen.ip, '192.168.1.107');
    }

    // 3. runSmartConnect: button never stuck disabled on failure, auto mode leaves button clickable
    {
        const { VcamCore, elements, setFetch } = createHarness();
        setFetch(async (url) => {
            if (url.endsWith('/api/connect_adb')) return { ok: true, json: async () => ({ status: 'error' }) };
            if (url.endsWith('/api/connect')) throw new Error('network error');
            return { ok: true, json: async () => ({}) };
        });

        await VcamCore.runSmartConnect({
            isAuto: true,
            getState: () => ({
                selectedDevice: null,
                availableDevices: [{ name: 'samsung SM-A346E', ip: '192.168.1.107' }],
                savedPairedDevices: { '192.168.1.107': { name: 'samsung SM-A346E', ip: '192.168.1.107', paired: true } }
            })
        });
        assert.strictEqual(elements.btnSmartConnect.disabled, false);

        await VcamCore.runSmartConnect({
            isAuto: false,
            getState: () => ({
                selectedDevice: null,
                availableDevices: [{ name: 'samsung SM-A346E', ip: '192.168.1.107' }],
                savedPairedDevices: { '192.168.1.107': { name: 'samsung SM-A346E', ip: '192.168.1.107', paired: true } }
            })
        });
        assert.strictEqual(elements.btnSmartConnect.disabled, false);
        assert.strictEqual(elements.btnSmartConnect.classList.contains('opacity-70'), false);
    }

    // 4. updateWin11VcamBadge
    {
        const { VcamCore, elements } = createHarness();
        VcamCore.updateWin11VcamBadge(true, true, 'en');
        assert.strictEqual(elements.win11VcamStatusBadge.dataset.state, 'active');
        VcamCore.updateWin11VcamBadge(true, false, 'en');
        assert.strictEqual(elements.win11VcamStatusBadge.dataset.state, 'fallback');
    }

    // 5. isCameraUnitMatching & filterPhysicalCameraUnits
    {
        const { VcamCore } = createHarness();
        assert.strictEqual(VcamCore.isCameraUnitMatching('1', 'front'), true);
        assert.strictEqual(VcamCore.isCameraUnitMatching('0', '1x'), true);
        assert.strictEqual(VcamCore.isCameraUnitMatching('macro', '54'), true);
        assert.strictEqual(VcamCore.isCameraUnitMatching('0.5x', '50'), true);
        assert.strictEqual(VcamCore.isCameraUnitMatching('0', '1'), false);

        const filtered = VcamCore.filterPhysicalCameraUnits([
            { id: '0.5x', type: 'ultra_wide' },
            { id: '0', type: 'wide' },
            { id: '0', type: 'wide' },
            { id: '2x', type: 'tele' },
            { id: 'macro', type: 'macro' },
            { id: '1', type: 'front' }
        ]);
        assert.deepStrictEqual(Array.from(filtered, (u) => u.id), ['0.5x', '0', 'macro', '1']);
    }

    // 6. syncPairedDevices does not retain stale tokens in localStorage and avoids spurious re-pairing
    {
        const { VcamCore, setFetch } = createHarness();
        let pairCalled = 0;
        let connectBody = null;
        setFetch(async (url, opts) => {
            if (url.endsWith('/api/paired_devices')) {
                return { ok: true, json: async () => [{ name: 'samsung SM-A346E', ip: '192.168.1.107', paired: true }] };
            }
            if (url.endsWith('/api/connect_adb')) return { ok: true, json: async () => ({ status: 'error' }) };
            if (url.includes('/api/pair_device')) {
                pairCalled++;
                return { ok: true, json: async () => ({ status: 'paired', auth_token: 'new' }) };
            }
            if (url.endsWith('/api/connect')) {
                connectBody = JSON.parse(opts.body);
                return { ok: true, json: async () => ({ status: 'connected', mode: 'wifi' }) };
            }
            return { ok: true, json: async () => ({}) };
        });

        const synced = await VcamCore.syncPairedDevices({
            '192.168.1.107': { name: 'samsung SM-A346E', ip: '192.168.1.107', paired: true, token: 'stale-token-old' }
        });
        assert.strictEqual(synced['192.168.1.107'].paired, true);
        assert.strictEqual(synced['192.168.1.107'].token, undefined);

        let localMap = { '192.168.1.99': { name: 'Old', ip: '192.168.1.99', paired: true } };
        await VcamCore.runSmartConnect({
            isAuto: false,
            getState: () => ({
                selectedDevice: { name: 'samsung SM-A346E', ip: '192.168.1.107' },
                availableDevices: [{ name: 'samsung SM-A346E', ip: '192.168.1.107' }],
                savedPairedDevices: localMap
            }),
            syncPairedDevices: async () => {
                localMap = await VcamCore.syncPairedDevices(localMap);
            }
        });
        assert.strictEqual(pairCalled, 0);
        assert.strictEqual(connectBody.ip, '192.168.1.107');
        assert.strictEqual(connectBody.auth_token, '');
    }

    console.log('[OK] WebCoreUnitTests passed (6 suites).');
}

run().catch((err) => {
    console.error(err);
    process.exit(1);
});
