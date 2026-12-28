/* -*- mode: c++; indent-tabs-mode: nil -*- */
/** @file TarSource.h files and directories that are added to an archive */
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

#ifndef _QORE_TAR_TARSOURCE_H
#define _QORE_TAR_TARSOURCE_H

#include "TarLimits.h"

#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include <functional>
#include <string>
#include <utility>
#include <vector>

//! A file descriptor that is closed with the object
class TarFd {
public:
    DLLLOCAL explicit TarFd(int fd = -1) : fd(fd) {
    }

    TarFd(const TarFd&) = delete;
    TarFd& operator=(const TarFd&) = delete;

    DLLLOCAL ~TarFd() {
        reset();
    }

    DLLLOCAL int get() const {
        return fd;
    }

    //! Closes the descriptor, and takes another one; returns what close() returned
    DLLLOCAL int reset(int nfd = -1) {
        int rc = fd >= 0 ? close(fd) : 0;
        fd = nfd;
        return rc;
    }

    //! Gives the descriptor away
    DLLLOCAL int release() {
        int rv = fd;
        fd = -1;
        return rv;
    }

private:
    int fd;
};

//! Opens a file whose content is added to an archive; links are followed
/** It never waits, and a device or a pipe is not opened.

    @param st set to the information about the file

    @return the descriptor, or -1 for an exception
*/
DLLLOCAL int tar_open_source(const char* path, struct stat& st, ExceptionSink* xsink);

//! A file, directory or link that TarSourceTree has found
struct TarFoundPath {
    //! a directory has a slash at its end
    std::string path;
    //! where the name in its directory starts
    size_t name;
    //! the number of directories below the first one that it is in
    size_t depth;
    dev_t dev;
    ino_t ino;
    //! S_IFREG, S_IFDIR or S_IFLNK
    mode_t type;
    int64 size;

    //! Returns the name without slashes at its end
    DLLLOCAL std::string getName() const;

    DLLLOCAL bool isSame(const struct stat& st) const {
        return st.st_dev == dev && st.st_ino == ino && (st.st_mode & S_IFMT) == type;
    }
};

//! Finds what is in a directory, and opens it again to add it to an archive
/** Another thread or process can replace a directory with a link meanwhile. If links are not followed, each directory
    is opened in the one that it was found in, and the way back is checked, too, so no part of a path is looked up
    twice. One descriptor is open at a time, as a tree can be deeper than the number of files that a process can open.

    The policy is asked for each path when it is found, and for the real path of what was opened.  A link that is not
    followed belongs to its directory.
*/
class TarSourceTree {
public:
    //! Returns true for a file that is left out
    typedef std::function<bool(const struct stat&)> Skipped;

    /** @param follow true if links are followed; each directory is only found once then
        @param counter counts what is found
    */
    DLLLOCAL TarSourceTree(bool follow, TarCounter& counter) : follow(follow), counter(counter) {
    }

    //! Finds a file, or a directory with all that is in it: each directory comes before what it contains
    /** Pipes, sockets and devices are left out.

        @param path the path; it is followed if it is a link

        @return 0 for OK, -1 for an exception
    */
    DLLLOCAL int find(const char* path, const Skipped& skipped, ExceptionSink* xsink);

    //! Returns what was found
    DLLLOCAL const std::vector<TarFoundPath>& getPaths() const {
        return paths;
    }

    //! Opens what was found; the calls must be made in the order of getPaths()
    /** @param fd takes the descriptor of a file or directory
        @param target set to the target of a link

        @return 0 for OK, -1 for an exception
    */
    DLLLOCAL int open(const TarFoundPath& found, TarFd& fd, struct stat& st, std::string& target,
                      ExceptionSink* xsink);

    //! Goes into a directory; takes its descriptor
    DLLLOCAL void enter(TarFd& fd, const struct stat& st);

private:
    const bool follow;
    TarCounter& counter;
    std::vector<TarFoundPath> paths;
    //! the current directory, if it is not the first one
    TarFd dir;
    //! what the directories on the way to it are
    std::vector<std::pair<dev_t, ino_t>> dirs;

    //! Goes to the directory of a path
    /** @param name set to the path in this directory

        @return the descriptor, which stays with this object, AT_FDCWD, or -1 for an exception
    */
    DLLLOCAL int goTo(const TarFoundPath& found, std::string& name, ExceptionSink* xsink);

    //! Returns true if a link at this place is followed
    DLLLOCAL bool isFollowed(const TarFoundPath& found) const {
        return follow || !found.depth;
    }

    //! Puts the paths of what is in a directory into a list
    DLLLOCAL int readDirectory(int fd, const TarFoundPath& found, std::vector<TarFoundPath>& todo,
                               ExceptionSink* xsink);
};

#endif // _QORE_TAR_TARSOURCE_H
