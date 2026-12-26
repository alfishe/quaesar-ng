cmake_minimum_required(VERSION 3.16 FATAL_ERROR)

# qemu-uae: QEMU's PowerPC core as a shared library, loaded at run time by libs/uae_lib/qemuvga/qemu.cpp.
# Included only with -DPPC=ON. Provides qemu_uae_deploy(<target>).

set(QEMU_UAE_REPOSITORY "https://github.com/BlitterStudio/amiberry-qemu-uae.git")
set(QEMU_UAE_COMMIT "a8361698d3463ff08e1e10bcd557196d6a10a7a6")  # QEMU 11.2.0, library interface 3.8

set(QEMU_UAE_LIBRARY "" CACHE FILEPATH "Ready-made qemu-uae library (empty = build it)")
set(QEMU_UAE_SOURCE_DIR "" CACHE PATH "Local checkout of amiberry-qemu-uae (empty = clone it)")
set(QEMU_UAE_TARBALL "" CACHE FILEPATH "Local qemu-11.2.0.tar.xz (empty = download it)")
set(QEMU_UAE_JOBS "" CACHE STRING "Parallel jobs of the QEMU build (empty = all processors)")

if (APPLE)
    set(QEMU_UAE_NAME "qemu-uae.dylib")
elseif (CMAKE_SYSTEM_NAME STREQUAL "Linux")
    set(QEMU_UAE_NAME "qemu-uae.so")
else()
    message(FATAL_ERROR "PPC=ON is supported on macOS and Linux only, not on ${CMAKE_SYSTEM_NAME}. "
        "Configure with -DPPC=OFF.")
endif()

if (QEMU_UAE_LIBRARY)
    if (NOT EXISTS "${QEMU_UAE_LIBRARY}" OR IS_DIRECTORY "${QEMU_UAE_LIBRARY}")
        message(FATAL_ERROR "PPC=ON: QEMU_UAE_LIBRARY is not a file: ${QEMU_UAE_LIBRARY}")
    endif()
    message(STATUS "PPC: using ${QEMU_UAE_LIBRARY}")
else()
    # The library must have the architecture of the emulator, and its build script knows only the host's.
    if (CMAKE_CROSSCOMPILING)
        message(FATAL_ERROR "PPC=ON: qemu-uae cannot be cross-compiled here. Set QEMU_UAE_LIBRARY.")
    endif()
    if (APPLE AND CMAKE_OSX_ARCHITECTURES AND NOT CMAKE_OSX_ARCHITECTURES STREQUAL CMAKE_HOST_SYSTEM_PROCESSOR)
        message(FATAL_ERROR "PPC=ON: qemu-uae is built for ${CMAKE_HOST_SYSTEM_PROCESSOR} only, not for "
            "\"${CMAKE_OSX_ARCHITECTURES}\". Set QEMU_UAE_LIBRARY.")
    endif()

    # Collect everything that is missing, so that one message names it all.
    set(_missing "")
    set(_path "$ENV{PATH}")
    macro(qemu_uae_need var what)
        find_program(${var} NAMES ${ARGN})
        mark_as_advanced(${var})
        if (${var})
            # CMake also searches outside of PATH (Homebrew, when started from an IDE); the build script does not.
            get_filename_component(_dir "${${var}}" DIRECTORY)
            string(APPEND _path ":${_dir}")
        else()
            list(APPEND _missing "${what}")
        endif()
    endmacro()
    qemu_uae_need(QEMU_UAE_BASH "bash" bash)
    qemu_uae_need(QEMU_UAE_CC "a C compiler (cc)" cc)
    qemu_uae_need(QEMU_UAE_NINJA "ninja" ninja ninja-build)
    qemu_uae_need(QEMU_UAE_PATCH_TOOL "patch" patch)
    qemu_uae_need(QEMU_UAE_XZ "xz" xz)
    qemu_uae_need(QEMU_UAE_SHA "sha256sum or shasum" sha256sum shasum)
    qemu_uae_need(QEMU_UAE_PKG_CONFIG "pkg-config" pkg-config pkgconf)
    if (NOT QEMU_UAE_SOURCE_DIR)
        qemu_uae_need(QEMU_UAE_GIT "git (or QEMU_UAE_SOURCE_DIR)" git)
    endif()
    if (NOT QEMU_UAE_TARBALL)
        qemu_uae_need(QEMU_UAE_DOWNLOADER "curl or wget (or QEMU_UAE_TARBALL)" curl wget)
    endif()

    # QEMU 11.2 takes the first suitable interpreter of this list from PATH
    set(_python "")
    foreach(_name python3 python python3.15 python3.14 python3.13 python3.12)
        if (NOT _python)
            execute_process(
                COMMAND "${CMAKE_COMMAND}" -E env "PATH=${_path}" "${_name}" -c "import sys, venv, ensurepip; sys.exit(sys.version_info < (3, 12))"
                RESULT_VARIABLE _result OUTPUT_QUIET ERROR_QUIET)
            if (_result EQUAL 0)
                set(_python "${_name}")
            endif()
        endif()
    endforeach()
    if (NOT _python)
        list(APPEND _missing "Python 3.12 or newer with the venv module")
    endif()

    if (QEMU_UAE_PKG_CONFIG)
        foreach(_module glib-2.0 zlib)
            execute_process(COMMAND "${QEMU_UAE_PKG_CONFIG}" --exists "${_module}" RESULT_VARIABLE _result)
            if (NOT _result EQUAL 0)
                list(APPEND _missing "the development files of ${_module}")
            endif()
        endforeach()
    endif()

    if (_missing)
        string(REPLACE ";" "\n  - " _missing "${_missing}")
        message(FATAL_ERROR "PPC=ON builds the qemu-uae library. Missing on this computer:\n  - ${_missing}\n"
            "Install these, set QEMU_UAE_LIBRARY to a ready-made library, or configure with -DPPC=OFF. "
            "See docs/09-build-system.md.")
    endif()

    if (QEMU_UAE_TARBALL AND NOT EXISTS "${QEMU_UAE_TARBALL}")
        message(FATAL_ERROR "PPC=ON: QEMU_UAE_TARBALL does not exist: ${QEMU_UAE_TARBALL}")
    endif()
    if (QEMU_UAE_SOURCE_DIR)
        if (NOT EXISTS "${QEMU_UAE_SOURCE_DIR}/build-qemu-uae-plugin.sh")
            message(FATAL_ERROR "PPC=ON: no build-qemu-uae-plugin.sh in QEMU_UAE_SOURCE_DIR: ${QEMU_UAE_SOURCE_DIR}")
        endif()
        set(_source SOURCE_DIR "${QEMU_UAE_SOURCE_DIR}" DOWNLOAD_COMMAND "")
    else()
        set(_source GIT_REPOSITORY "${QEMU_UAE_REPOSITORY}" GIT_TAG "${QEMU_UAE_COMMIT}")
    endif()

    set(_work "${CMAKE_BINARY_DIR}/qemu_uae/work")
    # --clean: the script cannot patch a source tree a second time, and the step runs again when an option changes.
    set(_command "${QEMU_UAE_BASH}" <SOURCE_DIR>/build-qemu-uae-plugin.sh --clean --work-dir "${_work}")
    if (QEMU_UAE_TARBALL)
        list(APPEND _command --tarball "${QEMU_UAE_TARBALL}")
    endif()
    if (QEMU_UAE_JOBS)
        list(APPEND _command --jobs "${QEMU_UAE_JOBS}")
    endif()

    include(ExternalProject)
    ExternalProject_Add(qemu_uae
        PREFIX "${CMAKE_BINARY_DIR}/qemu_uae"
        ${_source}
        UPDATE_COMMAND ""
        CONFIGURE_COMMAND ""
        # The script downloads QEMU (180 MB), checks its SHA-256, applies the patches and builds.
        BUILD_COMMAND "${CMAKE_COMMAND}" -E env "PATH=${_path}" "QEMU_UAE_NINJA=${QEMU_UAE_NINJA}"
            ${_command}
        BUILD_BYPRODUCTS "${_work}/${QEMU_UAE_NAME}"
        BUILD_IN_SOURCE FALSE
        INSTALL_COMMAND ""
        USES_TERMINAL_DOWNLOAD TRUE
        USES_TERMINAL_BUILD TRUE
    )
    set(QEMU_UAE_BUILT_LIBRARY "${_work}/${QEMU_UAE_NAME}")
    message(STATUS "PPC: qemu-uae will be built (${QEMU_UAE_COMMIT})")
endif()

# Copies the library next to the executable; a changed library links the executable again.
function(qemu_uae_deploy target)
    if (QEMU_UAE_LIBRARY)
        set(library "${QEMU_UAE_LIBRARY}")
    else()
        set(library "${QEMU_UAE_BUILT_LIBRARY}")
        add_dependencies(${target} qemu_uae)
    endif()
    set_property(TARGET ${target} APPEND PROPERTY LINK_DEPENDS "${library}")
    add_custom_command(TARGET ${target} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${library}" "$<TARGET_FILE_DIR:${target}>/${QEMU_UAE_NAME}"
        VERBATIM
    )
endfunction()
