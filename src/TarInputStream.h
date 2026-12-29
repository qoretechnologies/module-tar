/* -*- mode: c++; indent-tabs-mode: nil -*- */
/** @file TarInputStream.h TarInputStream class header */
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

#ifndef _QORE_TAR_TARINPUTSTREAM_H
#define _QORE_TAR_TARINPUTSTREAM_H

#include "TarReader.h"
#include "TarStreamCall.h"

#include <memory>

//! TarInputStream - InputStream implementation for reading tar entries
class TarInputStream : public InputStream {
public:
    //! Creates the object with a reader that is at the entry
    DLLLOCAL explicit TarInputStream(std::unique_ptr<TarReader> reader);
    DLLLOCAL virtual ~TarInputStream();

    DLLLOCAL virtual const char* getName() override { return "TarInputStream"; }
    DLLLOCAL virtual int64 read(void* ptr, int64 limit, ExceptionSink* xsink) override;
    DLLLOCAL virtual int64 peek(ExceptionSink* xsink) override;
    DLLLOCAL bool isClosed() { return closed; }

    //! Reads data; the memory grows with what is there
    /** @param limit the greatest number of bytes

        @return the data, or nullptr at the end or in case of an exception
    */
    DLLLOCAL BinaryNode* readData(int64 limit, ExceptionSink* xsink);

    DLLLOCAL QoreHashNode* getEntryInfo(ExceptionSink* xsink);

private:
    //! true while a call is running
    std::atomic<bool> in_use{false};
    //! only this stream uses it
    std::unique_ptr<TarReader> reader;
    int64 entry_size;
    int64 bytes_read;
    bool closed;
    int peek_byte;
    bool has_peek;
    //! true after an error: the position in the entry is not known
    bool failed = false;

    //! Checks if the stream can be read; returns 0 for OK, -1 for an exception
    DLLLOCAL int checkOpen(ExceptionSink* xsink) const;

    //! Reads data; the caller has marked the stream as in use
    DLLLOCAL int64 readIntern(void* ptr, int64 limit, ExceptionSink* xsink);
};

#endif // _QORE_TAR_TARINPUTSTREAM_H
