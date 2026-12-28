/* -*- mode: c++; indent-tabs-mode: nil -*- */
/** @file TarSource.cpp files and directories that are added to an archive */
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

#include "TarSource.h"

#include <dirent.h>
#include <fcntl.h>
#include <limits.h>

#include <cassert>
#include <cerrno>
#include <cstring>
#include <memory>
#include <set>

static constexpr int TarOpenFile = O_RDONLY | O_NONBLOCK | O_CLOEXEC;
static constexpr int TarOpenDirectory = TarOpenFile | O_DIRECTORY;

//! Checks if the policy allows to read a path
static bool tar_can_read(const char* path, ExceptionSink* xsink) {
    QoreSandboxManagerHelper smh(QoreSandboxManagerHelper::Policy);
    return !smh || smh->checkFilesystemAccess(path, QSEC_READ, xsink);
}

//! Returns the real path of an open file, or an empty string if it cannot be found
static std::string tar_real_path(int fd) {
    std::vector<char> buf(PATH_MAX);
#ifdef F_GETPATH
    return fcntl(fd, F_GETPATH, buf.data()) ? std::string() : std::string(buf.data());
#else
    const std::string link = "/proc/self/fd/" + std::to_string(fd);
    ssize_t size = readlink(link.c_str(), buf.data(), buf.size());
    struct stat st[2];
    // the name of a file that has none any more says so, and so is that of no file
    std::string rv(buf.data(), size > 0 && size < (ssize_t)buf.size() ? size : 0);
    return !rv.empty() && !stat(rv.c_str(), &st[0]) && !fstat(fd, &st[1]) && st[0].st_dev == st[1].st_dev
        && st[0].st_ino == st[1].st_ino ? rv : std::string();
#endif
}

//! Asks the policy for the real path of what was opened, as a link on the way to it can change meanwhile
static bool tar_can_read_opened(int fd, const char* path, ExceptionSink* xsink) {
    QoreSandboxManagerHelper smh(QoreSandboxManagerHelper::Policy);
    if (!smh) {
        return true;
    }
    const std::string real = tar_real_path(fd);
    if (real.empty()) {
        xsink->raiseException("TAR-ERROR", "failed to add '%s': its real path cannot be found", path);
        return false;
    }
    ExceptionSink denied;
    if (!smh->checkFilesystemAccess(real.c_str(), QSEC_READ, &denied)) {
        // the caller only gets to know the path that it gave
        denied.clear();
        xsink->raiseException("FILESYSTEM-ACCESS-DENIED", "Access to '%s' denied: it was replaced by a link to a path "
            "that the security policy does not permit to read", path);
        return false;
    }
    return true;
}

int tar_open_source(const char* path, struct stat& st, ExceptionSink* xsink) {
    if (!tar_can_read(path, xsink)) {
        return -1;
    }
    // a device can do something when it is opened, so it is only opened if it was a file before
    if (stat(path, &st)) {
        xsink->raiseErrnoException("TAR-ERROR", errno, "failed to add file '%s'", path);
        return -1;
    }
    const bool regular = S_ISREG(st.st_mode);
    TarFd fd(regular ? open(path, TarOpenFile) : -1);
    if (regular && (fd.get() < 0 || fstat(fd.get(), &st))) {
        xsink->raiseErrnoException("TAR-ERROR", errno, "failed to add file '%s'", path);
        return -1;
    }
    if (!regular || !S_ISREG(st.st_mode)) {
        xsink->raiseException("TAR-ERROR", "failed to add file '%s': it is not a regular file", path);
        return -1;
    }
    return tar_can_read_opened(fd.get(), path, xsink) ? fd.release() : -1;
}

std::string TarFoundPath::getName() const {
    size_t end = path.find_last_not_of('/');
    return end == std::string::npos || end < name ? path.substr(name, 1) : path.substr(name, end + 1 - name);
}

static void tar_raise_replaced(const std::string& path, ExceptionSink* xsink) {
    xsink->raiseException("TAR-ERROR", "failed to add path '%s': it was replaced or moved", path.c_str());
}

int TarSourceTree::goTo(const TarFoundPath& found, std::string& name, ExceptionSink* xsink) {
    if (follow) {
        // the way back from a directory behind a link is another one
        name = found.path;
        return AT_FDCWD;
    }
    name = found.depth ? found.getName() : found.path;
    while (dirs.size() > found.depth) {
        dirs.pop_back();
        if (dirs.empty()) {
            break;
        }
        dir.reset(openat(dir.get(), "..", TarOpenDirectory | O_NOFOLLOW));
        struct stat st;
        if (dir.get() < 0 || fstat(dir.get(), &st) || st.st_dev != dirs.back().first
            || st.st_ino != dirs.back().second) {
            tar_raise_replaced(found.path, xsink);
            return -1;
        }
    }
    assert(dirs.size() == found.depth);
    return dirs.empty() ? AT_FDCWD : dir.get();
}

void TarSourceTree::enter(TarFd& fd, const struct stat& st) {
    if (!follow) {
        dir.reset(fd.release());
        dirs.emplace_back(st.st_dev, st.st_ino);
    }
}

int TarSourceTree::readDirectory(int fd, const TarFoundPath& found, std::vector<TarFoundPath>& todo,
                                 ExceptionSink* xsink) {
    TarFd copy(fcntl(fd, F_DUPFD_CLOEXEC, 0));
    std::unique_ptr<DIR, int (*)(DIR*)> d(copy.get() < 0 ? nullptr : fdopendir(copy.get()), &closedir);
    if (!d) {
        xsink->raiseErrnoException("TAR-ERROR", errno, "failed to add directory '%s'", found.path.c_str());
        return -1;
    }
    copy.release();
    while (true) {
        errno = 0;
        const struct dirent* entry = readdir(d.get());
        if (!entry) {
            if (errno) {
                xsink->raiseErrnoException("TAR-ERROR", errno, "failed to read directory '%s'", found.path.c_str());
                return -1;
            }
            return 0;
        }
        if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, "..")) {
            continue;
        }
        std::string path = found.path + entry->d_name;
        if (counter.addPath(path, xsink)) {
            return -1;
        }
        todo.push_back({std::move(path), found.path.size(), found.depth + 1, 0, 0, 0, 0});
    }
}

int TarSourceTree::find(const char* path, const Skipped& skipped, ExceptionSink* xsink) {
    // the last one is the next one to look at
    std::vector<TarFoundPath> todo;
    todo.push_back({path, 0, 0, 0, 0, 0, 0});
    if (counter.addPath(todo.back().path, xsink)) {
        return -1;
    }
    // the directories that were found, if links are followed
    std::set<std::pair<dev_t, ino_t>> seen;

    while (!todo.empty()) {
        TarFoundPath found = std::move(todo.back());
        todo.pop_back();
        std::string name;
        int parent = goTo(found, name, xsink);
        if (parent == -1 || (!found.depth && !tar_can_read(found.path.c_str(), xsink))) {
            return -1;
        }
        // the system does not see how long the path is, if it only gets the name
        struct stat st;
        errno = ENAMETOOLONG;
        if (found.path.size() >= PATH_MAX
            || fstatat(parent, name.c_str(), &st, isFollowed(found) ? 0 : AT_SYMLINK_NOFOLLOW)) {
            xsink->raiseErrnoException("TAR-ERROR", errno, "failed to add path '%s'", found.path.c_str());
            return -1;
        }
        found.type = st.st_mode & S_IFMT;
        if (skipped(st) || (!S_ISREG(st.st_mode) && !S_ISDIR(st.st_mode) && !S_ISLNK(st.st_mode))) {
            continue;
        }
        // a link that is not followed only needs its directory: the policy would look at what is behind it
        if (found.depth && !S_ISLNK(st.st_mode) && !tar_can_read(found.path.c_str(), xsink)) {
            return -1;
        }
        if (!S_ISDIR(st.st_mode)) {
            found.dev = st.st_dev;
            found.ino = st.st_ino;
            found.size = S_ISREG(st.st_mode) ? st.st_size : 0;
            if (counter.addBytes(found.size, found.path.c_str(), xsink)) {
                return -1;
            }
            paths.push_back(std::move(found));
            continue;
        }
        if (found.path.back() != '/') {
            found.path += '/';
        }
        TarFd fd(openat(parent, name.c_str(), TarOpenDirectory | (isFollowed(found) ? 0 : O_NOFOLLOW)));
        if (fd.get() < 0 || fstat(fd.get(), &st)) {
            xsink->raiseErrnoException("TAR-ERROR", errno, "failed to add directory '%s'", found.path.c_str());
            return -1;
        }
        if (!tar_can_read_opened(fd.get(), found.path.c_str(), xsink)) {
            return -1;
        }
        // from here on, it is this directory
        found.dev = st.st_dev;
        found.ino = st.st_ino;
        if (follow && !seen.insert(std::make_pair(st.st_dev, st.st_ino)).second) {
            continue;
        }
        if (readDirectory(fd.get(), found, todo, xsink)) {
            return -1;
        }
        enter(fd, st);
        paths.push_back(std::move(found));
    }
    return 0;
}

int TarSourceTree::open(const TarFoundPath& found, TarFd& fd, struct stat& st, std::string& target,
                        ExceptionSink* xsink) {
    std::string name;
    int parent = goTo(found, name, xsink);
    if (parent == -1) {
        return -1;
    }
    const char* path = found.path.c_str();
    if (found.type == S_IFLNK) {
        std::vector<char> buf(PATH_MAX);
        ssize_t size = readlinkat(parent, name.c_str(), buf.data(), buf.size());
        if (size < 0 || fstatat(parent, name.c_str(), &st, AT_SYMLINK_NOFOLLOW)) {
            xsink->raiseErrnoException("TAR-ERROR", errno, "failed to add link '%s'", path);
            return -1;
        }
        target.assign(buf.data(), size);
    } else {
        // it does not wait if it is a pipe now
        fd.reset(openat(parent, name.c_str(), (found.type == S_IFDIR ? TarOpenDirectory : TarOpenFile)
            | (isFollowed(found) ? 0 : O_NOFOLLOW)));
        if (fd.get() < 0 || fstat(fd.get(), &st)) {
            xsink->raiseErrnoException("TAR-ERROR", errno, "failed to add path '%s'", path);
            return -1;
        }
    }
    if (!found.isSame(st)) {
        tar_raise_replaced(found.path, xsink);
        return -1;
    }
    if (found.type == S_IFLNK) {
        return 0;
    }
    if (!tar_can_read_opened(fd.get(), path, xsink)) {
        return -1;
    }
    // it can be longer now
    return found.type == S_IFREG && st.st_size > found.size
        ? counter.addBytes(st.st_size - found.size, path, xsink) : 0;
}
