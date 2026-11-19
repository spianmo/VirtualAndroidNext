# SPDX-License-Identifier: GPL-2.0-or-later
#
# Repository-wide checks. Component tests live beside their component.

van_add_python_test(NAME repository-license-headers SUITE tooling
    SCRIPT "${PROJECT_SOURCE_DIR}/tools/lint/check_license_headers.py"
    ARGS --root "${PROJECT_SOURCE_DIR}")
van_add_python_test(NAME repository-environment-portability SUITE tooling
    SCRIPT "${PROJECT_SOURCE_DIR}/tools/lint/check_portability.py"
    ARGS --root "${PROJECT_SOURCE_DIR}")
van_add_python_test(NAME repository-cmake-tests SUITE tooling
    SCRIPT "${PROJECT_SOURCE_DIR}/tools/lint/check_cmake_tests.py"
    ARGS --root "${PROJECT_SOURCE_DIR}")
van_add_python_test(NAME repository-no-x18 SUITE tooling
    SCRIPT "${PROJECT_SOURCE_DIR}/tools/lint/check_x18.py"
    ARGS --root "${PROJECT_SOURCE_DIR}")
