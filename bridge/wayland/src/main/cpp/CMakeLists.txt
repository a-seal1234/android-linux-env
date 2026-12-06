cmake_minimum_required(VERSION 3.22.1)
project("wayland_bridge")

add_library(
    wayland_bridge
    SHARED
    wayland_server.cpp
    wayland_presenter.cpp
    wayland_input.cpp
    wayland_protocol.cpp
    wayland_clipboard_relay.cpp
    wayland_jni.cpp
    audio_bridge.cpp
    pty_bridge.cpp
)

find_library(
    android-lib
    android
)

find_library(
    log-lib
    log
)

find_library(
    aaudio-lib
    aaudio
)

find_library(
    egl-lib
    EGL
)

find_library(
    gles-lib
    GLESv2
)

target_link_libraries(
    wayland_bridge
    ${android-lib}
    ${log-lib}
    ${aaudio-lib}
    ${egl-lib}
    ${gles-lib}
)
