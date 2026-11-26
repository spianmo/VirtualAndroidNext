# SPDX-License-Identifier: GPL-2.0-or-later
#
# AndroidPipe services of the stock emulator other than graphics: qemud,
# QemuMiscPipe, clipboard, multidisplay (services/README.md). They attach to
# the devices component's PipeCore through van/devices/android_pipe.h.

if(NOT TARGET van::devices)
    message(STATUS "services: skipped, the devices component is not enabled")
    return()
endif()

add_library(van_services STATIC
    src/boot_properties.cpp
    src/camera.cpp
    src/camera_convert.cpp
    src/clipboard.cpp
    src/fingerprint.cpp
    src/gps.cpp
    src/hw_control.cpp
    src/media_bitstream.cpp
    src/media_codecs.cpp
    src/misc_pipe.cpp
    src/multidisplay.cpp
    src/pipe.cpp
    src/protocol.cpp
    src/qemud.cpp
    src/sensors.cpp
    src/services.cpp
)
if(APPLE)
    # the host media codecs' VideoToolbox decoders (media_codecs.h)
    target_sources(van_services PRIVATE src/media_videotoolbox.cpp)
    target_link_libraries(van_services PUBLIC
        "-framework VideoToolbox" "-framework CoreMedia" "-framework CoreVideo" "-framework CoreFoundation")
endif()
add_library(van::services ALIAS van_services)
target_include_directories(van_services PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(van_services PUBLIC van::devices)
# Service callbacks run inside the pipe transports, on vCPU threads: no
# exceptions, as devices. RTTI stays on for the same reason as there.
van_target_defaults(van_services NO_EXCEPTIONS)
target_compile_options(van_services PRIVATE $<$<COMPILE_LANGUAGE:CXX>:-frtti>)

if(VAN_HOST_RUNNABLE)
    add_subdirectory(tests)
endif()
