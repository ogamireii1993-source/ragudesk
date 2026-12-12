cmake_minimum_required(VERSION 3.22)
project(RaguDesk VERSION 2.0.0 LANGUAGES CXX)

if(WIN32)
    enable_language(RC)
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

enable_testing()

add_library(ragudesk_core STATIC
    core/crypto.cpp
    core/audio_codec.cpp
    core/net_socket.cpp
    core/discovery.cpp
    core/fec.cpp
    core/congestion.cpp
    core/stun.cpp
    core/relay.cpp
    core/video_transport.cpp
    core/session.cpp
    core/trust_store.cpp
    core/usbip_tunnel.cpp
    core/host_engine.cpp
)

target_include_directories(ragudesk_core PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}
)

if(MSVC)
    target_compile_options(ragudesk_core PUBLIC /W4 /EHsc /utf-8)
else()
    target_compile_options(ragudesk_core PUBLIC -Wall -Wextra)
    if(NOT WIN32)
        target_compile_options(ragudesk_core PUBLIC -pthread)
    endif()
endif()

if(WIN32)
    target_compile_definitions(ragudesk_core PUBLIC
        WIN32_LEAN_AND_MEAN
        NOMINMAX
        _CRT_SECURE_NO_WARNINGS
    )
    target_link_libraries(ragudesk_core PUBLIC
        ws2_32
        iphlpapi
        bcrypt
    )
else()
    find_package(Threads REQUIRED)
    target_link_libraries(ragudesk_core PUBLIC Threads::Threads)
    find_package(PkgConfig QUIET)
    if(PkgConfig_FOUND)
        pkg_check_modules(AVFILTER QUIET libavfilter)
        if(AVFILTER_FOUND)
            target_compile_definitions(ragudesk_core INTERFACE RAGUDESK_HAVE_AVFILTER=1)
        endif()
    endif()
endif()

# Portable tests also run in Windows Release builds.
foreach(test_name IN ITEMS test_crypto test_transport test_decode_queue test_win_pixels
                           test_v2_core test_v2_relay test_gamepad)
    add_executable(${test_name} tests/${test_name}.cpp)
    target_link_libraries(${test_name} PRIVATE ragudesk_core)
    add_test(NAME ${test_name} COMMAND ${test_name})
endforeach()

add_executable(ragudesk-relay relay/relay_main.cpp)
target_link_libraries(ragudesk-relay PRIVATE ragudesk_core)

add_executable(test_usbip_dualsense
    tests/test_usbip_dualsense.cpp
    platform/windows/win_usbip_dualsense.cpp
)
target_link_libraries(test_usbip_dualsense PRIVATE ragudesk_core)
add_test(NAME test_usbip_dualsense COMMAND test_usbip_dualsense)

if(WIN32)
    set(WIN_BACKEND_SRCS
        platform/common/opus_codec.cpp
        platform/windows/win_dxgi_capture.cpp
        platform/windows/win_mf_encoder.cpp
        platform/windows/win_mf_decoder.cpp
        platform/windows/win_wasapi_audio.cpp
        platform/windows/win_input.cpp
        platform/windows/win_clipboard.cpp
        platform/windows/win_usbip_dualsense.cpp
        platform/windows/win_gamepad_host.cpp
        platform/windows/win_gamepad_client.cpp
        platform/windows/win_d3d11_client.cpp
    )

    set(WIN_LIBS
        d3d11
        dxgi
        d3dcompiler
        d2d1
        dwrite
        windowscodecs
        dwmapi
        mfplat
        mfuuid
        mfreadwrite
        evr
        strmiids
        ole32
        oleaut32
        uuid
        ws2_32
        iphlpapi
        bcrypt
        hid
        setupapi
        avrt
        mmdevapi
        propsys
        shell32
        comdlg32
        advapi32
        user32
        gdi32
    )

    add_executable(RaguDesk WIN32
        platform/windows/win_app_main.cpp
        ${WIN_BACKEND_SRCS}
        platform/windows/ragudesk.rc
        platform/windows/ragudesk.manifest
    )
    target_compile_definitions(RaguDesk PRIVATE _UNICODE UNICODE)
    target_link_libraries(RaguDesk PRIVATE ragudesk_core ${WIN_LIBS})

    add_executable(ragudesk-host
        platform/windows/win_host_main.cpp
        ${WIN_BACKEND_SRCS}
        platform/windows/ragudesk.rc
    )
    target_compile_definitions(ragudesk-host PRIVATE _UNICODE UNICODE)
    target_link_libraries(ragudesk-host PRIVATE ragudesk_core ${WIN_LIBS})

    add_executable(ragudesk-client
        platform/windows/win_client_main.cpp
        ${WIN_BACKEND_SRCS}
        platform/windows/ragudesk.rc
    )
    target_compile_definitions(ragudesk-client PRIVATE _UNICODE UNICODE)
    target_link_libraries(ragudesk-client PRIVATE ragudesk_core ${WIN_LIBS})

    add_executable(test_win_smoke
        tests/test_win_smoke.cpp
        ${WIN_BACKEND_SRCS}
    )
    target_compile_definitions(test_win_smoke PRIVATE _UNICODE UNICODE)
    target_link_libraries(test_win_smoke PRIVATE ragudesk_core ${WIN_LIBS})
    add_test(NAME test_win_smoke COMMAND test_win_smoke)

    add_custom_command(TARGET RaguDesk POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_directory
            "${CMAKE_SOURCE_DIR}/assets"
            "$<TARGET_FILE_DIR:RaguDesk>/assets"
        COMMENT "Copying assets next to Windows binaries"
    )
endif()
