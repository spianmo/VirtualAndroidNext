# SPDX-License-Identifier: GPL-2.0-or-later
#
# van_apple_framework(<target> NAME <Name> [IDENTIFIER <bundle id suffix>])
#
# Makes the SHARED library <target> an iOS framework <Name>.framework (a
# flat bundle: the binary <Name> and Info.plist; install name
# @rpath/<Name>.framework/<Name>), as an application embeds it; the
# application signs it when it copies it. The bundle identifier is
# org.virtualandroidnext.<suffix> (default: <Name> in lower case). Only for
# VAN_PLATFORM ios and ios-simulator; elsewhere the library stays a dylib.

set(VAN_FRAMEWORK_INFO_PLIST "${CMAKE_CURRENT_LIST_DIR}/VanFrameworkInfo.plist.in")
# read by the Info.plist template
if(VAN_PLATFORM STREQUAL "ios-simulator")
    set(VAN_FRAMEWORK_PLATFORM iPhoneSimulator)
else()
    set(VAN_FRAMEWORK_PLATFORM iPhoneOS)
endif()

function(van_apple_framework target)
    cmake_parse_arguments(PARSE_ARGV 1 arg "" "NAME;IDENTIFIER" "")
    if(NOT arg_NAME)
        message(FATAL_ERROR "van_apple_framework(${target}): NAME is required")
    endif()
    if(NOT VAN_PLATFORM MATCHES "^ios")
        return()
    endif()
    if(NOT arg_IDENTIFIER)
        string(TOLOWER "${arg_NAME}" arg_IDENTIFIER)
    endif()
    set_target_properties(${target} PROPERTIES
        FRAMEWORK TRUE
        OUTPUT_NAME "${arg_NAME}"
        MACOSX_FRAMEWORK_IDENTIFIER "org.virtualandroidnext.${arg_IDENTIFIER}"
        MACOSX_FRAMEWORK_BUNDLE_VERSION "${PROJECT_VERSION}"
        MACOSX_FRAMEWORK_SHORT_VERSION_STRING "${PROJECT_VERSION}"
        MACOSX_FRAMEWORK_INFO_PLIST "${VAN_FRAMEWORK_INFO_PLIST}"
        INSTALL_NAME_DIR "@rpath"
        BUILD_WITH_INSTALL_NAME_DIR ON)
endfunction()
