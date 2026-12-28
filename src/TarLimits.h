/* -*- mode: c++; indent-tabs-mode: nil -*- */
/** @file TarLimits.h limits for what one call reads and adds */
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

#ifndef _QORE_TAR_TARLIMITS_H
#define _QORE_TAR_TARLIMITS_H

#include "tar-module.h"

#include <string>
#include <vector>

//! What one call can read from an archive or add to it; the text of each value is in Qore::Tar::TarLimitOptions
struct TarLimitValues {
    int64 max_entries = 250000;
    int64 max_entry_size = 1024LL * 1024 * 1024;
    int64 max_memory_size = 1024LL * 1024 * 1024;
    int64 max_total_size = 64LL * 1024 * 1024 * 1024;
    int64 max_ratio = 200;

    //! Takes the values that are set in a TarLimitOptions hash
    /** @return 0 for OK, -1 for an exception
    */
    DLLLOCAL int set(const QoreHashNode* options, ExceptionSink* xsink);

    //! Returns a TarLimitOptions hash
    DLLLOCAL QoreHashNode* get(ExceptionSink* xsink) const;

    //! Refuses values that are higher than others if the calling code is restricted
    /** @return 0 for OK, -1 for an exception
    */
    DLLLOCAL int checkRaised(const TarLimitValues& from, ExceptionSink* xsink) const;
};

//! TarLimits - private data class for the TarLimits Qore class; it does not change
class QoreTarLimits : public AbstractPrivateData {
public:
    DLLLOCAL explicit QoreTarLimits(const TarLimitValues& values) : values(values) {
    }

    const TarLimitValues values;

protected:
    DLLLOCAL virtual ~QoreTarLimits() {
    }
};

//! Counts what one call reads from archives, and ends it when a limit is reached or the call is cancelled
/** All methods with an ExceptionSink argument return 0 for OK, and -1 for an exception.
*/
class TarCounter {
public:
    //! The memory that an entry needs in a list or hash, without its name
    static constexpr int64 ItemSize = 128;

    /** @param limits the limits
        @param action what is done, for the message if the call is cancelled
    */
    DLLLOCAL TarCounter(const TarLimitValues& limits, const char* action) : limits(limits), action(action) {
    }

    //! Sets the size of the archive in bytes; for a pipe, the size of what was read
    DLLLOCAL void setArchiveSize(int64 size) {
        archive_size = size;
    }

    //! Counts an entry
    DLLLOCAL int addEntry(ExceptionSink* xsink);

    //! Counts a path that is added to an archive, and keeps it until the end of the call
    DLLLOCAL int addPath(const std::string& path, ExceptionSink* xsink);

    //! Counts directories that will be made for the path of an entry
    /** @param count their number
        @param size the size of all their paths
    */
    DLLLOCAL int addDirectories(int64 count, int64 size, const char* entry, ExceptionSink* xsink);

    //! Counts memory that is kept until the end of the call
    DLLLOCAL int addMemory(int64 size, const char* entry, ExceptionSink* xsink);

    //! Checks memory that is needed for a short time
    DLLLOCAL int checkMemory(int64 size, ExceptionSink* xsink) const;

    //! Checks if the call was cancelled
    /** @param size the number of bytes that were read
    */
    DLLLOCAL int checkCancel(int64 size, ExceptionSink* xsink);

    //! Checks now if the call was cancelled
    DLLLOCAL int checkCancel(ExceptionSink* xsink) {
        return checkCancel(CheckSize, xsink);
    }

    //! Counts the content of an entry that is returned in memory, before it is read
    /** @param size the size that the archive gives for it; TarReader reads no more than that
    */
    DLLLOCAL int addContent(int64 size, const char* entry, ExceptionSink* xsink);

    //! Counts bytes that were unpacked or copied
    DLLLOCAL int addBytes(int64 size, const char* entry, ExceptionSink* xsink);

    //! Notes a file, directory or link that was made and stays there also if the call ends with an error
    DLLLOCAL void addWritten(const std::string& path) {
        written.push_back(path);
    }

private:
    //! The unpacked size is compared with the size of the archive only above this number of bytes
    static constexpr int64 RatioFrom = 8LL * 1024 * 1024 * 1024;

    //! The number of bytes after which it is checked again if the call was cancelled
    static constexpr int64 CheckSize = 1024 * 1024;

    const TarLimitValues limits;
    const char* action;
    int64 archive_size = 0;
    int64 entries = 0;
    int64 memory = 0;
    int64 bytes = 0;
    int64 unchecked = 0;
    std::vector<std::string> written;

    //! Raises TAR-LIMIT-ERROR
    /** @param option the name of the option
        @param allowed its value
        @param entry the name of the entry, or nullptr
        @param text what has reached the limit
    */
    DLLLOCAL int raise(const char* option, int64 allowed, const char* entry, const char* text,
                       ExceptionSink* xsink) const;
};

#endif // _QORE_TAR_TARLIMITS_H
