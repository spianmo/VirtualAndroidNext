# SPDX-License-Identifier: GPL-2.0-or-later
#
# Profile tools (engine/README.md, "Hot-set files"):
#   van_hotset       library: the engine's profile as a hot-set file, and the
#                    file id of a path (hotset.h), for embedders
#   van_hotset.py    merges, shows and checks hot-set files

add_library(van_hotset STATIC hotset.cc)
target_include_directories(van_hotset PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(van_hotset PUBLIC van_engine)
van_target_defaults(van_hotset)
