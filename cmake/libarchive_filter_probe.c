/* -*- mode: c; indent-tabs-mode: nil -*- */
/** @file libarchive_filter_probe.c configure-time probe for the libarchive compression write filters */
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

/*
    Configure-time probe for the qore tar module.

    Opens a write archive and adds each of the compression write filters that the module uses (gzip, zstd, lz4,
    bzip2, xz), requiring ARCHIVE_OK for every one.  ARCHIVE_WARN is treated as a failure: it means libarchive would
    spawn an external compressor program, which sandboxed Qore code must never do and which makes the output depend on
    PATH.

    The names of the filters that are not available (those that do not return ARCHIVE_OK) are printed to stdout, one
    per line, and the program exits with a non-zero status if any filter is missing, zero if every filter is present.
*/

#include <archive.h>

#include <stdio.h>
#include <stddef.h>

typedef int (*add_filter_t)(struct archive*);

int main(void) {
    const char* names[] = {"gzip", "zstd", "lz4", "bzip2", "xz"};
    const add_filter_t funcs[] = {
        archive_write_add_filter_gzip,
        archive_write_add_filter_zstd,
        archive_write_add_filter_lz4,
        archive_write_add_filter_bzip2,
        archive_write_add_filter_xz,
    };
    const size_t n = sizeof(names) / sizeof(names[0]);

    int missing = 0;
    for (size_t i = 0; i < n; ++i) {
        struct archive* a = archive_write_new();
        if (!a) {
            printf("%s\n", names[i]);
            ++missing;
            continue;
        }
        /* only ARCHIVE_OK means the filter is compiled in; ARCHIVE_WARN means an external program would be used */
        if (funcs[i](a) != ARCHIVE_OK) {
            printf("%s\n", names[i]);
            ++missing;
        }
        archive_write_free(a);
    }

    return missing ? 1 : 0;
}
