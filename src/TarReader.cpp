/* -*- mode: c++; indent-tabs-mode: nil -*- */
/** @file TarReader.cpp reads an archive once and counts what it reads */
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

#include "TarReader.h"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

//! Returns the code of the filter that unpacks an archive with the given first bytes
static int tar_find_filter(const unsigned char* p, size_t size) {
    auto starts = [p, size](const char* magic, size_t len) {
        return size >= len && !memcmp(p, magic, len);
    };
    if (starts("\x1f\x8b", 2)) {
        return ARCHIVE_FILTER_GZIP;
    }
    if (starts("\x1f\x9d", 2)) {
        return ARCHIVE_FILTER_COMPRESS;
    }
    if (starts("BZh", 3)) {
        return ARCHIVE_FILTER_BZIP2;
    }
    if (starts("\xfd" "7zXZ\0", 6)) {
        return ARCHIVE_FILTER_XZ;
    }
    if (starts("LZIP", 4)) {
        return ARCHIVE_FILTER_LZIP;
    }
    // the second one starts a frame that is skipped
    if (starts("\x28\xb5\x2f\xfd", 4) || (size >= 4 && (p[0] & 0xf0) == 0x50 && !memcmp(p + 1, "\x2a\x4d\x18", 3))) {
        return ARCHIVE_FILTER_ZSTD;
    }
    // the second one is the old format
    if (starts("\x04\x22\x4d\x18", 4) || starts("\x02\x21\x4c\x18", 4)) {
        return ARCHIVE_FILTER_LZ4;
    }
    // lzma has no magic number: a byte with parameters, the size of the dictionary (one or two bits are set), the size
    // of the data or -1, and the first byte of the data, which is 0
    if (size > 13 && p[0] < 225 && !p[13] && (size < 262 || memcmp(p + 257, "ustar", 5))) {
        uint32_t dict = p[1] | p[2] << 8 | p[3] << 16 | (uint32_t)p[4] << 24;
        uint32_t rest = dict & (dict - 1);
        bool unknown = !memcmp(p + 5, "\xff\xff\xff\xff\xff\xff\xff\xff", 8);
        if (dict >= 4096 && !(rest & (rest - 1)) && (unknown || (!p[11] && !p[12]))) {
            return ARCHIVE_FILTER_LZMA;
        }
    }
    return ARCHIVE_FILTER_NONE;
}

//! What can be read, for errors
#define TAR_READABLE "only tar archives with at most one compression can be read: gzip, bzip2, compress, lzma, xz, " \
    "lzip, zstd or lz4"

TarReader::~TarReader() {
    if (archive) {
        archive_read_free(archive);
    }
    if (unpacker) {
        archive_read_free(unpacker);
    }
    if (fd >= 0) {
        close(fd);
    }
}

la_ssize_t TarReader::readInputCallback(struct archive* a, void* self, const void** ptr) {
    return static_cast<TarReader*>(self)->readInput(a, ptr);
}

la_ssize_t TarReader::readBytesCallback(struct archive*, void* self, const void** ptr) {
    return static_cast<TarReader*>(self)->readBytes(ptr);
}

la_int64_t TarReader::skipBytesCallback(struct archive*, void* self, la_int64_t size) {
    return static_cast<TarReader*>(self)->skipBytes(size);
}

int TarReader::checkSilent(struct archive* for_archive) const {
    if (!unpacker || input_pos - unpacked_pos <= MaxSilentSize) {
        return 0;
    }
    // older versions of libarchive do not know "%lld"
    archive_set_error(for_archive, EINVAL, "the compression has more than %jd bytes without content",
        static_cast<intmax_t>(MaxSilentSize));
    return -1;
}

la_ssize_t TarReader::readInput(struct archive* for_archive, const void** ptr) {
    if (data) {
        size_t size = std::min<size_t>(data->size() - input_pos, BlockSize);
        *ptr = data->data() + input_pos;
        input_pos += size;
        if (checkSilent(for_archive)) {
            return ARCHIVE_FATAL;
        }
        return counter.checkCancel(size, sink) ? ARCHIVE_FATAL : size;
    }
    *ptr = buffer.get();
    if (!peeked) {
        ssize_t rc;
        do {
            rc = ::read(fd, buffer.get(), BlockSize);
        } while (rc < 0 && errno == EINTR);
        if (rc < 0) {
            archive_set_error(for_archive, errno, "the archive cannot be read: %s", strerror(errno));
            return ARCHIVE_FATAL;
        }
        buffered = rc;
        input_pos += rc;
    }
    peeked = false;
    if (checkSilent(for_archive)) {
        return ARCHIVE_FATAL;
    }
    if (input_size == INT64_MAX) {
        // the size of a pipe is not known
        counter.setArchiveSize(input_pos);
    }
    return counter.checkCancel(buffered, sink) ? ARCHIVE_FATAL : buffered;
}

la_ssize_t TarReader::readBytes(const void** ptr) {
    // more data is needed, so what was returned before is used
    if (count(delivered, sink)) {
        return ARCHIVE_FATAL;
    }
    if (in_header) {
        // libarchive can need much time for a block
        if (counter.checkCancel(sink)) {
            return ARCHIVE_FATAL;
        }
        int64 size = delivered - header_start;
        if (size > MaxHeaderSize) {
            sink->raiseException("TAR-ERROR", "cannot read an archive entry header: the headers of an entry are larger "
                "than " QLLD " bytes", +MaxHeaderSize);
            return ARCHIVE_FATAL;
        }
        if (size > BlockSize && counter.checkMemory(size * HeaderMemory, sink)) {
            return ARCHIVE_FATAL;
        }
    }
    la_ssize_t rc;
    if (unpacker) {
        while (!block_size) {
            if (unpacked) {
                return 0;
            }
            const void* p;
            la_int64_t offset;
            int r = archive_read_data_block(unpacker, &p, &block_size, &offset);
            if (r == ARCHIVE_EOF) {
                block_size = 0;
                unpacked = true;
                continue;
            }
            if (r != ARCHIVE_OK && r != ARCHIVE_WARN) {
                block_size = 0;
                archive_set_error(archive, archive_errno(unpacker), "%s", get_archive_error(unpacker));
                return ARCHIVE_FATAL;
            }
            block = static_cast<const char*>(p);
        }
        unpacked_pos = input_pos;
        rc = std::min<size_t>(block_size, BlockSize);
        *ptr = block;
        block += rc;
        block_size -= rc;
    } else {
        rc = readInput(archive, ptr);
        if (rc < 0) {
            return rc;
        }
    }
    if (findLists(static_cast<const char*>(*ptr), rc)) {
        return ARCHIVE_FATAL;
    }
    delivered += rc;
    return rc;
}

//! Returns the number in a field of a tar header; -1 if there is none
static int64 tar_header_number(const char* field, size_t size) {
    if (*field & 0x80) {
        // a binary number; only small ones are of interest
        int64 rv = *field & 0x3f;
        for (size_t i = 1; i < size; ++i) {
            if (rv > (INT64_MAX >> 8)) {
                return INT64_MAX;
            }
            rv = (rv << 8) | static_cast<unsigned char>(field[i]);
        }
        return rv;
    }
    size_t i = 0;
    while (i < size && (field[i] == ' ' || field[i] == '\t')) {
        ++i;
    }
    int64 rv = -1;
    for (; i < size && field[i] >= '0' && field[i] <= '7'; ++i) {
        rv = std::max<int64>(rv, 0) * 8 + (field[i] - '0');
    }
    return rv;
}

//! Returns true if the block can be a header of tar
static bool tar_is_header(const char* header) {
    int64 number = tar_header_number(header + 148, 8);
    if (number <= 0) {
        return false;
    }
    // the sum of all bytes, with spaces in its own field; some writers used signed bytes
    int64 sum = 8 * ' ';
    int64 signed_sum = sum;
    for (size_t i = 0; i < 512; ++i) {
        if (i < 148 || i >= 156) {
            sum += static_cast<unsigned char>(header[i]);
            signed_sum += static_cast<signed char>(header[i]);
        }
    }
    return number == sum || number == signed_sum;
}

void TarReader::findListsAt(const char* ptr, size_t size, int64 offset) {
    int64 end = offset + size;
    // the headers of tar are at multiples of 512
    int64 pos = (std::max(next_header, offset) + 511) / 512 * 512;
    for (; pos + 512 <= end; pos += 512) {
        const char* header = ptr + (pos - offset);
        if (!tar_is_header(header)) {
            continue;
        }
        int64 content = std::max<int64>(tar_header_number(header + 124, 12), 0);
        switch (header[156]) {
            case 'A':
                // an access list of Solaris
                lists.emplace_back(pos, content);
                // fall through
            case 'g':
            case 'K':
            case 'L':
            case 'x':
            case 'X':
                if (content <= MaxHeaderSize) {
                    headers.emplace_back(pos, pos + 512 + (content + 511) / 512 * 512);
                }
                break;
            case 'N':
            case 'V':
                // versions of libarchive differ
                break;
            default:
                headers.emplace_back(pos, 0);
                break;
        }
    }
    next_header = std::max(next_header, pos);

    // the records of pax headers are "<size of the record> <key>=<value>\n"; the value can have any bytes
    static const char Key[] = " SCHILY.acl.";
    static constexpr size_t KeySize = sizeof(Key) - 1;
    size_t start = std::max<int64>(next_key - offset, 0);
    while (start < size) {
        const char* key = static_cast<const char*>(memmem(ptr + start, size - start, Key, KeySize));
        if (!key) {
            break;
        }
        size_t at = key - ptr;
        start = at + KeySize;
        next_key = offset + start;
        int64 list = 0;
        int64 unit = 1;
        size_t digits = at;
        while (digits && isdigit(static_cast<unsigned char>(ptr[digits - 1]))) {
            // leading zeros are allowed
            int digit = ptr[--digits] - '0';
            if (digit) {
                list = unit > MaxListSize ? MaxListSize + 1 : list + digit * unit;
            }
            unit = std::min<int64>(unit * 10, MaxListSize * 10);
        }
        if (list) {
            lists.emplace_back(offset + at, list);
        }
    }
}

int64 TarReader::findLastHeader() const {
    int64 pos = header_offset;
    // the headers are in the order of their offsets
    for (const std::pair<int64, int64>& header : headers) {
        if (header.first < pos) {
            continue;
        }
        if (header.first > pos) {
            break;
        }
        if (!header.second) {
            return pos;
        }
        pos = header.second;
    }
    return INT64_MAX;
}

int TarReader::findLists(const char* ptr, size_t size) {
    // what is needed from the last block: the digits before a key, and a header that is not complete
    static constexpr size_t TailSize = 1023;
    int64 offset = delivered + sought;
    if (offset != list_end) {
        // data was skipped
        list_tail.clear();
    }
    if (!in_header) {
        // the reader is behind the start of the last block, so an older list belongs to no later header
        int64 old = list_block - TailSize;
        auto is_old = [old](const std::pair<int64, int64>& i) { return i.first < old; };
        lists.erase(std::remove_if(lists.begin(), lists.end(), is_old), lists.end());
        headers.erase(std::remove_if(headers.begin(), headers.end(), is_old), headers.end());
    }
    list_block = offset;
    list_end = offset + size;

    if (!list_tail.empty()) {
        size_t old = list_tail.size();
        list_tail.append(ptr, std::min(size, TailSize));
        findListsAt(list_tail.data(), list_tail.size(), offset - old);
    }
    findListsAt(ptr, size, offset);
    if (size >= TailSize) {
        list_tail.assign(ptr + size - TailSize, TailSize);
    } else {
        if (list_tail.empty()) {
            list_tail.assign(ptr, size);
        }
        if (list_tail.size() > TailSize) {
            list_tail.erase(0, list_tail.size() - TailSize);
        }
    }

    if (in_header) {
        // the content of the entry is not a list
        int64 last = findLastHeader();
        int64 sum = 0;
        for (const std::pair<int64, int64>& list : lists) {
            if (list.first >= header_offset && list.first < last) {
                sum += std::min(list.second, MaxListSize + 1);
                if (sum > MaxListSize) {
                    sink->raiseException("TAR-ERROR", "cannot read an archive entry header: the access lists of an "
                        "entry are larger than " QLLD " bytes", +MaxListSize);
                    return -1;
                }
            }
        }
    }
    return 0;
}

la_int64_t TarReader::skipBytes(la_int64_t size) {
    size = std::min<int64>(size, input_size - input_pos);
    if (size <= 0 || (!data && lseek(fd, size, SEEK_CUR) < 0)) {
        // it is read then
        return 0;
    }
    input_pos += size;
    sought += size;
    return size;
}

int TarReader::openUnpacker(int filter, const unsigned char* start, size_t size, ExceptionSink* xsink) {
    unpacker = archive_read_new();
    if (!unpacker) {
        xsink->raiseException("TAR-ERROR", "failed to create archive reader");
        return -1;
    }
    archive_read_support_format_raw(unpacker);
    archive_read_support_format_empty(unpacker);
    int rc;
    if (filter == ARCHIVE_FILTER_COMPRESS) {
        // this filter reads data when it is created, so it cannot be set before the archive is opened; libarchive
        // looks for it once more in the unpacked data then, which starts with the first code of 9 bits
        if (size < 5 || start[3] == 0x1f || (start[4] & 1)) {
            xsink->raiseException("TAR-ERROR", "failed to open archive for reading: " TAR_READABLE);
            return -1;
        }
        rc = archive_read_support_filter_compress(unpacker);
    } else {
        rc = archive_read_append_filter(unpacker, filter);
    }
    // a warning means that a program would unpack it
    if (rc == ARCHIVE_OK) {
        rc = archive_read_open(unpacker, this, nullptr, readInputCallback, nullptr);
    }
    // data that the filter cannot unpack looks like no data, and the next call removes the error
    if (rc == ARCHIVE_OK && !archive_error_string(unpacker)) {
        struct archive_entry* raw;
        rc = archive_read_next_header(unpacker, &raw);
        if (rc == ARCHIVE_EOF && archive_filter_bytes(unpacker, -1) > 0) {
            // an archive without content
            unpacked = true;
            rc = ARCHIVE_OK;
        }
    } else {
        rc = ARCHIVE_FATAL;
    }
    if (rc != ARCHIVE_OK && !*xsink) {
        const char* error = archive_error_string(unpacker);
        xsink->raiseException("TAR-ERROR", "failed to open archive for reading: %s", error ? error
            : "the compressed data is damaged or not complete");
    }
    return *xsink ? -1 : 0;
}

int TarReader::openInput(bool can_seek, ExceptionSink* xsink) {
    counter.setArchiveSize(input_size);
    archive = archive_read_new();
    if (!archive) {
        xsink->raiseException("TAR-ERROR", "failed to create archive reader");
        return -1;
    }

    // tar archives of all kinds, and empty data; other formats can be compressed themselves
    archive_read_support_format_tar(archive);
    archive_read_support_format_empty(archive);

#ifdef DEBUG
    // the tests set it as it is on macOS
    if (getenv("QORE_TAR_TEST_MAC_EXT")) {
        archive_read_set_format_option(archive, "tar", "mac-ext", "1");
    }
#endif

    // on macOS, libarchive would take a file "._x" as metadata of the next entry; it is an entry like all others.
    // ARCHIVE_FAILED: this version of libarchive doesn't have the option
    if (archive_read_set_format_option(archive, "tar", "mac-ext", nullptr) < ARCHIVE_FAILED) {
        xsink->raiseException("TAR-ERROR", "failed to open archive for reading: %s", get_archive_error(archive));
        return -1;
    }

    const unsigned char* start;
    size_t size;
    if (data) {
        start = reinterpret_cast<const unsigned char*>(data->data());
        size = data->size();
    } else {
        buffer.reset(new char[BlockSize]);
        // a pipe can return less
        while (buffered < BlockSize) {
            ssize_t rc = ::read(fd, buffer.get() + buffered, BlockSize - buffered);
            if (rc < 0 && errno == EINTR) {
                if (counter.checkCancel(BlockSize, xsink)) {
                    return -1;
                }
                continue;
            }
            if (rc < 0) {
                xsink->raiseErrnoException("TAR-ERROR", errno, "failed to open archive for reading");
                return -1;
            }
            if (!rc) {
                break;
            }
            buffered += rc;
        }
        input_pos = buffered;
        peeked = true;
        start = reinterpret_cast<const unsigned char*>(buffer.get());
        size = buffered;
    }

    int filter = tar_find_filter(start, size);
    if (filter != ARCHIVE_FILTER_NONE) {
        if (openUnpacker(filter, start, size, xsink)) {
            return -1;
        }
        can_seek = false;
    }

    int rc = archive_read_open2(archive, this, nullptr, readBytesCallback, can_seek ? skipBytesCallback : nullptr,
        nullptr);
    if (*xsink) {
        return -1;
    }
    if (rc != ARCHIVE_OK) {
        xsink->raiseException("TAR-ERROR", "failed to open archive for reading: %s; " TAR_READABLE,
            get_archive_error(archive));
        return -1;
    }
    opened = true;
    return 0;
}

int TarReader::open(const std::shared_ptr<const TarBuffer>& archive_data, ExceptionSink* xsink) {
    assert(!archive);
    sink = xsink;
    if (!archive_data || archive_data->empty()) {
        // an exception is raised when an entry is read
        return 0;
    }
    data = archive_data;
    input_size = data->size();
    return openInput(true, xsink);
}

int TarReader::open(const char* path, ExceptionSink* xsink) {
    assert(!archive);
    sink = xsink;
    struct stat st;
    fd = ::open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0 || fstat(fd, &st)) {
        xsink->raiseErrnoException("TAR-ERROR", errno, "failed to open archive for reading: '%s'", path);
        return -1;
    }
    bool is_file = S_ISREG(st.st_mode);
    input_size = is_file ? (int64)st.st_size : INT64_MAX;
    return openInput(is_file, xsink);
}

int TarReader::count(int64 pos, ExceptionSink* xsink) {
    // zeros that are not in the archive are counted, too
    pos = std::max(pos, entry_start + returned) + zeros;
    if (pos <= counted) {
        return 0;
    }
    int64 size = pos - counted;
    counted = pos;
    return counter.addBytes(size, entry ? name.c_str() : nullptr, xsink);
}

int TarReader::skip(ExceptionSink* xsink) {
    // an error in the archive is found when the next header is read
    archive_read_data_skip(archive);
    if (*xsink) {
        return -1;
    }
    zeros += std::max<int64>(entry_start + returned - getPosition(), 0);
    entry_start = 0;
    returned = 0;
    return 0;
}

/* libarchive reports a header it could only partly read (for example, a name it cannot convert) as
   ARCHIVE_WARN, a damaged header it skipped while looking for the next one as ARCHIVE_RETRY, and a damaged
   archive as ARCHIVE_FAILED or ARCHIVE_FATAL.  Stopping at such a header without an error silently truncated
   entry listings, lookups and extraction: an archive with an unreadable entry looked complete without it.
   An entry read with a warning is used only when its name is readable; every other result except the end of
   the archive raises an exception.
*/
bool TarReader::next(ExceptionSink* xsink) {
    if (!opened) {
        xsink->raiseException("TAR-ERROR", "cannot read an archive entry header: there is no archive");
        return false;
    }
    sink = xsink;
    if (entry && skip(xsink)) {
        return false;
    }
    entry = nullptr;
    header_start = getPosition();
    header_offset = archive_filter_bytes(archive, 0);
    in_header = true;
    int rc = archive_read_next_header(archive, &entry);
    in_header = false;
    if (*xsink) {
        entry = nullptr;
        return false;
    }
    switch (rc) {
        case ARCHIVE_OK:
            break;
        case ARCHIVE_EOF:
            entry = nullptr;
            count(getPosition(), xsink);
            return false;
        case ARCHIVE_WARN: {
            const char* raw = tar_entry_pathname_raw(entry);
            if (raw && *raw) {
                break;
            }
            xsink->raiseException("TAR-ERROR", "cannot read the name of an archive entry: %s",
                                  get_archive_error(archive));
            entry = nullptr;
            return false;
        }
        case ARCHIVE_RETRY:
            xsink->raiseException("TAR-ERROR", "damaged archive entry header: %s", get_archive_error(archive));
            entry = nullptr;
            return false;
        default:
            xsink->raiseException("TAR-ERROR", "cannot read an archive entry header: %s", get_archive_error(archive));
            entry = nullptr;
            return false;
    }

    name = tar_entry_pathname(entry);
    entry_start = getPosition();
    return !counter.addEntry(xsink) && !count(entry_start, xsink);
}

bool TarReader::find(const std::string& key, ExceptionSink* xsink) {
    while (next(xsink)) {
        if (name == key) {
            return true;
        }
    }
    return false;
}

int64 TarReader::read(void* ptr, int64 size, ExceptionSink* xsink) {
    sink = xsink;
    char* buf = static_cast<char*>(ptr);
    int64 total = 0;
    while (total < size) {
        la_ssize_t rc = archive_read_data(archive, buf + total, std::min<int64>(size - total, +BlockSize));
        if (*xsink) {
            return -1;
        }
        if (rc < 0) {
            xsink->raiseException(read_error, "failed to read entry data: %s", get_archive_error(archive));
            return -1;
        }
        if (!rc) {
            break;
        }
        total += rc;
        returned += rc;
        if (count(getPosition(), xsink)) {
            return -1;
        }
    }
    return total;
}

int TarReader::readBlock(const void*& ptr, size_t& size, la_int64_t& offset, ExceptionSink* xsink) {
    sink = xsink;
    int rc = archive_read_data_block(archive, &ptr, &size, &offset);
    if (*xsink) {
        return -1;
    }
    if (rc == ARCHIVE_EOF) {
        return 0;
    }
    if (rc != ARCHIVE_OK && rc != ARCHIVE_WARN) {
        xsink->raiseException("TAR-ERROR", "failed to read data of entry '%s': %s", name.c_str(),
            get_archive_error(archive));
        return -1;
    }
    // libarchive counts a block when the next one is read
    returned += size;
    return count(getPosition(), xsink) ? -1 : 1;
}

BinaryNode* TarReader::readContent(ExceptionSink* xsink) {
    int64 size = archive_entry_size(entry);
    SimpleRefHolder<BinaryNode> rv(new BinaryNode);
    if (size <= 0) {
        return rv.release();
    }
    if (counter.addContent(size, name.c_str(), xsink)) {
        return nullptr;
    }
    // the memory is not allocated at once: a header can give any size
    std::unique_ptr<char[]> buf(new char[BlockSize]);
    while (true) {
        int64 rc = read(buf.get(), BlockSize, xsink);
        if (rc < 0) {
            return nullptr;
        }
        if (!rc) {
            break;
        }
        if (rc > size - (int64)rv->size()) {
            xsink->raiseException("TAR-ERROR", "failed to read entry data: entry '%s' has more data than its header "
                "gives", name.c_str());
            return nullptr;
        }
        rv->append(buf.get(), rc);
    }
    return rv.release();
}
