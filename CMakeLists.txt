cmake_minimum_required(VERSION 3.19)
project(Ironfang CXX C ASM)

# Engine release number. `./dev release` bumps it (docs/workflow.md).
set(IRONFANG_VERSION "v79")

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()

add_compile_options(-Wall -Wextra)
# -march target: native for local use; ./dev release also builds the portable downloads (x86-64-v4
# with and without AVX512-VNNI, x86-64-v3 with AVX-VNNI, as it is and without pext, x86-64-v2, and
# armv8-a with and without the dot product instructions). Without BMI2 the slider attacks use magic
# bitboards (include/magic.h); the NNUE uses AVX-512 with AVX512F + BW (x86-64-v4), else AVX2, else
# SSE4.1 (x86-64-v2), NEON on 64-bit ARM, WASM SIMD in the Emscripten build, else scalar code.
set(IRONFANG_MARCH native CACHE STRING "Value passed to -march")
# Instruction sets beyond the -march level, e.g. -mavxvnni (space-separated compiler flags).
set(IRONFANG_CPU_FLAGS "" CACHE STRING "Extra -m flags after -march")
# OFF: magic bitboards even with BMI2, for CPUs whose pext is microcoded (AMD before Zen 3).
option(IRONFANG_PEXT "Use pext/pdep slider attacks when the target has BMI2" ON)
if(EMSCRIPTEN)
    # WebAssembly (emcmake, ./dev wasm): 128-bit SIMD, native exception handling (std::bad_alloc).
    set(CMAKE_CXX_FLAGS_RELEASE "-O3 -DNDEBUG -msimd128 -fwasm-exceptions -flto")
    set(CMAKE_C_FLAGS_RELEASE "-O3 -DNDEBUG -msimd128 -flto")
    set(CMAKE_EXE_LINKER_FLAGS_RELEASE "-O3 -flto")
else()
    set(CMAKE_CXX_FLAGS_RELEASE "-O3 -DNDEBUG -march=${IRONFANG_MARCH} ${IRONFANG_CPU_FLAGS} -flto=auto")
    set(CMAKE_C_FLAGS_RELEASE "-O3 -DNDEBUG -march=${IRONFANG_MARCH} ${IRONFANG_CPU_FLAGS} -flto=auto")
    set(CMAKE_EXE_LINKER_FLAGS_RELEASE "-flto=auto")
endif()

# A fixed load address (Linux): table lookups then need no separate address computation.
# Windows code is position-independent in any case, and Android starts no other programs.
if(UNIX AND NOT APPLE AND NOT ANDROID AND NOT EMSCRIPTEN)
    add_compile_options(-fno-pie)
    add_link_options(-no-pie)
endif()

# ---------------------------------------------------------------------------
# Network: nets/nets.json names the default net; nets/<name>.nnue is fetched
# from GitHub Releases if missing, verified by sha256, and embedded in the binary.
# Override with -DIRONFANG_NET=ifn-XX; leave it empty to follow nets.json, so an
# existing build dir picks up a new default (nets.json is a configure dependency).
#
# IRONFANG_L1 is the feature-transformer width the engine is compiled for. Empty
# follows the net's "l1" in nets.json. A build for another width embeds no net
# and needs EvalFile (./dev does this for <ref>:<file.nnue>).
# ---------------------------------------------------------------------------
file(READ ${CMAKE_SOURCE_DIR}/nets/nets.json NETS_JSON)
string(JSON NET_DEFAULT GET "${NETS_JSON}" default)
string(JSON NET_RELEASE_URL GET "${NETS_JSON}" release_url)
set(IRONFANG_NET "" CACHE STRING "Network to embed (name from nets/nets.json, empty = its default)")
set(IRONFANG_L1 "" CACHE STRING "Feature-transformer width (empty = the embedded net's l1)")
if(IRONFANG_NET)
    set(NET_NAME ${IRONFANG_NET})
else()
    set(NET_NAME ${NET_DEFAULT})
endif()
string(JSON NET_L1 GET "${NETS_JSON}" nets ${NET_NAME} l1)
if(IRONFANG_L1)
    set(L1 ${IRONFANG_L1})
else()
    set(L1 ${NET_L1})
endif()
math(EXPR L1_MOD "${L1} % 64")
if(L1 LESS 64 OR NOT L1_MOD EQUAL 0)
    message(FATAL_ERROR "IRONFANG_L1=${L1}: must be a positive multiple of 64")
endif()
message(STATUS "L1 (feature-transformer width): ${L1}")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/nets/nets.json)

# The WebAssembly build embeds no net: the worker loads <name>.nnue at runtime (written next to the
# module with net.json, which names it), so the net downloads once and caches under its own name.
if(EMSCRIPTEN)
    set(IRONFANG_EMBED_NET OFF)
else()
    set(IRONFANG_EMBED_NET ON)
endif()

if(NOT L1 EQUAL NET_L1)
    if(IRONFANG_NET)
        message(FATAL_ERROR "${NET_NAME} has L1 ${NET_L1} but IRONFANG_L1=${L1}")
    endif()
    message(STATUS "Embedded net: none (${NET_NAME} has L1 ${NET_L1}), load one with EvalFile")
    unset(NET_NAME)
else()
    message(STATUS "Embedded net: ${NET_NAME}")
    string(JSON NET_SHA256 GET "${NETS_JSON}" nets ${NET_NAME} sha256)
    set(NET_FILE ${CMAKE_SOURCE_DIR}/nets/${NET_NAME}.nnue)

    if(NOT EXISTS ${NET_FILE})
        message(STATUS "Downloading ${NET_NAME}.nnue")
        file(DOWNLOAD ${NET_RELEASE_URL}/${NET_NAME}.nnue ${NET_FILE}
             STATUS DL_STATUS)  # hash is verified below
        list(GET DL_STATUS 0 DL_CODE)
        if(NOT DL_CODE EQUAL 0)
            file(REMOVE ${NET_FILE})  # what a failed download leaves behind
            message(FATAL_ERROR "Could not download ${NET_RELEASE_URL}/${NET_NAME}.nnue (${DL_STATUS}). "
                                "Try again, or put the file into nets/ yourself.")
        endif()
    endif()
    file(SHA256 ${NET_FILE} NET_ACTUAL_SHA)
    if(NOT NET_ACTUAL_SHA STREQUAL NET_SHA256)
        message(FATAL_ERROR "${NET_FILE} sha256 mismatch (expected ${NET_SHA256}, got ${NET_ACTUAL_SHA})")
    endif()
    # K32H3 layout (see NNUE::loadBuffer): 136194 bytes per unit of L1 plus 77952 fixed.
    file(SIZE ${NET_FILE} NET_SIZE)
    math(EXPR NET_EXPECTED_SIZE "136194 * ${L1} + 77952")
    if(NOT NET_SIZE EQUAL NET_EXPECTED_SIZE)
        message(FATAL_ERROR "${NET_FILE} is ${NET_SIZE} bytes, an L1 ${L1} net is ${NET_EXPECTED_SIZE} "
                            "(wrong \"l1\" in nets.json?)")
    endif()
endif()

# ---------------------------------------------------------------------------
# Engine
# ---------------------------------------------------------------------------
# Syzygy probing (Fathom); off in the WebAssembly build.
if(EMSCRIPTEN)
    set(IRONFANG_SYZYGY OFF)
else()
    set(IRONFANG_SYZYGY ON)
endif()
file(GLOB CORE_SOURCES CONFIGURE_DEPENDS src/*.cpp src/nnue/*.cpp src/search/*.cpp)
list(REMOVE_ITEM CORE_SOURCES ${CMAKE_SOURCE_DIR}/src/main.cpp)
if(IRONFANG_SYZYGY)
    list(APPEND CORE_SOURCES src/syzygy/tbprobe.c)
    # Third-party code (Fathom) is compiled as shipped, without our warning flags.
    set_source_files_properties(src/syzygy/tbprobe.c PROPERTIES COMPILE_OPTIONS -w)
endif()
add_library(ironfang_core STATIC ${CORE_SOURCES})
target_include_directories(ironfang_core PUBLIC include src/syzygy)
target_compile_definitions(ironfang_core PUBLIC
    IRONFANG_VERSION="${IRONFANG_VERSION}"
    IRONFANG_L1=${L1})
if(NOT IRONFANG_SYZYGY)
    target_compile_definitions(ironfang_core PUBLIC IRONFANG_NO_SYZYGY)
endif()
if(NOT IRONFANG_PEXT)
    target_compile_definitions(ironfang_core PUBLIC IRONFANG_NO_PEXT)
endif()
if(EMSCRIPTEN)
    # One thread: `go` searches before returning, Threads is fixed at 1 (src/uci.cpp).
    target_compile_definitions(ironfang_core PUBLIC IRONFANG_SINGLE_THREADED)
endif()
if(NET_NAME AND NOT IRONFANG_EMBED_NET)
    # The web net (docs/findings.md, "The network"): the default net with int8 FT rows (step
    # IRONFANG_WEB_STEP), brotli-compressed, named in net.json (tools/nets/int8_net.py: python3 with numpy,
    # the brotli CLI). native/ keeps the uncompressed IFN8 file for native checks; it is not deployed.
    set(IRONFANG_WEB_STEP 3 CACHE STRING "Step of the web net's int8 feature-transformer codes")
    set(WEB_NET_NAME ${NET_NAME}-int8-s${IRONFANG_WEB_STEP})
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    find_program(BROTLI_EXE brotli)
    if(NOT BROTLI_EXE)
        message(FATAL_ERROR "the web net needs the brotli CLI (pacman -S brotli)")
    endif()
    add_custom_command(
        OUTPUT ${CMAKE_BINARY_DIR}/${WEB_NET_NAME}.nnue.br ${CMAKE_BINARY_DIR}/net.json
               ${CMAKE_BINARY_DIR}/native/${WEB_NET_NAME}.nnue
        COMMAND ${CMAKE_COMMAND} -E make_directory native
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tools/nets/int8_net.py ${NET_FILE}
                native/${WEB_NET_NAME}.nnue --step ${IRONFANG_WEB_STEP}
                --br ${WEB_NET_NAME}.nnue.br --json net.json --name ${WEB_NET_NAME}
        WORKING_DIRECTORY ${CMAKE_BINARY_DIR}
        DEPENDS ${NET_FILE} ${CMAKE_SOURCE_DIR}/tools/nets/int8_net.py
        COMMENT "Web net ${WEB_NET_NAME} (brotli -11 takes minutes)"
        VERBATIM)
    add_custom_target(web_net ALL DEPENDS ${CMAKE_BINARY_DIR}/${WEB_NET_NAME}.nnue.br)
elseif(NET_NAME)
    target_compile_definitions(ironfang_core PUBLIC
        IRONFANG_NET_NAME="${NET_NAME}"
        IRONFANG_EMBEDDED_NET="${NET_FILE}")
    set_source_files_properties(src/nnue/load.cpp PROPERTIES OBJECT_DEPENDS ${NET_FILE})
endif()
if(NOT EMSCRIPTEN)
    find_package(Threads REQUIRED)
    target_link_libraries(ironfang_core PUBLIC Threads::Threads)
endif()
# Windows (MSYS2 or cmake/mingw-w64.cmake): one self-contained .exe, no runtime DLLs to ship.
if(WIN32)
    target_link_options(ironfang_core INTERFACE -static)
endif()

if(EMSCRIPTEN)
    # Two engines from the same sources: ironfang.js/.wasm (SIMD128, every browser) and
    # ironfang-relaxed.js/.wasm (relaxed SIMD int8 dot products for the network, which is faster; the worker
    # picks it when the browser validates relaxed SIMD). Each is a module factory (IronfangModule) for
    # web/engine/ironfang-worker.js and tools/wasm/run.mjs (node). Memory grows with Hash; the search
    # recursion needs a real stack.
    add_library(ironfang_core_relaxed STATIC ${CORE_SOURCES})
    get_target_property(CORE_DEFS ironfang_core INTERFACE_COMPILE_DEFINITIONS)
    target_compile_definitions(ironfang_core_relaxed PUBLIC ${CORE_DEFS})
    target_include_directories(ironfang_core_relaxed PUBLIC include src/syzygy)
    target_compile_options(ironfang_core_relaxed PUBLIC -mrelaxed-simd)
    target_link_options(ironfang_core_relaxed INTERFACE -mrelaxed-simd)
    # The brotli decoder (src/brotli, MIT, google/brotli v1.2.0 c/common + c/dec) unpacks the web net.
    file(GLOB BROTLI_DEC_SOURCES src/brotli/common/*.c src/brotli/dec/*.c)
    set_source_files_properties(${BROTLI_DEC_SOURCES} PROPERTIES COMPILE_OPTIONS -w)
    foreach(variant ironfang ironfang-relaxed)
        add_executable(${variant} src/wasm/web.cpp ${BROTLI_DEC_SOURCES})
        target_include_directories(${variant} PRIVATE src/brotli/include)
        if(variant STREQUAL "ironfang")
            target_link_libraries(${variant} PRIVATE ironfang_core)
        else()
            target_link_libraries(${variant} PRIVATE ironfang_core_relaxed)
        endif()
        target_link_options(${variant} PRIVATE
            -fwasm-exceptions
            -sMODULARIZE=1
            -sEXPORT_NAME=IronfangModule
            -sENVIRONMENT=web,worker,node
            -sALLOW_MEMORY_GROWTH=1
            -sINITIAL_MEMORY=256MB
            -sMAXIMUM_MEMORY=4GB
            -sSTACK_SIZE=8MB
            -sEXPORTED_FUNCTIONS=_ironfang_init,_ironfang_load_net,_ironfang_command,_malloc,_free
            -sEXPORTED_RUNTIME_METHODS=HEAPU8,stringToNewUTF8
            # a list of the library parts in the engine, which `./dev wasm` compares with NOTICE
            -Wl,--why-extract=${variant}.libs)
    endforeach()
    # The deployable engine folder: both modules, the worker, net.json and the versioned web net.
    configure_file(${CMAKE_SOURCE_DIR}/web/engine/ironfang-worker.js ${CMAKE_BINARY_DIR}/ironfang-worker.js COPYONLY)
    return()  # no native tests in this build
else()
    add_executable(ironfang src/main.cpp)
    target_link_libraries(ironfang PRIVATE ironfang_core)
    # The linker lists what it puts into the program. `./dev release` compares the list with NOTICE.
    if(NOT APPLE)
        target_link_options(ironfang PRIVATE LINKER:-Map=ironfang.map)
    endif()
endif()

# ---------------------------------------------------------------------------
# Tests: ctest --test-dir build
# ---------------------------------------------------------------------------
enable_testing()
foreach(t perft tt search uci)
    add_executable(${t}_test tests/${t}_test.cpp)
    target_link_libraries(${t}_test PRIVATE ironfang_core)
    target_compile_options(${t}_test PRIVATE -UNDEBUG)  # tests rely on assert()
    add_test(NAME ${t} COMMAND ${t}_test)
endforeach()
# tt_test asks for more memory than there is; the address sanitizer would end the program there.
set_tests_properties(tt PROPERTIES ENVIRONMENT "ASAN_OPTIONS=allocator_may_return_null=1")
add_test(NAME bench COMMAND ironfang bench 6)
set_tests_properties(bench PROPERTIES PASS_REGULAR_EXPRESSION "Bench: [1-9][0-9]* nodes")
