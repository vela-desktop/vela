# Vela targets modern x86-64 hardware (roughly 2017 and newer). The supported
# binary baseline is x86-64-v3, independently of the Vulkan 1.4 GPU requirement.
# An explicit local override is useful for repeatable CPU benchmarks or for
# optimizing a locally built installation (for example -march=znver5).
# Below-v3 targets are for local builds on older CPUs, which Vela does not
# support (docs/hardware.md), and for controlled A/B measurements.
set(VELA_CPU_TARGET "x86-64-v3" CACHE STRING
    "x86-64 -march target (minimum supported: x86-64-v3; local: native, znver5; older CPUs: x86-64-v2, x86-64)")
set_property(CACHE VELA_CPU_TARGET PROPERTY STRINGS x86-64-v3 x86-64-v4 native znver5 x86-64-v2 x86-64)
# The psABI level the session checks before starting the compositor: the
# highest one the target includes. Unused on other architectures.
set(VELA_CPU_LEVEL "")
if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|amd64|AMD64)$")
    if(VELA_CPU_TARGET STREQUAL "")
        message(FATAL_ERROR "VELA_CPU_TARGET must not be empty on x86-64")
    endif()
    include(CheckCCompilerFlag)
    include(CheckCXXCompilerFlag)
    string(MAKE_C_IDENTIFIER "${VELA_CPU_TARGET}" VELA_CPU_TARGET_IDENTIFIER)
    set(VELA_C_MARCH_TEST "VELA_C_MARCH_${VELA_CPU_TARGET_IDENTIFIER}")
    set(VELA_CXX_MARCH_TEST "VELA_CXX_MARCH_${VELA_CPU_TARGET_IDENTIFIER}")
    check_c_compiler_flag("-march=${VELA_CPU_TARGET}" ${VELA_C_MARCH_TEST})
    check_cxx_compiler_flag("-march=${VELA_CPU_TARGET}" ${VELA_CXX_MARCH_TEST})
    # Check the result *variables*; expanding their values can leave an invalid
    # if(NOT OR NOT) when one or both compiler flag probes fail.
    if(NOT ${VELA_C_MARCH_TEST} OR NOT ${VELA_CXX_MARCH_TEST})
        message(FATAL_ERROR
            "Compiler does not support VELA_CPU_TARGET='${VELA_CPU_TARGET}' for both C and C++")
    endif()
    # Applied after CMake's inherited CFLAGS/CXXFLAGS so the intended target
    # is effective even on distributions whose defaults contain -march=x86-64.
    # Only Vela's compiled code is affected, not Qt, wlroots, Mesa or shaders.
    add_compile_options("-march=${VELA_CPU_TARGET}")
    # Ask the compiler instead of reading the target's name: "native" and CPU
    # names such as "ivybridge" have a level too.
    include(CheckCSourceCompiles)
    include(CMakePushCheckState)
    cmake_push_check_state()
    string(APPEND CMAKE_REQUIRED_FLAGS " -march=${VELA_CPU_TARGET}")
    check_c_source_compiles("
#if !defined(__SSE4_2__) || !defined(__SSSE3__) || !defined(__POPCNT__) || !defined(__GCC_HAVE_SYNC_COMPARE_AND_SWAP_16)
#error below x86-64-v2
#endif
int main(void) { return 0; }" VELA_CPU_V2_${VELA_CPU_TARGET_IDENTIFIER})
    check_c_source_compiles("
#if !defined(__AVX2__) || !defined(__BMI__) || !defined(__BMI2__) || !defined(__F16C__) || !defined(__FMA__) || !defined(__LZCNT__) || !defined(__MOVBE__)
#error below x86-64-v3
#endif
int main(void) { return 0; }" VELA_CPU_V3_${VELA_CPU_TARGET_IDENTIFIER})
    cmake_pop_check_state()
    if(VELA_CPU_V3_${VELA_CPU_TARGET_IDENTIFIER})
        set(VELA_CPU_LEVEL x86-64-v3)
    elseif(VELA_CPU_V2_${VELA_CPU_TARGET_IDENTIFIER})
        set(VELA_CPU_LEVEL x86-64-v2)
    else()
        set(VELA_CPU_LEVEL x86-64)
    endif()
    # A failed probe must not weaken the check of the official packages.
    if(VELA_CPU_TARGET MATCHES "^x86-64-v[34]$" AND NOT VELA_CPU_LEVEL STREQUAL "x86-64-v3")
        message(FATAL_ERROR "The compiler does not report the x86-64-v3 features for ${VELA_CPU_TARGET}")
    endif()
    message(STATUS "Vela x86-64 code-generation target: ${VELA_CPU_TARGET} (session check: ${VELA_CPU_LEVEL})")
    if(NOT VELA_CPU_LEVEL STREQUAL "x86-64-v3")
        message(WARNING "VELA_CPU_TARGET='${VELA_CPU_TARGET}' is below x86-64-v3, "
            "the oldest architecture Vela supports. Use this build only on this kind of CPU.")
    endif()
else()
    message(STATUS "VELA_CPU_TARGET is x86-64-only; no CPU ISA flag on this target")
endif()
