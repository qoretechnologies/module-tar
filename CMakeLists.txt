cmake_minimum_required(VERSION 3.5.0)

project(qore-tar-module)

set(VERSION_MAJOR 1)
set(VERSION_MINOR 4)
set(VERSION_PATCH 2)

set(PROJECT_VERSION "${VERSION_MAJOR}.${VERSION_MINOR}.${VERSION_PATCH}")

if (${CMAKE_VERSION} VERSION_GREATER_EQUAL "3.12.0")
    cmake_policy(SET CMP0074 NEW)

    if (${CMAKE_VERSION} VERSION_GREATER_EQUAL "3.18.0")
        cmake_policy(SET CMP0053 NEW)
    endif()
endif()

cmake_policy(SET CMP0042 NEW)

if (UNIX AND NOT APPLE)
    set(LINUX TRUE)
endif()

find_package(Qore 2.0 REQUIRED)
include(GNUInstallDirs)

# Find libarchive (required) and make sure the one that is linked has every compression write filter the module uses
# (gzip, zstd, lz4, bzip2, xz) built in with ARCHIVE_OK, never relying on an external compressor program.  On macOS
# this prefers a package manager's libarchive (MacPorts/Homebrew) over the filter-less system one; on Linux it uses
# the libarchive that find_package finds, unchanged.
list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")
include(LibArchiveWithFilters)

# Find OpenSSL for encryption support
find_package(OpenSSL)

# Check for C++11.
include(CheckCXXCompilerFlag)
CHECK_CXX_COMPILER_FLAG("-std=c++11" COMPILER_SUPPORTS_CXX11)
if(COMPILER_SUPPORTS_CXX11)
    set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -std=c++11")
else()
    message(FATAL_ERROR "The compiler ${CMAKE_CXX_COMPILER} has no C++11 support. Please use a different C++ compiler.")
endif()

set(CMAKE_POSITION_INDEPENDENT_CODE ON)

set(QPP_SRC
    src/QC_TarLimits.qpp
    src/QC_TarFile.qpp
    src/QC_TarEntry.qpp
    src/QC_TarInputStream.qpp
    src/QC_TarOutputStream.qpp
)

set(CPP_SRC
    src/tar-module.cpp
    src/TarLimits.cpp
    src/TarLock.cpp
    src/TarReader.cpp
    src/TarSource.cpp
    src/QoreTarFile.cpp
    src/TarInputStream.cpp
    src/TarOutputStream.cpp
)

qore_wrap_qpp_value(QPP_SOURCES METALIST QPP_META_SRC ${QPP_SRC})

foreach (it ${QPP_SOURCES})
    GET_FILENAME_COMPONENT(_outfile ${it} NAME_WE)
    set(QPP_DOX ${QPP_DOX} ${CMAKE_CURRENT_BINARY_DIR}/${_outfile}.dox.h)
endforeach()

set(module_name "tar")

set(QMOD
    qlib/TarDataProvider
)

set(QORE_DOX_TMPL_SRC
  docs/mainpage.dox.tmpl
    docs/guide-tarcompression.dox.tmpl
    docs/guide-tardataprovider.dox.tmpl
    docs/guide-tarentryinfo.dox.tmpl
    docs/guide-tarerrors.dox.tmpl
    docs/guide-tarformats.dox.tmpl
    docs/guide-tarlimits.dox.tmpl
    docs/guide-tarqtar.dox.tmpl
    docs/guide-tarquickstart.dox.tmpl
    docs/guide-tarreleasenotes.dox.tmpl
    docs/guide-tarutilityfunctions.dox.tmpl
)

add_library(${module_name} MODULE ${CPP_SRC} ${QPP_SOURCES})

include_directories(${CMAKE_SOURCE_DIR}/src)
include_directories(${LibArchive_INCLUDE_DIRS})
target_include_directories(${module_name} PRIVATE $<BUILD_INTERFACE:${CMAKE_CURRENT_BINARY_DIR}/include>)

add_custom_target(QORE_INC_FILES DEPENDS ${QORE_INC_SRC})
add_dependencies(${module_name} QORE_INC_FILES)

target_link_libraries(${module_name} ${LibArchive_LIBRARIES} ${QORE_LIBRARY})

# Link CoreFoundation on macOS for Unicode normalization support
if(APPLE)
    target_link_libraries(${module_name} "-framework CoreFoundation")
endif()

if(OPENSSL_FOUND)
    target_compile_definitions(${module_name} PRIVATE HAVE_OPENSSL)
    target_include_directories(${module_name} PRIVATE ${OPENSSL_INCLUDE_DIR})
    target_link_libraries(${module_name} ${OPENSSL_LIBRARIES})
endif()

set(MODULE_DOX_INPUT ${CMAKE_CURRENT_BINARY_DIR}/mainpage.dox ${QPP_DOX})

if (DEFINED ENV{DOXYGEN_EXECUTABLE})
    set(DOXYGEN_EXECUTABLE $ENV{DOXYGEN_EXECUTABLE})
endif()

set(DOXYGEN_IMAGE_PATH "${CMAKE_SOURCE_DIR}/docs/images" CACHE STRING "Doxygen image path" FORCE)
file(MAKE_DIRECTORY "${CMAKE_BINARY_DIR}/images")
file(MAKE_DIRECTORY "${CMAKE_BINARY_DIR}/doxygen/qlib/TarDataProvider")
file(WRITE
    "${CMAKE_BINARY_DIR}/doxygen/qlib/TarDataProvider/tar-logo.svg.dox.h"
    "/** @file tar-logo.svg.dox.h\n    @brief TAR DataProvider logo file.\n*/\n"
)
list(APPEND MODULE_DOX_INPUT
    ${CMAKE_CURRENT_BINARY_DIR}/guide-tarcompression.dox
    ${CMAKE_CURRENT_BINARY_DIR}/guide-tardataprovider.dox
    ${CMAKE_CURRENT_BINARY_DIR}/guide-tarentryinfo.dox
    ${CMAKE_CURRENT_BINARY_DIR}/guide-tarerrors.dox
    ${CMAKE_CURRENT_BINARY_DIR}/guide-tarformats.dox
    ${CMAKE_CURRENT_BINARY_DIR}/guide-tarlimits.dox
    ${CMAKE_CURRENT_BINARY_DIR}/guide-tarqtar.dox
    ${CMAKE_CURRENT_BINARY_DIR}/guide-tarquickstart.dox
    ${CMAKE_CURRENT_BINARY_DIR}/guide-tarreleasenotes.dox
    ${CMAKE_CURRENT_BINARY_DIR}/guide-tarutilityfunctions.dox
)
set(QORE_DOXYGEN_IMAGES
    "${CMAKE_SOURCE_DIR}/qlib/TarDataProvider/tar-logo.svg"
)
qore_external_binary_module(${module_name} ${PROJECT_VERSION})

qore_dist(${PROJECT_VERSION})

qore_user_modules("${QMOD}")
qore_external_user_module("qlib/TarDataProvider" "")

# Reconcile the installed i18n catalog root against the fragments these modules
# currently own.  Installing catalogs is otherwise additive: a fragment installed by
# an earlier generation of these sources survives every later install, is still
# discovered, and makes catalog composition fail as soon as the current generation
# describes the same app differently.
#
# This must come after every call above that installs catalogs, both because those
# calls record the fragment set and because install() rules run in declaration order,
# which is what publishes the manifest after the fragments it describes.  Removals are
# scoped to this project, so fragments Qore and other products install into the same
# shared catalog root are untouched.  Guarded because the helper arrived in Qore 2.3.
if (COMMAND qore_finalize_catalog_install)
    qore_finalize_catalog_install()
endif()

# install qpp metadata files
if (COMMAND qore_install_qpp_metadata)
    qore_install_qpp_metadata(${module_name} ${QPP_META_SRC})
else()
    install(FILES ${QPP_META_SRC}
            DESTINATION ${CMAKE_INSTALL_DATADIR}/qore/metadata)
endif()

qore_config_info()

# install CLI tool
install(PROGRAMS bin/qtar DESTINATION ${CMAKE_INSTALL_BINDIR})

if (DOXYGEN_FOUND)
    qore_wrap_dox(QORE_DOX_SRC ${QORE_DOX_TMPL_SRC})
    add_custom_target(QORE_MOD_DOX_FILES DEPENDS ${QORE_DOX_SRC})
    add_custom_target(TAR_CHECK_DOX_INPUTS
        COMMAND ${CMAKE_COMMAND}
            "-DDOX_INPUTS=${MODULE_DOX_INPUT}"
            -P "${CMAKE_SOURCE_DIR}/cmake/CheckDoxInputs.cmake"
        COMMENT "Verifying Doxygen input files"
        VERBATIM
    )
    add_dependencies(TAR_CHECK_DOX_INPUTS ${module_name} QORE_MOD_DOX_FILES)
    add_dependencies(docs-module QORE_MOD_DOX_FILES TAR_CHECK_DOX_INPUTS)
endif()

# Resolve links between the native API and all companion user modules.
if (DOXYGEN_FOUND)
    qore_binary_module_two_phase_docs(${module_name} "TarDataProvider")
    if (TARGET docs-module-final)
        add_dependencies(docs-module-final TAR_CHECK_DOX_INPUTS)
    endif()
endif()
