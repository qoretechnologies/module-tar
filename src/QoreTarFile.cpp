/* -*- mode: c++; indent-tabs-mode: nil -*- */
/** @file QoreTarFile.cpp QoreTarFile class implementation */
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

#include "QoreTarFile.h"
#include "TarInputStream.h"
#include "TarOutputStream.h"
#include "QC_TarInputStream.h"
#include "QC_TarOutputStream.h"

#include <sys/stat.h>
#include <cstring>
#include <algorithm>
#include <memory>
#include <fnmatch.h>

// RAII wrapper for FILE*
class FileHandle {
public:
    explicit FileHandle(FILE* f = nullptr) : fp(f) {}
    ~FileHandle() { if (fp) fclose(fp); }
    FileHandle(const FileHandle&) = delete;
    FileHandle& operator=(const FileHandle&) = delete;
    FILE* get() const { return fp; }
    explicit operator bool() const { return fp != nullptr; }
private:
    FILE* fp;
};

// RAII wrapper for archive_entry*
class ArchiveEntryGuard {
public:
    explicit ArchiveEntryGuard(struct archive_entry* e = nullptr) : entry(e) {}
    ~ArchiveEntryGuard() { if (entry) archive_entry_free(entry); }
    ArchiveEntryGuard(const ArchiveEntryGuard&) = delete;
    ArchiveEntryGuard& operator=(const ArchiveEntryGuard&) = delete;
    struct archive_entry* get() const { return entry; }
    struct archive_entry* release() { auto e = entry; entry = nullptr; return e; }
    explicit operator bool() const { return entry != nullptr; }
private:
    struct archive_entry* entry;
};

// Helper function to check for path traversal attacks
// Returns true if path is safe, false if it contains dangerous components
static bool isPathSafe(const char* path) {
    if (!path || !*path) {
        return true;  // Empty path is safe
    }

    // Check for absolute paths
    if (path[0] == '/') {
        return false;
    }

    // Check for Windows absolute paths
    if ((path[0] >= 'A' && path[0] <= 'Z') || (path[0] >= 'a' && path[0] <= 'z')) {
        if (path[1] == ':') {
            return false;
        }
    }

    // Check for path traversal sequences
    const char* p = path;
    while (*p) {
        // Check for ".." component
        if (p[0] == '.' && p[1] == '.') {
            // Make sure it's actually a ".." path component
            if ((p == path || p[-1] == '/' || p[-1] == '\\') &&
                (p[2] == '\0' || p[2] == '/' || p[2] == '\\')) {
                return false;
            }
        }
        p++;
    }

    return true;
}

// Buffer size for reading/writing
#define TAR_BUFFER_SIZE 65536

// Constructor for file-based archive
QoreTarFile::QoreTarFile(const char* path, TarMode mode, int compression_method, int format, ExceptionSink* xsink)
    : filepath(path), mode(mode), read_archive(nullptr), write_archive(nullptr),
      compression_method(compression_method), compression_level(-1), format(format), in_memory(false), closed(false),
      memory_pos(0), input_stream(nullptr), output_stream(nullptr) {
    TarUtf8LocaleHelper utf8_locale;

    // Auto-detect compression from filename if not specified
    if (compression_method < 0) {
        this->compression_method = detect_compression_from_filename(path);
    }

    if (mode == TAR_MODE_READ) {
        openRead(xsink);
    } else if (mode == TAR_MODE_APPEND) {
        openAppend(xsink);
    } else {
        openWrite(xsink);
    }
}

// Constructor for in-memory archive (from binary data)
QoreTarFile::QoreTarFile(const BinaryNode* data, ExceptionSink* xsink)
    : mode(TAR_MODE_READ), read_archive(nullptr), write_archive(nullptr),
      compression_method(TAR_CM_NONE), compression_level(-1), format(TAR_FORMAT_PAX), in_memory(true), closed(false),
      memory_pos(0), input_stream(nullptr), output_stream(nullptr) {
    TarUtf8LocaleHelper utf8_locale;

    if (data && data->size() > 0) {
        memory_buffer.resize(data->size());
        memcpy(memory_buffer.data(), data->getPtr(), data->size());
    }
    openRead(xsink);
}

// Constructor for new in-memory archive
QoreTarFile::QoreTarFile(int compression_method, int format, ExceptionSink* xsink)
    : mode(TAR_MODE_WRITE), read_archive(nullptr), write_archive(nullptr),
      compression_method(compression_method >= 0 ? compression_method : TAR_CM_NONE),
      compression_level(-1), format(format >= 0 ? format : TAR_FORMAT_PAX), in_memory(true), closed(false),
      memory_pos(0), input_stream(nullptr), output_stream(nullptr) {
    TarUtf8LocaleHelper utf8_locale;

    openWrite(xsink);
}

// Constructor for stream-based reading
QoreTarFile::QoreTarFile(InputStream* input, ExceptionSink* xsink)
    : mode(TAR_MODE_READ), read_archive(nullptr), write_archive(nullptr),
      compression_method(TAR_CM_NONE), compression_level(-1), format(TAR_FORMAT_PAX), in_memory(false), closed(false),
      memory_pos(0), input_stream(input), output_stream(nullptr) {
    TarUtf8LocaleHelper utf8_locale;

    if (input) {
        input->ref();
    }
    // NOTE: don't call openRead() here; defer to first use via reopenRead()
    // Opening and then closing the libarchive reader consumes stream data,
    // making the stream unusable for a subsequent reopenRead() call
}

// Constructor for stream-based writing
QoreTarFile::QoreTarFile(OutputStream* output, int compression_method, int format, ExceptionSink* xsink)
    : mode(TAR_MODE_WRITE), read_archive(nullptr), write_archive(nullptr),
      compression_method(compression_method >= 0 ? compression_method : TAR_CM_NONE),
      compression_level(-1), format(format >= 0 ? format : TAR_FORMAT_PAX), in_memory(false), closed(false),
      memory_pos(0), input_stream(nullptr), output_stream(output) {
    TarUtf8LocaleHelper utf8_locale;

    if (output) {
        output->ref();
    }
    openWrite(xsink);
}

// Destructor
QoreTarFile::~QoreTarFile() {
    TarUtf8LocaleHelper utf8_locale;
    ExceptionSink xsink;
    if (!closed) {
        // nobody can get an exception here
        close(&xsink);
        xsink.clear();
    }
    if (input_stream) {
        input_stream->deref(&xsink);
    }
    if (output_stream) {
        output_stream->deref(&xsink);
    }
}

// Close the archive
void QoreTarFile::close(ExceptionSink* xsink) {
    TarUtf8LocaleHelper utf8_locale;
    if (closed) {
        return;
    }

    if (read_archive) {
        archive_read_close(read_archive);
        archive_read_free(read_archive);
        read_archive = nullptr;
    }

    closed = true;
    finishWrite(xsink);
}

// Writes the end of the archive
int QoreTarFile::finishWrite(ExceptionSink* xsink) {
    if (!write_archive) {
        return 0;
    }
    int rc = archive_write_close(write_archive);
    if (rc != ARCHIVE_OK) {
        xsink->raiseException("TAR-ERROR", "failed to write the end of the archive: %s",
                              get_archive_error(write_archive));
    }
    archive_write_free(write_archive);
    write_archive = nullptr;
    return rc == ARCHIVE_OK ? 0 : -1;
}

// Get archive as binary data
BinaryNode* QoreTarFile::toData(ExceptionSink* xsink) {
    TarUtf8LocaleHelper utf8_locale;
    if (!in_memory) {
        xsink->raiseException("TAR-ERROR", "cannot get binary data from file-based archive");
        return nullptr;
    }

    // Close write archive to finalize data
    if (finishWrite(xsink)) {
        return nullptr;
    }

    if (memory_buffer.empty()) {
        return new BinaryNode();
    }

    // Create a copy of the data - BinaryNode takes ownership of passed memory
    BinaryNode* result = new BinaryNode();
    result->append(memory_buffer.data(), memory_buffer.size());
    return result;
}

// Open for reading
void QoreTarFile::openRead(ExceptionSink* xsink) {
    TarUtf8LocaleHelper utf8_locale;
    // check filesystem sandbox access before opening file for reading
    if (!in_memory && !input_stream && !filepath.empty()) {
        QoreSandboxManagerHelper smh(QoreSandboxManagerHelper::Policy);
        if (smh && !smh->checkFilesystemAccess(filepath.c_str(), QSEC_READ, xsink)) {
            return;
        }
    }

    read_archive = archive_read_new();
    if (!read_archive) {
        xsink->raiseException("TAR-ERROR", "failed to create archive reader");
        return;
    }

    // Support all formats and compression filters
    archive_read_support_format_all(read_archive);
    archive_read_support_filter_all(read_archive);

    int r;
    if (in_memory) {
        if (memory_buffer.empty()) {
            // Empty archive, nothing to read
            return;
        }
        r = archive_read_open_memory(read_archive, memory_buffer.data(), memory_buffer.size());
    } else if (input_stream) {
        r = archive_read_open(read_archive, this, nullptr, stream_read_callback, stream_close_callback);
    } else {
        r = archive_read_open_filename(read_archive, filepath.c_str(), TAR_BUFFER_SIZE);
    }

    if (r != ARCHIVE_OK) {
        xsink->raiseException("TAR-ERROR", "failed to open archive for reading: %s",
                              get_archive_error(read_archive));
        archive_read_free(read_archive);
        read_archive = nullptr;
    }
}

// Open for writing
void QoreTarFile::openWrite(ExceptionSink* xsink) {
    TarUtf8LocaleHelper utf8_locale;
    // check filesystem sandbox access before opening file for writing
    if (!in_memory && !output_stream && !filepath.empty()) {
        QoreSandboxManagerHelper smh(QoreSandboxManagerHelper::Policy);
        if (smh && !smh->checkFilesystemAccess(filepath.c_str(), QSEC_WRITE | QSEC_CREATE, xsink)) {
            return;
        }
    }

    write_archive = archive_write_new();
    if (!write_archive) {
        xsink->raiseException("TAR-ERROR", "failed to create archive writer");
        return;
    }

    // Set format
    int archive_format = format_to_archive_format(format);
    if (archive_write_set_format(write_archive, archive_format) != ARCHIVE_OK) {
        xsink->raiseException("TAR-ERROR", "failed to set archive format: %s",
                              get_archive_error(write_archive));
        archive_write_free(write_archive);
        write_archive = nullptr;
        return;
    }

    // Setup compression filter
    setupCompressionFilter(xsink);
    if (*xsink) {
        archive_write_free(write_archive);
        write_archive = nullptr;
        return;
    }

    int r;
    if (compression_method != TAR_CM_NONE) {
        // no zeros behind the compressed data, as in files: the library for zstd refuses them
        archive_write_set_bytes_in_last_block(write_archive, 1);
    }
    if (in_memory) {
        r = archive_write_open(write_archive, this, nullptr, memory_write_callback, memory_close_callback);
    } else if (output_stream) {
        r = archive_write_open(write_archive, this, nullptr, stream_write_callback, stream_close_callback);
    } else {
        r = archive_write_open_filename(write_archive, filepath.c_str());
    }

    if (r != ARCHIVE_OK) {
        xsink->raiseException("TAR-ERROR", "failed to open archive for writing: %s",
                              get_archive_error(write_archive));
        archive_write_free(write_archive);
        write_archive = nullptr;
    }
}

// Open for appending - reads existing archive and prepares for writing new entries
void QoreTarFile::openAppend(ExceptionSink* xsink) {
    TarUtf8LocaleHelper utf8_locale;
    // For append mode, we need to:
    // 1. Read the existing archive
    // 2. Create a temporary write archive
    // 3. Copy all existing entries
    // 4. Then allow new entries to be added

    // check filesystem sandbox access for both reading and writing
    {
        QoreSandboxManagerHelper smh(QoreSandboxManagerHelper::Policy);
        if (smh && !smh->checkFilesystemAccess(filepath.c_str(), QSEC_READ | QSEC_WRITE | QSEC_CREATE, xsink)) {
            return;
        }
    }

    // Check if file exists
    struct stat st;
    if (stat(filepath.c_str(), &st) != 0) {
        // File doesn't exist - just open for writing
        mode = TAR_MODE_WRITE;
        openWrite(xsink);
        return;
    }

    // Read existing archive into memory
    std::vector<char> existing_data;
    FileHandle fp(fopen(filepath.c_str(), "rb"));
    if (!fp) {
        xsink->raiseException("TAR-ERROR", "failed to open archive for reading: %s", strerror(errno));
        return;
    }

    existing_data.resize(st.st_size);
    if (fread(existing_data.data(), 1, st.st_size, fp.get()) != (size_t)st.st_size) {
        xsink->raiseException("TAR-ERROR", "failed to read existing archive");
        return;
    }

    // Open read archive from memory
    read_archive = archive_read_new();
    if (!read_archive) {
        xsink->raiseException("TAR-ERROR", "failed to create archive reader");
        return;
    }

    archive_read_support_format_all(read_archive);
    archive_read_support_filter_all(read_archive);

    if (archive_read_open_memory(read_archive, existing_data.data(), existing_data.size()) != ARCHIVE_OK) {
        xsink->raiseException("TAR-ERROR", "failed to open existing archive: %s",
                              get_archive_error(read_archive));
        archive_read_free(read_archive);
        read_archive = nullptr;
        return;
    }

    // Open write archive to the same file (will overwrite)
    openWrite(xsink);
    if (*xsink) {
        archive_read_free(read_archive);
        read_archive = nullptr;
        return;
    }

    // Copy all existing entries
    copyEntries(xsink);

    // Close read archive - we're done with it
    archive_read_free(read_archive);
    read_archive = nullptr;

    // Now the write archive is ready for new entries
    // Mode stays as APPEND so we know we're in append mode
}

// Sets the names of an entry read from an archive to their NFC form, as they are presented
static void setEntryNamesNfc(struct archive_entry* entry) {
    const char* raw = tar_entry_pathname_raw(entry);
    if (raw) {
        std::string nfc = tar_nfc(raw);
        if (nfc != raw) {
            archive_entry_set_pathname(entry, nfc.c_str());
        }
    }
    raw = tar_entry_symlink_raw(entry);
    if (raw) {
        std::string nfc = tar_nfc(raw);
        if (nfc != raw) {
            archive_entry_set_symlink(entry, nfc.c_str());
        }
    }
    raw = tar_entry_hardlink_raw(entry);
    if (raw) {
        std::string nfc = tar_nfc(raw);
        if (nfc != raw) {
            archive_entry_set_hardlink(entry, nfc.c_str());
        }
    }
    raw = archive_entry_uname_utf8(entry);
    if (raw) {
        std::string nfc = tar_nfc(raw);
        if (nfc != raw) {
            archive_entry_set_uname(entry, nfc.c_str());
        }
    }
    raw = archive_entry_gname_utf8(entry);
    if (raw) {
        std::string nfc = tar_nfc(raw);
        if (nfc != raw) {
            archive_entry_set_gname(entry, nfc.c_str());
        }
    }
}

// Copy entries from read archive to write archive
void QoreTarFile::copyEntries(ExceptionSink* xsink) {
    TarUtf8LocaleHelper utf8_locale;
    if (!read_archive || !write_archive) {
        return;
    }

    struct archive_entry* entry;
    char buffer[TAR_BUFFER_SIZE];

    while (nextHeader(entry, xsink)) {
        // check for interrupt during entry copy
        if (qore_check_cancel(xsink, "tar archive copy")) {
            return;
        }

        // The names are written as they are presented (in NFC); libarchive normalized the names of pax headers
        // when it read them, to NFD on macOS
        setEntryNamesNfc(entry);

        // Write header to new archive
        int r = archive_write_header(write_archive, entry);
        if (r != ARCHIVE_OK) {
            xsink->raiseException("TAR-ERROR", "failed to copy entry header: %s",
                                  get_archive_error(write_archive));
            return;
        }

        // Copy data if this is a regular file with content
        if (archive_entry_size(entry) > 0) {
            la_ssize_t bytes_read;
            while ((bytes_read = archive_read_data(read_archive, buffer, sizeof(buffer))) > 0) {
                if (archive_write_data(write_archive, buffer, bytes_read) < 0) {
                    xsink->raiseException("TAR-ERROR", "failed to copy entry data: %s",
                                          get_archive_error(write_archive));
                    return;
                }
            }
            if (bytes_read < 0) {
                xsink->raiseException("TAR-ERROR", "failed to read entry data: %s",
                                      get_archive_error(read_archive));
                return;
            }
        }
    }
}

// Setup compression filter
void QoreTarFile::setupCompressionFilter(ExceptionSink* xsink) {
    TarUtf8LocaleHelper utf8_locale;
    int r = ARCHIVE_OK;

    switch (compression_method) {
        case TAR_CM_NONE:
            r = archive_write_add_filter_none(write_archive);
            break;
        case TAR_CM_GZIP:
            r = archive_write_add_filter_gzip(write_archive);
            break;
        case TAR_CM_BZIP2:
            r = archive_write_add_filter_bzip2(write_archive);
            break;
        case TAR_CM_XZ:
            r = archive_write_add_filter_xz(write_archive);
            break;
        case TAR_CM_ZSTD:
            r = archive_write_add_filter_zstd(write_archive);
            break;
        case TAR_CM_LZ4:
            r = archive_write_add_filter_lz4(write_archive);
            break;
        default:
            xsink->raiseException("TAR-ERROR", "invalid compression method: %d", compression_method);
            return;
    }

    if (r != ARCHIVE_OK) {
        xsink->raiseException("TAR-ERROR", "failed to set compression filter: %s",
                              get_archive_error(write_archive));
        return;
    }

    // Set compression level if specified (1-9)
    if (compression_level >= 1 && compression_level <= 9 && compression_method != TAR_CM_NONE) {
        char level_option[32];
        const char* filter_name = nullptr;
        switch (compression_method) {
            case TAR_CM_GZIP:  filter_name = "gzip"; break;
            case TAR_CM_BZIP2: filter_name = "bzip2"; break;
            case TAR_CM_XZ:    filter_name = "xz"; break;
            case TAR_CM_ZSTD:  filter_name = "zstd"; break;
            case TAR_CM_LZ4:   filter_name = "lz4"; break;
            default: break;
        }
        if (filter_name) {
            snprintf(level_option, sizeof(level_option), "%s:compression-level=%d", filter_name, compression_level);
            r = archive_write_set_options(write_archive, level_option);
            if (r != ARCHIVE_OK && r != ARCHIVE_WARN) {
                // Non-fatal: just log warning, don't fail
            }
        }
    }
}

// Reopen archive for reading
// Reads the next entry header of the open read archive
/* libarchive reports a header it could only partly read (for example, a name it cannot convert) as
   ARCHIVE_WARN, a damaged header it skipped while looking for the next one as ARCHIVE_RETRY, and a damaged
   archive as ARCHIVE_FAILED or ARCHIVE_FATAL.  Stopping at such a header without an error silently truncated
   entry listings, lookups and extraction: an archive with an unreadable entry looked complete without it.
   An entry read with a warning is used only when its name is readable; every other result except the end of
   the archive raises an exception.
*/
bool QoreTarFile::nextHeader(struct archive_entry*& entry, ExceptionSink* xsink) {
    int r = archive_read_next_header(read_archive, &entry);
    switch (r) {
        case ARCHIVE_OK:
            return true;
        case ARCHIVE_EOF:
            return false;
        case ARCHIVE_WARN: {
            const char* name = tar_entry_pathname_raw(entry);
            if (name && *name) {
                return true;
            }
            xsink->raiseException("TAR-ERROR", "cannot read the name of an archive entry: %s",
                                  get_archive_error(read_archive));
            return false;
        }
        case ARCHIVE_RETRY:
            xsink->raiseException("TAR-ERROR", "damaged archive entry header: %s", get_archive_error(read_archive));
            return false;
        default:
            xsink->raiseException("TAR-ERROR", "cannot read an archive entry header: %s",
                                  get_archive_error(read_archive));
            return false;
    }
}

void QoreTarFile::reopenRead(ExceptionSink* xsink) {
    TarUtf8LocaleHelper utf8_locale;
    // For stream-based reading: buffer the entire stream into memory on first pass
    // so subsequent reopenRead calls can re-read from the buffer (streams are not seekable)
    if (input_stream && memory_buffer.empty()) {
        // First pass: read entire stream into memory_buffer
        std::vector<char> buf(TAR_BUFFER_SIZE);
        while (true) {
            int64 bytes = input_stream->read(buf.data(), TAR_BUFFER_SIZE, xsink);
            if (*xsink) {
                return;
            }
            if (bytes <= 0) {
                break;
            }
            memory_buffer.insert(memory_buffer.end(), buf.data(), buf.data() + bytes);
        }
        // Switch to in-memory mode so openRead uses memory_buffer
        in_memory = true;
        input_stream->deref(xsink);
        input_stream = nullptr;
    }

    if (read_archive) {
        archive_read_close(read_archive);
        archive_read_free(read_archive);
        read_archive = nullptr;
    }
    memory_pos = 0;
    openRead(xsink);
}

// Check archive is open
bool QoreTarFile::checkOpen(ExceptionSink* xsink, bool forWrite) {
    TarUtf8LocaleHelper utf8_locale;
    if (closed) {
        xsink->raiseException("TAR-ERROR", "archive is closed");
        return false;
    }

    if (forWrite) {
        if (!write_archive) {
            xsink->raiseException("TAR-ERROR", "archive is not open for writing");
            return false;
        }
    } else {
        if (!read_archive && !in_memory && !input_stream) {
            xsink->raiseException("TAR-ERROR", "archive is not open for reading");
            return false;
        }
    }

    return true;
}

// Get list of all entries
QoreListNode* QoreTarFile::entries(ExceptionSink* xsink) {
    TarUtf8LocaleHelper utf8_locale;
    if (!checkOpen(xsink, false)) {
        return nullptr;
    }

    // Reopen to read from beginning
    reopenRead(xsink);
    if (*xsink) {
        return nullptr;
    }

    ReferenceHolder<QoreListNode> list(new QoreListNode(hashdeclTarEntryInfo->getTypeInfo()), xsink);

    struct archive_entry* entry;
    while (nextHeader(entry, xsink)) {
        // check for interrupt during entry enumeration
        if (qore_check_cancel(xsink, "tar archive entry enumeration")) {
            return nullptr;
        }
        QoreHashNode* info = createEntryInfo(entry, xsink);
        if (*xsink) {
            return nullptr;
        }
        list->push(info, xsink);
        archive_read_data_skip(read_archive);
    }

    if (*xsink) {
        return nullptr;
    }
    return list.release();
}

// Get number of entries
int64 QoreTarFile::count(ExceptionSink* xsink) {
    TarUtf8LocaleHelper utf8_locale;
    if (!checkOpen(xsink, false)) {
        return -1;
    }

    reopenRead(xsink);
    if (*xsink) {
        return -1;
    }

    int64 count = 0;
    struct archive_entry* entry;
    while (nextHeader(entry, xsink)) {
        count++;
        archive_read_data_skip(read_archive);
    }

    return *xsink ? -1 : count;
}

// Check if entry exists
bool QoreTarFile::hasEntry(const char* name, ExceptionSink* xsink) {
    TarUtf8LocaleHelper utf8_locale;
    if (!checkOpen(xsink, false)) {
        return false;
    }

    reopenRead(xsink);
    if (*xsink) {
        return false;
    }

    // names are compared in NFC, so that a name can be looked up in either form
    std::string key = tar_nfc(name);
    struct archive_entry* entry;
    while (nextHeader(entry, xsink)) {
        if (tar_entry_pathname(entry) == key) {
            return true;
        }
        archive_read_data_skip(read_archive);
    }

    return false;
}

// Get entry info
QoreHashNode* QoreTarFile::getEntry(const char* name, ExceptionSink* xsink) {
    TarUtf8LocaleHelper utf8_locale;
    if (!checkOpen(xsink, false)) {
        return nullptr;
    }

    reopenRead(xsink);
    if (*xsink) {
        return nullptr;
    }

    // names are compared in NFC, so that a name can be looked up in either form
    std::string key = tar_nfc(name);
    struct archive_entry* entry;
    while (nextHeader(entry, xsink)) {
        if (tar_entry_pathname(entry) == key) {
            return createEntryInfo(entry, xsink);
        }
        archive_read_data_skip(read_archive);
    }

    return nullptr;  // Entry not found
}

// Read entry as binary data
BinaryNode* QoreTarFile::read(const char* name, ExceptionSink* xsink) {
    TarUtf8LocaleHelper utf8_locale;
    if (!checkOpen(xsink, false)) {
        return nullptr;
    }

    reopenRead(xsink);
    if (*xsink) {
        return nullptr;
    }

    // names are compared in NFC, so that a name can be looked up in either form
    std::string key = tar_nfc(name);
    struct archive_entry* entry;
    while (nextHeader(entry, xsink)) {
        if (tar_entry_pathname(entry) == key) {
            int64 size = archive_entry_size(entry);
            if (size <= 0) {
                return new BinaryNode();
            }

            SimpleRefHolder<BinaryNode> data(new BinaryNode());
            // Note: don't use preallocate() as it sets size, not just capacity

            char buffer[TAR_BUFFER_SIZE];
            la_ssize_t bytes_read;
            while ((bytes_read = archive_read_data(read_archive, buffer, sizeof(buffer))) > 0) {
                // check for interrupt during data read
                if (qore_check_cancel(xsink, "tar archive data read")) {
                    return nullptr;
                }
                data->append(buffer, bytes_read);
            }

            if (bytes_read < 0) {
                xsink->raiseException("TAR-ERROR", "failed to read entry data: %s",
                                      get_archive_error(read_archive));
                return nullptr;
            }

            return data.release();
        }
        archive_read_data_skip(read_archive);
    }

    if (!*xsink) {
        xsink->raiseException("TAR-ERROR", "entry '%s' not found", name);
    }
    return nullptr;
}

// Read entry as text
QoreStringNode* QoreTarFile::readText(const char* name, const char* encoding, ExceptionSink* xsink) {
    TarUtf8LocaleHelper utf8_locale;
    SimpleRefHolder<BinaryNode> data(read(name, xsink));
    if (*xsink || !data) {
        return nullptr;
    }

    const QoreEncoding* enc = encoding ? QEM.findCreate(encoding) : QCS_DEFAULT;
    return new QoreStringNode((const char*)data->getPtr(), data->size(), enc);
}

// Create TarEntryInfo hash from archive_entry
QoreHashNode* QoreTarFile::createEntryInfo(struct archive_entry* entry, ExceptionSink* xsink) const {
    TarUtf8LocaleHelper utf8_locale;
    ReferenceHolder<QoreHashNode> info(new QoreHashNode(hashdeclTarEntryInfo, xsink), xsink);

    info->setKeyValue("name", new QoreStringNode(tar_entry_pathname(entry), QCS_UTF8), xsink);
    info->setKeyValue("size", archive_entry_size(entry), xsink);

    // Timestamps
    if (archive_entry_mtime_is_set(entry)) {
        info->setKeyValue("modified", DateTimeNode::makeAbsolute(currentTZ(), archive_entry_mtime(entry)), xsink);
    }
    if (archive_entry_atime_is_set(entry)) {
        info->setKeyValue("accessed", DateTimeNode::makeAbsolute(currentTZ(), archive_entry_atime(entry)), xsink);
    }
    if (archive_entry_ctime_is_set(entry)) {
        info->setKeyValue("created", DateTimeNode::makeAbsolute(currentTZ(), archive_entry_ctime(entry)), xsink);
    }

    info->setKeyValue("mode", archive_entry_mode(entry), xsink);
    info->setKeyValue("uid", (int64)archive_entry_uid(entry), xsink);
    info->setKeyValue("gid", (int64)archive_entry_gid(entry), xsink);

    // owner names are read like entry names: in UTF-8, in NFC
    const char* uname = archive_entry_uname_utf8(entry);
    if (!uname) {
        uname = archive_entry_uname(entry);
    }
    if (uname) {
        info->setKeyValue("uname", new QoreStringNode(tar_nfc(uname), QCS_UTF8), xsink);
    }

    const char* gname = archive_entry_gname_utf8(entry);
    if (!gname) {
        gname = archive_entry_gname(entry);
    }
    if (gname) {
        info->setKeyValue("gname", new QoreStringNode(tar_nfc(gname), QCS_UTF8), xsink);
    }

    // Determine type - check for hardlink first (hardlinks can have any filetype)
    int filetype = archive_entry_filetype(entry);
    const char* hardlink_target = tar_entry_hardlink_raw(entry);
    const char* type_str;
    if (hardlink_target && *hardlink_target) {
        type_str = "hardlink";
    } else {
        switch (filetype) {
            case AE_IFREG:  type_str = "file"; break;
            case AE_IFDIR:  type_str = "directory"; break;
            case AE_IFLNK:  type_str = "symlink"; break;
            case AE_IFCHR:  type_str = "chardev"; break;
            case AE_IFBLK:  type_str = "blockdev"; break;
            case AE_IFIFO:  type_str = "fifo"; break;
            case AE_IFSOCK: type_str = "socket"; break;
            default:        type_str = "unknown"; break;
        }
    }
    info->setKeyValue("type", new QoreStringNode(type_str), xsink);

    // Link target, in NFC like entry names
    const char* link = tar_entry_symlink_raw(entry);
    if (!link) {
        link = hardlink_target;
    }
    if (link) {
        info->setKeyValue("link_target", new QoreStringNode(tar_nfc(link), QCS_UTF8), xsink);
    }

    // Convenience flags
    info->setKeyValue("is_directory", filetype == AE_IFDIR, xsink);
    info->setKeyValue("is_symlink", filetype == AE_IFLNK, xsink);
    info->setKeyValue("is_hardlink", hardlink_target != nullptr, xsink);

    // Device numbers
    if (filetype == AE_IFCHR || filetype == AE_IFBLK) {
        info->setKeyValue("devmajor", (int64)archive_entry_devmajor(entry), xsink);
        info->setKeyValue("devminor", (int64)archive_entry_devminor(entry), xsink);
    }

    return info.release();
}

// Add binary data as entry
void QoreTarFile::add(const char* name, const BinaryNode* data, const QoreHashNode* opts, ExceptionSink* xsink) {
    TarUtf8LocaleHelper utf8_locale;
    if (!checkOpen(xsink, true)) {
        return;
    }

    int mode_val = 0644;
    int uid = 0, gid = 0;
    std::string uname, gname;
    int64 modified_time = 0;
    bool preserve_permissions = true;
    bool dereference_symlinks = false;

    if (opts) {
        parseAddOptions(opts, mode_val, uid, gid, uname, gname, modified_time,
                        preserve_permissions, dereference_symlinks, xsink);
        if (*xsink) {
            return;
        }
    }

    struct archive_entry* entry = archive_entry_new();
    if (!entry) {
        xsink->raiseException("TAR-ERROR", "failed to create archive entry");
        return;
    }

    archive_entry_set_pathname(entry, name);
    archive_entry_set_size(entry, data ? data->size() : 0);
    archive_entry_set_filetype(entry, AE_IFREG);
    archive_entry_set_perm(entry, mode_val);

    if (uid > 0) {
        archive_entry_set_uid(entry, uid);
    }
    if (gid > 0) {
        archive_entry_set_gid(entry, gid);
    }
    if (!uname.empty()) {
        archive_entry_set_uname(entry, uname.c_str());
    }
    if (!gname.empty()) {
        archive_entry_set_gname(entry, gname.c_str());
    }

    if (modified_time > 0) {
        archive_entry_set_mtime(entry, modified_time, 0);
    } else {
        archive_entry_set_mtime(entry, time(nullptr), 0);
    }

    int r = archive_write_header(write_archive, entry);
    if (r != ARCHIVE_OK) {
        xsink->raiseException("TAR-ERROR", "failed to write entry header: %s",
                              get_archive_error(write_archive));
        archive_entry_free(entry);
        return;
    }

    if (data && data->size() > 0) {
        la_ssize_t written = archive_write_data(write_archive, data->getPtr(), data->size());
        if (written < 0 || (size_t)written != data->size()) {
            xsink->raiseException("TAR-ERROR", "failed to write entry data: %s",
                                  get_archive_error(write_archive));
        }
    }

    archive_entry_free(entry);
}

// Add text as entry
void QoreTarFile::addText(const char* name, const QoreStringNode* text, const char* encoding,
                          const QoreHashNode* opts, ExceptionSink* xsink) {
    TarUtf8LocaleHelper utf8_locale;
    TempEncodingHelper str(text, QCS_UTF8, xsink);
    if (*xsink) {
        return;
    }

    // Create a BinaryNode with a copy of the string data
    SimpleRefHolder<BinaryNode> data(new BinaryNode());
    data->append(str->c_str(), str->size());
    add(name, *data, opts, xsink);
}

// Add file from filesystem
void QoreTarFile::addFile(const char* name, const char* filepath, const QoreHashNode* opts, ExceptionSink* xsink) {
    TarUtf8LocaleHelper utf8_locale;
    if (!checkOpen(xsink, true)) {
        return;
    }

    // check filesystem sandbox access before reading source file
    QoreSandboxManagerHelper smh(QoreSandboxManagerHelper::Policy);
    if (smh && !smh->checkFilesystemAccess(filepath, QSEC_READ, xsink)) {
        return;
    }

    struct stat st;
    if (stat(filepath, &st) != 0) {
        xsink->raiseException("TAR-ERROR", "failed to stat file '%s': %s", filepath, strerror(errno));
        return;
    }

    ArchiveEntryGuard entry(archive_entry_new());
    if (!entry) {
        xsink->raiseException("TAR-ERROR", "failed to create archive entry");
        return;
    }

    archive_entry_set_pathname(entry.get(), name);
    archive_entry_copy_stat(entry.get(), &st);

    int r = archive_write_header(write_archive, entry.get());
    if (r != ARCHIVE_OK) {
        xsink->raiseException("TAR-ERROR", "failed to write entry header: %s",
                              get_archive_error(write_archive));
        return;
    }

    // Read and write file data
    if (S_ISREG(st.st_mode) && st.st_size > 0) {
        FileHandle fp(fopen(filepath, "rb"));
        if (!fp) {
            xsink->raiseException("TAR-ERROR", "failed to open file '%s': %s", filepath, strerror(errno));
            return;
        }

        char buffer[TAR_BUFFER_SIZE];
        size_t bytes_read;
        while ((bytes_read = fread(buffer, 1, sizeof(buffer), fp.get())) > 0) {
            // check for interrupt during file data read
            if (qore_check_cancel(xsink, "tar archive file add")) {
                return;
            }
            if (archive_write_data(write_archive, buffer, bytes_read) < 0) {
                xsink->raiseException("TAR-ERROR", "failed to write file data: %s",
                                      get_archive_error(write_archive));
                return;
            }
        }
    }
}

// Add directory entry
void QoreTarFile::addDirectory(const char* name, const QoreHashNode* opts, ExceptionSink* xsink) {
    TarUtf8LocaleHelper utf8_locale;
    if (!checkOpen(xsink, true)) {
        return;
    }

    struct archive_entry* entry = archive_entry_new();
    if (!entry) {
        xsink->raiseException("TAR-ERROR", "failed to create archive entry");
        return;
    }

    // Ensure name ends with /
    std::string dirname = name;
    if (!dirname.empty() && dirname.back() != '/') {
        dirname += '/';
    }

    archive_entry_set_pathname(entry, dirname.c_str());
    archive_entry_set_filetype(entry, AE_IFDIR);
    archive_entry_set_perm(entry, 0755);
    archive_entry_set_mtime(entry, time(nullptr), 0);

    int r = archive_write_header(write_archive, entry);
    if (r != ARCHIVE_OK) {
        xsink->raiseException("TAR-ERROR", "failed to write directory entry: %s",
                              get_archive_error(write_archive));
    }

    archive_entry_free(entry);
}

// Add symlink entry
void QoreTarFile::addSymlink(const char* name, const char* target, const QoreHashNode* opts, ExceptionSink* xsink) {
    TarUtf8LocaleHelper utf8_locale;
    if (!checkOpen(xsink, true)) {
        return;
    }

    struct archive_entry* entry = archive_entry_new();
    if (!entry) {
        xsink->raiseException("TAR-ERROR", "failed to create archive entry");
        return;
    }

    archive_entry_set_pathname(entry, name);
    archive_entry_set_filetype(entry, AE_IFLNK);
    archive_entry_set_symlink(entry, target);
    archive_entry_set_perm(entry, 0777);
    archive_entry_set_mtime(entry, time(nullptr), 0);

    int r = archive_write_header(write_archive, entry);
    if (r != ARCHIVE_OK) {
        xsink->raiseException("TAR-ERROR", "failed to write symlink entry: %s",
                              get_archive_error(write_archive));
    }

    archive_entry_free(entry);
}

// Add hardlink entry
void QoreTarFile::addHardlink(const char* name, const char* target, const QoreHashNode* opts, ExceptionSink* xsink) {
    TarUtf8LocaleHelper utf8_locale;
    if (!checkOpen(xsink, true)) {
        return;
    }

    struct archive_entry* entry = archive_entry_new();
    if (!entry) {
        xsink->raiseException("TAR-ERROR", "failed to create archive entry");
        return;
    }

    archive_entry_set_pathname(entry, name);
    archive_entry_set_hardlink(entry, target);
    archive_entry_set_mtime(entry, time(nullptr), 0);

    int r = archive_write_header(write_archive, entry);
    if (r != ARCHIVE_OK) {
        xsink->raiseException("TAR-ERROR", "failed to write hardlink entry: %s",
                              get_archive_error(write_archive));
    }

    archive_entry_free(entry);
}

// Extract all entries, returns list of extracted entry names
QoreListNode* QoreTarFile::extractAll(const char* destPath, const QoreHashNode* opts,
                                       ExceptionSink* xsink,
                                       ResolvedCallReferenceNode* progress_callback,
                                       int64 total_entries) {
    return extractEntries(destPath, opts, nullptr, xsink, progress_callback, total_entries);
}

// Extract the given entry, or all entries, to a directory
QoreListNode* QoreTarFile::extractEntries(const char* destPath, const QoreHashNode* opts, const char* only_name,
                                          ExceptionSink* xsink,
                                          ResolvedCallReferenceNode* progress_callback,
                                          int64 total_entries) {
    TarUtf8LocaleHelper utf8_locale;
    if (!checkOpen(xsink, false)) {
        return nullptr;
    }

    std::string destination = destPath ? destPath : ".";
    bool preserve_permissions = true;
    bool preserve_ownership = false;
    bool preserve_times = true;
    bool overwrite = true;
    bool create_directories = true;
    int strip_count = 0;
    std::vector<std::string> include_patterns;
    std::vector<std::string> exclude_patterns;

    if (opts) {
        parseExtractOptions(opts, destination, preserve_permissions, preserve_ownership,
                            preserve_times, overwrite, create_directories, strip_count,
                            include_patterns, exclude_patterns, xsink);
        if (*xsink) {
            return nullptr;
        }
    }

    // check filesystem sandbox access before extracting to destination
    {
        QoreSandboxManagerHelper smh(QoreSandboxManagerHelper::Policy);
        if (smh && !smh->checkFilesystemAccess(destination.c_str(), QSEC_WRITE | QSEC_CREATE, xsink)) {
            return nullptr;
        }
    }

    reopenRead(xsink);
    if (*xsink) {
        return nullptr;
    }

    // Set up disk writer
    struct archive* disk = archive_write_disk_new();
    if (!disk) {
        xsink->raiseException("TAR-ERROR", "failed to create disk writer");
        return nullptr;
    }

    // Track extracted entry names
    ReferenceHolder<QoreListNode> extracted_names(new QoreListNode(stringTypeInfo), xsink);

    int flags = 0;
    if (preserve_times) {
        flags |= ARCHIVE_EXTRACT_TIME;
    }
    // libarchive creates missing parent directories unless told not to (module-tar#9)
    if (!create_directories) {
        flags |= ARCHIVE_EXTRACT_NO_AUTODIR;
    }
    if (preserve_permissions) {
        flags |= ARCHIVE_EXTRACT_PERM;
    }
    if (preserve_ownership) {
        flags |= ARCHIVE_EXTRACT_OWNER;
    }
    if (!overwrite) {
        flags |= ARCHIVE_EXTRACT_NO_OVERWRITE;
    }

    archive_write_disk_set_options(disk, flags);
    archive_write_disk_set_standard_lookup(disk);

    // a single entry is looked up by its name in NFC, as names are compared
    std::string key;
    if (only_name) {
        key = tar_nfc(only_name);
    }
    bool found = false;

    struct archive_entry* entry;
    while (nextHeader(entry, xsink)) {
        // check for interrupt during extraction
        if (qore_check_cancel(xsink, "tar archive extraction")) {
            break;
        }

        // Build destination path from the name in NFC, as the name is presented; it is copied before
        // archive_entry_set_pathname invalidates libarchive's
        std::string entry_name = tar_entry_pathname(entry);

        // a single entry: the other entries are skipped (their data is skipped by the next header read)
        if (only_name && entry_name != key) {
            continue;
        }

        // Security check: prevent path traversal attacks
        if (!isPathSafe(entry_name.c_str())) {
            xsink->raiseException("TAR-SECURITY-ERROR",
                "refusing to extract entry with unsafe path: '%s' (potential path traversal attack)",
                entry_name.c_str());
            break;
        }

        // Apply include/exclude filters (on original name before stripping); they do not apply to a single entry
        if (!only_name && !matchesFilters(entry_name.c_str(), include_patterns, exclude_patterns)) {
            continue;
        }

        // Apply path component stripping
        std::string effective_name = entry_name;
        if (strip_count > 0) {
            effective_name = stripPathComponents(entry_name, strip_count);
            if (effective_name.empty()) {
                if (only_name) {
                    xsink->raiseException("TAR-ERROR", "entry '%s' has no more than %d path components, which "
                        "strip_count removes", entry_name.c_str(), strip_count);
                    break;
                }
                continue;  // Not enough components; skip this entry
            }
        }
        found = true;

        std::string dest_path = destination + "/" + effective_name;
        archive_entry_set_pathname(entry, dest_path.c_str());

        // Update hardlink target path if this is a hardlink
        const char* raw_hardlink_target = tar_entry_hardlink_raw(entry);
        if (raw_hardlink_target && *raw_hardlink_target) {
            // the target is the name of another entry, in NFC like the names
            std::string hl_target = tar_nfc(raw_hardlink_target);
            // Also check hardlink target for path traversal
            if (!isPathSafe(hl_target.c_str())) {
                xsink->raiseException("TAR-SECURITY-ERROR",
                    "refusing to extract hardlink with unsafe target: '%s'",
                    hl_target.c_str());
                break;
            }
            // Strip hardlink target path the same way
            if (strip_count > 0) {
                hl_target = stripPathComponents(hl_target, strip_count);
                if (hl_target.empty()) {
                    if (only_name) {
                        xsink->raiseException("TAR-ERROR", "the target '%s' of hardlink entry '%s' has no more "
                            "than %d path components, which strip_count removes", tar_nfc(raw_hardlink_target).c_str(),
                            entry_name.c_str(), strip_count);
                        break;
                    }
                    continue;  // Target stripped away; skip
                }
            }
            std::string dest_link = destination + "/" + hl_target;
            archive_entry_set_hardlink(entry, dest_link.c_str());
        }

        // Also check symlink targets; a target is created in NFC, as it is presented
        const char* raw_symlink_target = tar_entry_symlink_raw(entry);
        if (raw_symlink_target && *raw_symlink_target) {
            std::string symlink_target = tar_nfc(raw_symlink_target);
            if (!isPathSafe(symlink_target.c_str())) {
                xsink->raiseException("TAR-SECURITY-ERROR",
                    "refusing to extract symlink with unsafe target: '%s'",
                    symlink_target.c_str());
                break;
            }
            if (symlink_target != raw_symlink_target) {
                archive_entry_set_symlink(entry, symlink_target.c_str());
            }
        }

        int r = archive_write_header(disk, entry);
        if (r != ARCHIVE_OK) {
            xsink->raiseException("TAR-ERROR", "failed to extract '%s': %s",
                                  entry_name.c_str(), get_archive_error(disk));
            break;
        }

        // Copy data
        if (archive_entry_size(entry) > 0) {
            const void* buffer;
            size_t size;
            la_int64_t offset;

            while (archive_read_data_block(read_archive, &buffer, &size, &offset) == ARCHIVE_OK) {
                if (archive_write_data_block(disk, buffer, size, offset) != ARCHIVE_OK) {
                    xsink->raiseException("TAR-ERROR", "failed to write data for '%s': %s",
                                          entry_name.c_str(), get_archive_error(disk));
                    break;
                }
            }
        }

        archive_write_finish_entry(disk);

        // Track successfully extracted entry name (use effective name after stripping)
        extracted_names->push(new QoreStringNode(effective_name), xsink);

        // Invoke progress callback if provided
        if (progress_callback) {
            int64 current = extracted_names->size();
            ReferenceHolder<QoreListNode> args(new QoreListNode(autoTypeInfo), xsink);
            args->push(new QoreStringNode(effective_name), xsink);
            args->push(current, xsink);
            args->push(total_entries, xsink);
            TarUtf8LocaleHelper::Suspend own_locale;
            progress_callback->execValue(*args, xsink);
            if (*xsink) {
                break;
            }
        }

        // a single entry is extracted once: the first entry with the name, as extractTo() does
        if (only_name) {
            break;
        }
    }

    archive_write_close(disk);
    archive_write_free(disk);

    if (*xsink) {
        return nullptr;
    }
    if (only_name && !found) {
        xsink->raiseException("TAR-ERROR", "entry '%s' not found", only_name);
        return nullptr;
    }
    return extracted_names.release();
}

// Extract single entry to a directory
void QoreTarFile::extractEntry(const char* name, const char* destPath, const QoreHashNode* opts,
                               ExceptionSink* xsink) {
    ReferenceHolder<QoreListNode> names(extractEntries(destPath, opts, name, xsink), xsink);
}

// Extract entry to destination
void QoreTarFile::extractTo(const char* name, const char* destination, ExceptionSink* xsink) {
    TarUtf8LocaleHelper utf8_locale;
    if (!checkOpen(xsink, false)) {
        return;
    }

    // check filesystem sandbox access before writing to destination
    {
        QoreSandboxManagerHelper smh(QoreSandboxManagerHelper::Policy);
        if (smh && !smh->checkFilesystemAccess(destination, QSEC_WRITE | QSEC_CREATE, xsink)) {
            return;
        }
    }

    reopenRead(xsink);
    if (*xsink) {
        return;
    }

    // names are compared in NFC, so that a name can be looked up in either form
    std::string key = tar_nfc(name);
    struct archive_entry* entry;
    while (nextHeader(entry, xsink)) {
        if (tar_entry_pathname(entry) == key) {
            // Found the entry, write to file
            FILE* fp = fopen(destination, "wb");
            if (!fp) {
                xsink->raiseException("TAR-ERROR", "failed to open destination file '%s': %s",
                                      destination, strerror(errno));
                return;
            }

            char buffer[TAR_BUFFER_SIZE];
            la_ssize_t bytes_read;
            while ((bytes_read = archive_read_data(read_archive, buffer, sizeof(buffer))) > 0) {
                // check for interrupt during extraction
                if (qore_check_cancel(xsink, "tar archive entry extraction")) {
                    fclose(fp);
                    return;
                }
                if (fwrite(buffer, 1, bytes_read, fp) != (size_t)bytes_read) {
                    xsink->raiseException("TAR-ERROR", "failed to write to destination file");
                    fclose(fp);
                    return;
                }
            }

            fclose(fp);
            return;
        }
        archive_read_data_skip(read_archive);
    }

    if (!*xsink) {
        xsink->raiseException("TAR-ERROR", "entry '%s' not found", name);
    }
}

// Get archive path
QoreStringNode* QoreTarFile::getPath() const {
    TarUtf8LocaleHelper utf8_locale;
    if (filepath.empty()) {
        return nullptr;
    }
    return new QoreStringNode(filepath);
}

// Parse add options
void QoreTarFile::parseAddOptions(const QoreHashNode* opts, int& mode, int& uid, int& gid,
                                  std::string& uname, std::string& gname, int64& modified_time,
                                  bool& preserve_permissions, bool& dereference_symlinks,
                                  ExceptionSink* xsink) const {
    TarUtf8LocaleHelper utf8_locale;
    if (!opts) {
        return;
    }

    QoreValue v = opts->getKeyValue("mode");
    if (!v.isNothing()) {
        mode = (int)v.getAsBigInt();
    }

    v = opts->getKeyValue("uid");
    if (!v.isNothing()) {
        uid = (int)v.getAsBigInt();
    }

    v = opts->getKeyValue("gid");
    if (!v.isNothing()) {
        gid = (int)v.getAsBigInt();
    }

    v = opts->getKeyValue("uname");
    if (v.getType() == NT_STRING) {
        QoreStringValueHelper str(v);
        uname.assign(str->c_str(), str->size());
    }

    v = opts->getKeyValue("gname");
    if (v.getType() == NT_STRING) {
        QoreStringValueHelper str(v);
        gname.assign(str->c_str(), str->size());
    }

    v = opts->getKeyValue("modified");
    if (v.getType() == NT_DATE) {
        modified_time = v.get<const DateTimeNode>()->getEpochSecondsUTC();
    }

    v = opts->getKeyValue("preserve_permissions");
    if (!v.isNothing()) {
        preserve_permissions = v.getAsBool();
    }

    v = opts->getKeyValue("dereference_symlinks");
    if (!v.isNothing()) {
        dereference_symlinks = v.getAsBool();
    }
}

// Parse extract options
void QoreTarFile::parseExtractOptions(const QoreHashNode* opts, std::string& destination,
                                       bool& preserve_permissions, bool& preserve_ownership,
                                       bool& preserve_times, bool& overwrite, bool& create_directories,
                                       int& strip_count, std::vector<std::string>& include_patterns,
                                       std::vector<std::string>& exclude_patterns,
                                       ExceptionSink* xsink) const {
    TarUtf8LocaleHelper utf8_locale;
    if (!opts) {
        return;
    }

    QoreValue v = opts->getKeyValue("destination");
    if (v.getType() == NT_STRING) {
        QoreStringValueHelper str(v);
        destination.assign(str->c_str(), str->size());
    }

    v = opts->getKeyValue("preserve_permissions");
    if (!v.isNothing()) {
        preserve_permissions = v.getAsBool();
    }

    v = opts->getKeyValue("preserve_ownership");
    if (!v.isNothing()) {
        preserve_ownership = v.getAsBool();
    }

    v = opts->getKeyValue("preserve_times");
    if (!v.isNothing()) {
        preserve_times = v.getAsBool();
    }

    v = opts->getKeyValue("overwrite");
    if (!v.isNothing()) {
        overwrite = v.getAsBool();
    }

    v = opts->getKeyValue("create_directories");
    if (!v.isNothing()) {
        create_directories = v.getAsBool();
    }

    v = opts->getKeyValue("strip_count");
    if (!v.isNothing()) {
        strip_count = (int)v.getAsBigInt();
    }

    v = opts->getKeyValue("include");
    if (v.getType() == NT_LIST) {
        const QoreListNode* l = v.get<const QoreListNode>();
        for (size_t i = 0, e = l->size(); i < e; ++i) {
            QoreValue elem = l->retrieveEntry(i);
            if (elem.getType() == NT_STRING) {
                QoreStringValueHelper str(elem);
                // patterns are matched against names in NFC
                include_patterns.emplace_back(tar_nfc(str->c_str()));
            }
        }
    }

    v = opts->getKeyValue("exclude");
    if (v.getType() == NT_LIST) {
        const QoreListNode* l = v.get<const QoreListNode>();
        for (size_t i = 0, e = l->size(); i < e; ++i) {
            QoreValue elem = l->retrieveEntry(i);
            if (elem.getType() == NT_STRING) {
                QoreStringValueHelper str(elem);
                exclude_patterns.emplace_back(tar_nfc(str->c_str()));
            }
        }
    }
}

bool QoreTarFile::matchesFilters(const char* name,
                                  const std::vector<std::string>& include_patterns,
                                  const std::vector<std::string>& exclude_patterns) {
    TarUtf8LocaleHelper utf8_locale;
    // If include patterns are specified, the entry must match at least one
    if (!include_patterns.empty()) {
        bool matched = false;
        for (const auto& pattern : include_patterns) {
            if (fnmatch(pattern.c_str(), name, 0) == 0) {
                matched = true;
                break;
            }
        }
        if (!matched) {
            return false;
        }
    }

    // If exclude patterns are specified, the entry must not match any
    for (const auto& pattern : exclude_patterns) {
        if (fnmatch(pattern.c_str(), name, 0) == 0) {
            return false;
        }
    }

    return true;
}

std::string QoreTarFile::stripPathComponents(const std::string& path, int count) {
    TarUtf8LocaleHelper utf8_locale;
    if (count <= 0 || path.empty()) {
        return path;
    }

    // Check for trailing slash (directory entry)
    bool trailing_slash = path.back() == '/';

    // Split on '/' and skip empty components
    std::vector<std::string> components;
    size_t start = 0;
    while (start < path.size()) {
        size_t pos = path.find('/', start);
        if (pos == std::string::npos) {
            components.push_back(path.substr(start));
            break;
        }
        if (pos > start) {
            components.push_back(path.substr(start, pos - start));
        }
        start = pos + 1;
    }

    // If not enough components remain after stripping, skip this entry
    if ((int)components.size() <= count) {
        return std::string();
    }

    // Rejoin remaining components
    std::string result;
    for (int i = count; i < (int)components.size(); ++i) {
        if (i > count) {
            result += '/';
        }
        result += components[i];
    }

    // Preserve trailing slash for directory entries
    if (trailing_slash && !result.empty()) {
        result += '/';
    }

    return result;
}

// Open an input stream for reading an entry
QoreObject* QoreTarFile::openInputStream(const char* name, ExceptionSink* xsink) {
    TarUtf8LocaleHelper utf8_locale;
    if (!checkOpen(xsink, false)) {
        return nullptr;
    }

    reopenRead(xsink);
    if (*xsink) {
        return nullptr;
    }

    // names are compared in NFC, so that a name can be looked up in either form
    std::string key = tar_nfc(name);
    struct archive_entry* entry;
    while (nextHeader(entry, xsink)) {
        if (tar_entry_pathname(entry) == key) {
            TarInputStream* is = new TarInputStream(read_archive, entry, xsink);
            if (*xsink) {
                delete is;
                return nullptr;
            }
            return new QoreObject(QC_TARINPUTSTREAM, getProgram(), is);
        }
        archive_read_data_skip(read_archive);
    }

    if (!*xsink) {
        xsink->raiseException("TAR-ERROR", "entry '%s' not found", name);
    }
    return nullptr;
}

// Open an output stream for writing an entry
QoreObject* QoreTarFile::openOutputStream(const char* name, const QoreHashNode* opts, ExceptionSink* xsink) {
    TarUtf8LocaleHelper utf8_locale;
    if (!checkOpen(xsink, true)) {
        return nullptr;
    }

    int mode_val = 0644;
    int uid = 0, gid = 0;
    std::string uname, gname;
    int64 modified_time = 0;
    bool preserve_permissions = true;
    bool dereference_symlinks = false;

    if (opts) {
        parseAddOptions(opts, mode_val, uid, gid, uname, gname, modified_time,
                        preserve_permissions, dereference_symlinks, xsink);
        if (*xsink) {
            return nullptr;
        }
    }

    TarOutputStream* os = new TarOutputStream(this, name, mode_val);
    return new QoreObject(QC_TAROUTPUTSTREAM, getProgram(), os);
}

// Memory read callback for libarchive
la_ssize_t QoreTarFile::memory_read_callback(struct archive*, void* client_data, const void** buffer) {
    TarUtf8LocaleHelper utf8_locale;
    QoreTarFile* self = static_cast<QoreTarFile*>(client_data);

    if (self->memory_pos >= self->memory_buffer.size()) {
        *buffer = nullptr;
        return 0;
    }

    size_t remaining = self->memory_buffer.size() - self->memory_pos;
    size_t to_read = std::min(remaining, (size_t)TAR_BUFFER_SIZE);

    *buffer = self->memory_buffer.data() + self->memory_pos;
    self->memory_pos += to_read;

    return to_read;
}

// Memory close callback
int QoreTarFile::memory_close_callback(struct archive*, void* client_data) {
    TarUtf8LocaleHelper utf8_locale;
    return ARCHIVE_OK;
}

// Memory write callback
la_ssize_t QoreTarFile::memory_write_callback(struct archive*, void* client_data, const void* buffer, size_t length) {
    TarUtf8LocaleHelper utf8_locale;
    QoreTarFile* self = static_cast<QoreTarFile*>(client_data);

    size_t old_size = self->memory_buffer.size();
    self->memory_buffer.resize(old_size + length);
    memcpy(self->memory_buffer.data() + old_size, buffer, length);

    return length;
}

// Stream read callback
la_ssize_t QoreTarFile::stream_read_callback(struct archive*, void* client_data, const void** buffer) {
    TarUtf8LocaleHelper utf8_locale;
    QoreTarFile* self = static_cast<QoreTarFile*>(client_data);
    // Lazy allocation: only allocate buffer when first used by this thread
    static thread_local std::unique_ptr<char[]> read_buffer;
    if (!read_buffer) {
        read_buffer.reset(new char[TAR_BUFFER_SIZE]);
    }

    if (!self->input_stream) {
        return 0;
    }

    ExceptionSink xsink;
    int64 bytes_read = self->input_stream->read(read_buffer.get(), TAR_BUFFER_SIZE, &xsink);
    if (xsink) {
        return ARCHIVE_FATAL;
    }

    *buffer = read_buffer.get();
    return bytes_read;
}

// Stream write callback
la_ssize_t QoreTarFile::stream_write_callback(struct archive*, void* client_data, const void* buffer, size_t length) {
    TarUtf8LocaleHelper utf8_locale;
    QoreTarFile* self = static_cast<QoreTarFile*>(client_data);

    if (!self->output_stream) {
        return ARCHIVE_FATAL;
    }

    ExceptionSink xsink;
    self->output_stream->write(buffer, length, &xsink);
    if (xsink) {
        return ARCHIVE_FATAL;
    }

    return length;
}

// Stream close callback
int QoreTarFile::stream_close_callback(struct archive*, void* client_data) {
    TarUtf8LocaleHelper utf8_locale;
    return ARCHIVE_OK;
}

// QoreTarEntry implementation
QoreTarEntry::QoreTarEntry(const std::string& name, int64 size, int64 modified, int64 accessed,
                           int64 created, int mode, int uid, int gid, const std::string& uname,
                           const std::string& gname, const std::string& type, const std::string& link_target,
                           int devmajor, int devminor)
    : name(name), size(size), modified(modified), accessed(accessed), created(created),
      mode(mode), uid(uid), gid(gid), uname(uname), gname(gname), type(type),
      link_target(link_target), devmajor(devmajor), devminor(devminor) {
}

QoreTarEntry::~QoreTarEntry() {
}

QoreStringNode* QoreTarEntry::getName() const {
    return new QoreStringNode(name);
}

DateTimeNode* QoreTarEntry::getModified() const {
    return DateTimeNode::makeAbsolute(currentTZ(), modified);
}

DateTimeNode* QoreTarEntry::getAccessed() const {
    if (accessed <= 0) {
        return nullptr;
    }
    return DateTimeNode::makeAbsolute(currentTZ(), accessed);
}

DateTimeNode* QoreTarEntry::getCreated() const {
    if (created <= 0) {
        return nullptr;
    }
    return DateTimeNode::makeAbsolute(currentTZ(), created);
}

QoreStringNode* QoreTarEntry::getUname() const {
    if (uname.empty()) {
        return nullptr;
    }
    return new QoreStringNode(uname);
}

QoreStringNode* QoreTarEntry::getGname() const {
    if (gname.empty()) {
        return nullptr;
    }
    return new QoreStringNode(gname);
}

QoreStringNode* QoreTarEntry::getType() const {
    return new QoreStringNode(type);
}

QoreStringNode* QoreTarEntry::getLinkTarget() const {
    if (link_target.empty()) {
        return nullptr;
    }
    return new QoreStringNode(link_target);
}
