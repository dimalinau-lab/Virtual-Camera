// Shared VirtualCam Web UI core across Motion Glass (index2.html) and Classic Aqua (index3.html)
(function (global) {
    'use strict';

    const BASE_URL = 'http://127.0.0.1:8000';

    function handleSystemHotkey(action, hooks) {
        const notify = hooks && hooks.notify ? hooks.notify : function () {};
        const setChecked = function (id, val) {
            const el = document.getElementById(id);
            if (el) el.checked = val;
        };

        if (action === 'mic_muted') {
            if (hooks && hooks.updateMicMuteUI) hooks.updateMicMuteUI(true);
            notify('Микрофон: Выключен (Ctrl+Shift+M)', 'mute');
        } else if (action === 'mic_unmuted') {
            if (hooks && hooks.updateMicMuteUI) hooks.updateMicMuteUI(false);
            notify('Микрофон: Активен (Ctrl+Shift+M)', 'active');
        } else if (action === 'privacy_on') {
            notify('Шторка активна (Blackout) [Ctrl+Shift+B]', 'mute');
        } else if (action === 'privacy_off') {
            notify('Шторка отключена [Ctrl+Shift+B]', 'active');
        } else if (action === 'cam_front') {
            notify('Камера: Фронтальная [Ctrl+Shift+C]', 'active');
        } else if (action === 'cam_back') {
            notify('Камера: Основная [Ctrl+Shift+C]', 'active');
        } else if (action === 'troll_on') {
            notify('Troll FX: Включены [Ctrl+Shift+T]', 'troll');
        } else if (action === 'troll_off') {
            notify('Troll FX: Выключены [Ctrl+Shift+T]', 'active');
        } else if (action === 'gsm_burst') {
            const lang = (hooks && hooks.getLang) ? hooks.getLang() : 'ru';
            const dict = (typeof translations !== 'undefined' && (translations[lang] || translations.en)) || {};
            notify(dict.trollGsmBurstToast || '2G GSM Buzz: Incoming Call [Ctrl+Shift+G]', 'troll');
        } else if (action === 'console_shown') {
            setChecked('showConsoleToggle', true);
            notify('Консоль отладки: Показана', 'active');
        } else if (action === 'console_hidden') {
            setChecked('showConsoleToggle', false);
            notify('Консоль отладки: Скрыта', 'active');
        } else if (action === 'tray_close_on') {
            setChecked('closeToTrayToggle', true);
            notify('Сворачивание в трей включено', 'active');
        } else if (action === 'tray_close_off') {
            setChecked('closeToTrayToggle', false);
            notify('Сворачивание в трей выключено', 'mute');
        } else if (action === 'flip180_on') {
            setChecked('flip180Toggle', true);
            notify('Поворот 180°: Включен', 'active');
        } else if (action === 'flip180_off') {
            setChecked('flip180Toggle', false);
            notify('Поворот 180°: Выключен', 'active');
        } else if (action === 'multicam_1') {
            if (hooks && hooks.switchMulticamChannel) hooks.switchMulticamChannel(1);
        } else if (action === 'multicam_2') {
            if (hooks && hooks.switchMulticamChannel) hooks.switchMulticamChannel(2);
        } else if (action === 'hud_toggle') {
            if (hooks && hooks.toggleHudTelemetry) hooks.toggleHudTelemetry();
        } else if (action === 'freeze_on') {
            notify('Стоп-кадр: ВКЛЮЧЕН (Ctrl+Shift+F)', 'troll');
        } else if (action === 'freeze_off') {
            notify('Стоп-кадр: ВЫКЛЮЧЕН (Ctrl+Shift+F)', 'active');
        } else if (action === 'pip_on') {
            notify('Компактный PIP: ВКЛ (Ctrl+Shift+P)', 'active');
        } else if (action === 'pip_off') {
            notify('Обычный режим (Ctrl+Shift+P)', 'active');
        }
    }

    function isDevicePaired(dev, savedPairedDevices) {
        if (!dev || !savedPairedDevices) return false;
        const byIp = dev.ip ? savedPairedDevices[dev.ip] : null;
        if (byIp && (byIp.paired || byIp.token)) return true;
        if (dev.name) {
            return Object.values(savedPairedDevices).some(function (p) {
                return p && p.name === dev.name && (p.paired || p.token);
            });
        }
        return false;
    }

    async function syncPairedDevices(savedPairedDevices) {
        try {
            const res = await fetch(BASE_URL + '/api/paired_devices');
            if (!res.ok) return null;
            const list = await res.json();
            const map = {};
            for (const item of list) {
                if (item.ip) {
                    map[item.ip] = {
                        name: item.name || item.ip,
                        ip: item.ip,
                        paired: !!item.paired
                    };
                }
            }
            localStorage.setItem('vcam_paired_list', JSON.stringify(map));
            return map;
        } catch (_) {
            return null;
        }
    }

    async function fetchDevicesIfChanged(lastHash) {
        try {
            const res = await fetch(BASE_URL + '/api/devices');
            const list = await res.json();
            const hash = JSON.stringify(list);
            if (hash !== lastHash) {
                return { changed: true, hash: hash, list: list };
            }
        } catch (_) {}
        return { changed: false, hash: lastHash, list: null };
    }

    function notifyMulticamChannel(ch) {
        return fetch(BASE_URL + '/api/multicam?channel=' + encodeURIComponent(ch), { method: 'POST' }).catch(function () {});
    }

    function unpairDeviceRemote(ip, token) {
        if (!ip) return Promise.resolve();
        return fetch(
            BASE_URL + '/api/unpair_device?ip=' + encodeURIComponent(ip) + '&token=' + encodeURIComponent(token || ''),
            { method: 'POST' }
        ).catch(function () {});
    }

    function safeAnime(params) {
        if (typeof anime !== 'undefined') {
            try { return anime(params); } catch (_) {}
        }
        if (params && params.targets) {
            const targets = typeof params.targets === 'string'
                ? document.querySelectorAll(params.targets)
                : (params.targets.length !== undefined ? params.targets : [params.targets]);
            Array.from(targets).forEach(function (el) {
                if (!el || !el.style) return;
                if (params.opacity !== undefined) el.style.opacity = Array.isArray(params.opacity) ? params.opacity[params.opacity.length - 1] : params.opacity;
                if (params.scale !== undefined) {
                    const s = Array.isArray(params.scale) ? params.scale[params.scale.length - 1] : params.scale;
                    el.style.transform = 'scale(' + s + ')';
                }
            });
        }
        return null;
    }

    function postApi(pathAndQuery) {
        return fetch(BASE_URL + pathAndQuery, { method: 'POST' }).catch(function () {});
    }

    async function runSmartConnect(opts) {
        const isAuto = !!(opts && opts.isAuto);
        const btn = document.getElementById('btnSmartConnect');
        if (btn && !isAuto) {
            btn.disabled = true;
            btn.classList.add('opacity-70');
        }
        const notify = (opts && opts.notify) ? opts.notify : function () {};
        if (!isAuto) notify('Поиск и подключение устройства...', 'active');

        let targetDev = null;
        let wifiErrorMsg = null;
        try {
            try {
                const adbRes = await fetch(BASE_URL + '/api/connect_adb', {
                    method: 'POST',
                    headers: { 'Accept': 'application/json' }
                });
                const adbData = await adbRes.json();
                if (adbData && adbData.status === 'connected') {
                    if (opts && opts.onConnected) opts.onConnected('usb');
                    notify('Подключено по USB (ADB)', 'active');
                    return;
                }
            } catch (_) {}

            if (isAuto && opts && opts.isStale && opts.isStale()) return;

            let state = (opts && opts.getState) ? opts.getState() : { selectedDevice: null, availableDevices: [], savedPairedDevices: {} };
            const pendingTasks = [];
            if ((!state.availableDevices || state.availableDevices.length === 0) && opts && opts.refreshDevices) {
                pendingTasks.push(opts.refreshDevices());
            }
            if (opts && opts.syncPairedDevices) {
                pendingTasks.push(opts.syncPairedDevices());
            }
            if (pendingTasks.length > 0) {
                await Promise.all(pendingTasks);
                state = opts.getState();
            }

            targetDev = pickTargetDevice(state.selectedDevice, state.availableDevices, state.savedPairedDevices);
            if (targetDev) {
                if (opts && opts.setSelectedDevice) opts.setSelectedDevice(targetDev);
                const sdt = document.getElementById('selectedDeviceText');
                if (sdt) sdt.innerText = targetDev.name || targetDev.ip;
            }

            if (targetDev && targetDev.ip) {
                const ip = targetDev.ip;
                const savedMap = state.savedPairedDevices || {};
                let token = savedMap[ip] ? savedMap[ip].token : '';
                const alreadyPaired = isDevicePaired(targetDev, savedMap);

                if (!alreadyPaired) {
                    const modal = document.getElementById('pairingModal');
                    if (modal) modal.classList.remove('hidden');
                    try {
                        const pairRes = await fetch(BASE_URL + '/api/pair_device?ip=' + encodeURIComponent(ip), { method: 'POST' });
                        const pairData = await pairRes.json();
                        if (modal) modal.classList.add('hidden');
                        if (pairData.status === 'paired' && pairData.auth_token) {
                            token = pairData.auth_token;
                            savedMap[ip] = { name: targetDev.name || ip, ip: ip, paired: true };
                            try { localStorage.setItem('vcam_paired_list', JSON.stringify(savedMap)); } catch (_) {}
                            if (opts && opts.onPairedUpdated) opts.onPairedUpdated(savedMap);
                        } else {
                            wifiErrorMsg = pairData.message || 'Сопряжение отклонено на смартфоне';
                        }
                    } catch (_) {
                        if (modal) modal.classList.add('hidden');
                        wifiErrorMsg = 'Не удалось запросить сопряжение с телефоном';
                    }
                }

                if (!wifiErrorMsg) {
                    try {
                        const res = await fetch(BASE_URL + '/api/connect', {
                            method: 'POST',
                            headers: { 'Content-Type': 'application/json' },
                            body: JSON.stringify({ ip: ip, auth_token: token || '' })
                        });
                        const data = await res.json();
                        if (data.status === 'connected') {
                            if (opts && opts.syncPairedDevices) opts.syncPairedDevices();
                            if (opts && opts.onConnected) opts.onConnected('wifi');
                            notify('Подключено по Wi-Fi: ' + (targetDev.name || ip), 'active');
                            return;
                        } else if (data.status === 'unauthorized') {
                            delete savedMap[ip];
                            try { localStorage.setItem('vcam_paired_list', JSON.stringify(savedMap)); } catch (_) {}
                            if (opts && opts.onPairedUpdated) opts.onPairedUpdated(savedMap);
                            wifiErrorMsg = 'Устройство отклонило токен. Подтвердите сопряжение на телефоне';
                        } else {
                            wifiErrorMsg = data.message || 'Смартфон не ответил по Wi-Fi';
                        }
                    } catch (_) {
                        wifiErrorMsg = 'Ошибка сетевого запроса к телефону';
                    }
                }
            }
        } finally {
            if (!opts || !opts.onFinally || opts.onFinally()) {
                if (btn) {
                    btn.disabled = false;
                    btn.classList.remove('opacity-70');
                }
            }
        }

        if (!isAuto) {
            if (targetDev && targetDev.ip) {
                notify('Wi-Fi (' + (targetDev.name || targetDev.ip) + '): ' + (wifiErrorMsg || 'нет ответа') + '. Убедитесь, что приложение открыто на телефоне', 'error');
            } else {
                notify('Смартфон не обнаружен в Wi-Fi сети. Запустите приложение на телефоне или подключите кабель USB', 'error');
            }
        }
    }

    function pickTargetDevice(selectedDevice, availableDevices, savedPairedDevices) {
        if (availableDevices && availableDevices.length > 0) {
            if (selectedDevice && selectedDevice.ip) {
                const onlineSelected = availableDevices.find(function (d) { return d && d.ip === selectedDevice.ip; });
                if (onlineSelected) return onlineSelected;
            }
            if (savedPairedDevices) {
                const pairedList = Object.values(savedPairedDevices);
                const pairedOnline = availableDevices.find(function (d) {
                    return d && pairedList.some(function (p) { return p && (p.ip === d.ip || (p.name && p.name === d.name)); });
                });
                if (pairedOnline) return pairedOnline;
            }
            return availableDevices[0];
        }
        if (selectedDevice && selectedDevice.ip) return selectedDevice;
        if (savedPairedDevices) {
            const keys = Object.keys(savedPairedDevices);
            if (keys.length > 0) {
                return savedPairedDevices[keys[keys.length - 1]];
            }
        }
        return null;
    }

    function updateWin11VcamBadge(supported, active, lang) {
        const el = document.getElementById('win11VcamStatusBadge');
        if (!el) return;
        const dict = (typeof translations !== 'undefined' && (translations[lang] || translations.ru || translations.en)) || {};
        if (active) {
            el.innerText = dict.win11VcamActive || 'Активен';
            el.dataset.state = 'active';
        } else {
            el.innerText = dict.win11VcamFallback || 'Активен';
            el.dataset.state = 'fallback';
        }
    }

    function applyFpsAvailability(opts) {
        const is4k = opts.currentPhoneRes === '4k';
        const curUnit = String(opts.currentCameraUnitId || '');
        const isUltraWide = (curUnit === '50' || curUnit === '0.5x' || curUnit === 'lens_0.5x');
        const isSensorFpsLimited = (isUltraWide || (opts.activeMaxSensorFps !== undefined && opts.activeMaxSensorFps <= 30));

        const opt60 = document.getElementById('optFps60');
        const fpsWarn = document.getElementById('fpsWarning');
        const dict = (typeof translations !== 'undefined' && (translations[opts.lang] || translations.ru || translations.en)) || {};

        if (is4k || isSensorFpsLimited) {
            if (opt60) {
                opt60.classList.add('opacity-40', 'cursor-not-allowed');
                opt60.classList.remove(opts.hoverClass || 'hover:bg-white/10', 'cursor-pointer');
            }
            if (opts.currentPhoneFps === 60 && opts.setPhoneFpsDisplay) {
                opts.setPhoneFpsDisplay(30);
            }
            if (fpsWarn) {
                fpsWarn.innerText = is4k
                    ? (dict.fpsLimitWarn || '60 FPS недоступно для 4K')
                    : 'Максимум для этого сенсора: 30 FPS';
                if (opts.warnClassName) {
                    fpsWarn.className = is4k ? (opts.warnClass4k || opts.warnClassName) : opts.warnClassName;
                }
                fpsWarn.classList.remove('hidden');
                if (opts.warnFlex) fpsWarn.classList.add('flex');
            }
        } else {
            if (opt60) {
                opt60.classList.remove('opacity-40', 'cursor-not-allowed');
                opt60.classList.add(opts.hoverClass || 'hover:bg-white/10', 'cursor-pointer');
            }
            if (fpsWarn) {
                fpsWarn.classList.add('hidden');
                if (opts.warnFlex) fpsWarn.classList.remove('flex');
            }
            if (opts.preferredPhoneFps === 60 && opts.currentPhoneFps !== 60 && opts.setPhoneFpsDisplay) {
                opts.setPhoneFpsDisplay(60);
                if (!opts.isRestoringSettings && opts.activeConnectionMode !== 'none' &&
                    opts.lastPhoneReportedFps !== undefined && opts.lastPhoneReportedFps < 60 && opts.onSyncNeeded) {
                    opts.onSyncNeeded();
                }
            }
        }
    }

    function isCameraUnitMatching(curId, uid) {
        if (!curId || !uid) return false;
        const c = String(curId).toLowerCase().trim();
        const u = String(uid).toLowerCase().trim();
        if (c === u) return true;
        const groups = [
            ['0', '1x', 'lens_1x', '56'],
            ['0.5x', 'lens_0.5x', '50', '58', '.5'],
            ['2x', 'lens_2x'],
            ['3x', 'lens_3x', '52'],
            ['5x', 'lens_5x'],
            ['macro', 'lens_macro', '54', 'm'],
            ['1', 'front', 'f']
        ];
        return groups.some(function (g) { return g.indexOf(c) !== -1 && g.indexOf(u) !== -1; });
    }

    function filterPhysicalCameraUnits(units) {
        if (!Array.isArray(units)) return [];
        const seen = new Set();
        const result = [];
        for (const u of units) {
            if (!u || u.id === undefined) continue;
            const normId = String(u.id);
            if (seen.has(normId)) continue;
            seen.add(normId);
            const uid = normId.toLowerCase();
            const utype = String(u.type || '').toLowerCase();
            if (uid === '2x' || uid === 'lens_2x' || uid === '3x' || uid === 'lens_3x' ||
                uid === '5x' || uid === 'lens_5x' || uid === '10x' || uid === 'lens_10x' ||
                utype === 'tele') {
                continue;
            }
            result.push(u);
        }
        return result;
    }

    // Offline ISO/IEC 18004 QR Code Version 6-L (41x41, up to 134 bytes, 2 blocks x (68 data + 18 EC), Mask 0)
    function encodeQrV6L(text) {
        const bytes = Array.from(new TextEncoder().encode(String(text || ''))).slice(0, 134);
        const SIZE = 41;
        const EXP = new Uint8Array(512);
        const LOG = new Uint8Array(256);
        let v = 1;
        for (let i = 0; i < 255; i++) {
            EXP[i] = v;
            LOG[v] = i;
            v = (v << 1) ^ (v & 0x80 ? 0x11D : 0);
        }
        for (let i = 255; i < 512; i++) EXP[i] = EXP[i - 255];
        const gfMul = (a, b) => (a === 0 || b === 0) ? 0 : EXP[LOG[a] + LOG[b]];

        // Build RS generator polynomial of degree 18
        let gen = [1];
        for (let i = 0; i < 18; i++) {
            const next = new Array(gen.length + 1).fill(0);
            for (let j = 0; j < gen.length; j++) {
                next[j] ^= gen[j];
                next[j + 1] ^= gfMul(gen[j], EXP[i]);
            }
            gen = next;
        }
        const rsEncode = (data) => {
            const rem = new Uint8Array(18);
            for (let i = 0; i < data.length; i++) {
                const factor = data[i] ^ rem[0];
                for (let j = 0; j < 17; j++) rem[j] = rem[j + 1] ^ gfMul(gen[j + 1], factor);
                rem[17] = gfMul(gen[18], factor);
            }
            return rem;
        };

        // Bitstream: Mode 0100 (Byte) + 8-bit length + bytes + terminator + pad to 136 bytes
        const bits = [];
        const pushBits = (val, n) => { for (let i = n - 1; i >= 0; i--) bits.push((val >> i) & 1); };
        pushBits(0x4, 4);
        pushBits(bytes.length, 8);
        for (const b of bytes) pushBits(b, 8);
        pushBits(0, Math.min(4, 136 * 8 - bits.length));
        while (bits.length % 8 !== 0) bits.push(0);
        const dataCw = new Uint8Array(136);
        let cwIdx = 0;
        for (let i = 0; i < bits.length; i += 8) {
            let b = 0;
            for (let k = 0; k < 8; k++) b = (b << 1) | bits[i + k];
            dataCw[cwIdx++] = b;
        }
        const pad = [0xEC, 0x11];
        for (let p = 0; cwIdx < 136; p++) dataCw[cwIdx++] = pad[p & 1];

        const b0 = dataCw.subarray(0, 68);
        const b1 = dataCw.subarray(68, 136);
        const e0 = rsEncode(b0);
        const e1 = rsEncode(b1);

        // Interleave data + EC codewords
        const allCw = [];
        for (let i = 0; i < 68; i++) { allCw.push(b0[i], b1[i]); }
        for (let i = 0; i < 18; i++) { allCw.push(e0[i], e1[i]); }

        const mat = Array.from({ length: SIZE }, () => new Int8Array(SIZE).fill(-1));
        const isFunc = Array.from({ length: SIZE }, () => new Uint8Array(SIZE));
        const setMod = (r, c, val, fn) => {
            if (r >= 0 && r < SIZE && c >= 0 && c < SIZE) {
                mat[r][c] = val ? 1 : 0;
                if (fn) isFunc[r][c] = 1;
            }
        };

        // Finder patterns + separators
        const drawFinder = (r0, c0) => {
            for (let dr = -1; dr <= 7; dr++) {
                for (let dc = -1; dc <= 7; dc++) {
                    const r = r0 + dr, c = c0 + dc;
                    if (r < 0 || r >= SIZE || c < 0 || c >= SIZE) continue;
                    const inSq = dr >= 0 && dr <= 6 && dc >= 0 && dc <= 6;
                    const dark = inSq && (dr === 0 || dr === 6 || dc === 0 || dc === 6 || (dr >= 2 && dr <= 4 && dc >= 2 && dc <= 4));
                    setMod(r, c, dark, true);
                }
            }
        };
        drawFinder(0, 0);
        drawFinder(0, SIZE - 7);
        drawFinder(SIZE - 7, 0);

        // Alignment pattern at (34, 34) for Version 6
        for (let dr = -2; dr <= 2; dr++) {
            for (let dc = -2; dc <= 2; dc++) {
                const dark = Math.max(Math.abs(dr), Math.abs(dc)) !== 1;
                setMod(34 + dr, 34 + dc, dark, true);
            }
        }

        // Timing patterns
        for (let i = 8; i < SIZE - 8; i++) {
            setMod(6, i, (i & 1) === 0, true);
            setMod(i, 6, (i & 1) === 0, true);
        }
        // Dark module
        setMod(SIZE - 8, 8, true, true);

        // Reserve format info areas and write Format Bits for Level L + Mask 0 (0x77C4, MSB first per ISO/IEC 18004 Fig.25)
        const fmt = 0x77C4;
        for (let i = 0; i < 15; i++) {
            const bit = (fmt >> (14 - i)) & 1;
            // Copy 1 (around top-left finder)
            if (i < 6) setMod(8, i, bit, true);
            else if (i === 6) setMod(8, 7, bit, true);
            else if (i === 7) setMod(8, 8, bit, true);
            else if (i === 8) setMod(7, 8, bit, true);
            else setMod(14 - i, 8, bit, true);

            // Copy 2 (bottom-left vertical + top-right horizontal)
            if (i < 7) setMod(SIZE - 1 - i, 8, bit, true);
            else setMod(8, SIZE - 15 + i, bit, true);
        }

        // Place data bits in zig-zag order + apply Mask 0: (r + c) % 2 === 0
        let bitIdx = 0;
        const totalBits = allCw.length * 8;
        for (let col = SIZE - 1; col >= 1; col -= 2) {
            if (col === 6) col--;
            const upward = (((SIZE - 1 - col) >> 1) & 1) === 0;
            for (let i = 0; i < SIZE; i++) {
                const r = upward ? (SIZE - 1 - i) : i;
                for (let dx = 0; dx < 2; dx++) {
                    const c = col - dx;
                    if (isFunc[r][c]) continue;
                    let b = 0;
                    if (bitIdx < totalBits) {
                        b = (allCw[bitIdx >> 3] >> (7 - (bitIdx & 7))) & 1;
                        bitIdx++;
                    }
                    if (((r + c) & 1) === 0) b ^= 1;
                    mat[r][c] = b;
                }
            }
        }
        return mat;
    }

    let qrPollTimer = null;

    function closeQrPairModal(immediate) {
        if (qrPollTimer) {
            clearInterval(qrPollTimer);
            qrPollTimer = null;
        }
        const el = document.getElementById('vcamQrPairModal');
        if (!el) return;
        if (!immediate && el.dataset && (el.dataset.atelier === '1' || el.dataset.animated === '1')) {
            el.removeAttribute('id');
            el.style.pointerEvents = 'none';
            el.style.opacity = '0';
            const card = el.firstElementChild;
            if (card) {
                card.style.opacity = '0';
                card.style.transform = 'translateY(8px) scale(0.97)';
            }
            setTimeout(() => { if (el.parentNode) el.remove(); }, 260);
            return;
        }
        el.remove();
    }

    async function openQrPairModal() {
        closeQrPairModal(true);
        const isAtelier = !!(typeof document !== 'undefined' && document.documentElement && document.documentElement.dataset && document.documentElement.dataset.theme === 'atelier');
        const isAqua = !isAtelier && !!(typeof document !== 'undefined' && document.querySelector && document.querySelector('.brushed-metal-panel'));
        const modal = document.createElement('div');
        modal.id = 'vcamQrPairModal';
        modal.dataset.animated = '1';
        if (isAtelier) modal.dataset.atelier = '1';
        modal.style.cssText = isAtelier
            ? 'position:fixed;inset:0;z-index:9999;background:rgba(15,23,42,0.42);backdrop-filter:blur(6px);display:flex;align-items:center;justify-content:center;padding:16px;opacity:0;transition:opacity 260ms cubic-bezier(0.22,1,0.36,1);'
            : (isAqua
                ? 'position:fixed;inset:0;z-index:9999;background:rgba(0,0,0,0.45);backdrop-filter:blur(6px);display:flex;align-items:center;justify-content:center;padding:16px;opacity:0;transition:opacity 260ms cubic-bezier(0.22,1,0.36,1);'
                : 'position:fixed;inset:0;z-index:9999;background:rgba(0,0,0,0.72);backdrop-filter:blur(8px);display:flex;align-items:center;justify-content:center;padding:16px;opacity:0;transition:opacity 260ms cubic-bezier(0.22,1,0.36,1);');

        const card = document.createElement('div');
        card.style.cssText = isAtelier
            ? 'background:#FFFFFF;border:1px solid #B6C0CE;border-radius:16px;padding:24px;width:320px;text-align:center;color:#111827;font-family:inherit;box-shadow:0 16px 40px rgba(15,23,42,0.14);opacity:0;transform:translateY(12px) scale(0.97);transition:opacity 300ms cubic-bezier(0.22,1,0.36,1),transform 300ms cubic-bezier(0.22,1,0.36,1);'
            : (isAqua
                ? 'background:linear-gradient(to bottom,#f4f5f7,#e3e5e8);border:1px solid #8a8f99;border-radius:14px;padding:22px;width:320px;text-align:center;color:#1f2937;font-family:inherit;box-shadow:0 18px 44px rgba(0,0,0,0.38);opacity:0;transform:translateY(12px) scale(0.97);transition:opacity 300ms cubic-bezier(0.22,1,0.36,1),transform 300ms cubic-bezier(0.22,1,0.36,1);'
                : 'background:#141418;border:1px solid rgba(255,255,255,0.12);border-radius:20px;padding:24px;width:320px;text-align:center;color:#fff;font-family:system-ui,-apple-system,sans-serif;box-shadow:0 24px 60px rgba(0,0,0,0.6);opacity:0;transform:translateY(12px) scale(0.97);transition:opacity 300ms cubic-bezier(0.22,1,0.36,1),transform 300ms cubic-bezier(0.22,1,0.36,1);');
        if (typeof requestAnimationFrame === 'function') {
            requestAnimationFrame(() => {
                modal.style.opacity = '1';
                card.style.opacity = '1';
                card.style.transform = 'translateY(0) scale(1)';
            });
        }

        const title = document.createElement('div');
        title.textContent = 'QR-подключение телефона';
        title.style.cssText = (isAtelier || isAqua)
            ? 'font-size:15px;font-weight:700;color:#111827;margin-bottom:6px;'
            : 'font-size:15px;font-weight:700;margin-bottom:6px;';

        const subtitle = document.createElement('div');
        subtitle.textContent = 'Наведите камеру телефона на QR-код и откройте ссылку VirtualCam';
        subtitle.style.cssText = (isAtelier || isAqua)
            ? 'font-size:12px;color:#475569;margin-bottom:16px;line-height:1.4;'
            : 'font-size:11px;color:#a1a1aa;margin-bottom:16px;line-height:1.4;';

        const canvas = document.createElement('canvas');
        canvas.width = 245;
        canvas.height = 245;
        canvas.style.cssText = (isAtelier || isAqua)
            ? 'display:block;margin:0 auto 14px;border-radius:12px;background:#FFFFFF;border:1px solid #CFD6E0;padding:8px;'
            : 'display:block;margin:0 auto 14px;border-radius:12px;background:#fff;padding:8px;';

        const infoEl = document.createElement('div');
        infoEl.textContent = 'Генерация одноразового ключа...';
        infoEl.style.cssText = (isAtelier || isAqua)
            ? 'font-size:11px;font-family:ui-monospace,SFMono-Regular,Consolas,monospace;color:#14532D;margin-bottom:14px;word-break:break-all;'
            : 'font-size:11px;color:#34d399;margin-bottom:14px;word-break:break-all;';

        const btnRow = document.createElement('div');
        btnRow.style.cssText = 'display:flex;gap:8px;justify-content:center;';

        const refreshBtn = document.createElement('button');
        refreshBtn.type = 'button';
        refreshBtn.textContent = 'Обновить QR';
        refreshBtn.style.cssText = isAtelier
            ? 'flex:1;padding:8px 12px;border-radius:8px;border:1px solid #B6C0CE;background:#EEF1F5;color:#111827;font-size:12px;font-weight:600;cursor:pointer;transition:background 240ms cubic-bezier(0.22,1,0.36,1),border-color 240ms cubic-bezier(0.22,1,0.36,1),transform 160ms cubic-bezier(0.22,1,0.36,1);'
            : (isAqua
                ? 'flex:1;padding:8px 12px;border-radius:999px;border:1px solid #8a8f99;background:linear-gradient(to bottom,#ffffff,#d5d8de);color:#111827;font-size:12px;font-weight:700;cursor:pointer;box-shadow:0 1px 3px rgba(0,0,0,0.2);transition:filter 180ms ease,transform 160ms cubic-bezier(0.22,1,0.36,1);'
                : 'flex:1;padding:8px 12px;border-radius:10px;border:1px solid rgba(255,255,255,0.15);background:rgba(255,255,255,0.08);color:#fff;font-size:12px;font-weight:600;cursor:pointer;transition:background 220ms cubic-bezier(0.22,1,0.36,1),transform 160ms cubic-bezier(0.22,1,0.36,1);');

        const closeBtn = document.createElement('button');
        closeBtn.type = 'button';
        closeBtn.textContent = 'Закрыть';
        closeBtn.style.cssText = isAtelier
            ? 'flex:1;padding:8px 12px;border-radius:8px;border:1px solid #1E40AF;background:#1D4ED8;color:#FFFFFF;font-size:12px;font-weight:600;cursor:pointer;transition:background 240ms cubic-bezier(0.22,1,0.36,1),border-color 240ms cubic-bezier(0.22,1,0.36,1),transform 160ms cubic-bezier(0.22,1,0.36,1);'
            : (isAqua
                ? 'flex:1;padding:8px 12px;border-radius:999px;border:1px solid #1e40af;background:linear-gradient(to bottom,#60a5fa,#2563eb);color:#FFFFFF;font-size:12px;font-weight:700;cursor:pointer;box-shadow:0 2px 5px rgba(37,99,235,0.35);transition:filter 180ms ease,transform 160ms cubic-bezier(0.22,1,0.36,1);'
                : 'flex:1;padding:8px 12px;border-radius:10px;border:none;background:#e11d48;color:#fff;font-size:12px;font-weight:600;cursor:pointer;transition:background 220ms cubic-bezier(0.22,1,0.36,1),transform 160ms cubic-bezier(0.22,1,0.36,1);');
        if (isAtelier) {
            refreshBtn.onmouseenter = () => { refreshBtn.style.background = '#E3E7EE'; refreshBtn.style.borderColor = '#94A3B8'; };
            refreshBtn.onmouseleave = () => { refreshBtn.style.background = '#EEF1F5'; refreshBtn.style.borderColor = '#B6C0CE'; refreshBtn.style.transform = ''; };
            closeBtn.onmouseenter = () => { closeBtn.style.background = '#1E40AF'; };
            closeBtn.onmouseleave = () => { closeBtn.style.background = '#1D4ED8'; closeBtn.style.transform = ''; };
        } else if (!isAqua) {
            refreshBtn.onmouseenter = () => { refreshBtn.style.background = 'rgba(255,255,255,0.15)'; };
            refreshBtn.onmouseleave = () => { refreshBtn.style.background = 'rgba(255,255,255,0.08)'; refreshBtn.style.transform = ''; };
            closeBtn.onmouseenter = () => { closeBtn.style.background = '#be123c'; };
            closeBtn.onmouseleave = () => { closeBtn.style.background = '#e11d48'; closeBtn.style.transform = ''; };
        }
        refreshBtn.onpointerdown = () => { refreshBtn.style.transform = 'scale(0.97)'; };
        refreshBtn.onpointerup = () => { refreshBtn.style.transform = ''; };
        closeBtn.onpointerdown = () => { closeBtn.style.transform = 'scale(0.97)'; };
        closeBtn.onpointerup = () => { closeBtn.style.transform = ''; };
        closeBtn.onclick = () => closeQrPairModal();

        modal.onclick = function (e) { if (e.target === modal) closeQrPairModal(); };
        btnRow.appendChild(refreshBtn);
        btnRow.appendChild(closeBtn);
        card.appendChild(title);
        card.appendChild(subtitle);
        card.appendChild(canvas);
        card.appendChild(infoEl);
        card.appendChild(btnRow);
        modal.appendChild(card);
        document.body.appendChild(modal);

        async function loadQr() {
            try {
                const res = await fetch('/api/qr_pair_info');
                const data = await res.json();
                if (!data || !data.uri) throw new Error('No URI');
                const mat = encodeQrV6L(data.uri);
                const ctx = canvas.getContext('2d');
                const scale = 5;
                const quiet = 4;
                const dim = (mat.length + quiet * 2) * scale;
                canvas.width = dim;
                canvas.height = dim;
                ctx.fillStyle = '#ffffff';
                ctx.fillRect(0, 0, dim, dim);
                ctx.fillStyle = '#000000';
                for (let r = 0; r < mat.length; r++) {
                    for (let c = 0; c < mat.length; c++) {
                        if (mat[r][c] === 1) {
                            ctx.fillRect((c + quiet) * scale, (r + quiet) * scale, scale, scale);
                        }
                    }
                }
                infoEl.textContent = '';
                infoEl.style.display = 'none';
            } catch (err) {
                infoEl.style.display = 'block';
                infoEl.style.color = (isAtelier || isAqua) ? '#B91C1C' : '#fb7185';
                infoEl.textContent = 'Ошибка генерации QR-кода';
            }
        }

        refreshBtn.onclick = loadQr;
        await loadQr();

        let wasPrimaryAtOpen = false;
        try {
            const initRes = await fetch('/api/telemetry');
            const initSt = await initRes.json();
            wasPrimaryAtOpen = !!(initSt && initSt.primary_streaming);
        } catch (_) {}

        qrPollTimer = setInterval(async function () {
            try {
                const stRes = await fetch('/api/telemetry');
                const st = await stRes.json();
                if (st && st.primary_streaming && !wasPrimaryAtOpen) {
                    closeQrPairModal();
                }
            } catch (_) {}
        }, 1500);
    }

    async function updateBgBlur(enabled, strength) {
        const q = [];
        if (enabled !== undefined) q.push('enabled=' + (enabled ? 'true' : 'false'));
        if (strength !== undefined) q.push('strength=' + encodeURIComponent(String(strength)));
        try {
            const res = await fetch('/api/bg_blur' + (q.length ? '?' + q.join('&') : ''), { method: 'POST' });
            return await res.json();
        } catch (_) { return null; }
    }

    async function updateOverlay(opts) {
        opts = opts || {};
        const q = [];
        if (opts.brb !== undefined) q.push('brb=' + (opts.brb ? 'true' : 'false'));
        if (opts.border !== undefined) q.push('border=' + (opts.border ? 'true' : 'false'));
        if (opts.text !== undefined) q.push('text=' + encodeURIComponent(String(opts.text)));
        if (opts.wm_x !== undefined) q.push('wm_x=' + Number(opts.wm_x).toFixed(4));
        if (opts.wm_y !== undefined) q.push('wm_y=' + Number(opts.wm_y).toFixed(4));
        if (opts.wm_scale !== undefined) q.push('wm_scale=' + Number(opts.wm_scale).toFixed(4));
        if (opts.reset_wm !== undefined) q.push('reset_wm=' + (opts.reset_wm ? 'true' : 'false'));
        if (opts.commit !== undefined) q.push('commit=' + (opts.commit ? '1' : '0'));
        try {
            const res = await fetch('/api/overlay' + (q.length ? '?' + q.join('&') : ''), { method: 'POST' });
            const data = await res.json();
            if (data && data.watermark) {
                _watermarkCache = data.watermark;
                syncInteractivePreviewOverlay();
                updateWatermarkToggleButtonUi(data.watermark.text);
            }
            return data;
        } catch (_) { return null; }
    }

    function updateWatermarkToggleButtonUi(liveText) {
        if (typeof document === 'undefined') return;
        const btn = document.getElementById('btnWatermarkToggle');
        if (!btn) return;
        const inp = document.getElementById('inpOverlayWatermark');
        const activeText = typeof liveText === 'string'
            ? liveText
            : (_watermarkCache && typeof _watermarkCache.text === 'string' ? _watermarkCache.text : '');
        const curInput = inp ? inp.value : '';
        const isShown = activeText.length > 0 && (curInput.trim() === '' || curInput === activeText);
        btn.dataset.active = isShown ? '1' : '0';
        btn.textContent = isShown ? 'Снять' : 'Вывести';
        if (btn.classList.contains('aqua-btn')) {
            btn.classList.toggle('aqua-btn-red', isShown);
            btn.classList.toggle('aqua-btn-graphite', !isShown);
        } else {
            btn.className = isShown
                ? 'h-8 px-3 rounded-xl bg-rose-500/20 border border-rose-500/40 hover:bg-rose-500/30 text-xs font-semibold text-rose-300 shrink-0 transition-colors'
                : 'h-8 px-3 rounded-xl bg-white/10 border border-transparent hover:bg-white/20 text-xs font-semibold text-white shrink-0 transition-colors';
        }
    }

    async function toggleWatermarkOverlay() {
        const inp = typeof document !== 'undefined' ? document.getElementById('inpOverlayWatermark') : null;
        const btn = typeof document !== 'undefined' ? document.getElementById('btnWatermarkToggle') : null;
        const activeText = _watermarkCache && typeof _watermarkCache.text === 'string' ? _watermarkCache.text : '';
        const txt = inp ? inp.value : '';
        const shouldHide = btn ? (btn.dataset.active === '1') : (activeText.length > 0 && txt === activeText);
        if (shouldHide) {
            const savedText = txt;
            const res = await updateOverlay({ text: '' });
            if (inp && savedText) inp.value = savedText;
            updateWatermarkToggleButtonUi('');
            return res;
        }
        const nextText = txt.trim() ? txt : activeText;
        const res = await updateOverlay({ text: nextText });
        updateWatermarkToggleButtonUi(res && res.watermark ? res.watermark.text : nextText);
        return res;
    }

    async function loadPipDevices(selectEl) {
        if (!selectEl) return;
        try {
            const res = await fetch('/api/pip/devices');
            const data = await res.json();
            selectEl.innerHTML = '';
            const list = (data && Array.isArray(data.devices)) ? data.devices : [];
            if (list.length === 0) {
                const opt = document.createElement('option');
                opt.value = '';
                opt.textContent = 'Камеры ПК не найдены';
                selectEl.appendChild(opt);
                return;
            }
            for (const cam of list) {
                const opt = document.createElement('option');
                opt.value = cam.id;
                opt.textContent = cam.name;
                if (data.active_id && data.active_id === cam.id) opt.selected = true;
                selectEl.appendChild(opt);
            }
        } catch (_) {}
    }

    async function updatePipMode(opts) {
        opts = opts || {};
        const q = [];
        if (opts.enabled !== undefined) q.push('enabled=' + (opts.enabled ? 'true' : 'false'));
        if (opts.corner !== undefined) q.push('corner=' + encodeURIComponent(String(opts.corner)));
        if (opts.scale !== undefined) q.push('scale=' + encodeURIComponent(String(opts.scale)));
        const body = (opts.device_id !== undefined) ? JSON.stringify({ device_id: String(opts.device_id) }) : undefined;
        try {
            const res = await fetch('/api/pip_mode' + (q.length ? '?' + q.join('&') : ''), {
                method: 'POST',
                headers: body ? { 'Content-Type': 'application/json' } : undefined,
                body: body
            });
            return await res.json();
        } catch (_) { return null; }
    }

    async function loadExtraCameraSources(selectEl) {
        if (!selectEl) return;
        try {
            const res = await fetch('/api/extra_cameras/sources');
            const data = await res.json();
            const prevVal = selectEl.value;
            selectEl.innerHTML = '';

            const phones = (data && Array.isArray(data.phones)) ? data.phones : [];
            const pcCams = (data && Array.isArray(data.pc_cameras)) ? data.pc_cameras : [];

            if (phones.length > 0) {
                const grpP = document.createElement('optgroup');
                grpP.label = 'Телефоны (Wi-Fi)';
                for (const p of phones) {
                    const opt = document.createElement('option');
                    opt.value = 'phone|' + p.ip;
                    const tag = p.is_primary ? ' [основной]' : (p.online ? ' • онлайн' : ' • сохранён');
                    opt.textContent = (p.name || p.ip) + ' (' + p.ip + ')' + tag;
                    opt.dataset.name = p.name || p.ip;
                    grpP.appendChild(opt);
                }
                selectEl.appendChild(grpP);
            }

            if (pcCams.length > 0) {
                const grpC = document.createElement('optgroup');
                grpC.label = 'Камеры ПК';
                for (const c of pcCams) {
                    const opt = document.createElement('option');
                    opt.value = 'pc|' + c.id;
                    opt.textContent = c.name;
                    opt.dataset.name = c.name;
                    grpC.appendChild(opt);
                }
                selectEl.appendChild(grpC);
            }

            if (phones.length === 0 && pcCams.length === 0) {
                const opt = document.createElement('option');
                opt.value = '';
                opt.textContent = 'Источники не найдены — нажмите ↻';
                selectEl.appendChild(opt);
            } else if (prevVal) {
                selectEl.value = prevVal;
            }
        } catch (_) {}
    }

    function renderExtraCameraLayers(containerEl, layers, isAqua) {
        if (!containerEl) return;
        const isAtelier = !!(typeof document !== 'undefined' && document.documentElement && document.documentElement.dataset && document.documentElement.dataset.theme === 'atelier');
        containerEl.innerHTML = '';
        if (!Array.isArray(layers) || layers.length === 0) {
            const empty = document.createElement('div');
            empty.className = isAtelier
                ? 'pip-empty'
                : (isAqua
                    ? 'text-[11px] text-gray-500 text-center py-1.5'
                    : 'text-[11px] text-zinc-500 text-center py-1.5');
            empty.textContent = 'Дополнительные камеры не добавлены';
            containerEl.appendChild(empty);
            return;
        }

        const corners = [
            ['0', 'Правый низ'],
            ['1', 'Левый низ'],
            ['2', 'Правый верх'],
            ['3', 'Левый верх'],
            ['4', 'Низ центр'],
            ['5', 'Верх центр']
        ];

        for (const layer of layers) {
            const card = document.createElement('div');
            card.className = isAtelier
                ? 'pip-card'
                : (isAqua
                    ? 'p-2 rounded border border-gray-300 bg-gray-50 flex flex-col gap-1.5'
                    : 'p-2 rounded-xl bg-black/40 border border-white/10 flex flex-col gap-1.5');

            const top = document.createElement('div');
            top.className = isAtelier ? 'pip-head' : 'flex items-center justify-between gap-1.5';

            const left = document.createElement('div');
            left.className = isAtelier ? 'pip-identity' : 'flex items-center gap-1.5 min-w-0';

            const dot = document.createElement('span');
            const dotColor = layer.live ? '#10b981' : (layer.status === 'offline' ? '#ef4444' : '#f59e0b');
            if (isAtelier) {
                dot.className = 'pip-dot';
                dot.style.background = dotColor;
            } else {
                dot.style.cssText = 'width:7px;height:7px;border-radius:50%;flex-shrink:0;background:' + dotColor + ';';
            }

            const badge = document.createElement('span');
            badge.className = isAtelier
                ? 'pip-badge'
                : (isAqua
                    ? 'text-[10px] px-1.5 py-0.5 rounded bg-blue-100 text-blue-800 font-bold shrink-0'
                    : 'text-[10px] px-1.5 py-0.5 rounded bg-white/10 text-zinc-300 font-medium shrink-0');
            badge.textContent = layer.source_type === 'phone' ? 'Телефон' : 'ПК';

            const title = document.createElement('span');
            title.className = isAtelier
                ? 'pip-name'
                : (isAqua
                    ? 'text-[11px] font-bold text-gray-800 truncate'
                    : 'text-[11px] font-medium text-zinc-200 truncate');
            title.textContent = layer.name || layer.source_id;
            title.title = layer.source_id;

            left.appendChild(dot);
            left.appendChild(badge);
            left.appendChild(title);

            const actions = document.createElement('div');
            actions.className = isAtelier ? 'pip-actions' : 'flex items-center gap-1 shrink-0';

            if (layer.source_type === 'phone') {
                const flipBtn = document.createElement('button');
                flipBtn.type = 'button';
                flipBtn.textContent = '⇄';
                flipBtn.title = 'Переключить фронтальную/основную камеру ЭТОГО телефона';
                flipBtn.className = isAtelier
                    ? 'pip-action-btn'
                    : (isAqua
                        ? 'px-1.5 h-5 rounded bg-blue-100 hover:bg-blue-200 text-blue-800 text-[10px] font-bold leading-none'
                        : 'px-1.5 h-5 rounded-lg bg-sky-500/20 hover:bg-sky-500/40 text-sky-300 text-[10px] font-bold leading-none flex items-center justify-center');
                flipBtn.onclick = function () {
                    fetch('/api/extra_cameras/phone_action?id=' + encodeURIComponent(layer.id) + '&action=switch_camera', { method: 'POST' });
                };
                actions.appendChild(flipBtn);
            }

            if (layers.length > 1) {
                const upBtn = document.createElement('button');
                upBtn.type = 'button';
                upBtn.textContent = '↑';
                upBtn.title = 'Поднять слой выше (поверх других)';
                upBtn.className = isAtelier
                    ? 'pip-action-btn'
                    : (isAqua
                        ? 'px-1 h-5 rounded bg-gray-200 hover:bg-gray-300 text-gray-800 text-[10px] font-bold leading-none'
                        : 'w-5 h-5 rounded-lg bg-white/10 hover:bg-white/20 text-zinc-200 text-[10px] font-bold leading-none flex items-center justify-center');
                upBtn.onclick = async function () {
                    const res = await fetch('/api/extra_cameras/reorder?id=' + encodeURIComponent(layer.id) + '&dir=up', { method: 'POST' });
                    const d = await res.json();
                    if (d && Array.isArray(d.layers)) {
                        renderExtraCameraLayers(containerEl, d.layers, isAqua);
                        syncInteractivePreviewOverlay(d.layers);
                    }
                };
                const dnBtn = document.createElement('button');
                dnBtn.type = 'button';
                dnBtn.textContent = '↓';
                dnBtn.title = 'Опустить слой ниже';
                dnBtn.className = upBtn.className;
                dnBtn.onclick = async function () {
                    const res = await fetch('/api/extra_cameras/reorder?id=' + encodeURIComponent(layer.id) + '&dir=down', { method: 'POST' });
                    const d = await res.json();
                    if (d && Array.isArray(d.layers)) {
                        renderExtraCameraLayers(containerEl, d.layers, isAqua);
                        syncInteractivePreviewOverlay(d.layers);
                    }
                };
                actions.appendChild(upBtn);
                actions.appendChild(dnBtn);
            }

            const visChk = document.createElement('input');
            visChk.type = 'checkbox';
            visChk.checked = !!layer.visible;
            if (!isAtelier) {
                visChk.title = 'Показать / скрыть камеру';
                visChk.className = 'cursor-pointer accent-emerald-500';
            }
            visChk.onchange = async function () {
                const res = await fetch('/api/extra_cameras/update?id=' + encodeURIComponent(layer.id) + '&visible=' + (visChk.checked ? 'true' : 'false'), { method: 'POST' });
                try { const d = await res.json(); if (d && Array.isArray(d.layers)) syncInteractivePreviewOverlay(d.layers); } catch (_) {}
            };

            let visControl = visChk;
            if (isAtelier) {
                const swWrap = document.createElement('label');
                swWrap.className = 'sw-wrap is-sm';
                swWrap.title = 'Показать / скрыть камеру';
                const swTrack = document.createElement('span');
                swTrack.className = 'sw-track';
                swWrap.appendChild(visChk);
                swWrap.appendChild(swTrack);
                visControl = swWrap;
            }

            const delBtn = document.createElement('button');
            delBtn.type = 'button';
            delBtn.textContent = '×';
            delBtn.title = 'Удалить камеру';
            delBtn.className = isAtelier
                ? 'pip-action-btn is-danger'
                : (isAqua
                    ? 'px-1.5 h-5 rounded bg-red-100 hover:bg-red-200 text-red-700 text-xs font-bold leading-none'
                    : 'w-5 h-5 rounded-lg bg-rose-500/20 hover:bg-rose-500/40 text-rose-300 text-xs font-bold leading-none flex items-center justify-center');
            delBtn.onclick = async function () {
                const res = await fetch('/api/extra_cameras/remove?id=' + encodeURIComponent(layer.id), { method: 'POST' });
                const data = await res.json();
                if (data && Array.isArray(data.layers)) {
                    renderExtraCameraLayers(containerEl, data.layers, isAqua);
                    syncInteractivePreviewOverlay(data.layers);
                }
            };

            actions.appendChild(visControl);
            actions.appendChild(delBtn);
            top.appendChild(left);
            top.appendChild(actions);

            const controls = document.createElement('div');
            controls.className = isAtelier ? 'pip-controls' : 'flex items-center gap-1.5';

            const selCorner = document.createElement('select');
            selCorner.className = isAtelier
                ? 'field-select pip-corner'
                : (isAqua
                    ? 'h-6 px-1 rounded border border-gray-400 text-[10px] bg-white'
                    : 'h-6 px-1.5 rounded-lg bg-zinc-900 border border-white/10 text-[10px] text-zinc-200');
            for (const [val, label] of corners) {
                const opt = document.createElement('option');
                opt.value = val;
                opt.textContent = label;
                if (String(layer.corner) === val) opt.selected = true;
                selCorner.appendChild(opt);
            }
            selCorner.onchange = async function () {
                await fetch('/api/extra_cameras/update?id=' + encodeURIComponent(layer.id) + '&corner=' + encodeURIComponent(selCorner.value), { method: 'POST' });
                setTimeout(function () { refreshExtraCameras(null, isAqua); }, 180);
            };

            const rng = document.createElement('input');
            rng.type = 'range';
            rng.min = '10';
            rng.max = '80';
            rng.value = String(layer.scale || 28);
            rng.className = isAtelier ? 'pip-scale-range' : (isAqua ? 'flex-1' : 'flex-1 accent-emerald-500 h-1.5');

            const lbl = document.createElement('span');
            lbl.className = isAtelier
                ? 'pip-scale-val'
                : (isAqua
                    ? 'text-[10px] font-mono text-gray-700 w-7 text-right'
                    : 'text-[10px] font-mono text-zinc-400 w-7 text-right');
            lbl.textContent = (layer.scale || 28) + '%';

            rng.oninput = async function () {
                lbl.textContent = rng.value + '%';
                try {
                    const res = await fetch('/api/extra_cameras/update?id=' + encodeURIComponent(layer.id) + '&scale=' + encodeURIComponent(rng.value), { method: 'POST' });
                    const d = await res.json();
                    if (d && Array.isArray(d.layers)) syncInteractivePreviewOverlay(d.layers);
                } catch (_) {}
            };

            controls.appendChild(selCorner);
            controls.appendChild(rng);
            controls.appendChild(lbl);

            card.appendChild(top);
            card.appendChild(controls);
            containerEl.appendChild(card);
        }
    }

    let _extraLayersCache = [];
    let _mainTransformCache = { custom: false, x: 0, y: 0, w: 1, h: 1 };
    let _watermarkCache = null;
    let _primaryStreamingCache = false;
    let _isDraggingLayer = false;
    let _isHoveringLayer = false;
    let _sceneLocked = (function () {
        try { return localStorage.getItem('vcam_scene_locked') === '1'; } catch (_) { return false; }
    })();
    let _overlayPollTimer = null;

    function updateSceneLockButtonUi() {
        const btn = document.getElementById('btnSceneLock');
        const qBtn = document.getElementById('btnQuickSceneEdit');
        const isAtelier = !!(typeof document !== 'undefined' && document.documentElement && document.documentElement.dataset && document.documentElement.dataset.theme === 'atelier');
        const isAqua = !isAtelier && !!(typeof document !== 'undefined' && document.querySelector && document.querySelector('.brushed-metal-panel'));
        const editingActive = !_sceneLocked;
        if (btn) {
            btn.textContent = _sceneLocked ? 'Вывести' : 'Снять';
            btn.title = _sceneLocked ? 'Вывести рамки управления камерами на превью' : 'Снять рамки управления камерами с превью';
            if (isAtelier) {
                btn.classList.toggle('is-active', editingActive);
            } else if (isAqua) {
                btn.classList.toggle('aqua-btn-blue', editingActive);
                btn.classList.toggle('aqua-btn-graphite', !editingActive);
            } else {
                btn.classList.toggle('bg-rose-600', editingActive);
                btn.classList.toggle('text-white', editingActive);
                btn.classList.toggle('bg-white/10', !editingActive);
                btn.classList.toggle('text-zinc-200', !editingActive);
            }
        }
        if (qBtn) {
            qBtn.title = _sceneLocked ? 'Включить перемещение и изменение размера кадра на превью' : 'Зафиксировать положение и размер кадра';
            qBtn.setAttribute('aria-pressed', String(editingActive));
            if (isAtelier) {
                qBtn.classList.toggle('is-active', editingActive);
            } else if (isAqua) {
                qBtn.classList.toggle('aqua-btn-blue', editingActive);
                qBtn.classList.toggle('aqua-btn-graphite', !editingActive);
            } else {
                qBtn.classList.toggle('bg-rose-500/20', editingActive);
                qBtn.classList.toggle('text-rose-300', editingActive);
                qBtn.classList.toggle('border-rose-500/40', editingActive);
                qBtn.classList.toggle('bg-white/5', !editingActive);
                qBtn.classList.toggle('text-zinc-300', !editingActive);
                qBtn.classList.toggle('border-transparent', !editingActive);
            }
        }
    }

    function toggleSceneLock() {
        _sceneLocked = !_sceneLocked;
        try { localStorage.setItem('vcam_scene_locked', _sceneLocked ? '1' : '0'); } catch (_) {}
        _isHoveringLayer = false;
        _isDraggingLayer = false;
        updateSceneLockButtonUi();
        syncInteractivePreviewOverlay();
        if (!_sceneLocked) {
            fetch('/api/extra_cameras')
                .then(function (r) { return r.json(); })
                .then(function (d) { if (d && Array.isArray(d.layers)) syncInteractivePreviewOverlay(d.layers, d.main_transform, d.primary_streaming, d.watermark); })
                .catch(function () {});
        }
        const msg = _sceneLocked ? 'Рамки сняты' : 'Рамки выведены';
        if (typeof showToast === 'function') {
            showToast(msg, _sceneLocked ? 'info' : 'active');
        } else if (typeof showAquaToast === 'function') {
            showAquaToast(msg);
        }
    }

    function getRenderedVideoRect(img) {
        if (!img || !img.parentElement) return null;
        const pRect = img.parentElement.getBoundingClientRect();
        const iRect = img.getBoundingClientRect();
        if (iRect.width < 32 || iRect.height < 32) return null;
        const natW = img.naturalWidth || 1280;
        const natH = img.naturalHeight || 720;
        const imgAspect = natW / natH;
        const boxAspect = iRect.width / iRect.height;
        let w = iRect.width, h = iRect.height, offX = 0, offY = 0;
        if (boxAspect > imgAspect) {
            h = iRect.height;
            w = h * imgAspect;
            offX = (iRect.width - w) / 2;
        } else {
            w = iRect.width;
            h = w / imgAspect;
            offY = (iRect.height - h) / 2;
        }
        return {
            left: (iRect.left - pRect.left) + offX,
            top: (iRect.top - pRect.top) + offY,
            width: w,
            height: h
        };
    }

    function syncInteractivePreviewOverlay(layers, mainTransform, primaryStreaming, watermark) {
        if (Array.isArray(layers)) _extraLayersCache = layers;
        if (mainTransform && typeof mainTransform === 'object') _mainTransformCache = mainTransform;
        if (typeof primaryStreaming === 'boolean') _primaryStreamingCache = primaryStreaming;
        if (watermark && typeof watermark === 'object') _watermarkCache = watermark;
        if (_isDraggingLayer || _isHoveringLayer) return;

        const img = document.getElementById('videoStream');
        if (!img || !img.parentElement) return;
        const parent = img.parentElement;

        let overlay = document.getElementById('extraCamInteractiveOverlay');
        const visibleLayers = _extraLayersCache.filter(function (l) { return l && l.visible; });

        if (img.classList.contains('hidden')) {
            if (visibleLayers.length > 0) {
                img.src = BASE_URL + '/stream?t=' + Date.now();
                img.classList.remove('hidden');
                const ph = document.getElementById('videoPlaceholder');
                if (ph) ph.classList.add('hidden');
            } else {
                if (overlay) overlay.innerHTML = '';
                return;
            }
        }

        const vr = getRenderedVideoRect(img);
        if (!vr) return;

        if (!overlay) {
            overlay = document.createElement('div');
            overlay.id = 'extraCamInteractiveOverlay';
            overlay.style.cssText = 'position:absolute;pointer-events:none;z-index:25;overflow:visible;';
            parent.appendChild(overlay);
        }
        overlay.style.left = vr.left + 'px';
        overlay.style.top = vr.top + 'px';
        overlay.style.width = vr.width + 'px';
        overlay.style.height = vr.height + 'px';
        overlay.innerHTML = '';

        if (_sceneLocked) {
            if (_primaryStreamingCache && _mainTransformCache && _mainTransformCache.custom) {
                const pill = document.createElement('div');
                pill.style.cssText = 'position:absolute;top:10px;right:10px;z-index:5;pointer-events:auto;display:flex;align-items:center;gap:6px;padding:4px 8px;border-radius:8px;background:rgba(15,23,42,0.82);border:1px solid rgba(255,255,255,0.16);box-shadow:0 4px 12px rgba(0,0,0,0.35);';
                const editBtn = document.createElement('button');
                editBtn.type = 'button';
                editBtn.textContent = 'Изменить размер';
                editBtn.style.cssText = 'background:#1D4ED8;color:#fff;border:none;border-radius:6px;padding:4px 8px;font-size:11px;font-weight:600;cursor:pointer;';
                editBtn.onclick = function (ev) { ev.stopPropagation(); toggleSceneLock(); };
                const resetBtn = document.createElement('button');
                resetBtn.type = 'button';
                resetBtn.textContent = 'Во весь экран';
                resetBtn.style.cssText = 'background:rgba(255,255,255,0.14);color:#fff;border:none;border-radius:6px;padding:4px 8px;font-size:11px;font-weight:600;cursor:pointer;';
                resetBtn.onclick = async function (ev) {
                    ev.stopPropagation();
                    const res = await fetch('/api/main_transform?reset=true', { method: 'POST' });
                    try {
                        const d = await res.json();
                        if (d && d.main_transform) syncInteractivePreviewOverlay(null, d.main_transform);
                    } catch (_) {}
                };
                pill.appendChild(editBtn);
                pill.appendChild(resetBtn);
                overlay.appendChild(pill);
            }
            return;
        }

        // 0. Интерактивная рамка ОСНОВНОГО видеопотока (только если основной телефон активен, z-index: 1)
        if (_primaryStreamingCache) (function renderMainBox() {
            const mt = _mainTransformCache || { custom: false, x: 0, y: 0, w: 1, h: 1 };
            const mx = (typeof mt.x === 'number' ? mt.x : 0) * vr.width;
            const my = (typeof mt.y === 'number' ? mt.y : 0) * vr.height;
            const mw = Math.max(48, (typeof mt.w === 'number' && mt.w > 0.04 ? mt.w : 1) * vr.width);
            const mh = Math.max(48, (typeof mt.h === 'number' && mt.h > 0.04 ? mt.h : 1) * vr.height);

            const mBox = document.createElement('div');
            mBox.style.cssText = 'position:absolute;z-index:1;pointer-events:auto;cursor:grab;box-sizing:border-box;border:1.5px dashed rgba(56,189,248,0.65);border-radius:4px;transition:border-color 140ms ease;user-select:none;touch-action:none;';
            mBox.style.left = mx + 'px';
            mBox.style.top = my + 'px';
            mBox.style.width = mw + 'px';
            mBox.style.height = mh + 'px';

            const mTag = document.createElement('div');
            const tagTop = my >= 28 ? '-26px' : '6px';
            const tagLeft = my >= 28 ? '0' : '6px';
            mTag.style.cssText = 'position:absolute;top:' + tagTop + ';left:' + tagLeft + ';padding:2px 7px;border-radius:6px;background:rgba(14,165,233,0.86);color:#fff;font-size:10px;font-weight:600;opacity:0.95;transition:opacity 140ms ease;pointer-events:none;white-space:nowrap;display:flex;align-items:center;gap:6px;';
            const mLbl = document.createElement('span');
            mLbl.textContent = '✥ Основная камера';
            mTag.appendChild(mLbl);

            if (mt.custom) {
                const rstBtn = document.createElement('button');
                rstBtn.type = 'button';
                rstBtn.textContent = '↺ Сброс';
                rstBtn.title = 'Вернуть основную камеру на весь экран';
                rstBtn.style.cssText = 'background:rgba(0,0,0,0.45);color:#fff;border:none;border-radius:4px;padding:1px 5px;font-size:10px;cursor:pointer;pointer-events:auto;';
                rstBtn.onpointerdown = function (ev) { ev.stopPropagation(); };
                rstBtn.onclick = async function (ev) {
                    ev.stopPropagation();
                    _isHoveringLayer = false;
                    const res = await fetch('/api/main_transform?reset=true', { method: 'POST' });
                    try {
                        const d = await res.json();
                        if (d && d.main_transform) syncInteractivePreviewOverlay(null, d.main_transform);
                    } catch (_) {}
                };
                mTag.appendChild(rstBtn);
            }

            const mHandle = document.createElement('div');
            mHandle.title = 'Изменить размер основной камеры';
            mHandle.textContent = '⤡';
            mHandle.style.cssText = 'position:absolute;right:4px;bottom:4px;width:20px;height:20px;border-radius:5px;background:rgba(14,165,233,0.92);color:#fff;font-size:12px;line-height:20px;text-align:center;border:1.5px solid #fff;cursor:nwse-resize;opacity:0.95;transition:opacity 140ms ease;box-shadow:0 1px 4px rgba(0,0,0,0.6);z-index:3;';

            mBox.onmouseenter = function () {
                _isHoveringLayer = true;
                mBox.style.borderColor = 'rgba(56,189,248,1)';
                mTag.style.opacity = '1';
                mHandle.style.opacity = '1';
            };
            mBox.onmouseleave = function () {
                if (!_isDraggingLayer) {
                    _isHoveringLayer = false;
                    mBox.style.borderColor = 'rgba(56,189,248,0.65)';
                    mTag.style.opacity = '0.9';
                    mHandle.style.opacity = '0.95';
                }
            };

            const sendMainRect = function (l, t, w, h) {
                fetch('/api/main_transform?x=' + (l / vr.width).toFixed(4) +
                      '&y=' + (t / vr.height).toFixed(4) +
                      '&w=' + (w / vr.width).toFixed(4) +
                      '&h=' + (h / vr.height).toFixed(4), { method: 'POST' });
            };

            mBox.onpointerdown = function (e) {
                if (e.target && e.target.dataset && e.target.dataset.resizeDir) return;
                if (e.target && e.target.tagName === 'BUTTON') return;
                e.preventDefault();
                e.stopPropagation();
                _isDraggingLayer = true;
                try { mBox.setPointerCapture(e.pointerId); } catch (_) {}
                mBox.style.cursor = 'grabbing';
                mBox.style.borderColor = '#38bdf8';

                const startX = e.clientX, startY = e.clientY;
                const initL = parseFloat(mBox.style.left) || 0;
                const initT = parseFloat(mBox.style.top) || 0;
                const boxW = parseFloat(mBox.style.width) || mw;
                const boxH = parseFloat(mBox.style.height) || mh;
                let lastSend = 0;

                mBox.onpointermove = function (ev) {
                    const nl = Math.max(0, Math.min(vr.width - boxW, initL + (ev.clientX - startX)));
                    const nt = Math.max(0, Math.min(vr.height - boxH, initT + (ev.clientY - startY)));
                    mBox.style.left = nl + 'px';
                    mBox.style.top = nt + 'px';
                    const now = Date.now();
                    if (now - lastSend >= 40) {
                        lastSend = now;
                        sendMainRect(nl, nt, boxW, boxH);
                    }
                };
                const finishDrag = function (ev) {
                    try { mBox.releasePointerCapture(ev.pointerId); } catch (_) {}
                    mBox.onpointermove = null;
                    mBox.onpointerup = null;
                    mBox.onpointercancel = null;
                    mBox.style.cursor = 'grab';
                    _isDraggingLayer = false;
                    _isHoveringLayer = false;
                    const fl = parseFloat(mBox.style.left) || 0;
                    const ft = parseFloat(mBox.style.top) || 0;
                    _mainTransformCache = { custom: true, x: fl / vr.width, y: ft / vr.height, w: boxW / vr.width, h: boxH / vr.height };
                    sendMainRect(fl, ft, boxW, boxH);
                };
                mBox.onpointerup = finishDrag;
                mBox.onpointercancel = finishDrag;
            };

            const attachMainResize = function (el, dir) {
                el.dataset.resizeDir = dir;
                el.onpointerdown = function (e) {
                    e.preventDefault();
                    e.stopPropagation();
                    _isDraggingLayer = true;
                    try { el.setPointerCapture(e.pointerId); } catch (_) {}
                    mBox.style.borderColor = '#38bdf8';
                    mTag.style.opacity = '1';
                    mHandle.style.opacity = '1';

                    const startX = e.clientX, startY = e.clientY;
                    const initL = parseFloat(mBox.style.left) || 0;
                    const initT = parseFloat(mBox.style.top) || 0;
                    const initW = parseFloat(mBox.style.width) || mw;
                    const initH = parseFloat(mBox.style.height) || mh;
                    const minW = Math.max(48, vr.width * 0.08);
                    const minH = Math.max(48, vr.height * 0.08);
                    let lastSend = 0;

                    el.onpointermove = function (ev) {
                        const dx = ev.clientX - startX;
                        const dy = ev.clientY - startY;
                        let nl = initL, nt = initT, nw = initW, nh = initH;
                        if (dir.indexOf('e') !== -1) nw = Math.max(minW, Math.min(vr.width - initL, initW + dx));
                        if (dir.indexOf('s') !== -1) nh = Math.max(minH, Math.min(vr.height - initT, initH + dy));
                        if (dir.indexOf('w') !== -1) {
                            const cdx = Math.max(-initL, Math.min(initW - minW, dx));
                            nl = initL + cdx; nw = initW - cdx;
                        }
                        if (dir.indexOf('n') !== -1) {
                            const cdy = Math.max(-initT, Math.min(initH - minH, dy));
                            nt = initT + cdy; nh = initH - cdy;
                        }
                        mBox.style.left = nl + 'px';
                        mBox.style.top = nt + 'px';
                        mBox.style.width = nw + 'px';
                        mBox.style.height = nh + 'px';
                        mLbl.textContent = '✥ Основная · ' + Math.round((nw / vr.width) * 100) + '% × ' + Math.round((nh / vr.height) * 100) + '%';
                        const now = Date.now();
                        if (now - lastSend >= 40) {
                            lastSend = now;
                            sendMainRect(nl, nt, nw, nh);
                        }
                    };
                    const finishResize = function (ev) {
                        try { el.releasePointerCapture(ev.pointerId); } catch (_) {}
                        el.onpointermove = null;
                        el.onpointerup = null;
                        el.onpointercancel = null;
                        _isDraggingLayer = false;
                        _isHoveringLayer = false;
                        const fl = parseFloat(mBox.style.left) || 0;
                        const ft = parseFloat(mBox.style.top) || 0;
                        const fw = parseFloat(mBox.style.width) || mw;
                        const fh = parseFloat(mBox.style.height) || mh;
                        _mainTransformCache = { custom: true, x: fl / vr.width, y: ft / vr.height, w: fw / vr.width, h: fh / vr.height };
                        sendMainRect(fl, ft, fw, fh);
                    };
                    el.onpointerup = finishResize;
                    el.onpointercancel = finishResize;
                };
            };

            const mEdges = [
                { dir: 'n',  css: 'position:absolute;top:0;left:16px;right:16px;height:10px;cursor:ns-resize;' },
                { dir: 's',  css: 'position:absolute;bottom:0;left:16px;right:26px;height:10px;cursor:ns-resize;' },
                { dir: 'w',  css: 'position:absolute;left:0;top:16px;bottom:16px;width:10px;cursor:ew-resize;' },
                { dir: 'e',  css: 'position:absolute;right:0;top:16px;bottom:26px;width:10px;cursor:ew-resize;' },
                { dir: 'nw', css: 'position:absolute;left:0;top:0;width:16px;height:16px;cursor:nwse-resize;' },
                { dir: 'ne', css: 'position:absolute;right:0;top:0;width:16px;height:16px;cursor:nesw-resize;' },
                { dir: 'sw', css: 'position:absolute;left:0;bottom:0;width:16px;height:16px;cursor:nesw-resize;' }
            ];
            for (const sp of mEdges) {
                const eEl = document.createElement('div');
                eEl.style.cssText = sp.css;
                attachMainResize(eEl, sp.dir);
                mBox.appendChild(eEl);
            }
            attachMainResize(mHandle, 'se');
            mBox.appendChild(mTag);
            mBox.appendChild(mHandle);
            overlay.appendChild(mBox);
        })();

        for (let idx = 0; idx < visibleLayers.length; idx++) {
            const layer = visibleLayers[idx];
            const box = document.createElement('div');
            const lx = (typeof layer.x === 'number' ? layer.x : 0.7) * vr.width;
            const ly = (typeof layer.y === 'number' ? layer.y : 0.7) * vr.height;
            const lw = Math.max(40, (typeof layer.w === 'number' && layer.w > 0.02 ? layer.w : (layer.scale || 28) / 100) * vr.width);
            const lh = Math.max(40, (typeof layer.h === 'number' && layer.h > 0.02 ? layer.h : lw * 0.5625 / vr.height) * vr.height);

            box.style.cssText = 'position:absolute;z-index:' + (2 + idx) + ';pointer-events:auto;cursor:grab;box-sizing:border-box;border:1.5px dashed rgba(16,185,129,0.65);border-radius:4px;transition:border-color 120ms ease,box-shadow 120ms ease;user-select:none;touch-action:none;';
            box.style.left = lx + 'px';
            box.style.top = ly + 'px';
            box.style.width = lw + 'px';
            box.style.height = lh + 'px';

            const tag = document.createElement('div');
            tag.style.cssText = 'position:absolute;top:4px;left:4px;padding:2px 6px;border-radius:6px;background:rgba(0,0,0,0.72);color:#fff;font-size:10px;font-weight:600;opacity:0.85;transition:opacity 120ms ease;pointer-events:none;max-width:calc(100% - 26px);white-space:nowrap;overflow:hidden;text-overflow:ellipsis;';
            tag.textContent = '✥ ' + (layer.name || layer.source_id);

            const handle = document.createElement('div');
            handle.title = 'Потяните для изменения размера (или колесо мыши)';
            handle.textContent = '⤡';
            handle.style.cssText = 'position:absolute;right:2px;bottom:2px;width:18px;height:18px;border-radius:5px;background:rgba(16,185,129,0.92);color:#fff;font-size:11px;line-height:18px;text-align:center;border:1.5px solid #fff;cursor:nwse-resize;opacity:0.9;transition:transform 120ms ease;box-shadow:0 1px 4px rgba(0,0,0,0.6);';

            box.onmouseenter = function () {
                _isHoveringLayer = true;
                box.style.border = '2px solid #10b981';
                box.style.boxShadow = '0 0 0 1px rgba(16,185,129,0.4)';
                tag.style.opacity = '1';
                handle.style.transform = 'scale(1.1)';
            };
            box.onmouseleave = function () {
                if (!_isDraggingLayer) {
                    _isHoveringLayer = false;
                    box.style.border = '1.5px dashed rgba(16,185,129,0.65)';
                    box.style.boxShadow = 'none';
                    tag.style.opacity = '0.85';
                    handle.style.transform = 'scale(1)';
                }
            };

            // Колесо мыши над камерой — плавный ресайз
            box.onwheel = function (e) {
                e.preventDefault();
                e.stopPropagation();
                const delta = e.deltaY < 0 ? 3 : -3;
                const nextScale = Math.max(10, Math.min(80, Number(layer.scale || 28) + delta));
                if (nextScale === layer.scale) return;
                layer.scale = nextScale;
                tag.textContent = '✥ ' + (layer.name || layer.source_id) + ' · ' + nextScale + '%';
                fetch('/api/extra_cameras/update?id=' + encodeURIComponent(layer.id) + '&scale=' + nextScale, { method: 'POST' })
                    .then(function () {
                        setTimeout(function () {
                            _isHoveringLayer = false;
                            refreshExtraCameras(document.getElementById('extraCamerasList'), !!document.querySelector('.aqua-btn'));
                        }, 160);
                    });
            };

            // Перетаскивание позиции мышкой (внутри рамки, но не за ручки ресайза)
            box.onpointerdown = function (e) {
                if (e.target && e.target.dataset && e.target.dataset.resizeDir) return;
                e.preventDefault();
                e.stopPropagation();
                _isDraggingLayer = true;
                try { box.setPointerCapture(e.pointerId); } catch (_) {}
                box.style.cursor = 'grabbing';
                box.style.border = '2px solid #10b981';

                const startX = e.clientX;
                const startY = e.clientY;
                const initLeft = parseFloat(box.style.left) || 0;
                const initTop = parseFloat(box.style.top) || 0;
                const boxW = parseFloat(box.style.width) || lw;
                const boxH = parseFloat(box.style.height) || lh;
                let lastSend = 0;

                const sendPos = function (nx, ny) {
                    fetch('/api/extra_cameras/update?id=' + encodeURIComponent(layer.id) +
                          '&x=' + nx.toFixed(4) + '&y=' + ny.toFixed(4), { method: 'POST' });
                };

                box.onpointermove = function (ev) {
                    const nl = Math.max(0, Math.min(vr.width - boxW, initLeft + (ev.clientX - startX)));
                    const nt = Math.max(0, Math.min(vr.height - boxH, initTop + (ev.clientY - startY)));
                    box.style.left = nl + 'px';
                    box.style.top = nt + 'px';
                    const now = Date.now();
                    if (now - lastSend >= 40) {
                        lastSend = now;
                        sendPos(nl / vr.width, nt / vr.height);
                    }
                };

                const finishBoxDrag = function (ev) {
                    try { box.releasePointerCapture(ev.pointerId); } catch (_) {}
                    box.onpointermove = null;
                    box.onpointerup = null;
                    box.onpointercancel = null;
                    box.style.cursor = 'grab';
                    _isDraggingLayer = false;
                    _isHoveringLayer = false;
                    const fl = parseFloat(box.style.left) || 0;
                    const ft = parseFloat(box.style.top) || 0;
                    layer.x = fl / vr.width;
                    layer.y = ft / vr.height;
                    sendPos(layer.x, layer.y);
                };
                box.onpointerup = finishBoxDrag;
                box.onpointercancel = finishBoxDrag;
            };

            // Универсальный 8-сторонний ресайз (верх, низ, лево, право + все 4 угла)
            const attachResizeHandle = function (el, dir) {
                el.dataset.resizeDir = dir;
                el.onpointerdown = function (e) {
                    e.preventDefault();
                    e.stopPropagation();
                    _isDraggingLayer = true;
                    try { el.setPointerCapture(e.pointerId); } catch (_) {}
                    box.style.border = '2px solid #10b981';

                    const startX = e.clientX;
                    const startY = e.clientY;
                    const initL = parseFloat(box.style.left) || 0;
                    const initT = parseFloat(box.style.top) || 0;
                    const initW = parseFloat(box.style.width) || lw;
                    const initH = parseFloat(box.style.height) || lh;
                    const minW = Math.max(40, vr.width * 0.06);
                    const minH = Math.max(40, vr.height * 0.06);
                    let lastSend = 0;

                    const sendRect = function (l, t, w, h) {
                        fetch('/api/extra_cameras/update?id=' + encodeURIComponent(layer.id) +
                              '&x=' + (l / vr.width).toFixed(4) +
                              '&y=' + (t / vr.height).toFixed(4) +
                              '&w=' + (w / vr.width).toFixed(4) +
                              '&h=' + (h / vr.height).toFixed(4), { method: 'POST' });
                    };

                    el.onpointermove = function (ev) {
                        const dx = ev.clientX - startX;
                        const dy = ev.clientY - startY;
                        let nl = initL, nt = initT, nw = initW, nh = initH;

                        if (dir.indexOf('e') !== -1) {
                            nw = Math.max(minW, Math.min(vr.width - initL, initW + dx));
                        }
                        if (dir.indexOf('s') !== -1) {
                            nh = Math.max(minH, Math.min(vr.height - initT, initH + dy));
                        }
                        if (dir.indexOf('w') !== -1) {
                            const maxDx = initW - minW;
                            const clampedDx = Math.max(-initL, Math.min(maxDx, dx));
                            nl = initL + clampedDx;
                            nw = initW - clampedDx;
                        }
                        if (dir.indexOf('n') !== -1) {
                            const maxDy = initH - minH;
                            const clampedDy = Math.max(-initT, Math.min(maxDy, dy));
                            nt = initT + clampedDy;
                            nh = initH - clampedDy;
                        }

                        box.style.left = nl + 'px';
                        box.style.top = nt + 'px';
                        box.style.width = nw + 'px';
                        box.style.height = nh + 'px';
                        tag.textContent = '✥ ' + Math.round((nw / vr.width) * 100) + '% × ' + Math.round((nh / vr.height) * 100) + '%';

                        const now = Date.now();
                        if (now - lastSend >= 40) {
                            lastSend = now;
                            sendRect(nl, nt, nw, nh);
                        }
                    };

                    const finishHandleResize = function (ev) {
                        try { el.releasePointerCapture(ev.pointerId); } catch (_) {}
                        el.onpointermove = null;
                        el.onpointerup = null;
                        el.onpointercancel = null;
                        _isDraggingLayer = false;
                        _isHoveringLayer = false;
                        const fl = parseFloat(box.style.left) || 0;
                        const ft = parseFloat(box.style.top) || 0;
                        const fw = parseFloat(box.style.width) || lw;
                        const fh = parseFloat(box.style.height) || lh;
                        layer.x = fl / vr.width;
                        layer.y = ft / vr.height;
                        layer.w = fw / vr.width;
                        layer.h = fh / vr.height;
                        sendRect(fl, ft, fw, fh);
                    };
                    el.onpointerup = finishHandleResize;
                    el.onpointercancel = finishHandleResize;
                };
            };

            // 4 стороны (верх, низ, лево, право) + 3 доп. угла + правый нижний уголок
            const edgeSpecs = [
                { dir: 'n',  css: 'position:absolute;top:-4px;left:12px;right:12px;height:8px;cursor:ns-resize;' },
                { dir: 's',  css: 'position:absolute;bottom:-4px;left:12px;right:20px;height:8px;cursor:ns-resize;' },
                { dir: 'w',  css: 'position:absolute;left:-4px;top:12px;bottom:12px;width:8px;cursor:ew-resize;' },
                { dir: 'e',  css: 'position:absolute;right:-4px;top:12px;bottom:20px;width:8px;cursor:ew-resize;' },
                { dir: 'nw', css: 'position:absolute;left:-4px;top:-4px;width:12px;height:12px;cursor:nwse-resize;' },
                { dir: 'ne', css: 'position:absolute;right:-4px;top:-4px;width:12px;height:12px;cursor:nesw-resize;' },
                { dir: 'sw', css: 'position:absolute;left:-4px;bottom:-4px;width:12px;height:12px;cursor:nesw-resize;' }
            ];
            for (const spec of edgeSpecs) {
                const edgeEl = document.createElement('div');
                edgeEl.style.cssText = spec.css;
                attachResizeHandle(edgeEl, spec.dir);
                box.appendChild(edgeEl);
            }
            attachResizeHandle(handle, 'se');

            box.appendChild(tag);
            box.appendChild(handle);
            overlay.appendChild(box);
        }

        // Интерактивная рамка ВОДЯНОГО ЗНАКА (z-index: 50, поверх камер)
        if (_watermarkCache && typeof _watermarkCache.text === 'string' && _watermarkCache.text.length > 0) (function renderWatermarkBox() {
            const wm = _watermarkCache;
            let curScale = (typeof wm.scale === 'number' && wm.scale >= 0.5) ? wm.scale : 1.0;
            const wx = Math.max(0, (typeof wm.x === 'number' ? wm.x : 0.8) * vr.width);
            const wy = Math.max(0, (typeof wm.y === 'number' ? wm.y : 0.03) * vr.height);
            const ww = Math.max(36, (typeof wm.w === 'number' && wm.w > 0.005 ? wm.w : 0.14) * vr.width);
            const wh = Math.max(22, (typeof wm.h === 'number' && wm.h > 0.005 ? wm.h : 0.05) * vr.height);

            const wmBox = document.createElement('div');
            wmBox.style.cssText = 'position:absolute;z-index:50;pointer-events:auto;cursor:grab;box-sizing:border-box;border:1.5px dashed rgba(245,158,11,0.85);border-radius:4px;transition:border-color 140ms ease,box-shadow 140ms ease;user-select:none;touch-action:none;';
            wmBox.style.left = Math.min(wx, Math.max(0, vr.width - ww)) + 'px';
            wmBox.style.top = Math.min(wy, Math.max(0, vr.height - wh)) + 'px';
            wmBox.style.width = ww + 'px';
            wmBox.style.height = wh + 'px';

            const wmTag = document.createElement('div');
            const initTop = parseFloat(wmBox.style.top) || 0;
            wmTag.style.cssText = 'position:absolute;left:0;padding:2px 7px;border-radius:6px;background:rgba(217,119,6,0.92);color:#fff;font-size:10px;font-weight:600;opacity:0.95;transition:opacity 140ms ease;pointer-events:none;white-space:nowrap;display:flex;align-items:center;gap:6px;';
            wmTag.style.top = (initTop >= 28 ? -26 : (wh + 4)) + 'px';

            const wmLbl = document.createElement('span');
            wmLbl.textContent = '✥ Водяной знак' + (Math.abs(curScale - 1.0) > 0.02 ? ' · ' + Math.round(curScale * 100) + '%' : '');
            wmTag.appendChild(wmLbl);

            if (wm.custom) {
                const rstWmBtn = document.createElement('button');
                rstWmBtn.type = 'button';
                rstWmBtn.textContent = '↺ Сброс';
                rstWmBtn.title = 'Вернуть водяной знак в угол по умолчанию';
                rstWmBtn.style.cssText = 'background:rgba(0,0,0,0.45);color:#fff;border:none;border-radius:4px;padding:1px 5px;font-size:10px;cursor:pointer;pointer-events:auto;';
                rstWmBtn.onpointerdown = function (ev) { ev.stopPropagation(); };
                rstWmBtn.onclick = async function (ev) {
                    ev.stopPropagation();
                    _isHoveringLayer = false;
                    await updateOverlay({ reset_wm: true });
                };
                wmTag.appendChild(rstWmBtn);
            }

            const wmHandle = document.createElement('div');
            wmHandle.title = 'Потяните для изменения размера водяного знака';
            wmHandle.textContent = '⤡';
            wmHandle.style.cssText = 'position:absolute;right:-6px;bottom:-6px;width:18px;height:18px;border-radius:5px;background:rgba(217,119,6,0.95);color:#fff;font-size:11px;line-height:18px;text-align:center;border:1.5px solid #fff;cursor:nwse-resize;opacity:0.95;transition:transform 120ms ease;box-shadow:0 1px 4px rgba(0,0,0,0.6);z-index:2;';

            wmBox.onmouseenter = function () {
                _isHoveringLayer = true;
                wmBox.style.border = '2px solid #f59e0b';
                wmBox.style.boxShadow = '0 0 0 1px rgba(245,158,11,0.35)';
                wmTag.style.opacity = '1';
                wmHandle.style.transform = 'scale(1.1)';
            };
            wmBox.onmouseleave = function () {
                if (!_isDraggingLayer) {
                    _isHoveringLayer = false;
                    wmBox.style.border = '1.5px dashed rgba(245,158,11,0.85)';
                    wmBox.style.boxShadow = 'none';
                    wmTag.style.opacity = '0.95';
                    wmHandle.style.transform = 'scale(1)';
                }
            };

            const sendWmTransform = function (l, t, scale, commit) {
                const q = [
                    'wm_x=' + Math.max(0, l / vr.width).toFixed(4),
                    'wm_y=' + Math.max(0, t / vr.height).toFixed(4),
                    'wm_scale=' + Math.max(0.5, Math.min(3.0, scale)).toFixed(4),
                    'commit=' + (commit ? '1' : '0')
                ];
                return fetch('/api/overlay?' + q.join('&'), { method: 'POST' })
                    .then(function (r) { return r.json(); })
                    .then(function (d) {
                        if (commit && d && d.watermark) {
                            _watermarkCache = d.watermark;
                            syncInteractivePreviewOverlay();
                        }
                    })
                    .catch(function () {});
            };

            wmBox.onpointerdown = function (e) {
                if (e.target === wmHandle || (e.target && e.target.tagName === 'BUTTON')) return;
                e.stopPropagation();
                e.preventDefault();
                _isDraggingLayer = true;
                wmBox.style.cursor = 'grabbing';
                try { wmBox.setPointerCapture(e.pointerId); } catch (_) {}

                const startX = e.clientX;
                const startY = e.clientY;
                const initL = parseFloat(wmBox.style.left) || 0;
                const initT = parseFloat(wmBox.style.top) || 0;
                const curW = parseFloat(wmBox.style.width) || ww;
                const curH = parseFloat(wmBox.style.height) || wh;
                let lastSend = 0;

                wmBox.onpointermove = function (ev) {
                    const nl = Math.max(0, Math.min(vr.width - curW, initL + (ev.clientX - startX)));
                    const nt = Math.max(0, Math.min(vr.height - curH, initT + (ev.clientY - startY)));
                    wmBox.style.left = nl + 'px';
                    wmBox.style.top = nt + 'px';
                    wmTag.style.top = (nt >= 28 ? -26 : (curH + 4)) + 'px';
                    const now = Date.now();
                    if (now - lastSend >= 40) {
                        lastSend = now;
                        sendWmTransform(nl, nt, curScale, false);
                    }
                };
                const finishWmDrag = function (ev) {
                    try { wmBox.releasePointerCapture(ev.pointerId); } catch (_) {}
                    wmBox.onpointermove = null;
                    wmBox.onpointerup = null;
                    wmBox.onpointercancel = null;
                    wmBox.style.cursor = 'grab';
                    _isDraggingLayer = false;
                    _isHoveringLayer = false;
                    const fl = parseFloat(wmBox.style.left) || 0;
                    const ft = parseFloat(wmBox.style.top) || 0;
                    _watermarkCache = Object.assign({}, wm, {
                        custom: true,
                        x: fl / vr.width,
                        y: ft / vr.height,
                        scale: curScale
                    });
                    sendWmTransform(fl, ft, curScale, true);
                };
                wmBox.onpointerup = finishWmDrag;
                wmBox.onpointercancel = finishWmDrag;
            };

            wmHandle.onpointerdown = function (e) {
                e.stopPropagation();
                e.preventDefault();
                _isDraggingLayer = true;
                try { wmHandle.setPointerCapture(e.pointerId); } catch (_) {}

                const startX = e.clientX;
                const startY = e.clientY;
                const initL = parseFloat(wmBox.style.left) || 0;
                const initT = parseFloat(wmBox.style.top) || 0;
                const initW = parseFloat(wmBox.style.width) || ww;
                const initH = parseFloat(wmBox.style.height) || wh;
                const initScale = curScale;
                const denom = (initW * initW + initH * initH) || 1;
                let nextScale = initScale;
                let lastSend = 0;

                wmHandle.onpointermove = function (ev) {
                    const dx = ev.clientX - startX;
                    const dy = ev.clientY - startY;
                    const proj = ((initW + dx) * initW + (initH + dy) * initH) / denom;
                    nextScale = Math.max(0.5, Math.min(3.0, initScale * proj));
                    const ratio = nextScale / initScale;
                    const nw = Math.max(24, Math.min(vr.width - initL, initW * ratio));
                    const nh = Math.max(16, Math.min(vr.height - initT, initH * ratio));
                    wmBox.style.width = nw + 'px';
                    wmBox.style.height = nh + 'px';
                    wmTag.style.top = (initT >= 28 ? -26 : (nh + 4)) + 'px';
                    wmLbl.textContent = '✥ Водяной знак · ' + Math.round(nextScale * 100) + '%';
                    const now = Date.now();
                    if (now - lastSend >= 50) {
                        lastSend = now;
                        sendWmTransform(initL, initT, nextScale, false);
                    }
                };
                const finishWmResize = function (ev) {
                    try { wmHandle.releasePointerCapture(ev.pointerId); } catch (_) {}
                    wmHandle.onpointermove = null;
                    wmHandle.onpointerup = null;
                    wmHandle.onpointercancel = null;
                    _isDraggingLayer = false;
                    _isHoveringLayer = false;
                    curScale = nextScale;
                    _watermarkCache = Object.assign({}, wm, {
                        custom: true,
                        x: initL / vr.width,
                        y: initT / vr.height,
                        scale: nextScale
                    });
                    sendWmTransform(initL, initT, nextScale, true);
                };
                wmHandle.onpointerup = finishWmResize;
                wmHandle.onpointercancel = finishWmResize;
            };

            wmBox.appendChild(wmTag);
            wmBox.appendChild(wmHandle);
            overlay.appendChild(wmBox);
        })();
    }

    async function refreshExtraCameras(containerEl, isAqua) {
        try {
            const res = await fetch('/api/extra_cameras');
            const data = await res.json();
            if (data && Array.isArray(data.layers)) {
                if (containerEl) renderExtraCameraLayers(containerEl, data.layers, isAqua);
                syncInteractivePreviewOverlay(data.layers, data.main_transform, data.primary_streaming, data.watermark);
            }
        } catch (_) {}
    }

    async function addExtraCameraFromUi(selectEl, containerEl, isAqua) {
        if (!selectEl || !selectEl.value) {
            await loadExtraCameraSources(selectEl);
            return;
        }
        const raw = selectEl.value;
        const sep = raw.indexOf('|');
        if (sep <= 0) return;
        const sourceType = raw.slice(0, sep);
        const sourceId = raw.slice(sep + 1);
        const selOpt = selectEl.options[selectEl.selectedIndex];
        const name = (selOpt && selOpt.dataset && selOpt.dataset.name) ? selOpt.dataset.name : sourceId;
        try {
            const res = await fetch('/api/extra_cameras/add', {
                method: 'POST',
                headers: { 'Content-Type': 'application/json' },
                body: JSON.stringify({ source_type: sourceType, source_id: sourceId, name: name })
            });
            const data = await res.json();
            if (data && data.status === 'error' && data.message) {
                if (typeof showToast === 'function') showToast(data.message, 'error');
                return;
            }
            if (data && Array.isArray(data.layers)) {
                renderExtraCameraLayers(containerEl, data.layers, isAqua);
                syncInteractivePreviewOverlay(data.layers);
                setTimeout(function () { refreshExtraCameras(containerEl, isAqua); }, 1800);
            }
        } catch (_) {}
    }

    async function addExtraPhoneByIp(inputEl, containerEl, isAqua) {
        if (!inputEl) return;
        const ip = (inputEl.value || '').trim();
        if (!ip) return;
        try {
            const res = await fetch('/api/extra_cameras/add', {
                method: 'POST',
                headers: { 'Content-Type': 'application/json' },
                body: JSON.stringify({ source_type: 'phone', source_id: ip, name: 'Телефон ' + ip })
            });
            const data = await res.json();
            if (data && data.status === 'error' && data.message) {
                if (typeof showToast === 'function') showToast(data.message, 'error');
                return;
            }
            if (data && data.status === 'ok' && Array.isArray(data.layers)) {
                inputEl.value = '';
                renderExtraCameraLayers(containerEl, data.layers, isAqua);
                syncInteractivePreviewOverlay(data.layers);
                setTimeout(function () { refreshExtraCameras(containerEl, isAqua); }, 1800);
            }
        } catch (_) {}
    }

    function syncStudioEffectsFromConfig(cfg) {
        if (!cfg || typeof document === 'undefined') return;
        const isAtelier = !!(document.documentElement && document.documentElement.dataset && document.documentElement.dataset.theme === 'atelier');
        const isAqua = !!document.querySelector('.aqua-btn');
        const chkBlur = document.getElementById('chkBgBlur');
        const rngBlur = document.getElementById('rngBgBlur');
        const valBlur = document.getElementById('valBgBlur');
        if (chkBlur && typeof cfg.bg_blur_enabled === 'boolean') chkBlur.checked = cfg.bg_blur_enabled;
        if (rngBlur && typeof cfg.bg_blur_strength === 'number') {
            rngBlur.value = String(cfg.bg_blur_strength);
            if (valBlur) valBlur.textContent = String(cfg.bg_blur_strength);
        }
        const btnBorder = document.getElementById('btnOverlayBorder');
        if (btnBorder && typeof cfg.overlay_border === 'boolean') {
            btnBorder.dataset.active = cfg.overlay_border ? '1' : '0';
            if (isAtelier) {
                btnBorder.classList.toggle('is-active', cfg.overlay_border);
            } else if (isAqua) {
                btnBorder.classList.toggle('aqua-btn-blue', cfg.overlay_border);
            } else {
                btnBorder.classList.toggle('bg-cyan-600', cfg.overlay_border);
                btnBorder.classList.toggle('text-white', cfg.overlay_border);
            }
        }
        const btnBrb = document.getElementById('btnOverlayBrb');
        if (btnBrb && cfg.reset_brb) {
            btnBrb.dataset.active = '0';
            if (isAtelier) {
                btnBrb.classList.remove('is-active');
            } else {
                btnBrb.classList.remove('bg-rose-600', 'text-white', 'aqua-btn-blue');
            }
        }
        const inpWm = document.getElementById('inpOverlayWatermark');
        if (inpWm && typeof cfg.overlay_watermark === 'string') {
            inpWm.value = cfg.overlay_watermark;
            if (!cfg.overlay_watermark) {
                _watermarkCache = null;
                syncInteractivePreviewOverlay();
            } else {
                _watermarkCache = {
                    text: cfg.overlay_watermark,
                    custom: !!cfg.overlay_wm_custom,
                    x: typeof cfg.overlay_wm_x === 'number' ? cfg.overlay_wm_x : (_watermarkCache ? _watermarkCache.x : 0.8),
                    y: typeof cfg.overlay_wm_y === 'number' ? cfg.overlay_wm_y : (_watermarkCache ? _watermarkCache.y : 0.03),
                    w: (_watermarkCache && _watermarkCache.w) ? _watermarkCache.w : 0.14,
                    h: (_watermarkCache && _watermarkCache.h) ? _watermarkCache.h : 0.05,
                    scale: typeof cfg.overlay_wm_scale === 'number' ? cfg.overlay_wm_scale : 1.0
                };
                fetch('/api/extra_cameras')
                    .then(function (r) { return r.json(); })
                    .then(function (d) {
                        if (d && Array.isArray(d.layers)) syncInteractivePreviewOverlay(d.layers, d.main_transform, d.primary_streaming, d.watermark);
                    })
                    .catch(function () {});
            }
            updateWatermarkToggleButtonUi(cfg.overlay_watermark);
        }
    }

    global.VcamCore = {
        BASE_URL: BASE_URL,
        postApi: postApi,
        pickTargetDevice: pickTargetDevice,
        runSmartConnect: runSmartConnect,
        isCameraUnitMatching: isCameraUnitMatching,
        filterPhysicalCameraUnits: filterPhysicalCameraUnits,
        updateWin11VcamBadge: updateWin11VcamBadge,
        applyFpsAvailability: applyFpsAvailability,
        handleSystemHotkey: handleSystemHotkey,
        isDevicePaired: isDevicePaired,
        syncPairedDevices: syncPairedDevices,
        fetchDevicesIfChanged: fetchDevicesIfChanged,
        notifyMulticamChannel: notifyMulticamChannel,
        unpairDeviceRemote: unpairDeviceRemote,
        encodeQrV6L: encodeQrV6L,
        openQrPairModal: openQrPairModal,
        closeQrPairModal: closeQrPairModal,
        updateBgBlur: updateBgBlur,
        updateOverlay: updateOverlay,
        toggleWatermarkOverlay: toggleWatermarkOverlay,
        updateWatermarkToggleButtonUi: updateWatermarkToggleButtonUi,
        loadPipDevices: loadPipDevices,
        updatePipMode: updatePipMode,
        loadExtraCameraSources: loadExtraCameraSources,
        renderExtraCameraLayers: renderExtraCameraLayers,
        refreshExtraCameras: refreshExtraCameras,
        addExtraCameraFromUi: addExtraCameraFromUi,
        addExtraPhoneByIp: addExtraPhoneByIp,
        toggleSceneLock: toggleSceneLock,
        syncStudioEffectsFromConfig: syncStudioEffectsFromConfig,
        syncInteractivePreviewOverlay: syncInteractivePreviewOverlay,
        safeAnime: safeAnime
    };

    if (typeof document !== 'undefined' && typeof document.addEventListener === 'function') {
        document.addEventListener('DOMContentLoaded', function () {
            updateSceneLockButtonUi();
            fetch('/api/get_config')
                .then(function (r) { return r.json(); })
                .then(function (cfg) { syncStudioEffectsFromConfig(cfg); })
                .catch(function () {});
            const sel = document.getElementById('selExtraCamSource');
            const list = document.getElementById('extraCamerasList');
            const isAqua = !!document.querySelector('.aqua-btn');
            if (sel) loadExtraCameraSources(sel);
            if (list) refreshExtraCameras(list, isAqua);
            window.addEventListener('resize', function () { syncInteractivePreviewOverlay(); });
            const vid = document.getElementById('videoStream');
            if (vid) {
                vid.addEventListener('load', function () { syncInteractivePreviewOverlay(); });
                if (typeof ResizeObserver !== 'undefined') {
                    new ResizeObserver(function () { syncInteractivePreviewOverlay(); }).observe(vid);
                }
            }
            if (!_overlayPollTimer) {
                _overlayPollTimer = setInterval(function () {
                    if (!_isDraggingLayer && !_isHoveringLayer) {
                        fetch('/api/extra_cameras')
                            .then(function (r) { return r.json(); })
                            .then(function (d) { if (d && Array.isArray(d.layers)) syncInteractivePreviewOverlay(d.layers, d.main_transform, d.primary_streaming, d.watermark); })
                            .catch(function () {});
                    }
                }, 1500);
            }
        });
    }
})(window);
