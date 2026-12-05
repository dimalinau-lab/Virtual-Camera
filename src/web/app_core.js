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
            if ((!state.availableDevices || state.availableDevices.length === 0) && opts && opts.refreshDevices) {
                await opts.refreshDevices();
                state = opts.getState();
            }
            if (opts && opts.syncPairedDevices) {
                await opts.syncPairedDevices();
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
            el.innerText = dict.win11VcamActive || 'Win11 FrameServer + DirectShow активны';
            el.dataset.state = 'active';
        } else {
            el.innerText = dict.win11VcamFallback || (supported ? 'DirectShow (Win11 Standby)' : 'DirectShow (Win10 Fallback)');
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
        safeAnime: safeAnime
    };
})(window);
