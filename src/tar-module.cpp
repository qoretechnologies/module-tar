/* -*- mode: c++; indent-tabs-mode: nil -*- */
/** @file tar-module.cpp tar module implementation */
/*
    Qore tar module

    Copyright (C) 2026 Qore Technologies, s.r.o.

    Permission is hereby granted, free of charge, to any person obtaining a
    copy of this software and associated documentation files (the "Software"),
    to deal in the Software without restriction, including without limitation
    the rights to use, copy, modify, merge, publish, distribute, sublicense,
    and/or sell copies of the Software, and to permit persons to whom the
    Software is furnished to do so, subject to the following conditions:

    The above copyright notice and this permission notice shall be included in
    all copies or substantial portions of the Software.

    THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
    IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
    FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
    AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
    LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
    FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
    DEALINGS IN THE SOFTWARE.
*/

#include "tar-module.h"
#include "QC_TarLimits.h"
#include "QC_TarFile.h"
#include "QC_TarEntry.h"
#include "QC_TarInputStream.h"
#include "QC_TarOutputStream.h"

#include <cstring>
#include <locale.h>
#include <memory>
#include <vector>

#ifdef __APPLE__
#include <CoreFoundation/CoreFoundation.h>

namespace {
//! Releases a CoreFoundation object when it goes out of scope
class CfReleaser {
public:
    DLLLOCAL explicit CfReleaser(CFTypeRef obj) : obj(obj) {
    }

    DLLLOCAL ~CfReleaser() {
        if (obj) {
            CFRelease(obj);
        }
    }

    CfReleaser(const CfReleaser&) = delete;
    CfReleaser& operator=(const CfReleaser&) = delete;

private:
    CFTypeRef obj;
};
}
#endif

std::string tar_nfc(const char* str) {
    if (!str) {
        return std::string();
    }
    // an ASCII string is in every normalization form
    const char* p = str;
    while (*p && !(static_cast<unsigned char>(*p) & 0x80)) {
        ++p;
    }
    if (!*p) {
        return std::string(str);
    }

#ifdef __APPLE__
    CFStringRef cfstr = CFStringCreateWithCString(kCFAllocatorDefault, str, kCFStringEncodingUTF8);
    if (!cfstr) {
        // not valid UTF-8
        return std::string(str);
    }
    CfReleaser cfstr_holder(cfstr);
    CFMutableStringRef normalized = CFStringCreateMutableCopy(kCFAllocatorDefault, 0, cfstr);
    if (!normalized) {
        return std::string(str);
    }
    CfReleaser normalized_holder(normalized);
    CFStringNormalize(normalized, kCFStringNormalizationFormC);

    CFRange range = CFRangeMake(0, CFStringGetLength(normalized));
    CFIndex size = 0;
    if (CFStringGetBytes(normalized, range, kCFStringEncodingUTF8, 0, false, nullptr, 0, &size) != range.length) {
        return std::string(str);
    }
    std::vector<UInt8> buf(size);
    if (CFStringGetBytes(normalized, range, kCFStringEncodingUTF8, 0, false, buf.data(), size, &size)
            != range.length) {
        return std::string(str);
    }
    return std::string(reinterpret_cast<const char*>(buf.data()), size);
#else
    // libarchive normalizes UTF-8 to NFC when it converts it to the character set of a UTF-8 locale, as it does
    // with the names of pax headers
    TarUtf8LocaleHelper utf8_locale;
    std::unique_ptr<struct archive_entry, decltype(&archive_entry_free)> entry(archive_entry_new(),
        archive_entry_free);
    if (!entry || !archive_entry_update_pathname_utf8(entry.get(), str)) {
        return std::string(str);
    }
    const char* normalized = archive_entry_pathname(entry.get());
    return normalized ? std::string(normalized) : std::string(str);
#endif
}

// Forward declaration for qpp-generated function initializer
DLLLOCAL void init_TarFile_functions(QoreNamespace& ns);

static void tar_module_init(QoreModuleInitContext& ctx, ExceptionSink& xsink);
static void tar_module_ns_init(QoreNamespace* rns, QoreNamespace* qns, ExceptionSink& xsink);
static void tar_module_delete();

// the module's namespace; purged when the module is deleted (see QoreModuleInfo::ns)
QoreNamespace TarNS("Qore::Tar");

extern "C" DLLEXPORT void tar_qore_module_desc(QoreModuleInfo& mod_info) {
    mod_info.name = "tar";
    mod_info.version = PACKAGE_VERSION;
    mod_info.desc = "Qore TAR archive module";
    mod_info.author = "Qore Technologies, s.r.o.";
    mod_info.url = "https://github.com/qorelanguage/module-tar";
    mod_info.api_major = QORE_MODULE_API_MAJOR;
    mod_info.api_minor = QORE_MODULE_API_MINOR;
    mod_info.init = tar_module_init;
    mod_info.ns_init = tar_module_ns_init;
    mod_info.del = tar_module_delete;
#ifdef QORE_HAS_MODULE_NS_PURGE
    // the namespace is purged when the module is deleted, before the types are freed (see QoreModuleInfo::ns)
    mod_info.ns = &TarNS;
#endif
    mod_info.license = QL_MIT;
    mod_info.license_str = "MIT";
}

// Global hashdecl pointers
const TypedHashDecl* hashdeclTarLimitOptions = nullptr;
const TypedHashDecl* hashdeclTarEntryInfo = nullptr;
const TypedHashDecl* hashdeclTarAddOptions = nullptr;
const TypedHashDecl* hashdeclTarExtractOptions = nullptr;
const TypedHashDecl* hashdeclTarVerifyResult = nullptr;
const TypedHashDecl* hashdeclTarCreateOptions = nullptr;

static void tar_module_init(QoreModuleInitContext& ctx, ExceptionSink& xsink) {
    // Set locale to support UTF-8 filenames in archives
    setlocale(LC_ALL, "");

    // Initialize hashdecls (defined in QPP files for documentation)
    hashdeclTarLimitOptions = init_hashdecl_TarLimitOptions(TarNS);
    hashdeclTarEntryInfo = init_hashdecl_TarEntryInfo(TarNS);
    hashdeclTarAddOptions = init_hashdecl_TarAddOptions(TarNS);
    hashdeclTarExtractOptions = init_hashdecl_TarExtractOptions(TarNS);
    hashdeclTarVerifyResult = init_hashdecl_TarVerifyResult(TarNS);
    hashdeclTarCreateOptions = init_hashdecl_TarCreateOptions(TarNS);

    // Initialize classes - stream and limit classes must be initialized before TarFile
    // because its methods have them in their types
    TarNS.addSystemClass(initTarLimitsClass(TarNS));
    TarNS.addSystemClass(initTarInputStreamClass(TarNS));
    TarNS.addSystemClass(initTarOutputStreamClass(TarNS));
    TarNS.addSystemClass(initTarFileClass(TarNS));
    TarNS.addSystemClass(initTarEntryClass(TarNS));

    // Initialize namespace-level functions
    init_TarFile_functions(TarNS);
}

static void tar_module_ns_init(QoreNamespace* rns, QoreNamespace* qns, ExceptionSink& xsink) {
    qns->addNamespace(TarNS.copy());
}

static void tar_module_delete() {
    // Cleanup if needed
}

// Helper function to get libarchive error message
const char* get_archive_error(struct archive* a) {
    const char* err = archive_error_string(a);
    return err ? err : "unknown error";
}

// Helper function to convert compression method constant to libarchive filter
int compression_method_to_filter(int method) {
    switch (method) {
        case TAR_CM_NONE:
            return ARCHIVE_FILTER_NONE;
        case TAR_CM_GZIP:
            return ARCHIVE_FILTER_GZIP;
        case TAR_CM_BZIP2:
            return ARCHIVE_FILTER_BZIP2;
        case TAR_CM_XZ:
            return ARCHIVE_FILTER_XZ;
        case TAR_CM_ZSTD:
            return ARCHIVE_FILTER_ZSTD;
        case TAR_CM_LZ4:
            return ARCHIVE_FILTER_LZ4;
        default:
            return ARCHIVE_FILTER_NONE;
    }
}

// Helper function to convert format constant to libarchive format
int format_to_archive_format(int format) {
    switch (format) {
        case TAR_FORMAT_USTAR:
            return ARCHIVE_FORMAT_TAR_USTAR;
        case TAR_FORMAT_PAX:
            return ARCHIVE_FORMAT_TAR_PAX_INTERCHANGE;
        case TAR_FORMAT_GNU:
            return ARCHIVE_FORMAT_TAR_GNUTAR;
        case TAR_FORMAT_V7:
            return ARCHIVE_FORMAT_TAR;
        default:
            return ARCHIVE_FORMAT_TAR_PAX_INTERCHANGE;
    }
}

// Helper function to detect compression from filename
int detect_compression_from_filename(const char* filename) {
    if (!filename) {
        return TAR_CM_NONE;
    }

    size_t len = strlen(filename);
    if (len < 4) {
        return TAR_CM_NONE;
    }

    // Check for common extensions
    if (len >= 7 && strcmp(filename + len - 7, ".tar.gz") == 0) {
        return TAR_CM_GZIP;
    }
    if (len >= 4 && strcmp(filename + len - 4, ".tgz") == 0) {
        return TAR_CM_GZIP;
    }
    if (len >= 8 && strcmp(filename + len - 8, ".tar.bz2") == 0) {
        return TAR_CM_BZIP2;
    }
    if (len >= 5 && strcmp(filename + len - 5, ".tbz2") == 0) {
        return TAR_CM_BZIP2;
    }
    if (len >= 4 && strcmp(filename + len - 4, ".tbz") == 0) {
        return TAR_CM_BZIP2;
    }
    if (len >= 7 && strcmp(filename + len - 7, ".tar.xz") == 0) {
        return TAR_CM_XZ;
    }
    if (len >= 4 && strcmp(filename + len - 4, ".txz") == 0) {
        return TAR_CM_XZ;
    }
    if (len >= 8 && strcmp(filename + len - 8, ".tar.zst") == 0) {
        return TAR_CM_ZSTD;
    }
    if (len >= 9 && strcmp(filename + len - 9, ".tar.zstd") == 0) {
        return TAR_CM_ZSTD;
    }
    if (len >= 8 && strcmp(filename + len - 8, ".tar.lz4") == 0) {
        return TAR_CM_LZ4;
    }
    if (len >= 4 && strcmp(filename + len - 4, ".tar") == 0) {
        return TAR_CM_NONE;
    }

    return TAR_CM_NONE;
}
