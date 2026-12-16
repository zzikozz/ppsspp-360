# CMake toolchain file for PPSSPP Xbox 360 payload using xsdk + vulkan4xenon.
#
# Usage:
#   cmake -S . -B build-xbox360 -DCMAKE_TOOLCHAIN_FILE=cmake/Toolchains/xbox360-xsdk.cmake
#
# Requires: xsdk at XSDK_ROOT (default: /home/zakar/xsdk on WSL, or C:/Users/zakar/Desktop/xsdk)
#           xsdk toolchain at XSDK_TOOLCHAIN (default: $HOME/xsdk-gcc)
#           vulkan4xenon at ext/vulkan4xenon

set(CMAKE_SYSTEM_NAME Generic)
set(CMAKE_SYSTEM_PROCESSOR powerpc)
set(CMAKE_CROSSCOMPILING 1)

set(XBOX360 ON CACHE BOOL "Build the Xbox 360 port" FORCE)
set(XSDK TRUE CACHE BOOL "Build with xsdk" FORCE)

if(NOT DEFINED XSDK_ROOT)
    if(EXISTS "$ENV{HOME}/xsdk")
        set(XSDK_ROOT "$ENV{HOME}/xsdk")
    elseif(EXISTS "/mnt/c/Users/zakar/Desktop/xsdk")
        set(XSDK_ROOT "/mnt/c/Users/zakar/Desktop/xsdk")
    else()
        set(XSDK_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../ext/xsdk")
    endif()
endif()
get_filename_component(XSDK_ROOT "${XSDK_ROOT}" ABSOLUTE)

if(NOT DEFINED XSDK_TOOLCHAIN)
    set(XSDK_TOOLCHAIN "$ENV{HOME}/xsdk-gcc")
endif()
set(XSDK_PREFIX "${XSDK_TOOLCHAIN}/bin/powerpc-xsdk-elf-")

set(CMAKE_C_COMPILER "${XSDK_PREFIX}gcc")
set(CMAKE_CXX_COMPILER "${XSDK_PREFIX}g++")
set(CMAKE_ASM_COMPILER "${XSDK_PREFIX}gcc")
set(CMAKE_AR "${XSDK_PREFIX}ar")
set(CMAKE_RANLIB "${XSDK_PREFIX}ranlib")
set(CMAKE_OBJDUMP "${XSDK_PREFIX}objdump")

set(XENON_ARCH_FLAGS "-mcpu=cell -mno-altivec -fno-pic -ffixed-r14 -ffixed-r15 -ffixed-r16 -ffixed-r17 -ffixed-r18 -ffixed-r19 -ffixed-r20 -ffixed-r21 -ffixed-r22 -ffixed-r23 -ffixed-r24 -ffixed-r25 -ffixed-r26 -ffixed-r27 -ffixed-r28 -ffixed-r29 -ffixed-r30 -ffixed-r31")
set(CMAKE_C_FLAGS_INIT "${XENON_ARCH_FLAGS} -D_XBOX -D__XSDK__ -DXSDK -ffunction-sections -fdata-sections")
set(CMAKE_CXX_FLAGS_INIT "${XENON_ARCH_FLAGS} -D_XBOX -D__XSDK__ -DXSDK -DNO_MMAP -ffunction-sections -fdata-sections")
set(CMAKE_ASM_FLAGS_INIT "-mcpu=cell -Wa,-mregnames -D_XBOX -D__XSDK__")

set(CMAKE_C_STANDARD_INCLUDE_DIRECTORIES "${XSDK_ROOT}/include")
set(CMAKE_CXX_STANDARD_INCLUDE_DIRECTORIES "${XSDK_ROOT}/include")

# xsdk titles link with xsdk.ld and libxsdk.a; PPSSPP will use its own linker script later.
set(CMAKE_EXE_LINKER_FLAGS_INIT "${XENON_ARCH_FLAGS} -static -nostdlib -T${XSDK_ROOT}/src/xsdk.ld -Wl,--gc-sections")

set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)
set(CMAKE_FIND_ROOT_PATH "${XSDK_TOOLCHAIN}/powerpc-xsdk-elf")
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)

set(CMAKE_DL_LIBS "")
set(BUILD_SHARED_LIBS OFF CACHE BOOL "Build shared libraries" FORCE)
# No desktop OpenGL/Vulkan on Xbox 360 (vulkan4xenon is a separate thin3d backend).
set(NO_OPENGL ON CACHE BOOL "" FORCE)
# armips is a build-time tool; its bundled ghc::filesystem doesn't match the source
# under the cross toolchain, so use the toolchain's std::filesystem instead.
set(ARMIPS_USE_STD_FILESYSTEM ON CACHE BOOL "" FORCE)
set(CMAKE_HAVE_LIBC_PTHREAD 1)
set(ENV{PKG_CONFIG_LIBDIR} "${XSDK_TOOLCHAIN}/powerpc-xsdk-elf/lib/pkgconfig")
set(ENV{PKG_CONFIG_PATH} "")

set(XSDK_LINK_LIBRARIES "-Wl,--start-group <LINK_LIBRARIES> -lstdc++ -lsupc++ ${XSDK_ROOT}/build/libxsdk.a -lc -lm -lgcc -Wl,--end-group")
set(CMAKE_C_LINK_EXECUTABLE
    "<CMAKE_C_COMPILER> <FLAGS> <CMAKE_C_LINK_FLAGS> <LINK_FLAGS> <OBJECTS> -o <TARGET> ${XSDK_LINK_LIBRARIES}")
set(CMAKE_CXX_LINK_EXECUTABLE
    "<CMAKE_CXX_COMPILER> <FLAGS> <CMAKE_CXX_LINK_FLAGS> <LINK_FLAGS> <OBJECTS> -o <TARGET> ${XSDK_LINK_LIBRARIES}")

function(xsdk_add_xex target)
    cmake_parse_arguments(PARSE_ARGV 1 XEX "" "TITLE_ID;NAME;VERSION" "")
    set(options)
    if(DEFINED XEX_TITLE_ID)
        list(APPEND options --title-id "${XEX_TITLE_ID}")
    endif()
    if(DEFINED XEX_NAME)
        list(APPEND options --title-name "${XEX_NAME}")
    endif()
    if(DEFINED XEX_VERSION)
        list(APPEND options --version "${XEX_VERSION}")
    endif()
    add_custom_command(TARGET ${target} POST_BUILD
        COMMAND sh -c "'${CMAKE_OBJDUMP}' -d '$<TARGET_FILE:${target}>' | python3 '${XSDK_ROOT}/tools/xenia_scan.py' || true"
        COMMAND python3 "${XSDK_ROOT}/tools/elf2xex.py" ${options}
            "$<TARGET_FILE:${target}>" "$<TARGET_FILE_DIR:${target}>/${target}.xex"
        VERBATIM)
endfunction()
