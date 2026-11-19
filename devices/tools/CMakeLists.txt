# SPDX-License-Identifier: GPL-2.0-or-later

add_executable(van-devices-dtb van_devices_dtb.cpp)
target_link_libraries(van-devices-dtb PRIVATE van::devices)
van_target_defaults(van-devices-dtb)
