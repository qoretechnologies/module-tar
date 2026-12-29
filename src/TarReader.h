/* -*- mode: c++; indent-tabs-mode: nil -*- */
/** @file TarReader.h reads an archive once and counts what it reads */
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

#ifndef _QORE_TAR_TARREADER_H
#define _QORE_TAR_TARREADER_H

#include "TarLimits.h"

#include <memory>
#include <string>
#include <utility>
#include <vector>

//! The bytes of an archive in memory
typedef std::vector<char> TarBuffer;

//! Reads an archive once from its start, and counts what it reads
/** Each call and each stream has its own reader, so none of them changes the position of another one.

    One libarchive object unpacks the archive with the one filter that its first bytes tell, and another one reads the
    tar format.  All data that the second one gets comes from readBytes(), which counts it, checks if the call was
    cancelled, and can end the call: a header can have any size, and libarchive reads all of it at once.

    All methods are called with a TarUtf8LocaleHelper in the caller.
*/
class TarReader {
public:
    //! The size of the blocks for reading; what is read is counted after each one
    static constexpr int64 BlockSize = 65536;

    //! The size of the headers of one entry, with its long names, its attributes and its map of a sparse file
    static constexpr int64 MaxHeaderSize = 16 * 1024 * 1024;

    //! The memory that libarchive needs for a byte of a header, such as 48 bytes for each 4 bytes of a map
    static constexpr int64 HeaderMemory = 32;

    //! The size of the access lists of one entry
    /** libarchive compares each entry of a list with all entries before it, so the time grows with the square of the
        size; it reads a list at once.
    */
    static constexpr int64 MaxListSize = 128 * 1024;

    //! The size of the stored data that a compression can have before the next unpacked data
    /** The blocks of lz4 have up to 4 MiB.  Other data without content, such as the name in the header of gzip, is kept
        in memory by some versions of libarchive.
    */
    static constexpr int64 MaxSilentSize = 5 * 1024 * 1024;

    /** @param limits the limits
        @param action what is done, for the message if the call is cancelled
    */
    DLLLOCAL TarReader(const TarLimitValues& limits, const char* action) : counter(limits, action) {
    }

    DLLLOCAL ~TarReader();

    TarReader(const TarReader&) = delete;
    TarReader& operator=(const TarReader&) = delete;

    //! Sets the code of the exceptions for data that cannot be read; the default is \c TAR-ERROR
    /** @param code a string constant
    */
    DLLLOCAL void setReadError(const char* code) {
        read_error = code;
    }

    //! Opens an archive in memory; it is kept until the reader is deleted
    /** @return 0 for OK, -1 for an exception
    */
    DLLLOCAL int open(const std::shared_ptr<const TarBuffer>& data, ExceptionSink* xsink);

    //! Opens a file, for which the caller has checked the policy
    /** @return 0 for OK, -1 for an exception
    */
    DLLLOCAL int open(const char* path, ExceptionSink* xsink);

    //! Goes to the next entry
    /** @return true if there is one; false at the end of the archive or for an exception
    */
    DLLLOCAL bool next(ExceptionSink* xsink);

    //! Goes to the first entry with the given name
    /** @param name the name in NFC

        @return true if it was found; false if not or for an exception
    */
    DLLLOCAL bool find(const std::string& name, ExceptionSink* xsink);

    //! Returns the current entry
    DLLLOCAL struct archive_entry* getEntry() const {
        return entry;
    }

    //! Returns the name of the current entry in NFC
    DLLLOCAL const std::string& getName() const {
        return name;
    }

    //! Reads data of the current entry; the parts of a sparse file that are not in the archive are read as zeros
    /** @return the number of bytes, 0 at the end, or -1 for an exception
    */
    DLLLOCAL int64 read(void* ptr, int64 size, ExceptionSink* xsink);

    //! Returns the next block of the current entry as it is in the archive
    /** @return 1 if there is one, 0 at the end, or -1 for an exception
    */
    DLLLOCAL int readBlock(const void*& ptr, size_t& size, la_int64_t& offset, ExceptionSink* xsink);

    //! Reads the content of the current entry into memory
    /** @return the content, or nullptr for an exception
    */
    DLLLOCAL BinaryNode* readContent(ExceptionSink* xsink);

    //! Returns the number of bytes that were read from the current entry
    DLLLOCAL int64 getReturned() const {
        return returned;
    }

    //! Returns the counter
    DLLLOCAL TarCounter& getCounter() {
        return counter;
    }

private:
    TarCounter counter;
    /** Of the content of an entry, and of the archive's file
    */
    const char* read_error = "TAR-ERROR";
    //! reads the tar format
    struct archive* archive = nullptr;
    //! unpacks a compressed archive
    struct archive* unpacker = nullptr;
    struct archive_entry* entry = nullptr;
    //! the archive in memory, or its file
    std::shared_ptr<const TarBuffer> data;
    int fd = -1;
    //! a block of the file, and how much of it is there
    std::unique_ptr<char[]> buffer;
    size_t buffered = 0;
    //! true if the block was read to find the compression, and was not used yet
    bool peeked = false;
    //! the position in the archive as it is stored, and its size; INT64_MAX if it is not known
    int64 input_pos = 0;
    int64 input_size = 0;
    //! the position in the stored archive when the last unpacked data was used
    int64 unpacked_pos = 0;
    //! what is left of the current unpacked block
    const char* block = nullptr;
    size_t block_size = 0;
    //! true if there are no more unpacked blocks
    bool unpacked = false;
    //! the exception sink of the current call
    ExceptionSink* sink = nullptr;
    std::string name;
    //! false if there is no data to read
    bool opened = false;
    //! true while a header is read
    bool in_header = false;
    //! the position in the unpacked archive before the header
    int64 header_start = 0;
    //! the same with the data that was skipped
    int64 header_offset = 0;
    //! the last bytes that findLists() has seen
    std::string list_tail;
    //! the offset in the unpacked archive after them, and the start of the last block
    int64 list_end = 0;
    int64 list_block = 0;
    //! the offsets from which findLists() still has to look for headers and for keys
    int64 next_header = 0;
    int64 next_key = 0;
    //! the offsets and the sizes of what can be an access list
    std::vector<std::pair<int64, int64>> lists;
    //! the offsets of what can be a header, and of the next header after it; 0 if it is the last one of its entry
    std::vector<std::pair<int64, int64>> headers;
    //! the unpacked bytes that the reader of the tar format has got
    int64 delivered = 0;
    //! what was skipped in this way
    int64 sought = 0;
    //! the position in the unpacked archive after the header of the current entry
    int64 entry_start = 0;
    //! the bytes that read() returned for the current entry
    int64 returned = 0;
    //! the bytes that read() returned for earlier entries and that are not in the archive
    int64 zeros = 0;
    //! what the counter has got
    int64 counted = 0;

    //! Opens the archive after its data or its file was set
    /** @param can_seek true if data can be skipped without reading it
    */
    DLLLOCAL int openInput(bool can_seek, ExceptionSink* xsink);

    //! Opens the object that unpacks the archive
    /** @param filter the code of the filter
        @param start the first bytes of the archive
        @param size their number
    */
    DLLLOCAL int openUnpacker(int filter, const unsigned char* start, size_t size, ExceptionSink* xsink);

    //! Returns the next block of the archive as it is stored
    /** @return the size, 0 at the end, or ARCHIVE_FATAL if an exception was raised
    */
    DLLLOCAL la_ssize_t readInput(const void** ptr);

    //! Raises an exception if the compression has too much data without content
    /** @return 0 for OK, -1 for an exception
    */
    DLLLOCAL int checkSilent() const;

    //! Returns the next block of the unpacked archive; what was returned before is counted
    /** @return the size, 0 at the end, or ARCHIVE_FATAL for an error or an exception
    */
    DLLLOCAL la_ssize_t readBytes(const void** ptr);

    //! Finds the access lists in the next block of the unpacked archive, before the reader of the tar format gets it
    /** @param ptr the block
        @param size its size

        @return 0 for OK, -1 if the lists of the current header are too large (an exception was raised)
    */
    DLLLOCAL int findLists(const char* ptr, size_t size);

    //! Finds the access lists in data that is at the given offset in the unpacked archive
    DLLLOCAL void findListsAt(const char* ptr, size_t size, int64 offset);

    //! Returns the offset at which the last header of the current entry begins; INT64_MAX if it is not known
    DLLLOCAL int64 findLastHeader() const;

    //! Skips data in an archive that is not compressed
    DLLLOCAL la_int64_t skipBytes(la_int64_t size);

    //! The callbacks of libarchive
    DLLLOCAL static la_ssize_t readInputCallback(struct archive* a, void* self, const void** ptr);
    DLLLOCAL static la_ssize_t readBytesCallback(struct archive* a, void* self, const void** ptr);
    DLLLOCAL static la_int64_t skipBytesCallback(struct archive* a, void* self, la_int64_t size);

    //! Returns the number of bytes of the unpacked archive that were read
    DLLLOCAL int64 getPosition() const {
        return archive_filter_bytes(archive, 0) - sought;
    }

    //! Counts what was read since the last call
    /** @param pos the position in the unpacked archive
    */
    DLLLOCAL int count(int64 pos, ExceptionSink* xsink);

    //! Skips the rest of the current entry
    DLLLOCAL int skip(ExceptionSink* xsink);
};

#endif // _QORE_TAR_TARREADER_H
