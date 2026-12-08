#pragma once

#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <cstdint>
#include <string>
#include <mutex>
#include <atomic>

using Microsoft::WRL::ComPtr;

struct D3D11ShaderParams {
    float brightness;        // -1.0 .. 1.0 (из -100..100)
    float contrast;          // 0.5 .. 2.0  (из 50..200)
    float saturation;        // 0.0 .. 2.0  (из 0..200)
    float colorTemp;         // -0.5 .. 0.5 (из -50..50)

    int   lutPreset;         // 0..5
    float zoom;              // 1.0 .. 3.0
    float panX;              // -0.5 .. 0.5
    float panY;              // -0.5 .. 0.5

    int   trollPixelate;     // >1
    int   trollOverexposure; // 0 или 1
    int   trollBitcrush;     // 0 или 1
    int   trollGlitch;       // 0 или 1

    float timeSeconds;
    float canvasWidth;
    float canvasHeight;
    float isPortrait;

    // Portrait rotation & Aspect Ratio helpers
    int   portraitMirror;    // 0 или 1 (g_mirrorEnabled)
    int   portraitFlip180;   // 0 или 1 (g_flip180)
    int   portraitIsFront;   // 0 или 1 (g_isFrontCamera)
    int   aspectRatioMode;   // 0: 9:16 (Phone Portrait), 1: 4:3 (Classic), 2: 16:9 (Wide)

    int   streamOrientation;   // 0, 90, 180, 270 (MagerCam protocol)
    float animAngleRad;        // Плавный угол поворота в радианах (Emil Kowalski Physics, 180 ms)
    float animBlend;           // 0.0 (16:9 Landscape) -> 1.0 (9:16 Portrait Pillarbox)
    float animAspectHalfWidth; // Плавная полуширина кадра (0.1582..0.5)
};

class D3D11OpticsPipeline {
public:
    static D3D11OpticsPipeline& instance();

    D3D11OpticsPipeline();
    ~D3D11OpticsPipeline();

    bool init(int width = 1280, int height = 720);
    bool resize(int width, int height);
    void cleanup();
    bool isReady() const { return m_initialized.load(std::memory_order_acquire); }

    // Аппаратная обработка Studio Optics и Troll FX на GPU:
    // Принимает входной BGRA кадр и параметры, возвращает обработанный BGRA
    bool processBgra(const uint32_t* srcBgra, uint32_t* dstBgra, const D3D11ShaderParams& params);

    // Аппаратная обработка + прямое GPU-преобразование в NV12 без CPU нагрузки.
    // Использует double-buffered staging для устранения GPU stall.
    bool processToNv12(const uint32_t* srcBgra, uint8_t* dstNv12, const D3D11ShaderParams& params);

    // Прямой ультра-быстрый конвейер NV12 -> D3D11 (Y: R8, UV: R8G8) -> Studio Optics -> VCam NV12 (< 1 мс!)
    // Полностью устраняет sws_scale, конверсию в BGRA и CPU overhead.
    // Поддерживает как независимые плоскости Y/UV со своими strides (из AVFrame/D3D11VA), так и непрерывный буфер.
    bool processNv12ToNv12(const uint8_t* srcY, int strideY, const uint8_t* srcUV, int strideUV, int inW, int inH, uint8_t* dstNv12, const D3D11ShaderParams& params);
    bool processNv12ToNv12(const uint8_t* srcNv12, int inW, int inH, uint8_t* dstNv12, const D3D11ShaderParams& params);

    // Истинный Zero-Copy GPU конвейер: D3D11VA декодерная текстура (VRAM) -> Studio Optics -> VCam NV12
    // Без единого скачивания исходного 4K кадра на CPU!
    bool processD3D11TextureToNv12(ID3D11Texture2D* srcTex, UINT srcSubresource, int inW, int inH, uint8_t* dstNv12, const D3D11ShaderParams& params);

    // Zero-Copy GPU конвейер с опциональной генерацией промежуточного кадра (Motion-Compensated 30->60 FPS)
    bool processD3D11TextureToNv12WithSynth(
        ID3D11Texture2D* srcTex,
        UINT srcSubresource,
        int inW, int inH,
        uint8_t* dstCurrNv12,
        uint8_t* dstInterpNv12,
        bool synthesizeInterp,
        bool* outDidSynth,
        const D3D11ShaderParams& params
    );

    bool processNv12ToNv12WithSynth(
        const uint8_t* srcY, int strideY,
        const uint8_t* srcUV, int strideUV,
        int inW, int inH,
        uint8_t* dstCurrNv12,
        uint8_t* dstInterpNv12,
        bool synthesizeInterp,
        bool* outDidSynth,
        const D3D11ShaderParams& params
    );

    void resetMotionHistory();

    ID3D11Device* getDevice() const { return m_device.Get(); }
    ID3D11DeviceContext* getContext() const { return m_context.Get(); }
    std::recursive_mutex& getDeviceMutex() { return m_deviceMutex; }

    // Количество кадров, пропущенных из-за того, что staging ещё занят GPU (диагностика).
    int getStallSkipCount() const { return m_stallSkipCount; }
    void resetStallSkipCount() { m_stallSkipCount = 0; }

    // Разделяемый хэндл DXGI для Zero-Copy драйвера
    HANDLE getSharedHandle() const { return m_sharedHandle; }

private:
    bool compileShaders();
    bool createResources();
    void releaseSizeDependentResources();
    bool ensureNv12InputResources(int inW, int inH);
    bool ensureGpuNv12InputResources(int inW, int inH);
    bool runNv12PassesAndReadback(
        ID3D11ShaderResourceView* ySrv,
        ID3D11ShaderResourceView* uvSrv,
        uint8_t* dstCurrNv12,
        uint8_t* dstInterpNv12,
        bool synthesizeInterp,
        bool* outDidSynth,
        const D3D11ShaderParams& params
    );
    void renderProcessedToNv12Targets(ID3D11ShaderResourceView* processedSrv, ID3D11Texture2D* yStaging, ID3D11Texture2D* uvStaging);
    bool readbackNv12Staging(ID3D11Texture2D* yStaging, ID3D11Texture2D* uvStaging, UINT yMapFlags, UINT uvMapFlags, uint8_t* dstNv12);

    std::atomic<bool> m_initialized{ false };
    int m_width = 1280;
    int m_height = 720;

    std::recursive_mutex            m_deviceMutex;
    ComPtr<ID3D11Device>            m_device;
    ComPtr<ID3D11DeviceContext>     m_context;

    // Входная динамическая текстура (BGRA)
    ComPtr<ID3D11Texture2D>          m_inputTex;
    ComPtr<ID3D11ShaderResourceView> m_inputSRV;

    // Входные динамические текстуры прямого NV12 (Y: R8_UNORM, UV: R8G8_UNORM)
    ComPtr<ID3D11Texture2D>          m_inputYTex;
    ComPtr<ID3D11ShaderResourceView> m_inputYSRV;
    ComPtr<ID3D11Texture2D>          m_inputUVTex;
    ComPtr<ID3D11ShaderResourceView> m_inputUVSRV;
    int                              m_inputTexW = 0;
    int                              m_inputTexH = 0;

    // GPU-GPU входная текстура прямого NV12 для Zero-Copy из D3D11VA декодера
    ComPtr<ID3D11Texture2D>          m_gpuInputNv12Tex;
    ComPtr<ID3D11ShaderResourceView> m_gpuInputYSRV;
    ComPtr<ID3D11ShaderResourceView> m_gpuInputUVSRV;
    int                              m_gpuInputTexW = 0;
    int                              m_gpuInputTexH = 0;

    // Промежуточная текстура рендера Studio Optics (BGRA)
    ComPtr<ID3D11Texture2D>          m_processedTex;
    ComPtr<ID3D11RenderTargetView>   m_processedRTV;
    ComPtr<ID3D11ShaderResourceView> m_processedSRV;
    HANDLE                          m_sharedHandle = nullptr;

    // Staging текстура для быстрого чтения BGRA обратно на CPU
    ComPtr<ID3D11Texture2D>          m_stagingBgraTex;

    // Текстуры для GPU NV12 конвертации (Y и UV плоскости)
    ComPtr<ID3D11Texture2D>          m_nv12YTex;
    ComPtr<ID3D11RenderTargetView>   m_nv12YRTV;
    // Triple-buffered staging (3 текстуры) для 100% устранения GPU→CPU stall
    ComPtr<ID3D11Texture2D>          m_nv12YStagingTex[3];

    ComPtr<ID3D11Texture2D>          m_nv12UVTex;
    ComPtr<ID3D11RenderTargetView>   m_nv12UVRTV;
    ComPtr<ID3D11Texture2D>          m_nv12UVStagingTex[3];

    int                              m_stagingFrameIndex = 0;  // Текущий write-индекс staging ring
    int                              m_stallSkipCount    = 0;  // Счётчик DO_NOT_WAIT пропусков

    // Ресурсы Motion-Compensated Frame Synthesis (30->60 FPS на GPU)
    bool                             m_hasPrevProcessed = false;
    int                              m_mvWidth = 160;
    int                              m_mvHeight = 90;
    ComPtr<ID3D11Texture2D>          m_prevProcessedTex;
    ComPtr<ID3D11ShaderResourceView> m_prevProcessedSRV;
    ComPtr<ID3D11Texture2D>          m_motionVecTex;
    ComPtr<ID3D11RenderTargetView>   m_motionVecRTV;
    ComPtr<ID3D11ShaderResourceView> m_motionVecSRV;
    ComPtr<ID3D11Texture2D>          m_motionSmoothTex;
    ComPtr<ID3D11RenderTargetView>   m_motionSmoothRTV;
    ComPtr<ID3D11ShaderResourceView> m_motionSmoothSRV;
    ComPtr<ID3D11Texture2D>          m_interpProcessedTex;
    ComPtr<ID3D11RenderTargetView>   m_interpProcessedRTV;
    ComPtr<ID3D11ShaderResourceView> m_interpProcessedSRV;
    ComPtr<ID3D11Texture2D>          m_interpYStagingTex;
    ComPtr<ID3D11Texture2D>          m_interpUVStagingTex;

    // Константный буфер параметров шейдера
    ComPtr<ID3D11Buffer>            m_constantBuffer;

    // Шейдеры
    ComPtr<ID3D11VertexShader>      m_vertexShader;
    ComPtr<ID3D11PixelShader>       m_opticsPixelShader;
    ComPtr<ID3D11PixelShader>       m_opticsNv12PixelShader;
    ComPtr<ID3D11PixelShader>       m_nv12YPixelShader;
    ComPtr<ID3D11PixelShader>       m_nv12UVPixelShader;
    ComPtr<ID3D11PixelShader>       m_motionVecPixelShader;
    ComPtr<ID3D11PixelShader>       m_motionSmoothPixelShader;
    ComPtr<ID3D11PixelShader>       m_motionWarpBlendPixelShader;

    // Сэмплеры
    ComPtr<ID3D11SamplerState>      m_linearSampler;
    ComPtr<ID3D11SamplerState>      m_pointSampler;

    // Растеризатор
    ComPtr<ID3D11RasterizerState>   m_rasterizerState;
};
