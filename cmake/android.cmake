# Cross-compile a build for Android on 64-bit ARM with the Android NDK (clang + lld):
#   cmake -S . -B build/android -G Ninja --toolchain cmake/android.cmake
# The NDK is expected in .dev/android-ndk (docs/setup.md, "Releases"); -DANDROID_NDK=<dir> names another place.
#
# The program uses only the system libraries that every Android has, and contains the C++ library. Such a
# program is started by Android's own loader, which this computer does not have. For the tests, add
# -DCMAKE_EXE_LINKER_FLAGS=-static: the same code, linked together with Android's C library, runs in the
# emulator qemu-user, and ctest uses it.
set(CMAKE_SYSTEM_NAME Android)
# Android 10. Older versions have no fast thread-local variables, and before Android 9 no aligned_alloc.
set(CMAKE_SYSTEM_VERSION 29)
set(CMAKE_ANDROID_ARCH_ABI arm64-v8a)
set(CMAKE_ANDROID_STL_TYPE c++_static)

if(NOT ANDROID_NDK)
    get_filename_component(ANDROID_NDK "${CMAKE_CURRENT_LIST_DIR}/../.dev/android-ndk" ABSOLUTE)
endif()
set(ANDROID_NDK "${ANDROID_NDK}" CACHE PATH "Android NDK root")
set(CMAKE_ANDROID_NDK "${ANDROID_NDK}")
# CMake's test programs are configured separately and have to find the same NDK.
list(APPEND CMAKE_TRY_COMPILE_PLATFORM_VARIABLES ANDROID_NDK)

# Without this, CMake's own Android settings choose RelWithDebInfo, which CMakeLists.txt gives no flags.
set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type")

# Every 64-bit ARM processor. The default of CMakeLists.txt, native, means the computer that compiles.
set(IRONFANG_MARCH armv8-a CACHE STRING "Value passed to -march")

if(NOT CMAKE_CROSSCOMPILING_EMULATOR)
    find_program(QEMU_AARCH64 qemu-aarch64)
    if(QEMU_AARCH64)
        set(CMAKE_CROSSCOMPILING_EMULATOR "${QEMU_AARCH64}")
    endif()
endif()
