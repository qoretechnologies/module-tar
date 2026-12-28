/* -*- mode: c++; indent-tabs-mode: nil -*- */
/** @file TarLimits.cpp limits for what is read from archives */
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

#include "TarLimits.h"

//! The options and the values that they set
static const struct {
    const char* name;
    int64 TarLimitValues::* value;
} tar_limit_options[] = {
    {"max_entries", &TarLimitValues::max_entries},
    {"max_entry_size", &TarLimitValues::max_entry_size},
    {"max_memory_size", &TarLimitValues::max_memory_size},
    {"max_total_size", &TarLimitValues::max_total_size},
    {"max_ratio", &TarLimitValues::max_ratio},
};

int TarLimitValues::set(const QoreHashNode* options, ExceptionSink* xsink) {
    if (!options) {
        return 0;
    }
    for (const auto& option : tar_limit_options) {
        QoreValue v = options->getKeyValue(option.name);
        if (v.isNothing()) {
            continue;
        }
        int64 value = v.getAsBigInt();
        if (value < 1) {
            xsink->raiseException("TAR-ERROR", "the limit '%s' must be at least 1; got " QLLD, option.name, value);
            return -1;
        }
        this->*option.value = value;
    }
    return 0;
}

QoreHashNode* TarLimitValues::get(ExceptionSink* xsink) const {
    ReferenceHolder<QoreHashNode> h(new QoreHashNode(hashdeclTarLimitOptions, xsink), xsink);
    for (const auto& option : tar_limit_options) {
        h->setKeyValue(option.name, this->*option.value, xsink);
    }
    return h.release();
}

//! Returns true if a sandbox governs the calling code, or it is restricted from controlling the process
/** Limits protect the memory and the disk that it shares with others
*/
static bool tar_caller_restricted() {
    QoreSandboxManagerHelper smh(QoreSandboxManagerHelper::Policy);
    if (smh) {
        return true;
    }
#ifdef QORE_HAVE_CALLER_AMBIENT_PREDICATES
    // also the code that a host-created object was lent to
    return qore_caller_lent_to_restricts_domain(QDOM_PROCESS);
#else
    return qore_caller_restricts_domain(QDOM_PROCESS);
#endif
}

int TarLimitValues::checkRaised(const TarLimitValues& from, ExceptionSink* xsink) const {
    for (const auto& option : tar_limit_options) {
        if (this->*option.value <= from.*option.value) {
            continue;
        }
        if (!tar_caller_restricted()) {
            return 0;
        }
        xsink->raiseException("PERMISSION-DENIED", "the limit '%s' cannot be raised from " QLLD " to " QLLD ": the "
            "calling code (also the code that a host-created object was lent to) is restricted from the "
            "PROCESS_CONTROL functional domain, or a sandbox governs it", option.name, from.*option.value,
            this->*option.value);
        return -1;
    }
    return 0;
}

int TarCounter::raise(const char* option, int64 allowed, const char* entry, const char* text,
                      ExceptionSink* xsink) const {
    ReferenceHolder<QoreHashNode> arg(new QoreHashNode(autoTypeInfo), xsink);
    arg->setKeyValue("limit", new QoreStringNode(option), xsink);
    arg->setKeyValue("allowed", allowed, xsink);
    if (entry) {
        arg->setKeyValue("entry", new QoreStringNode(entry, QCS_UTF8), xsink);
    }
    ReferenceHolder<QoreListNode> paths(new QoreListNode(stringTypeInfo), xsink);
    for (const std::string& path : written) {
        paths->push(new QoreStringNode(path), xsink);
    }
    arg->setKeyValue("written", paths.release(), xsink);

    if (entry) {
        xsink->raiseExceptionArg("TAR-LIMIT-ERROR", arg.release(), "entry '%s': %s; the limit '%s' is " QLLD,
            entry, text, option, allowed);
    } else {
        xsink->raiseExceptionArg("TAR-LIMIT-ERROR", arg.release(), "%s; the limit '%s' is " QLLD, text, option,
            allowed);
    }
    return -1;
}

int TarCounter::addEntry(ExceptionSink* xsink) {
    if (++entries > limits.max_entries) {
        return raise("max_entries", limits.max_entries, nullptr, "the archive has too many entries", xsink);
    }
    // a skipped entry has no data that would be counted
    return checkCancel(CheckSize / 100, xsink);
}

int TarCounter::addDirectories(int64 count, int64 size, const char* entry, ExceptionSink* xsink) {
    if (count > limits.max_entries - entries) {
        return raise("max_entries", limits.max_entries, entry,
            "the call makes too many entries and directories", xsink);
    }
    entries += count;
    // each path is kept twice
    return addMemory(count * ItemSize + 2 * size, entry, xsink);
}

int TarCounter::addPath(const std::string& path, ExceptionSink* xsink) {
    if (++entries > limits.max_entries) {
        return raise("max_entries", limits.max_entries, path.c_str(), "the call adds too many files and directories",
            xsink);
    }
    // the path is in a list, and its name in another string
    return addMemory(ItemSize + 2 * (int64)path.size(), path.c_str(), xsink) || checkCancel(CheckSize / 100, xsink)
        ? -1 : 0;
}

int TarCounter::checkMemory(int64 size, ExceptionSink* xsink) const {
    if (size > limits.max_memory_size - memory) {
        return raise("max_memory_size", limits.max_memory_size, nullptr, "the headers of an entry need too much memory",
            xsink);
    }
    return 0;
}

int TarCounter::addMemory(int64 size, const char* entry, ExceptionSink* xsink) {
    if (size > limits.max_memory_size - memory) {
        return raise("max_memory_size", limits.max_memory_size, entry, "the call needs too much memory", xsink);
    }
    memory += size;
    return 0;
}

int TarCounter::addContent(int64 size, const char* entry, ExceptionSink* xsink) {
    if (size > limits.max_entry_size) {
        return raise("max_entry_size", limits.max_entry_size, entry, "the content is too large to be read into memory",
            xsink);
    }
    // a size below 0 is an error of the archive, which the reader finds
    return size > 0 ? addMemory(size, entry, xsink) : 0;
}

int TarCounter::addBytes(int64 size, const char* entry, ExceptionSink* xsink) {
    if (size > limits.max_total_size - bytes) {
        return raise("max_total_size", limits.max_total_size, entry, "the call unpacks too much data", xsink);
    }
    bytes += size;
    if (bytes > RatioFrom && (bytes - 1) / limits.max_ratio >= archive_size) {
        return raise("max_ratio", limits.max_ratio, entry, "the archive unpacks to too much data for its size", xsink);
    }
    return checkCancel(size, xsink);
}

int TarCounter::checkCancel(int64 size, ExceptionSink* xsink) {
    unchecked += size;
    if (unchecked < CheckSize) {
        return 0;
    }
    unchecked = 0;
    return qore_check_cancel(xsink, action) ? -1 : 0;
}
