# SPDX-License-Identifier: GPL-2.0-or-later
#
# Unit tests: each protocol against a fake guest pipe (support/fake_pipe.h),
# and the whole set through the devices' virtio-vsock and its pipe port with
# the vsock guest of devices/tests/support, and through goldfish_pipe as its
# driver does. One executable per area.

set(VAN_SERVICES_TESTS
    protocol
    qemud
    sensors
    misc_pipe
    clipboard
    multidisplay
    camera
    gps_fingerprint_hw_control
    registry
    vsock_e2e
    goldfish_e2e
)
foreach(name IN LISTS VAN_SERVICES_TESTS)
    add_executable(van-services-test-${name} test_${name}.cpp)
    target_include_directories(van-services-test-${name} PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/support"
        "${PROJECT_SOURCE_DIR}/devices/tests/support")
    target_link_libraries(van-services-test-${name} PRIVATE van::services)
    van_target_defaults(van-services-test-${name})
    van_add_test(NAME services-${name} SUITE unit COMMAND van-services-test-${name})
endforeach()
