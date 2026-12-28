# Cross-compile a Windows x86-64 build with llvm-mingw (clang + lld, UCRT):
#   cmake -S . -B build/win -G Ninja --toolchain cmake/mingw-w64.cmake
# The toolchain root defaults to .dev/llvm-mingw (unpacked release of mstorsjo/llvm-mingw,
# see docs/setup.md, "Releases"); override with -DLLVM_MINGW=<dir>.
# With Wine installed, ctest and ./dev run the .exe through it.
set(CMAKE_SYSTEM_NAME Windows)
set(CMAKE_SYSTEM_PROCESSOR x86_64)

if(NOT LLVM_MINGW)
    get_filename_component(LLVM_MINGW "${CMAKE_CURRENT_LIST_DIR}/../.dev/llvm-mingw" ABSOLUTE)
endif()
set(LLVM_MINGW "${LLVM_MINGW}" CACHE PATH "llvm-mingw toolchain root")
set(CMAKE_C_COMPILER "${LLVM_MINGW}/bin/x86_64-w64-mingw32-clang")
set(CMAKE_CXX_COMPILER "${LLVM_MINGW}/bin/x86_64-w64-mingw32-clang++")
set(CMAKE_ASM_COMPILER "${LLVM_MINGW}/bin/x86_64-w64-mingw32-clang")
set(CMAKE_RC_COMPILER "${LLVM_MINGW}/bin/x86_64-w64-mingw32-windres")
set(CMAKE_FIND_ROOT_PATH "${LLVM_MINGW}/x86_64-w64-mingw32")
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)

find_program(WINE_EXE wine)
if(WINE_EXE)
    set(CMAKE_CROSSCOMPILING_EMULATOR "${WINE_EXE}")
endif()
