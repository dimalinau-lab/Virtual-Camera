cmake_minimum_required(VERSION 3.20)
project(VirtualCamNative C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

option(VCAM_DRIVER_ONLY "Build only the COM virtual camera driver DLL (for x86 build)" OFF)

add_compile_definitions(WIN32_LEAN_AND_MEAN CPPHTTPLIB_NO_OPENSSL)

if (MSVC)
    add_compile_options(/utf-8)
endif()

# Папка вывода по умолчанию
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/bin")
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_CURRENT_SOURCE_DIR}/bin")
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_CURRENT_SOURCE_DIR}/bin")
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/bin")
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY_RELEASE "${CMAKE_CURRENT_SOURCE_DIR}/bin")
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY_DEBUG "${CMAKE_CURRENT_SOURCE_DIR}/bin")

include_directories(${CMAKE_CURRENT_SOURCE_DIR}/src)

if(NOT VCAM_DRIVER_ONLY)
    # Поиск и подключение OpenMP
    find_package(OpenMP REQUIRED)

    if(DEFINED ENV{FFMPEG_ROOT} AND NOT DEFINED FFMPEG_ROOT)
        set(FFMPEG_ROOT "$ENV{FFMPEG_ROOT}" CACHE PATH "FFmpeg directory")
    else()
        set(FFMPEG_ROOT "D:/ffmpeg-master-latest-win64-gpl-shared" CACHE PATH "FFmpeg directory")
    endif()

    include(FetchContent)

    # 1. Microsoft Edge WebView2 SDK
    if(EXISTS "${CMAKE_BINARY_DIR}/_deps/webview2_sdk-src/build/native/include/WebView2.h")
        set(webview2_sdk_SOURCE_DIR "${CMAKE_BINARY_DIR}/_deps/webview2_sdk-src")
    else()
        FetchContent_Declare(
            webview2_sdk
            URL "https://globalcdn.nuget.org/packages/microsoft.web.webview2.1.0.2592.51.nupkg"
            DOWNLOAD_NO_EXTRACT FALSE
            TLS_VERIFY ON
            DOWNLOAD_EXTRACT_TIMESTAMP TRUE
        )
        FetchContent_MakeAvailable(webview2_sdk)
    endif()

    set(WEBVIEW2_INCLUDE_DIR "${webview2_sdk_SOURCE_DIR}/build/native/include")
    set(WEBVIEW2_LIB_PATH    "${webview2_sdk_SOURCE_DIR}/build/native/x64/WebView2Loader.dll.lib")
    set(WEBVIEW2_LOADER_DLL  "${webview2_sdk_SOURCE_DIR}/build/native/x64/WebView2Loader.dll")

    include_directories(
        ${CMAKE_CURRENT_SOURCE_DIR}/third_party/rnnoise/include
        ${CMAKE_CURRENT_SOURCE_DIR}/third_party/onnxruntime/include
        ${FFMPEG_ROOT}/include
        ${WEBVIEW2_INCLUDE_DIR}
    )

    # 0. Xiph RNNoise (BSD-3-Clause) - нейросетевое шумоподавление 48 кГц
    add_library(rnnoise STATIC
        third_party/rnnoise/src/celt_lpc.c
        third_party/rnnoise/src/denoise.c
        third_party/rnnoise/src/kiss_fft.c
        third_party/rnnoise/src/pitch.c
        third_party/rnnoise/src/rnn.c
        third_party/rnnoise/src/rnn_data.c
        third_party/rnnoise/src/rnn_reader.c
    )
    target_include_directories(rnnoise PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/third_party/rnnoise/include
        ${CMAKE_CURRENT_SOURCE_DIR}/third_party/rnnoise/src
    )
    target_compile_definitions(rnnoise PRIVATE _USE_MATH_DEFINES _CRT_SECURE_NO_WARNINGS)
    if(MSVC)
        target_compile_options(rnnoise PRIVATE /W0)
    endif()

    link_directories(
        ${CMAKE_CURRENT_SOURCE_DIR}/redist/msvc_lib
        ${FFMPEG_ROOT}/lib
    )
endif()

# 1. COM DLL драйвер виртуальной камеры и микрофона
add_library(NativeMFVirtualCam SHARED
    src/dllmain.cpp
    src/virtual_camera.cpp
    src/virtual_camera.hpp
    src/dshow_cam.hpp
    src/vcam_idle_card.hpp
    src/vcam_pixel_ops.hpp
    src/vcam_driver_log.hpp
    src/virtual_audio.hpp
    src/mf_shared_mem.hpp
)

target_link_libraries(NativeMFVirtualCam PRIVATE
    mfplat
    mfuuid
    mf
    mfcore
    ole32
    advapi32
    gdi32
    user32
    shlwapi
    strmiids
)
if(CMAKE_SIZEOF_VOID_P EQUAL 4)
    set(VCAM_DRIVER_OUTPUT_NAME "VirtualCam32")
else()
    set(VCAM_DRIVER_OUTPUT_NAME "VirtualCam")
endif()

set_target_properties(NativeMFVirtualCam PROPERTIES
    OUTPUT_NAME "${VCAM_DRIVER_OUTPUT_NAME}"
    MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
)

if(NOT VCAM_DRIVER_ONLY)
# 2. Исполняемый файл приложения (GUI + стример + локальный HTTP + аудио)
add_executable(VirtualCamNative
    src/main.cpp
    src/gui_window.hpp
    src/gui_window.cpp
    src/http_server.hpp
    src/http_server.cpp
    src/tcp_receiver.cpp
    src/tcp_receiver.hpp
    src/nvdec_decoder.cpp
    src/nvdec_decoder.hpp
    src/audio_receiver.cpp
    src/audio_receiver.hpp
    src/udp_discovery.hpp
    src/mf_vcam_writer.hpp
    src/mf_shared_mem.hpp
    src/d3d11_optics_pipeline.hpp
    src/d3d11_optics_pipeline.cpp
    src/adb_helper.hpp
    src/adb_helper.cpp
    src/driver_registrar.hpp
    src/win11_vcam.hpp
    src/update_manager.hpp
    src/update_manager.cpp
)

target_link_libraries(VirtualCamNative PRIVATE
    ${WEBVIEW2_LIB_PATH}
    avcodec
    avutil
    swscale
    ws2_32
    winmm
    advapi32
    shell32
    ole32
    oleaut32
    dwmapi
    d3d11
    dxgi
    d3dcompiler
    winhttp
    bcrypt
    iphlpapi
    rnnoise
    OpenMP::OpenMP_CXX
)

if (MSVC)
    target_compile_options(VirtualCamNative PRIVATE /openmp)
endif()

set_target_properties(VirtualCamNative PROPERTIES OUTPUT_NAME "VirtualCam")

# Автоопределение версионированных DLL FFmpeg для /DELAYLOAD (устойчиво к смене ABI)
function(vcam_find_ffmpeg_dll out_var prefix default_name)
    file(GLOB _dll_matches CONFIGURE_DEPENDS "${FFMPEG_ROOT}/bin/${prefix}-*.dll")
    if(_dll_matches)
        list(GET _dll_matches 0 _first_dll)
        get_filename_component(_dll_name "${_first_dll}" NAME)
        set(${out_var} "${_dll_name}" PARENT_SCOPE)
    else()
        set(${out_var} "${default_name}" PARENT_SCOPE)
    endif()
endfunction()

vcam_find_ffmpeg_dll(FFMPEG_AVCODEC_DLL "avcodec" "avcodec-63.dll")
vcam_find_ffmpeg_dll(FFMPEG_AVUTIL_DLL  "avutil"  "avutil-61.dll")
vcam_find_ffmpeg_dll(FFMPEG_SWSCALE_DLL "swscale" "swscale-10.dll")
vcam_find_ffmpeg_dll(FFMPEG_SWRESAMPLE_DLL "swresample" "swresample-7.dll")

target_link_options(VirtualCamNative PRIVATE
    "/DELAYLOAD:${FFMPEG_AVCODEC_DLL}"
    "/DELAYLOAD:${FFMPEG_AVUTIL_DLL}"
    "/DELAYLOAD:${FFMPEG_SWSCALE_DLL}"
    "delayimp.lib"
)

# Автоматическое структурированное копирование файлов в рабочую папку bin после сборки
add_custom_command(TARGET VirtualCamNative POST_BUILD
    # 1. Копируем WebView2Loader.dll в корень
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
    "${WEBVIEW2_LOADER_DLL}"
    "$<TARGET_FILE_DIR:VirtualCamNative>/WebView2Loader.dll"
    
    # 2. Копируем только необходимые runtime DLL FFmpeg в подпапку ffmpeg/ (без CLI утилит и неиспользуемых библиотек)
    COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:VirtualCamNative>/ffmpeg"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${FFMPEG_ROOT}/bin/${FFMPEG_AVCODEC_DLL}" "$<TARGET_FILE_DIR:VirtualCamNative>/ffmpeg/${FFMPEG_AVCODEC_DLL}"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${FFMPEG_ROOT}/bin/${FFMPEG_AVUTIL_DLL}" "$<TARGET_FILE_DIR:VirtualCamNative>/ffmpeg/${FFMPEG_AVUTIL_DLL}"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${FFMPEG_ROOT}/bin/${FFMPEG_SWSCALE_DLL}" "$<TARGET_FILE_DIR:VirtualCamNative>/ffmpeg/${FFMPEG_SWSCALE_DLL}"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${FFMPEG_ROOT}/bin/${FFMPEG_SWRESAMPLE_DLL}" "$<TARGET_FILE_DIR:VirtualCamNative>/ffmpeg/${FFMPEG_SWRESAMPLE_DLL}"

    # 3. Копируем веб-ресурсы в подпапку web/
    COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:VirtualCamNative>/web"
    COMMAND ${CMAKE_COMMAND} -E copy_directory
    "${CMAKE_CURRENT_SOURCE_DIR}/src/web"
    "$<TARGET_FILE_DIR:VirtualCamNative>/web"
    
    # 4. Копируем иконку в корень
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
    "${CMAKE_CURRENT_SOURCE_DIR}/icon.ico"
    "$<TARGET_FILE_DIR:VirtualCamNative>/icon.ico"

    # 5. Копируем ADB файлы в подпапку adb/
    COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:VirtualCamNative>/adb"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_CURRENT_SOURCE_DIR}/redist/adb.exe" "$<TARGET_FILE_DIR:VirtualCamNative>/adb/adb.exe"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_CURRENT_SOURCE_DIR}/redist/AdbWinApi.dll" "$<TARGET_FILE_DIR:VirtualCamNative>/adb/AdbWinApi.dll"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_CURRENT_SOURCE_DIR}/redist/AdbWinUsbApi.dll" "$<TARGET_FILE_DIR:VirtualCamNative>/adb/AdbWinUsbApi.dll"

    # 6. Синхронизируем обратную копию VirtualCamNative.exe с VirtualCam.exe
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:VirtualCamNative>" "$<TARGET_FILE_DIR:VirtualCamNative>/VirtualCamNative.exe"
    
    COMMENT "Копирование DLL зависимостей и структурированных ресурсов в bin..."
)

enable_testing()
add_executable(VirtualCamTests tests/unit_tests.cpp src/d3d11_optics_pipeline.cpp src/update_manager.cpp)
target_link_libraries(VirtualCamTests PRIVATE advapi32 bcrypt d3d11 dxgi d3dcompiler gdi32 ole32 shell32 strmiids mfplat mfuuid winhttp rnnoise)
add_dependencies(VirtualCamTests NativeMFVirtualCam)
add_test(NAME VirtualCamUnitTests COMMAND VirtualCamTests)

find_program(NODE_EXECUTABLE node)
if(NODE_EXECUTABLE)
    add_test(NAME WebCoreUnitTests COMMAND ${NODE_EXECUTABLE} "${CMAKE_CURRENT_SOURCE_DIR}/tests/web_core_test.js")
endif()
endif()
