# Release v3.3.0 — Technical Changelog

**Release Date:** 2026-12-08  
**Build Profile:** Release (MSVC x64 / C++20, Static CRT `/MT` for `VirtualCam.dll`)  
**Target Platforms:** Windows 10/11 x64 (DirectShow & Media Foundation `MFCreateVirtualCamera`) | Android 8.0+ ARM64/Universal (`Camera2` / OpenGL ES)

---

## Critical Bug Fixes & Regressions Resolved

### 1. [Native/Win11-MF] Windows 11 `MFCreateVirtualCamera` activation failure in New Teams & UWP/MSIX clients
- **Symptom:** `VirtualCam Win11 Camera` failed to appear or reported *"Camera in use / Failed to start video"* in New Microsoft Teams (MSIX), Windows Camera, and browsers on Windows 11.
- **Root Cause:** `VirtualCamClassFactory::CreateInstance` in `src/dllmain.cpp` instantiated `VirtualCamMediaSource` only when `riid == IID_IMFMediaSource`, returning `DShowCaptureFilter` (`E_NOINTERFACE`) when Windows FrameServer queried `IMFActivate` or `IMFMediaSourceEx`. `VirtualCamMediaSource` and `VirtualCamMediaStream` also lacked `ChainInterfaces<...>` for base COM interfaces, `IMFMediaSourceEx`, `IMFGetService`, `IKsControl`, `IMFMediaStream2`, and required FrameServer stream attributes (`MF_DEVICESTREAM_FRAMESERVER_SHARED`, `MF_DEVICESTREAM_STREAM_CATEGORY`).
- **Architectural Fix:**
  - Dedicated `CLSID_Win11MFVirtualCam` (`{B4C9E2A1-7D3F-4E8A-9C1B-5F2A8D6E4C31}`) in `src/mf_shared_mem.hpp` and `src/win11_vcam.hpp`, paired with `VirtualCamMFClassFactory` in `src/dllmain.cpp`.
  - Implemented `VirtualCamMFActivate`, `VirtualCamMediaSource` (`IMFMediaSourceEx`, `IMFGetService`, `IKsControl`), and `VirtualCamMediaStream` (`IMFMediaStream2`, `IKsControl`) with WRL `ChainInterfaces` in `src/virtual_camera.hpp` and `src/virtual_camera.cpp`.
  - `VirtualCamMediaSource::Start` now applies client-selected stream media types, `RequestSample` scales mismatched resolutions via `ScaleNV12()` with monotonic `MFGetSystemTime()`, and `DllRegisterServer` grants `LocalService` (`S-1-5-19`) and `ALL APPLICATION PACKAGES` (`S-1-15-2-1`) read/execute ACLs on `VirtualCam.dll`.
- **Verification:** `VirtualCamUnitTests` loads `bin\VirtualCam.dll` via `LoadLibraryW` + `DllGetClassObject`, verifies `IMFActivate` -> `IMFMediaSourceEx` -> `IMFMediaStream2` -> `IKsControl`/`IMFGetService` attributes, and delivers `640x360` NV12 `IMFSample` buffers.

### 2. [Native/DirectShow] "Camera Busy" deadlock on Stop/Resolution Switch & Missing Stream in Google Meet / Teams
- **Symptom:** Switching resolution or closing/reopening the camera tab in Google Meet or Teams caused Chromium `VideoCaptureService` to hang on `Stop()` (`NotReadableError` / *"Camera is in use"*) or render a black/empty stream.
- **Root Cause:** `DShowPin::StopStreaming()` called `Decommit()` without `BeginFlush()`/`EndFlush()` on downstream `IPin`, deadlocking threads blocked inside `IMemInputPin::Receive()`. `DShowCaptureFilter::Pause()` started streaming (`State_Paused` pushing frames) and returned `S_OK` instead of `VFW_S_CANT_CUE`. `DShowPin::Connect()` omitted `QueryAccept()` checks, failed on partial `AM_MEDIA_TYPE` (`subtype == GUID_NULL`), hardcoded `cbAlign = 16`, lacked `YUY2`/`RGB32` and `VIDEOINFOHEADER2`, blocked `SetFormat()` on connected-stopped pins, and used `hdr->width` instead of `max(width, height)` for capability ceilings in portrait mode.
- **Architectural Fix:**
  - Added `BeginFlush()` before `Decommit()`/`join()` and `EndFlush()` after `join()` in `DShowPin::StopStreaming()`, stopped streaming in `Pause()` (`VFW_S_CANT_CUE` from `GetState()`), and fixed `Receive()` non-`S_OK` loop exit without double-`Release()`.
  - Added `MEDIASUBTYPE_YUY2`, `MEDIASUBTYPE_RGB32`, `FORMAT_VideoInfo2` (`VIDEOINFOHEADER2`), partial media-type negotiation, `cbAlign = 1` with `CLSID_MemoryAllocator` fallback, connected-stopped `SetFormat()` with allocator buffer resize, portrait long-edge ceiling, snapshot bounds in `DShowEnumMediaTypes`, and automatic stale Shared Memory reopen (> 3 s `writerTick`).
- **Verification:** Verified with mock downstream `IPin`/`IMemInputPin`/`IMemAllocator` blocking inside `Receive()` until `BeginFlush()`, plus `VIDEOINFOHEADER2`, partial `GUID_NULL` subtype, connected-stopped `SetFormat` (`I420` -> `YUY2`), and `720x1280` portrait capability ceiling assertions in `tests/unit_tests.cpp`.

### 3. [Build/Packaging] Clean-machine `regsvr32` silent failure & installer sequencing race
- **Symptom:** On clean Windows systems without pre-installed VC++ 2015–2022 Redistributable, `VirtualCam.dll` failed to register silently during setup (`regsvr32 /s`).
- **Root Cause:** `NativeMFVirtualCam` (`VirtualCam.dll`) linked dynamic CRT/OpenMP (`MSVCP140.dll`, `VCRUNTIME140.dll`, `VCRUNTIME140_1.dll`) and `installer.iss` launched `VC_redist.x64.exe` without `waituntilterminated` before `regsvr32.exe`.
- **Architectural Fix:** Switched `NativeMFVirtualCam` in `CMakeLists.txt` to static CRT (`MultiThreaded` / `/MT`), scoped `/openmp` strictly to `VirtualCamNative`, added `waituntilterminated` to `VC_redist.x64.exe` and `runasoriginaluser` to post-install launch in `installer.iss`, and waited for elevated `--register` completion in `src/main.cpp` before starting `Win11VirtualCamManager`.
- **Verification:** PE import inspection on `bin\VirtualCam.dll` confirms only `ADVAPI32.dll`, `GDI32.dll`, `KERNEL32.dll`, `MFPlat.DLL`, `ole32.dll`, and `USER32.dll` (zero `MSVCP140`/`VCRUNTIME140`/`VCOMP140` imports).

### 4. [Native/IPC] Shared Memory cross-integrity access & multi-process driver diagnostics
- **Symptom:** Sandboxed/Low-IL browser capture services or elevated/non-elevated process mismatches failed to open `Local\MFVirtualCam_SharedMemory` or `Local\MFVirtualCam_FrameEvent` without diagnostic trace.
- **Root Cause:** Shared memory DACL lacked Low Integrity mandatory label (`S:(ML;;NW;;;LW)`) and `AU` read/write grant, and `VirtualCam.dll` had no cross-process log sink.
- **Architectural Fix:** Upgraded SDDL in `src/mf_vcam_writer.hpp` with `S:(ML;;NW;;;LW)` + DACL-only fallback, added session-namespace fallback (`Session\1..16\...`) in `src/virtual_camera.cpp`, and added exception-free append-only lifecycle logging to `%ProgramData%\VirtualCamNative\logs\vcam_driver.log` (`src/vcam_driver_log.hpp`, 1 MiB rotation).

---

## Architecture, Security & GPU Features

- **[Native/Crypto & Android/Crypto]** End-to-end optional AES-256-GCM stream payload encryption (`StreamCrypto` in `src/stream_crypto.hpp` using Windows CNG AES-NI and `StreamCrypto.kt` using `AES/GCM/NoPadding`) keyed from the pairing token (`SHA-256("vcam-aes256gcm-v1:" + token)`) with `MC_FLAG_ENCRYPTED` (`0x04`) and 16-byte `McPacketHeader` AAD authentication.
- **[Native/GPU-Optics]** Hardware D3D11 background blur (`GpuBackgroundBlur` in `src/gpu_bg_blur.hpp`) and multi-camera PiP / transform / watermark / BRB compositor (`FrameOverlayPipCompositor` in `src/frame_overlay_pip.hpp`, `ExtraCameraManager` in `src/secondary_cam_capture.hpp`).
- **[Android/Pairing & PC/WebUI]** Instant QR pairing (`vcam://pair?...`, `QrPairingHelper.kt`, `/api/qr_pair_info`) with LAN UDP acknowledgment, `ControlServer.kt` pairing rate-limiting, and synchronized UI controls (`index2.html`, `index3.html`, `app_core.js`).

---

## Binary Artifacts & Verification Hashes

Full release checksums for all packaged installers, hot-swap ZIPs, standalone binaries, and APK are published in `SHA256SUMS.txt`.

| Artifact Name | Platform / Arch | Size | SHA-256 Checksum |
| :--- | :--- | :--- | :--- |
| `VirtualCam.exe` | Windows 10/11 x64 | 1,393,664 B | `fd1d0138972faa8ba23d3f75de40025dea69642296c538de0ea81fef33f1d49a` |
| `VirtualCamNative.exe` | Windows 10/11 x64 (compat) | 1,393,664 B | `fd1d0138972faa8ba23d3f75de40025dea69642296c538de0ea81fef33f1d49a` |
| `VirtualCam.dll` | DirectShow / MF x64 (Static CRT) | 274,944 B | `0bf3095fa9ca5de42069f6a55024d383c5a2d787f9223dc87119484fc9a535a8` |
| `VirtualCam_Setup_v3.3.0.exe` | Windows x64 Inno Setup | 64,545,906 B | `3a511beb368c7ef95ed7029cfe192aaae532b5efd8deae9a83964f929b9d40e1` |
| `VirtualCamNative_Setup_v3.3.0.exe` | Windows x64 Inno Setup (compat) | 64,545,906 B | `3a511beb368c7ef95ed7029cfe192aaae532b5efd8deae9a83964f929b9d40e1` |
| `VirtualCam_Update.zip` | Windows x64 Hot-Swap ZIP | 56,732,545 B | `34426d0c393f41e431ec4e70f37464894e9f8deb8828f66dcecef692cbaeb863` |
| `VirtualCam-v3.3.0.zip` | Windows x64 Portable ZIP | 56,732,545 B | `34426d0c393f41e431ec4e70f37464894e9f8deb8828f66dcecef692cbaeb863` |
| `VirtualCamNative_Update.zip` | Windows x64 Hot-Swap ZIP (compat) | 56,732,545 B | `34426d0c393f41e431ec4e70f37464894e9f8deb8828f66dcecef692cbaeb863` |
| `VirtualCam-v3.3.0.apk` | Android 8.0+ | 6,056,523 B | `91bb210822ac6514e3d4dca93d6a75bbac7fb5d8b9096b45242425d34e693325` |
