# Cross-compile a build for Linux on 64-bit ARM with the GCC cross compiler (Arch Linux: the package
# aarch64-linux-gnu-gcc):
#   cmake -S . -B build/arm -G Ninja --toolchain cmake/aarch64-linux.cmake
# The program uses the C and C++ libraries of the system it runs on, which must not be older than the cross
# compiler's. With qemu-user installed, ctest runs the tests in the emulator, with the cross compiler's own
# libraries.
set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR aarch64)

set(CMAKE_C_COMPILER aarch64-linux-gnu-gcc)
set(CMAKE_CXX_COMPILER aarch64-linux-gnu-g++)
set(CMAKE_ASM_COMPILER aarch64-linux-gnu-gcc)
# The library ironfang_core consists of link-time optimisation objects, which only GCC's own ar can index.
set(CMAKE_AR aarch64-linux-gnu-gcc-ar CACHE FILEPATH "Archiver")
set(CMAKE_RANLIB aarch64-linux-gnu-gcc-ranlib CACHE FILEPATH "Archive indexer")
set(CMAKE_FIND_ROOT_PATH /usr/aarch64-linux-gnu)
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)

# Every 64-bit ARM processor. The default of CMakeLists.txt, native, means the computer that compiles.
set(IRONFANG_MARCH armv8-a CACHE STRING "Value passed to -march")

if(NOT CMAKE_CROSSCOMPILING_EMULATOR)
    find_program(QEMU_AARCH64 qemu-aarch64)
    if(QEMU_AARCH64)
        set(CMAKE_CROSSCOMPILING_EMULATOR "${QEMU_AARCH64};-L;/usr/aarch64-linux-gnu")
    endif()
endif()
