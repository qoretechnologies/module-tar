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
#include <fcntl.h>
#include <limits.h>
#include <unistd.h>
#include <atomic>
#include <cerrno>
#include <cstring>
#include <algorithm>
#include <memory>
#include <unordered_map>
#include <unordered_set>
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

//! The memory that the information of an entry needs, without its names
static constexpr int64 TarInfoSize = 2048;

//! A new name for a file in a directory until the file is complete
/** @param dir the directory with a slash at its end, or empty
*/
static std::string tar_new_name(const std::string& dir) {
    static std::atomic<unsigned> sequence{0};
    struct timespec now = {};
    clock_gettime(CLOCK_REALTIME, &now);
    char buf[80];
    snprintf(buf, sizeof(buf), ".qore-tar-%lx-%x-%lx", (unsigned long)getpid(), ++sequence,
        (unsigned long)now.tv_nsec);
    return dir + buf;
}

//! Removes a file with the object, unless it has got its name
class TarNewFile {
public:
    TarNewFile() = default;
    TarNewFile(const TarNewFile&) = delete;
    TarNewFile& operator=(const TarNewFile&) = delete;

    DLLLOCAL ~TarNewFile() {
        if (!path.empty()) {
            unlink(path.c_str());
        }
    }

    //! Sets a new path next to the given one, and returns it
    DLLLOCAL const std::string& create(const std::string& target) {
        size_t pos = target.rfind('/');
        path = tar_new_name(pos == std::string::npos ? std::string() : target.substr(0, pos + 1));
        return path;
    }

    //! Returns the path until the file has got its name
    DLLLOCAL const std::string& getPath() const {
        return path;
    }

    //! Gives the file its name; returns 0, or -1 with errno
    /** @param target the path
        @param replace true to replace a file, link or empty directory; otherwise it is an error if there is one
    */
    DLLLOCAL int commit(const std::string& target, bool replace) {
        if (!replace) {
            if (!link(path.c_str(), target.c_str())) {
                // the destructor removes the other name
                return 0;
            }
            struct stat st;
            if (errno == EEXIST || !lstat(target.c_str(), &st)) {
                errno = EEXIST;
                return -1;
            }
            // the file system has no hard links
        }
        if (rename(path.c_str(), target.c_str())
            && (errno != EISDIR || rmdir(target.c_str()) || rename(path.c_str(), target.c_str()))) {
            return -1;
        }
        path.clear();
        return 0;
    }

private:
    std::string path;
};

//! Finds the directories that libarchive makes for a path
class TarDirectories {
public:
    /** @param make true if missing parents of a path are made
    */
    DLLLOCAL explicit TarDirectories(bool make) : make(make) {
    }

    //! Sets the path that is written next, and counts the directories that will be made for it
    /** @param path the path; it is shorter than PATH_MAX
        @param self true if the path is a directory, too; the entry itself is counted already
        @param entry the name of the entry

        @return 0 for OK, -1 for an exception
    */
    DLLLOCAL int start(const std::string& path, bool self, const char* entry, TarCounter& counter,
                       ExceptionSink* xsink) {
        missing.clear();
        dir = path;
        while (dir.size() > 1 && dir.back() == '/') {
            dir.pop_back();
        }
        // the parents are found from the end, so each one is the start of the path
        std::string parent = dir;
        int64 count = 0;
        int64 size = 0;
        while (true) {
            if (self) {
                struct stat st;
                if (known.count(parent) || !lstat(parent.c_str(), &st) || (errno != ENOENT && errno != ENOTDIR)) {
                    break;
                }
                if (parent.size() < dir.size()) {
                    ++count;
                    size += parent.size();
                }
                missing.push_back(parent.size());
            }
            self = true;
            size_t pos = make ? parent.rfind('/') : std::string::npos;
            if (pos == std::string::npos) {
                break;
            }
            while (pos && parent[pos - 1] == '/') {
                --pos;
            }
            if (!pos) {
                break;
            }
            parent.resize(pos);
        }
        return count ? counter.addDirectories(count, size, entry, xsink) : 0;
    }

    //! Notes the directories that were made since start()
    DLLLOCAL void finish(TarCounter& counter) {
        for (auto i = missing.rbegin(); i != missing.rend(); ++i) {
            struct stat st;
            std::string made = dir.substr(0, *i);
            if (!lstat(made.c_str(), &st)) {
                counter.addWritten(made);
                known.insert(made);
            }
        }
        missing.clear();
    }

private:
    //! directories that were made, so they are not looked for again
    std::unordered_set<std::string> known;
    const bool make;
    //! the path that is written
    std::string dir;
    //! the lengths of the directories in it that are not there
    std::vector<size_t> missing;
};

// Constructor for file-based archive
QoreTarFile::QoreTarFile(const char* path, TarMode mode, int compression_method, int format, const TarLimitValues& limits,
                         ExceptionSink* xsink)
    : filepath(path), mode(mode), write_archive(nullptr),
      compression_method(compression_method), compression_level(-1), format(format), in_memory(false), closed(false),
      limits(limits), input_stream(nullptr), output_stream(nullptr) {
    TarUtf8LocaleHelper utf8_locale;

    // Auto-detect compression from filename if not specified
    if (compression_method < 0) {
        this->compression_method = detect_compression_from_filename(path);
    }

    if (mode == TAR_MODE_READ) {
        checkRead(xsink);
    } else if (mode == TAR_MODE_APPEND) {
        openAppend(xsink);
    } else {
        openWrite(xsink);
    }
}

// Constructor for in-memory archive (from binary data)
QoreTarFile::QoreTarFile(const BinaryNode* data, const TarLimitValues& limits, ExceptionSink* xsink)
    : mode(TAR_MODE_READ), write_archive(nullptr),
      compression_method(TAR_CM_NONE), compression_level(-1), format(TAR_FORMAT_PAX), in_memory(true), closed(false),
      limits(limits), input_stream(nullptr), output_stream(nullptr) {
    TarUtf8LocaleHelper utf8_locale;

    if (data && data->size() > 0) {
        const char* ptr = static_cast<const char*>(data->getPtr());
        memory_buffer->assign(ptr, ptr + data->size());
    }
    checkRead(xsink);
}

// Constructor for new in-memory archive
QoreTarFile::QoreTarFile(int compression_method, int format, const TarLimitValues& limits,
                         ExceptionSink* xsink)
    : mode(TAR_MODE_WRITE), write_archive(nullptr),
      compression_method(compression_method >= 0 ? compression_method : TAR_CM_NONE),
      compression_level(-1), format(format >= 0 ? format : TAR_FORMAT_PAX), in_memory(true), closed(false),
      limits(limits), input_stream(nullptr), output_stream(nullptr) {
    TarUtf8LocaleHelper utf8_locale;

    openWrite(xsink);
}

// Constructor for stream-based reading
QoreTarFile::QoreTarFile(InputStream* input, const TarLimitValues& limits, ExceptionSink* xsink)
    : mode(TAR_MODE_READ), write_archive(nullptr),
      compression_method(TAR_CM_NONE), compression_level(-1), format(TAR_FORMAT_PAX), in_memory(false), closed(false),
      limits(limits), input_stream(input), output_stream(nullptr) {
    TarUtf8LocaleHelper utf8_locale;

    if (input) {
        input->ref();
    }
    // the stream is read by the first call that needs the archive; see openRead()
}

// Constructor for stream-based writing
QoreTarFile::QoreTarFile(OutputStream* output, int compression_method, int format, const TarLimitValues& limits,
                         ExceptionSink* xsink)
    : mode(TAR_MODE_WRITE), write_archive(nullptr),
      compression_method(compression_method >= 0 ? compression_method : TAR_CM_NONE),
      compression_level(-1), format(format >= 0 ? format : TAR_FORMAT_PAX), in_memory(false), closed(false),
      limits(limits), input_stream(nullptr), output_stream(output) {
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

    closed = true;
    if (in_memory) {
        // toData() raises an exception if the archive is not complete
        ExceptionSink ignored;
        finishWrite(&ignored);
        ignored.clear();
    } else {
        finishWrite(xsink);
    }
    if (append_file.reset() && !*xsink) {
        xsink->raiseErrnoException("TAR-ERROR", errno, "failed to write archive '%s'", filepath.c_str());
    }
}

// Writes the end of the archive
int QoreTarFile::finishWrite(ExceptionSink* xsink) {
    if (!write_archive) {
        return 0;
    }
    int rc = archive_write_close(write_archive);
    if (rc != ARCHIVE_OK) {
        raiseWriteError("failed to write the end of the archive", xsink);
    }
    archive_write_free(write_archive);
    write_archive = nullptr;
    return rc == ARCHIVE_OK ? 0 : -1;
}

// Raises the exception for an error of the write archive
void QoreTarFile::raiseWriteError(const char* what, ExceptionSink* xsink) const {
    if (memory_needed) {
        TarCounter counter(getLimits(), "writing a TAR archive in memory");
        if (counter.addMemory(memory_needed, nullptr, xsink)) {
            return;
        }
    }
    xsink->raiseException("TAR-ERROR", "%s: %s", what, write_archive ? get_archive_error(write_archive)
        : "the archive is not complete");
}

// Checks if an archive in memory can have more data
int QoreTarFile::checkMemory(size_t size, ExceptionSink* xsink) const {
    if (!in_memory) {
        return 0;
    }
    TarCounter counter(getLimits(), "writing a TAR archive in memory");
    return counter.addMemory(getBuffer()->size(), nullptr, xsink) || counter.addMemory(size, nullptr, xsink) ? -1 : 0;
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
    if (memory_needed) {
        raiseWriteError("failed to return the archive", xsink);
        return nullptr;
    }

    std::shared_ptr<const TarBuffer> data = getBuffer();
    TarCounter counter(getLimits(), "returning TAR archive data");
    if (counter.addMemory(data->size(), nullptr, xsink)) {
        return nullptr;
    }

    // Create a copy of the data - BinaryNode takes ownership of passed memory
    BinaryNode* result = new BinaryNode();
    if (!data->empty()) {
        result->append(data->data(), data->size());
    }
    return result;
}

// Reads the input stream into memory: it can be read only once
int QoreTarFile::readStream(ExceptionSink* xsink) {
    TarCounter counter(getLimits(), "reading a TAR archive from a stream");
    std::vector<char> buf(TAR_BUFFER_SIZE);
    // after an exception, the next call goes on
    if (counter.addMemory(memory_buffer->size(), nullptr, xsink)) {
        return -1;
    }
    while (true) {
        if (qore_check_cancel(xsink, "reading a TAR archive from a stream")) {
            return -1;
        }
        int64 bytes = input_stream->read(buf.data(), TAR_BUFFER_SIZE, xsink);
        if (*xsink) {
            return -1;
        }
        if (bytes <= 0) {
            break;
        }
        // nobody else has the buffer yet
        memory_buffer->insert(memory_buffer->end(), buf.data(), buf.data() + bytes);
        if (counter.addMemory(bytes, nullptr, xsink)) {
            return -1;
        }
    }
    in_memory = true;
    input_stream->deref(xsink);
    input_stream = nullptr;
    return *xsink ? -1 : 0;
}

// Opens the archive for a call
int QoreTarFile::openRead(TarReader& reader, ExceptionSink* xsink) {
    if (input_stream && readStream(xsink)) {
        return -1;
    }
    if (in_memory) {
        return reader.open(getBuffer(), xsink);
    }
    // check filesystem sandbox access before opening file for reading
    if (!filepath.empty()) {
        QoreSandboxManagerHelper smh(QoreSandboxManagerHelper::Policy);
        if (smh && !smh->checkFilesystemAccess(filepath.c_str(), QSEC_READ, xsink)) {
            return -1;
        }
    }
    return reader.open(filepath.c_str(), xsink);
}

// Checks if the archive can be opened for reading
void QoreTarFile::checkRead(ExceptionSink* xsink) {
    TarReader reader(getLimits(), "opening a TAR archive");
    readable = !openRead(reader, xsink);
}

// Open for writing
void QoreTarFile::openWrite(ExceptionSink* xsink, bool append) {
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
    } else if (append) {
        // no padding at the end, as in other files
        archive_write_set_bytes_in_last_block(write_archive, 1);
        r = archive_write_open(write_archive, this, nullptr, append_write_callback, stream_close_callback);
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
    // 2. Copy all existing entries to a new archive in memory
    // 3. Replace the content of the file; it stays as it is if one of the steps before raises an exception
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

    // there is nothing to copy, and nothing to replace
    if (!S_ISREG(st.st_mode)) {
        openWrite(xsink);
        return;
    }

    TarReader reader(getLimits(), "tar archive copy");
    if (reader.open(filepath.c_str(), xsink)) {
        return;
    }
    openWrite(xsink, true);
    if (*xsink) {
        return;
    }
    if (copyEntries(reader, nullptr, xsink) < 0 || replaceContent(xsink)) {
        archive_write_free(write_archive);
        write_archive = nullptr;
        return;
    }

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

//! Adds the names in the list as the archive presents them; returns 0, or -1 for an exception
static int getNames(const QoreListNode* list, std::unordered_set<std::string>& names, ExceptionSink* xsink) {
    if (!list) {
        return 0;
    }
    ConstListIterator i(list);
    while (i.next()) {
        // entry names are stored and compared in UTF-8
        TempEncodingHelper name(i.getValue().get<const QoreStringNode>(), QCS_UTF8, xsink);
        if (*xsink) {
            return -1;
        }
        names.insert(tar_nfc(name->c_str()));
    }
    return 0;
}

// Copy entries from an archive to the write archive
int64 QoreTarFile::copyEntries(TarReader& reader, const std::unordered_set<std::string>* without,
                               ExceptionSink* xsink) {
    TarUtf8LocaleHelper utf8_locale;
    int64 copied = 0;
    std::unique_ptr<char[]> buffer(new char[TAR_BUFFER_SIZE]);
    // the new archive is kept in memory until all is copied
    size_t size = 0;
    auto count = [&] () -> int {
        size_t added = append_buffer.size() - size;
        size = append_buffer.size();
        return reader.getCounter().addMemory(added, reader.getName().c_str(), xsink);
    };

    while (reader.next(xsink)) {
        // check for interrupt during entry copy
        if (qore_check_cancel(xsink, "tar archive copy")) {
            return -1;
        }
        if (without && without->count(reader.getName())) {
            continue;
        }
        ++copied;

        // The names are written as they are presented (in NFC); libarchive normalized the names of pax headers
        // when it read them, to NFD on macOS
        struct archive_entry* entry = reader.getEntry();
        setEntryNamesNfc(entry);

        // Write header to new archive
        int r = archive_write_header(write_archive, entry);
        if (r != ARCHIVE_OK) {
            raiseWriteError("failed to copy entry header", xsink);
            return -1;
        }
        if (count()) {
            return -1;
        }

        // Copy data if this is a regular file with content
        if (archive_entry_size(entry) > 0) {
            int64 bytes_read;
            while ((bytes_read = reader.read(buffer.get(), TAR_BUFFER_SIZE, xsink)) > 0) {
                if (archive_write_data(write_archive, buffer.get(), bytes_read) < 0) {
                    raiseWriteError("failed to copy entry data", xsink);
                    return -1;
                }
                if (count()) {
                    return -1;
                }
            }
            if (bytes_read < 0) {
                return -1;
            }
        }
    }
    return *xsink ? -1 : copied;
}

// Adds the entries of another archive
int64 QoreTarFile::addEntries(QoreTarFile& source, const QoreListNode* without, ExceptionSink* xsink) {
    TarUtf8LocaleHelper utf8_locale;
    if (&source == this) {
        xsink->raiseException("TAR-ERROR", "the entries of an archive cannot be added to the same archive");
        return -1;
    }
    if (!checkOpen(xsink, true) || !source.checkOpen(xsink, false)) {
        return -1;
    }
    std::unordered_set<std::string> names;
    if (getNames(without, names, xsink)) {
        return -1;
    }
    TarReader reader(source.getLimits(), "tar archive copy");
    if (source.openRead(reader, xsink)) {
        return -1;
    }
    return copyEntries(reader, &names, xsink);
}

// Writes data to the file; returns 0, or -1 with errno
static int tar_write(int fd, const char* ptr, size_t size) {
    while (size) {
        ssize_t rc = write(fd, ptr, size);
        if (rc < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }
        ptr += rc;
        size -= rc;
    }
    return 0;
}

// Replaces the content of the archive file with the copied entries; the file itself, its owner and its mode stay
int QoreTarFile::replaceContent(ExceptionSink* xsink) {
    append_file.reset(open(filepath.c_str(), O_WRONLY | O_TRUNC | O_CLOEXEC));
    if (append_file.get() < 0 || tar_write(append_file.get(), append_buffer.data(), append_buffer.size())) {
        xsink->raiseErrnoException("TAR-ERROR", errno, "failed to write archive '%s'", filepath.c_str());
        return -1;
    }
    TarBuffer().swap(append_buffer);
    return 0;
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
        if (!readable && !in_memory && !input_stream) {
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

    TarReader reader(getLimits(), "tar archive entry enumeration");
    if (openRead(reader, xsink)) {
        return nullptr;
    }

    ReferenceHolder<QoreListNode> list(new QoreListNode(hashdeclTarEntryInfo->getTypeInfo()), xsink);
    while (reader.next(xsink)) {
        if (reader.getCounter().addMemory(getInfoSize(reader), reader.getName().c_str(), xsink)) {
            return nullptr;
        }
        QoreHashNode* info = createEntryInfo(reader.getEntry(), xsink);
        if (*xsink) {
            return nullptr;
        }
        list->push(info, xsink);
    }

    if (*xsink) {
        return nullptr;
    }
    return list.release();
}

// Returns the memory for the information of the current entry
int64 QoreTarFile::getInfoSize(const TarReader& reader) {
    struct archive_entry* entry = reader.getEntry();
    int64 size = TarInfoSize + reader.getName().size();
    for (const char* str : {tar_entry_symlink_raw(entry), tar_entry_hardlink_raw(entry),
            archive_entry_uname_utf8(entry), archive_entry_gname_utf8(entry)}) {
        if (str) {
            size += strlen(str);
        }
    }
    return size;
}

// Get number of entries
int64 QoreTarFile::count(ExceptionSink* xsink) {
    TarUtf8LocaleHelper utf8_locale;
    if (!checkOpen(xsink, false)) {
        return -1;
    }

    TarReader reader(getLimits(), "counting TAR archive entries");
    if (openRead(reader, xsink)) {
        return -1;
    }

    int64 count = 0;
    while (reader.next(xsink)) {
        count++;
    }

    return *xsink ? -1 : count;
}

// Check if entry exists
bool QoreTarFile::hasEntry(const char* name, ExceptionSink* xsink) {
    TarUtf8LocaleHelper utf8_locale;
    if (!checkOpen(xsink, false)) {
        return false;
    }

    // names are compared in NFC, so that a name can be looked up in either form
    TarReader reader(getLimits(), "looking for a TAR archive entry");
    return !openRead(reader, xsink) && reader.find(tar_nfc(name), xsink);
}

// Get entry info
QoreHashNode* QoreTarFile::getEntry(const char* name, ExceptionSink* xsink) {
    TarUtf8LocaleHelper utf8_locale;
    if (!checkOpen(xsink, false)) {
        return nullptr;
    }

    // names are compared in NFC, so that a name can be looked up in either form
    TarReader reader(getLimits(), "looking for a TAR archive entry");
    if (openRead(reader, xsink) || !reader.find(tar_nfc(name), xsink)) {
        return nullptr;
    }
    return createEntryInfo(reader.getEntry(), xsink);
}

// Read entry as binary data
BinaryNode* QoreTarFile::read(const char* name, ExceptionSink* xsink) {
    TarUtf8LocaleHelper utf8_locale;
    if (!checkOpen(xsink, false)) {
        return nullptr;
    }

    TarReader reader(getLimits(), "tar archive data read");
    if (openRead(reader, xsink) || findEx(reader, name, xsink)) {
        return nullptr;
    }
    return reader.readContent(xsink);
}

// Goes to the first entry with the given name
int QoreTarFile::findEx(TarReader& reader, const char* name, ExceptionSink* xsink) {
    // names are compared in NFC, so that a name can be looked up in either form
    if (reader.find(tar_nfc(name), xsink)) {
        return 0;
    }
    if (!*xsink) {
        xsink->raiseException("TAR-ERROR", "entry '%s' not found", name);
    }
    return -1;
}

// Returns true if an entry is a file with its own content
static bool tar_is_file(struct archive_entry* entry) {
    const char* target = tar_entry_hardlink_raw(entry);
    return archive_entry_filetype(entry) == AE_IFREG && !(target && *target);
}

// Reads several files, or all, in one pass
QoreHashNode* QoreTarFile::readAll(const QoreListNode* names, bool latest, ExceptionSink* xsink) {
    TarUtf8LocaleHelper utf8_locale;
    if (!checkOpen(xsink, false)) {
        return nullptr;
    }

    std::unordered_set<std::string> wanted;
    if (getNames(names, wanted, xsink)) {
        return nullptr;
    }

    TarReader reader(getLimits(), "tar archive data read");
    if (openRead(reader, xsink)) {
        return nullptr;
    }

    ReferenceHolder<QoreHashNode> h(new QoreHashNode(binaryTypeInfo), xsink);
    // the first entry of a name counts, as in read(), or the last file
    std::unordered_set<std::string> seen;
    while (reader.next(xsink)) {
        const std::string& name = reader.getName();
        if (names && !wanted.count(name)) {
            continue;
        }
        if (seen.count(name)) {
            if (!latest || !tar_is_file(reader.getEntry())) {
                continue;
            }
            // the older content is released first
            QoreValue old = h->getKeyValue(name.c_str());
            if (old.getType() == NT_BINARY) {
                int64 size = old.get<const BinaryNode>()->size();
                h->setKeyValue(name.c_str(), new BinaryNode, xsink);
                reader.getCounter().addMemory(-size, name.c_str(), xsink);
            }
        } else {
            if (reader.getCounter().addMemory(TarCounter::ItemSize + 2 * (int64)name.size(), name.c_str(), xsink)) {
                return nullptr;
            }
            seen.insert(name);
        }
        if (tar_is_file(reader.getEntry())) {
            BinaryNode* data = reader.readContent(xsink);
            if (!data) {
                return nullptr;
            }
            h->setKeyValue(name.c_str(), data, xsink);
        }
    }
    return *xsink ? nullptr : h.release();
}

// Returns the type of an entry as in TarEntryInfo
static const char* tar_get_type(struct archive_entry* entry) {
    // check for hardlink first (hardlinks can have any filetype)
    const char* target = tar_entry_hardlink_raw(entry);
    if (target && *target) {
        return "hardlink";
    }
    switch (archive_entry_filetype(entry)) {
        case AE_IFREG: return "file";
        case AE_IFDIR: return "directory";
        case AE_IFLNK: return "symlink";
        case AE_IFCHR: return "chardev";
        case AE_IFBLK: return "blockdev";
        case AE_IFIFO: return "fifo";
        case AE_IFSOCK: return "socket";
        default: return "unknown";
    }
}

// Reads the data of all entries
QoreListNode* QoreTarFile::verify(ExceptionSink* xsink) {
    TarUtf8LocaleHelper utf8_locale;
    if (!checkOpen(xsink, false)) {
        return nullptr;
    }

    TarReader reader(getLimits(), "tar archive verification");
    if (openRead(reader, xsink)) {
        return nullptr;
    }

    std::unique_ptr<char[]> buffer(new char[TAR_BUFFER_SIZE]);
    ReferenceHolder<QoreListNode> list(new QoreListNode(hashdeclTarVerifyResult->getTypeInfo()), xsink);
    bool stop = false;
    while (!stop && reader.next(xsink)) {
        const std::string& name = reader.getName();
        if (reader.getCounter().addMemory(TarInfoSize + (int64)name.size(), name.c_str(), xsink)) {
            return nullptr;
        }
        int64 expected = tar_is_file(reader.getEntry()) ? archive_entry_size(reader.getEntry()) : 0;
        int64 size = 0;
        SimpleRefHolder<QoreStringNode> error;
        if (expected > 0) {
            ExceptionSink read_xsink;
            int64 rc;
            while ((rc = reader.read(buffer.get(), TAR_BUFFER_SIZE, &read_xsink)) > 0) {
            }
            size = reader.getReturned();
            if (rc < 0) {
                QoreValue err = read_xsink.getExceptionErr();
                if (err.getType() != NT_STRING || strcmp(err.get<const QoreStringNode>()->c_str(), "TAR-ERROR")) {
                    // a limit, or the call was cancelled
                    xsink->assimilate(read_xsink);
                    return nullptr;
                }
                QoreStringValueHelper desc(read_xsink.getExceptionDesc());
                error = new QoreStringNode(**desc);
                read_xsink.clear();
                // the place of the next entry is not known
                stop = true;
            } else if (size != expected) {
                error = new QoreStringNodeMaker("expected " QLLD " bytes, got " QLLD, expected, size);
            }
        }

        ReferenceHolder<QoreHashNode> h(new QoreHashNode(hashdeclTarVerifyResult, xsink), xsink);
        h->setKeyValue("name", new QoreStringNode(name, QCS_UTF8), xsink);
        h->setKeyValue("type", new QoreStringNode(tar_get_type(reader.getEntry())), xsink);
        h->setKeyValue("size", size, xsink);
        h->setKeyValue("valid", !error, xsink);
        if (error) {
            h->setKeyValue("error", error.release(), xsink);
        }
        list->push(h.release(), xsink);
    }
    return *xsink ? nullptr : list.release();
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

    int filetype = archive_entry_filetype(entry);
    // (hardlinks can have any filetype)
    const char* hardlink_target = tar_entry_hardlink_raw(entry);
    info->setKeyValue("type", new QoreStringNode(tar_get_type(entry)), xsink);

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
        raiseWriteError("failed to write entry header", xsink);
        archive_entry_free(entry);
        return;
    }

    if (data && data->size() > 0) {
        la_ssize_t written = archive_write_data(write_archive, data->getPtr(), data->size());
        if (written < 0 || (size_t)written != data->size()) {
            raiseWriteError("failed to write entry data", xsink);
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
        raiseWriteError("failed to write entry header", xsink);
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
                raiseWriteError("failed to write file data", xsink);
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
        raiseWriteError("failed to write directory entry", xsink);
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
        raiseWriteError("failed to write symlink entry", xsink);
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
        raiseWriteError("failed to write hardlink entry", xsink);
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

// Writes the current entry to the file system
int QoreTarFile::writeEntry(TarReader& reader, struct archive* disk, const std::string& path, TarNewFile* file,
                            bool overwrite, TarDirectories& directories, ExceptionSink* xsink) {
    struct archive_entry* entry = reader.getEntry();
    const char* name = reader.getName().c_str();
    TarCounter& counter = reader.getCounter();
    bool is_dir = archive_entry_filetype(entry) == AE_IFDIR;

    // a file is written under another name first, which can be longer; also the directories are only made if it fits
    size_t size = std::max(path.size(), file ? file->getPath().size() : 0);
    if (size >= PATH_MAX) {
        xsink->raiseException("TAR-ERROR", "failed to extract an entry: its path needs " QLLD " bytes, and the system "
            "allows less than %d", (int64)size, PATH_MAX);
        return -1;
    }
    if (directories.start(path, is_dir, name, counter, xsink)) {
        return -1;
    }
    int r = archive_write_header(disk, entry);
    directories.finish(counter);
    if (r != ARCHIVE_OK) {
        xsink->raiseException("TAR-ERROR", "failed to extract '%s': %s", name, get_archive_error(disk));
        archive_write_finish_entry(disk);
        return -1;
    }

    // Copy data
    if (archive_entry_size(entry) > 0) {
        const void* buffer;
        size_t size;
        la_int64_t offset;

        while (reader.readBlock(buffer, size, offset, xsink) > 0) {
            if (archive_write_data_block(disk, buffer, size, offset) != ARCHIVE_OK) {
                xsink->raiseException("TAR-ERROR", "failed to write data for '%s': %s", name,
                                      get_archive_error(disk));
                break;
            }
        }
    }

    // times or an owner that cannot be set are a warning
    if (archive_write_finish_entry(disk) < ARCHIVE_WARN && !*xsink) {
        xsink->raiseException("TAR-ERROR", "failed to write '%s': %s", name, get_archive_error(disk));
    }
    if (*xsink) {
        return -1;
    }
    if (file && file->commit(path, overwrite)) {
        if (errno == EEXIST && !overwrite) {
            // it was made meanwhile, and stays
            return 0;
        }
        xsink->raiseErrnoException("TAR-ERROR", errno, "failed to extract '%s'", name);
        return -1;
    }
    if (!is_dir) {
        counter.addWritten(path);
    }
    return 0;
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

    TarReader reader(getLimits(), "tar archive extraction");
    if (openRead(reader, xsink)) {
        return nullptr;
    }
    TarDirectories directories(create_directories);

    // Set up disk writer
    std::unique_ptr<struct archive, int (*)(struct archive*)> disk_guard(archive_write_disk_new(), archive_write_free);
    struct archive* disk = disk_guard.get();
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

    while (reader.next(xsink)) {
        // check for interrupt during extraction
        if (qore_check_cancel(xsink, "tar archive extraction")) {
            break;
        }

        // Build destination path from the name in NFC, as the name is presented; it is copied before
        // archive_entry_set_pathname invalidates libarchive's
        struct archive_entry* entry = reader.getEntry();
        const std::string& entry_name = reader.getName();

        // a single entry: the other entries are skipped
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
        // the paths and names in the lists
        if (reader.getCounter().addMemory(TarCounter::ItemSize + 2 * (int64)dest_path.size(), entry_name.c_str(),
                xsink)) {
            break;
        }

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

        // a file gets its name when it is complete; what is there already stays until then
        TarNewFile file;
        size_t slash = dest_path.rfind('/');
        bool is_new = tar_is_file(entry) && slash + 1 < dest_path.size() && dest_path.compare(slash, 3, "/.");
        // what is there already is not an error then
        struct stat st;
        bool keep = !overwrite && archive_entry_filetype(entry) != AE_IFDIR && !lstat(dest_path.c_str(), &st);
        archive_entry_set_pathname(entry, is_new ? file.create(dest_path).c_str() : dest_path.c_str());

        if (!keep && writeEntry(reader, disk, dest_path, is_new ? &file : nullptr, overwrite, directories, xsink)) {
            break;
        }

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

    std::unique_ptr<char[]> buffer(new char[TAR_BUFFER_SIZE]);
    struct stat st;
    bool exists = !stat(destination, &st);
    if (exists && S_ISREG(st.st_mode)) {
        // the content of the file is replaced, so its owner, its mode and its links stay; it is only touched if the
        // whole entry can be read
        TarReader check(getLimits(), "tar archive entry extraction");
        if (openRead(check, xsink) || findEx(check, name, xsink)) {
            return;
        }
        while (check.read(buffer.get(), TAR_BUFFER_SIZE, xsink) > 0) {
        }
        if (*xsink) {
            return;
        }
    }

    TarReader reader(getLimits(), "tar archive entry extraction");
    if (openRead(reader, xsink) || findEx(reader, name, xsink)) {
        return;
    }

    // a new file gets its name when it is complete; a link to a place where nothing is yet is followed
    TarNewFile file;
    bool is_new = !exists && lstat(destination, &st);
    const char* path = is_new ? file.create(destination).c_str() : destination;
    TarFd fd(open(path, O_WRONLY | O_CREAT | O_CLOEXEC | (is_new ? O_EXCL : O_TRUNC), 0666));
    if (fd.get() < 0) {
        xsink->raiseException("TAR-ERROR", "failed to open destination file '%s': %s", destination, strerror(errno));
        return;
    }

    int64 bytes_read;
    while ((bytes_read = reader.read(buffer.get(), TAR_BUFFER_SIZE, xsink)) > 0) {
        if (tar_write(fd.get(), buffer.get(), bytes_read)) {
            xsink->raiseErrnoException("TAR-ERROR", errno, "failed to write to destination file '%s'", destination);
            return;
        }
    }
    if (bytes_read < 0) {
        return;
    }
    if (fd.reset() || (is_new && file.commit(destination, true))) {
        xsink->raiseErrnoException("TAR-ERROR", errno, "failed to write to destination file '%s'", destination);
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

    // the stream has its own reader, so other calls do not change its position
    std::unique_ptr<TarReader> reader(new TarReader(getLimits(), "reading a TAR archive entry",
        "TAR-READ-ERROR"));
    if (openRead(*reader, xsink) || findEx(*reader, name, xsink)) {
        return nullptr;
    }
    return new QoreObject(QC_TARINPUTSTREAM, getProgram(), new TarInputStream(std::move(reader)));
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

// Returns the archive in memory
std::shared_ptr<const TarBuffer> QoreTarFile::getBuffer() const {
    AutoLocker al(buffer_lock);
    return memory_buffer;
}

// Memory close callback
int QoreTarFile::memory_close_callback(struct archive*, void* client_data) {
    TarUtf8LocaleHelper utf8_locale;
    return ARCHIVE_OK;
}

// Memory write callback
la_ssize_t QoreTarFile::memory_write_callback(struct archive* a, void* client_data, const void* buffer,
                                              size_t length) {
    TarUtf8LocaleHelper utf8_locale;
    QoreTarFile* self = static_cast<QoreTarFile*>(client_data);
    int64 allowed = self->getLimits().max_memory_size;

    AutoLocker al(self->buffer_lock);
    if (self->memory_buffer.use_count() > 1) {
        // a stream reads it
        self->memory_buffer = std::make_shared<TarBuffer>(*self->memory_buffer);
    }
    const char* ptr = static_cast<const char*>(buffer);
    int64 needed = self->memory_buffer->size() + length;
    if (needed > allowed || self->memory_needed) {
        // raiseWriteError() raises the exception
        self->memory_needed = std::max(needed, self->memory_needed);
        archive_set_error(a, ENOMEM, "the archive needs too much memory");
        return ARCHIVE_FATAL;
    }
    self->memory_buffer->insert(self->memory_buffer->end(), ptr, ptr + length);

    return length;
}

// Write callback for an archive that new entries are added to
la_ssize_t QoreTarFile::append_write_callback(struct archive* a, void* client_data, const void* buffer,
                                              size_t length) {
    QoreTarFile* self = static_cast<QoreTarFile*>(client_data);
    const char* ptr = static_cast<const char*>(buffer);

    if (self->append_file.get() < 0) {
        self->append_buffer.insert(self->append_buffer.end(), ptr, ptr + length);
        return length;
    }
    if (tar_write(self->append_file.get(), ptr, length)) {
        archive_set_error(a, errno, "Write error");
        return ARCHIVE_FATAL;
    }
    return length;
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
