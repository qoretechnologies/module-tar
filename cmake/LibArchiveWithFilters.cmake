# Copyright (C) 2026 Qore Technologies, s.r.o.
# LibArchiveWithFilters.cmake
#
# Selects a libarchive that has every compression write filter the tar module uses (gzip, zstd, lz4, bzip2, xz) built
# in.  A filter must be added with ARCHIVE_OK; ARCHIVE_WARN, which means libarchive would spawn an external compressor
# program, is rejected: sandboxed Qore code must never run external programs, and the output would otherwise depend on
# PATH.
#
# Candidates, in order:
#   - the library the builder chose explicitly (LibArchive_LIBRARY / LibArchive_INCLUDE_DIR / LibArchive_ROOT), if any;
#     when one is given it is the only candidate, so the builder's choice is honoured and, if it fails the probe, the
#     fatal error names it;
#   - otherwise, on macOS, a package manager's libarchive (MacPorts in /opt/local, Homebrew), which has the write
#     filters, before the system one in /usr/lib (which does not);
#   - the libarchive that find_package(LibArchive) finds (on Linux the normal system libarchive, which normally passes).
#     find_package is called without REQUIRED, so a host where it finds nothing simply contributes no candidate instead
#     of failing here with an unhelpful message; the final fatal error below reports that no libarchive was found.
#
# Each candidate is compiled and run with its own result variables and build directory, so a candidate is always built
# and run against its own libarchive.  A candidate's library value is kept whole (a single variable per candidate, not
# a shared list), so a list-valued library such as a static "libarchive.a;libz.so" keeps every entry.
#
# The probe cannot run in every environment.  Two controls cover that without silently accepting an unverified library
# on a normal build:
#   - CMAKE_CROSSCOMPILING: the probe cannot be run for the target, so the write filters are not checked; a warning is
#     emitted and the find_package libarchive is accepted (on Linux the same library as before, so no worse).
#   - TAR_SKIP_LIBARCHIVE_PROBE (default OFF): skips the probe entirely, reports the filters as unverified and accepts
#     the find_package libarchive.
# In a normal (non-cross) build where a candidate compiles but the probe binary cannot be executed (for example a
# sandboxed or non-executable build directory) and the skip is off, configuration stops with a fatal error that says
# the probe could not be run and points at TAR_SKIP_LIBARCHIVE_PROBE.
#
# If no available libarchive passes the probe, configuration stops with a fatal error naming the write filters that are
# missing and the libraries that were tried.
#
# On success this sets, in the including scope:
#   LibArchive_INCLUDE_DIRS  - the include directory of the selected libarchive
#   LibArchive_LIBRARIES     - the library (or libraries) of the selected libarchive

set(_TAR_REQUIRED_WRITE_FILTERS gzip zstd lz4 bzip2 xz)

option(TAR_SKIP_LIBARCHIVE_PROBE
    "Skip the libarchive write-filter probe and accept the discovered libarchive unverified"
    OFF)

# Probe one libarchive (given a unique id, its include dir and its library or libraries).  Sets ${_ok_var} TRUE when
# every required write filter returns ARCHIVE_OK; otherwise sets ${_detail_var} to a human-readable reason and, when
# the probe compiled but its program could not be executed, sets ${_norun_var} TRUE so the caller can tell that case
# apart from genuinely missing filters.
function(_tar_probe_libarchive _id _inc _lib _ok_var _detail_var _norun_var)
    set(${_ok_var} FALSE PARENT_SCOPE)
    set(${_detail_var} "" PARENT_SCOPE)
    set(${_norun_var} FALSE PARENT_SCOPE)
    if (NOT _inc OR NOT _lib)
        set(${_detail_var} "no libarchive header or library found" PARENT_SCOPE)
        return()
    endif()

    # Give each candidate its own result variables and build directory so it is always compiled and run against its
    # own libarchive: try_run caches its compile and run results in the named variables, so distinct names (one id per
    # candidate) and a per-candidate build directory keep the candidates independent.
    unset(_compile_result CACHE)
    unset(_run_result CACHE)
    set(_bindir "${CMAKE_BINARY_DIR}/libarchive-filter-probe-${_id}")
    try_run(_run_result _compile_result
        "${_bindir}"
        "${CMAKE_CURRENT_LIST_DIR}/libarchive_filter_probe.c"
        CMAKE_FLAGS "-DINCLUDE_DIRECTORIES=${_inc}"
        LINK_LIBRARIES "${_lib}"
        COMPILE_OUTPUT_VARIABLE _compile_output
        RUN_OUTPUT_VARIABLE _run_output)

    if (NOT _compile_result)
        set(${_detail_var} "the probe did not compile or link against this libarchive" PARENT_SCOPE)
        return()
    endif()
    # try_run sets the run-result variable to "FAILED_TO_RUN" when the program was built but could not be executed, and
    # to the program's exit code when it ran.  Distinguish the two: a could-not-run is not missing filters.
    if (_run_result STREQUAL "FAILED_TO_RUN")
        set(${_detail_var} "the libarchive filter probe could not be run" PARENT_SCOPE)
        set(${_norun_var} TRUE PARENT_SCOPE)
        return()
    endif()
    if (NOT _run_result EQUAL 0)
        string(STRIP "${_run_output}" _run_output)
        string(REPLACE "\n" " " _run_output "${_run_output}")
        if (_run_output STREQUAL "")
            set(${_detail_var} "the libarchive filter probe could not be run" PARENT_SCOPE)
            set(${_norun_var} TRUE PARENT_SCOPE)
        else()
            set(${_detail_var} "missing write filters: ${_run_output}" PARENT_SCOPE)
        endif()
        return()
    endif()

    set(${_ok_var} TRUE PARENT_SCOPE)
endfunction()

# Fatal error for the case where no libarchive was found at all.
macro(_tar_fatal_no_library)
    message(FATAL_ERROR
        "No libarchive was found for the tar module.\n"
        "On macOS install MacPorts libarchive (sudo port install libarchive) or Homebrew libarchive "
        "(brew install libarchive); on Linux install a libarchive built with gzip, zstd, lz4, bzip2 and xz support, "
        "or set LibArchive_ROOT or LibArchive_LIBRARY to point at one.")
endmacro()

# Append a candidate as its own numbered variables so a list-valued library stays whole.
set(_tar_ncand 0)
macro(_tar_add_candidate _lbl _inc _lib)
    set(_tar_cand_label_${_tar_ncand} "${_lbl}")
    set(_tar_cand_inc_${_tar_ncand} "${_inc}")
    set(_tar_cand_lib_${_tar_ncand} "${_lib}")
    math(EXPR _tar_ncand "${_tar_ncand} + 1")
endmacro()

# Resolve a package-manager prefix to an include dir and a library and add it as a candidate.
macro(_tar_add_prefix_candidate _label _prefix)
    set(_cand_inc "_cand_inc-NOTFOUND")
    set(_cand_lib "_cand_lib-NOTFOUND")
    find_path(_cand_inc NAMES archive.h PATHS "${_prefix}/include" NO_DEFAULT_PATH)
    find_library(_cand_lib NAMES archive libarchive PATHS "${_prefix}/lib" NO_DEFAULT_PATH)
    if (_cand_inc AND _cand_lib)
        _tar_add_candidate("${_label} (${_prefix})" "${_cand_inc}" "${_cand_lib}")
    endif()
    unset(_cand_inc CACHE)
    unset(_cand_lib CACHE)
endmacro()

# Detect the builder's explicit libarchive choice BEFORE find_package, and do it on every configure so that a
# corrected -DLibArchive_LIBRARY in the same build folder takes effect.  find_package fills LibArchive_LIBRARY and
# LibArchive_INCLUDE_DIR itself, so its last result is remembered below in _TAR_LIBARCHIVE_FP_LIB /
# _TAR_LIBARCHIVE_FP_INC: a value that is set and differs from that remembered result is the builder's, not
# find_package's own value carried over in the cache.  LibArchive_ROOT is only ever an input to find_package, so it is
# the builder's whenever it is set.
set(_tar_builder_lib "")
set(_tar_builder_inc "")
set(_tar_builder_root "")
if (DEFINED LibArchive_LIBRARY AND LibArchive_LIBRARY
        AND NOT LibArchive_LIBRARY STREQUAL "${_TAR_LIBARCHIVE_FP_LIB}")
    set(_tar_builder_lib "${LibArchive_LIBRARY}")
endif()
if (DEFINED LibArchive_INCLUDE_DIR AND LibArchive_INCLUDE_DIR
        AND NOT LibArchive_INCLUDE_DIR STREQUAL "${_TAR_LIBARCHIVE_FP_INC}")
    set(_tar_builder_inc "${LibArchive_INCLUDE_DIR}")
endif()
if (DEFINED LibArchive_ROOT AND LibArchive_ROOT)
    set(_tar_builder_root "${LibArchive_ROOT}")
endif()

set(_tar_builder_choice FALSE)
if (_tar_builder_lib OR _tar_builder_inc OR _tar_builder_root)
    set(_tar_builder_choice TRUE)
endif()

# find_package gives the default/system libarchive (honouring any builder LibArchive_ROOT / LibArchive_LIBRARY).  No
# REQUIRED: a host where nothing is found contributes no candidate and the final fatal error reports it.
find_package(LibArchive)

# Remember find_package's own result so the next configure can tell it from a builder override, but only when the
# builder chose nothing this time: otherwise a builder override would be stored and mistaken for find_package's value
# on the following configure.
if (NOT _tar_builder_choice)
    set(_TAR_LIBARCHIVE_FP_LIB "${LibArchive_LIBRARY}" CACHE INTERNAL "last find_package libarchive library")
    set(_TAR_LIBARCHIVE_FP_INC "${LibArchive_INCLUDE_DIR}" CACHE INTERNAL "last find_package libarchive include dir")
endif()

# the library accepted without probing (cross build or skip): the builder's explicit library if given, else the one
# find_package found.
set(_tar_accept_inc "")
set(_tar_accept_lib "")
if (_tar_builder_lib)
    set(_tar_accept_lib "${_tar_builder_lib}")
    if (_tar_builder_inc)
        set(_tar_accept_inc "${_tar_builder_inc}")
    else()
        set(_tar_accept_inc "${LibArchive_INCLUDE_DIRS}")
    endif()
elseif (LibArchive_FOUND)
    set(_tar_accept_lib "${LibArchive_LIBRARIES}")
    set(_tar_accept_inc "${LibArchive_INCLUDE_DIRS}")
endif()

# TAR_SKIP_LIBARCHIVE_PROBE: accept the discovered libarchive without checking the filters.
if (TAR_SKIP_LIBARCHIVE_PROBE)
    if (NOT _tar_accept_lib)
        _tar_fatal_no_library()
    endif()
    set(LibArchive_INCLUDE_DIRS "${_tar_accept_inc}")
    set(LibArchive_LIBRARIES "${_tar_accept_lib}")
    message(STATUS
        "tar: libarchive write filters unverified: the probe was skipped (TAR_SKIP_LIBARCHIVE_PROBE is set): "
        "${_tar_accept_lib}")
    return()
endif()

# Cross build: the probe cannot be run for the target, so the filters cannot be checked here.  Do not fail; warn and
# accept the find_package libarchive (on Linux the same library as before).
if (CMAKE_CROSSCOMPILING)
    if (NOT _tar_accept_lib)
        _tar_fatal_no_library()
    endif()
    set(LibArchive_INCLUDE_DIRS "${_tar_accept_inc}")
    set(LibArchive_LIBRARIES "${_tar_accept_lib}")
    message(WARNING
        "tar: libarchive write filters not checked: cross build; accepting the discovered libarchive "
        "(${_tar_accept_lib}).  Make sure it provides the ${_TAR_REQUIRED_WRITE_FILTERS} write filters.")
    return()
endif()

# Build the candidate list.
if (_tar_builder_choice)
    # honour the builder's explicit choice: probe only it
    _tar_add_candidate("builder-specified" "${_tar_accept_inc}" "${_tar_accept_lib}")
else()
    if (APPLE)
        # package-manager libarchive (with the write filters) is preferred over the system libarchive
        _tar_add_prefix_candidate("MacPorts" "/opt/local")
        _tar_add_prefix_candidate("Homebrew" "/opt/homebrew/opt/libarchive")
        _tar_add_prefix_candidate("Homebrew" "/usr/local/opt/libarchive")
        if (DEFINED ENV{HOMEBREW_PREFIX})
            _tar_add_prefix_candidate("Homebrew" "$ENV{HOMEBREW_PREFIX}/opt/libarchive")
        endif()
    endif()
    # the libarchive that find_package found (system on macOS, the normal one on Linux), only if it was found
    if (LibArchive_FOUND)
        _tar_add_candidate("find_package" "${LibArchive_INCLUDE_DIRS}" "${LibArchive_LIBRARIES}")
    endif()
endif()

set(_tar_selected FALSE)
set(_tar_tried_report "")
set(_tar_any_norun FALSE)
set(_tar_i 0)
while (_tar_i LESS _tar_ncand)
    set(_label "${_tar_cand_label_${_tar_i}}")
    set(_inc "${_tar_cand_inc_${_tar_i}}")
    set(_lib "${_tar_cand_lib_${_tar_i}}")

    _tar_probe_libarchive("${_tar_i}" "${_inc}" "${_lib}" _ok _detail _norun)
    if (_ok)
        set(LibArchive_INCLUDE_DIRS "${_inc}")
        set(LibArchive_LIBRARIES "${_lib}")
        set(_tar_selected TRUE)
        message(STATUS "tar: using ${_label} libarchive with the required write filters: ${_lib}")
        break()
    endif()
    if (_norun)
        set(_tar_any_norun TRUE)
    endif()
    string(APPEND _tar_tried_report "\n  - ${_label}: ${_lib} (include: ${_inc}): ${_detail}")
    math(EXPR _tar_i "${_tar_i} + 1")
endwhile()

if (NOT _tar_selected)
    if (_tar_ncand EQUAL 0)
        _tar_fatal_no_library()
    endif()
    set(_tar_norun_hint "")
    if (_tar_any_norun)
        string(CONCAT _tar_norun_hint
            "\nThe probe could not be run for at least one candidate (for example a sandboxed or non-executable build "
            "directory).  If the libarchive you are building against does have the required write filters, configure "
            "with -DTAR_SKIP_LIBARCHIVE_PROBE=ON to accept it without running the probe.")
    endif()
    message(FATAL_ERROR
        "No available libarchive has all of the required write filters "
        "(${_TAR_REQUIRED_WRITE_FILTERS}) compiled in with ARCHIVE_OK.\n"
        "The tar module needs these built in so that it never invokes an external compressor program.\n"
        "libarchive installations tried:${_tar_tried_report}\n"
        "On macOS install MacPorts libarchive (sudo port install libarchive) or Homebrew libarchive "
        "(brew install libarchive); on Linux install a libarchive built with gzip, zstd, lz4, bzip2 and xz support."
        "${_tar_norun_hint}")
endif()
