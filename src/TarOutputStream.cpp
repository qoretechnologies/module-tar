/* -*- mode: c++; indent-tabs-mode: nil -*- */
/** @file TarOutputStream.cpp TarOutputStream class implementation */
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

#include "TarOutputStream.h"
#include "QoreTarFile.h"
#include <exception>
#include <cstring>

TarOutputStream::TarOutputStream(QoreTarFile* parent, struct archive_entry* entry)
    : parent(parent), entry(entry), closed(false) {
    parent->ref();
}

TarOutputStream::~TarOutputStream() {
    // Only explicit close() publishes an entry. Unwinding discards the buffer.
    ExceptionSink xsink;
    parent->deref(&xsink);
}

void TarOutputStream::write(const void* ptr, int64 count, ExceptionSink* xsink) {
    TarStreamCall call(in_use, getName(), xsink);
    if (!call) {
        return;
    }
    TarUtf8LocaleHelper utf8_locale;
    if (closed) {
        xsink->raiseException("STREAM-CLOSED-ERROR", "stream is closed");
        return;
    }

    if (count <= 0) {
        return;
    }

    // Buffer the data - we need to know total size before writing header
    size_t old_size = buffer.size();
    if (static_cast<uint64_t>(count) > buffer.max_size() - old_size) {
        closed = true;
        xsink->raiseException("TAR-ERROR", "entry too large to buffer");
        return;
    }
    if (parent->checkMemory(old_size + count, xsink)) {
        closed = true;
        return;
    }
    try {
        buffer.resize(old_size + count);
    } catch (const std::exception& e) {
        closed = true;
        xsink->raiseException("TAR-ERROR", "cannot buffer entry: %s", e.what());
        return;
    }
    memcpy(buffer.data() + old_size, ptr, count);
}

void TarOutputStream::close(ExceptionSink* xsink) {
    TarStreamCall call(in_use, getName(), xsink);
    if (!call) {
        return;
    }
    TarUtf8LocaleHelper utf8_locale;
    if (closed) {
        return;
    }
    // the stream has its data and can be closed again if the archive cannot be had, or not be changed now
    TarCall use(parent->getLock(), xsink);
    if (!use || parent->checkProgress(xsink)) {
        return;
    }

    closed = true;

    // Now write the entry with full data; the archive may have been closed while this entry was buffered
    parent->addContent(entry.get(), buffer.data(), buffer.size(), xsink);
    std::vector<char>().swap(buffer);
}
