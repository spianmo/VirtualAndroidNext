# SPDX-License-Identifier: GPL-2.0-or-later
#
# Engine tests:
#   engine-unit            decoder, TLB, translation cache, chaining, exits, FP/SIMD,
#                          exclusives and atomics, code hash, profile, file identity,
#                          precompiled code with a test-only precompiled block, and the
#                          native units' identity functions and declarations (unit)
#   engine-region          the region runtime: hand-written native units (rgn_units.S) run
#                          against the gadget path, links, ring, inline cache, native table,
#                          fills and faults, polls and budget, kills while vCPUs run (unit)
#   engine-region-race     the region runtime's lookups of a page's unit against an
#                          invalidation of the page, forced through the interleaving points
#                          (unit, van_engine_hooked)
#   engine-native-diff     random and exhaustive sequences against native execution (unit)
#   engine-atomic-stress   threads on one address space; atomic counters must be exact (unit)
#   engine-code-stress     IC IVAU and host-side code invalidation while vCPUs of one address
#                          space run and a writer rewrites their code (unit)
#   engine-code-stress-jitter  the same with random delays at the engine's interleaving
#                          points (unit, van_engine_hooked)
#   engine-aspace-churn    address spaces destroyed, as the kernel host does, while
#                          vCPUs that may still have them selected run others (unit)
#   engine-code-race       fixed orderings of translation and invalidation, and of the lookup
#                          without the engine mutex against kills and table growth, forced
#                          through those points (unit, van_engine_hooked)
#   engine-tsan-scope      the built-in ThreadSanitizer suppressions hide guest-memory races
#                          and nothing else (unit; ThreadSanitizer builds only)
#   engine-bench           ns per guest instruction; checks its own results (unit, perf)
#   engine-gadget-bank     generator self-checks and disassembly invariants (tooling)
#   engine-hotset          van_hotset.py on hot-set files written by the engine (tooling)
#   engine-inventory       a64_inventory.tsv covers the decode table; every implemented
#                          form has a differential test (tooling)
#   engine-llvm-profile    the engine accepts exactly the encodings LLVM's disassembler
#                          decodes with the profile's features (tooling, needs llvm-objdump)

find_package(Threads REQUIRED)

add_executable(engine_unit_tests
    c_api.c
    test_main.cc
    test_atomic.cc
    test_codeid.cc
    test_decode.cc
    test_exec.cc
    test_fpsimd.cc
    test_mmu.cc
    test_sys.cc
    test_units.cc)
target_link_libraries(engine_unit_tests PRIVATE van_engine_internal)
van_target_defaults(engine_unit_tests)
van_add_test(NAME engine-unit SUITE unit COMMAND engine_unit_tests)

# engine-region: the region runtime with hand-written units (rgn_units.S,
# its own object library so engine-gadget-bank checks its disassembly too).
add_library(engine_rgn_units OBJECT rgn_units.S)
add_dependencies(engine_rgn_units van_engine_generated)
target_include_directories(engine_rgn_units PRIVATE "${VAN_ENGINE_GEN}")
add_executable(engine_region_tests test_main.cc test_region.cc tsan_suppressions.cc
    $<TARGET_OBJECTS:engine_rgn_units>)
target_link_libraries(engine_region_tests PRIVATE van_engine_internal Threads::Threads)
van_target_defaults(engine_region_tests)
van_add_test(NAME engine-region SUITE unit COMMAND engine_region_tests)

add_executable(engine_native_diff native_diff.cc)
target_link_libraries(engine_native_diff PRIVATE van_engine_internal)
van_target_defaults(engine_native_diff)
van_add_test(NAME engine-native-diff SUITE unit TIMEOUT 600
    COMMAND engine_native_diff --cases 3000 --seed 1
            --inventory "${CMAKE_CURRENT_SOURCE_DIR}/a64_inventory.tsv")

# The multi-threaded tests carry the engine's ThreadSanitizer suppressions
# (tsan_suppressions.cc; inert without -fsanitize=thread).
add_executable(engine_atomic_stress atomic_stress.cc tsan_suppressions.cc)
target_link_libraries(engine_atomic_stress PRIVATE van_engine Threads::Threads)
van_target_defaults(engine_atomic_stress)
van_add_test(NAME engine-atomic-stress SUITE unit
    COMMAND engine_atomic_stress --threads 8 --iters 200000 --seconds 90)

add_executable(engine_code_stress code_stress.cc tsan_suppressions.cc)
target_link_libraries(engine_code_stress PRIVATE van_engine Threads::Threads)
van_target_defaults(engine_code_stress)
van_add_test(NAME engine-code-stress SUITE unit
    COMMAND engine_code_stress --runners 4 --sync-runners 2 --iters 200000 --seconds 90)

add_executable(engine_aspace_churn aspace_churn.cc tsan_suppressions.cc)
target_link_libraries(engine_aspace_churn PRIVATE van_engine Threads::Threads)
van_target_defaults(engine_aspace_churn)
van_add_test(NAME engine-aspace-churn SUITE unit
    COMMAND engine_aspace_churn --vcpus 4 --spaces 6 --runs 20000 --seconds 60 --cache 8192)

# The engine with its interleaving points live (VAN_ENGINE_TEST_HOOKS, see
# src/internal.h), for the race tests only; nothing else links it.
add_library(van_engine_hooked STATIC ${VAN_ENGINE_SOURCES} $<TARGET_OBJECTS:van_engine_gadgets>)
add_dependencies(van_engine_hooked van_engine_generated)
target_compile_definitions(van_engine_hooked PUBLIC VAN_ENGINE_TEST_HOOKS=1)
target_include_directories(van_engine_hooked
    PUBLIC "${PROJECT_SOURCE_DIR}/engine/include" "${PROJECT_SOURCE_DIR}/engine/src" "${VAN_ENGINE_GEN}")
van_target_defaults(van_engine_hooked NO_EXCEPTIONS)

add_executable(engine_code_stress_jitter code_stress.cc tsan_suppressions.cc)
target_link_libraries(engine_code_stress_jitter PRIVATE van_engine_hooked Threads::Threads)
van_target_defaults(engine_code_stress_jitter)
van_add_test(NAME engine-code-stress-jitter SUITE unit
    COMMAND engine_code_stress_jitter --runners 4 --sync-runners 2 --iters 100000 --seconds 90
            --jitter)

add_executable(engine_code_race code_race.cc tsan_suppressions.cc)
target_link_libraries(engine_code_race PRIVATE van_engine_hooked Threads::Threads)
van_target_defaults(engine_code_race)
van_add_test(NAME engine-code-race SUITE unit COMMAND engine_code_race)

# test_region.cc's hooked cases (VAN_ENGINE_TEST_HOOKS) with the same units.
add_executable(engine_region_race test_main.cc test_region.cc tsan_suppressions.cc
    $<TARGET_OBJECTS:engine_rgn_units>)
target_link_libraries(engine_region_race PRIVATE van_engine_hooked Threads::Threads)
van_target_defaults(engine_region_race)
van_add_test(NAME engine-region-race SUITE unit
    COMMAND engine_region_race rgn_race_head rgn_race_link rgn_race_indirect rgn_race_head_retry)

# ThreadSanitizer builds (-fsanitize=thread in CMAKE_CXX_FLAGS) check the
# suppressions' scope.
if(CMAKE_CXX_FLAGS MATCHES "-fsanitize=([a-z,]*,)?thread")
    add_executable(engine_tsan_scope tsan_scope.cc tsan_suppressions.cc)
    target_link_libraries(engine_tsan_scope PRIVATE van_engine_internal Threads::Threads)
    van_target_defaults(engine_tsan_scope)
    van_add_test(NAME engine-tsan-scope SUITE unit COMMAND engine_tsan_scope)
endif()

add_executable(engine_bench bench.cc)
target_link_libraries(engine_bench PRIVATE van_engine)
van_target_defaults(engine_bench)
van_add_test(NAME engine-bench SUITE unit LABELS perf COMMAND engine_bench)

van_add_python_test(NAME engine-gadget-bank SUITE tooling
    SCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/check_bank.py"
    ARGS --generator "${PROJECT_SOURCE_DIR}/engine/gen/gen_gadgets.py"
         --objdump "${CMAKE_OBJDUMP}"
         --object "$<TARGET_OBJECTS:van_engine_gadgets>"
         --units "$<TARGET_OBJECTS:engine_rgn_units>")
# engine-hotset: van_hotset.py reads, merges and checks the hot-set files the
# engine and the van_hotset library write.
add_executable(engine_hotset_writer hotset_writer.cc)
target_link_libraries(engine_hotset_writer PRIVATE van_hotset)
van_target_defaults(engine_hotset_writer)
van_add_python_test(NAME engine-hotset SUITE tooling
    SCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/check_hotset.py"
    ARGS --tool "${PROJECT_SOURCE_DIR}/engine/tools/van_hotset.py"
         --writer "$<TARGET_FILE:engine_hotset_writer>")
van_add_python_test(NAME engine-inventory SUITE tooling
    SCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/check_inventory.py"
    ARGS --table "${PROJECT_SOURCE_DIR}/engine/src/decode/a64.tbl"
         --inventory "${CMAKE_CURRENT_SOURCE_DIR}/a64_inventory.tsv"
         --gen-dir "${PROJECT_SOURCE_DIR}/engine/gen")

# engine-llvm-profile: LLVM's disassembler, restricted to the profile's
# features, decodes exactly the FP/SIMD and load/store encodings the engine
# runs. Needs an llvm-objdump (Xcode's objdump is one).
add_executable(engine_decode_accepts decode_accepts.cc)
target_link_libraries(engine_decode_accepts PRIVATE van_engine_internal)
van_target_defaults(engine_decode_accepts)
find_program(VAN_LLVM_OBJDUMP NAMES llvm-objdump llvm-objdump-20 llvm-objdump-19 llvm-objdump-18)
if(NOT VAN_LLVM_OBJDUMP AND CMAKE_OBJDUMP)
    execute_process(COMMAND "${CMAKE_OBJDUMP}" --version OUTPUT_VARIABLE objdump_version
                    ERROR_QUIET INPUT_FILE /dev/null)
    if(objdump_version MATCHES "LLVM")
        set(VAN_LLVM_OBJDUMP "${CMAKE_OBJDUMP}")
    endif()
endif()
if(VAN_LLVM_OBJDUMP)
    van_add_python_test(NAME engine-llvm-profile SUITE tooling
        SCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/check_llvm_profile.py"
        ARGS --accepts "$<TARGET_FILE:engine_decode_accepts>"
             --cc "${CMAKE_C_COMPILER}" --objdump "${VAN_LLVM_OBJDUMP}"
             --table "${PROJECT_SOURCE_DIR}/engine/src/decode/a64.tbl"
             --gen-dir "${PROJECT_SOURCE_DIR}/engine/gen")
else()
    message(STATUS "engine-llvm-profile: skipped, no llvm-objdump found")
endif()
