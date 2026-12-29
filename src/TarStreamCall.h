/* -*- mode: c++; indent-tabs-mode: nil -*- */
/** @file TarStreamCall.h defines the class for the calls of a stream */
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

#ifndef _QORE_TAR_TARSTREAMCALL_H
#define _QORE_TAR_TARSTREAMCALL_H

#include "tar-module.h"

#include <atomic>

//! Marks a stream as in use as long as one of its calls is running; another call is refused
/** A stream is used directly by the objects that read from it or write to it, so each of its calls needs this, whether
    it comes from a method of the stream or not. It is no lock: a call that waits could wait for itself, as an archive
    that is written to a stream runs the code of that stream.
*/
class TarStreamCall {
public:
    /** @param in_use the mark of the stream
        @param cls the name of the class, for the exception
        @param xsink an exception is raised here if the stream is in use; the caller must return then
    */
    DLLLOCAL TarStreamCall(std::atomic<bool>& in_use, const char* cls, ExceptionSink* xsink) {
        if (!in_use.exchange(true, std::memory_order_acquire)) {
            mark = &in_use;
            return;
        }
        xsink->raiseException("STREAM-IN-USE-ERROR", "another call of this %s object is running; it can be used by one "
            "call at a time", cls);
    }

    DLLLOCAL ~TarStreamCall() {
        if (mark) {
            mark->store(false, std::memory_order_release);
        }
    }

    TarStreamCall(const TarStreamCall&) = delete;
    TarStreamCall& operator=(const TarStreamCall&) = delete;

    //! Returns true if the call can go on
    DLLLOCAL explicit operator bool() const {
        return mark;
    }

private:
    std::atomic<bool>* mark = nullptr;
};

#endif // _QORE_TAR_TARSTREAMCALL_H
