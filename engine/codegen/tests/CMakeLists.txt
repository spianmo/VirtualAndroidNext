# SPDX-License-Identifier: GPL-2.0-or-later
#
# van_codegen tests:
#   codegen-unit   the generator's view of the region ABI: version, register map (unit)

add_executable(codegen_unit_tests test_codegen.cc)
target_link_libraries(codegen_unit_tests PRIVATE van_codegen)
van_target_defaults(codegen_unit_tests)
van_add_test(NAME codegen-unit SUITE unit COMMAND codegen_unit_tests)
