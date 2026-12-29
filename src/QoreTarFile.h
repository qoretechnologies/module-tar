/* -*- mode: c++; indent-tabs-mode: nil -*- */
/** @file QoreTarFile.h QoreTarFile class header */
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

#ifndef _QORE_TAR_QORETARFILE_H
#define _QORE_TAR_QORETARFILE_H

#include "GlobPattern.h"
#include "TarLock.h"
#include "TarReader.h"
#include "TarSource.h"

#include <memory>
#include <string>
#include <unistd.h>
#include <unordered_set>
#include <vector>

class TarNewFile;
class TarDirectories;

//! QoreTarFile - private data class for TarFile Qore class
/** Each method that uses the archive has it for its whole work (TarCall), so another thread waits until the call ends.
    What does not need this never changes after the constructor, or has a lock of its own: the limits, which can be set
    while a call is running, and the pointer to the archive in memory, which a stream of an entry uses.
*/
class QoreTarFile : public AbstractPrivateData {
public:
    //! Constructor for file-based archive
    DLLLOCAL QoreTarFile(const char* path, TarMode mode, int compression_method, int compression_level, int format,
                         const TarLimitValues& limits, ExceptionSink* xsink);

    //! Constructor for in-memory archive (from binary data)
    DLLLOCAL QoreTarFile(const BinaryNode* data, const TarLimitValues& limits, ExceptionSink* xsink);

    //! Constructor for new in-memory archive
    DLLLOCAL QoreTarFile(int compression_method, int compression_level, int format, const TarLimitValues& limits,
                         ExceptionSink* xsink);

    //! Constructor for stream-based reading
    DLLLOCAL QoreTarFile(InputStream* input, const TarLimitValues& limits, ExceptionSink* xsink);

    //! Constructor for stream-based writing
    DLLLOCAL QoreTarFile(OutputStream* output, int compression_method, int compression_level, int format,
                         const TarLimitValues& limits, ExceptionSink* xsink);

    //! Destructor
    DLLLOCAL virtual ~QoreTarFile();

    //! Close the archive
    DLLLOCAL void close(ExceptionSink* xsink);

    //! Get archive as binary data (for in-memory archives)
    DLLLOCAL BinaryNode* toData(ExceptionSink* xsink);

    //! Get list of all entries
    DLLLOCAL QoreListNode* entries(ExceptionSink* xsink);

    //! Get number of entries
    DLLLOCAL int64 count(ExceptionSink* xsink);

    //! Check if entry exists
    DLLLOCAL bool hasEntry(const char* name, ExceptionSink* xsink);

    //! Read entry as binary data
    DLLLOCAL BinaryNode* read(const char* name, ExceptionSink* xsink);

    //! Reads all files or those with the given names in one pass
    /** @param latest true if the last file of a name counts, not the first entry

        @return a hash of the contents by name
    */
    DLLLOCAL QoreHashNode* readAll(const QoreListNode* names, bool latest, ExceptionSink* xsink);

    //! Reads the data of all entries, and returns a list with a TarVerifyResult hash for each one
    DLLLOCAL QoreListNode* verify(ExceptionSink* xsink);

    //! Returns the limits for each call
    DLLLOCAL TarLimitValues getLimits() const {
        AutoLocker al(limits_lock);
        return limits;
    }

    //! Sets the limits for later calls; raises an exception if restricted code raises one
    DLLLOCAL void setLimits(const TarLimitValues& values, ExceptionSink* xsink) {
        AutoLocker al(limits_lock);
        if (!values.checkRaised(limits, xsink)) {
            limits = values;
        }
    }

    //! Read entry as text
    DLLLOCAL QoreStringNode* readText(const char* name, const char* encoding, ExceptionSink* xsink);

    //! Get entry info
    DLLLOCAL QoreHashNode* getEntry(const char* name, ExceptionSink* xsink);

    //! Add binary data as entry
    DLLLOCAL void add(const char* name, const BinaryNode* data, const QoreHashNode* opts, ExceptionSink* xsink);

    //! Add text as entry
    DLLLOCAL void addText(const char* name, const QoreStringNode* text, const char* encoding,
                          const QoreHashNode* opts, ExceptionSink* xsink);

    //! Add file from filesystem
    DLLLOCAL void addFile(const char* name, const char* filepath, const QoreHashNode* opts, ExceptionSink* xsink);

    //! Adds a file, or a directory with all that is in it
    /** @param name the name of the entry; the names of what is in a directory are below it
        @param progress called after each entry, or nullptr

        @return the number of entries that were added, or -1 for an exception
    */
    DLLLOCAL int64 addPath(const char* name, const char* path, const QoreHashNode* opts,
                           const ResolvedCallReferenceNode* progress, ExceptionSink* xsink);

    //! Adds a file with the given content; its size is set in the entry
    DLLLOCAL void addContent(struct archive_entry* entry, const void* data, size_t size, ExceptionSink* xsink);

    //! Add directory entry
    DLLLOCAL void addDirectory(const char* name, const QoreHashNode* opts, ExceptionSink* xsink);

    //! Add symlink entry
    DLLLOCAL void addSymlink(const char* name, const char* target, const QoreHashNode* opts, ExceptionSink* xsink);

    //! Add hardlink entry
    DLLLOCAL void addHardlink(const char* name, const char* target, const QoreHashNode* opts, ExceptionSink* xsink);

    //! Adds the entries of another archive, each one with its own content
    /** @param without the names of entries that are not added

        @return the number of entries that were added, or -1 for an exception
    */
    DLLLOCAL int64 addEntries(QoreTarFile& source, const QoreListNode* without, ExceptionSink* xsink);

    //! Extract all entries to directory, returns list of extracted entry names
    DLLLOCAL QoreListNode* extractAll(const char* destPath, const QoreHashNode* opts,
                                       ExceptionSink* xsink,
                                       ResolvedCallReferenceNode* progress_callback = nullptr);

    //! Extract a single entry to a directory, as extractAll() extracts it
    /** the entry's path below the directory is its name; the options are those of extractAll(), except that the
        include and exclude patterns do not apply; raises TAR-ERROR if there is no entry with the name
    */
    DLLLOCAL void extractEntry(const char* name, const char* destPath, const QoreHashNode* opts,
                               ExceptionSink* xsink);

    //! Extract entry to specific destination
    DLLLOCAL void extractTo(const char* name, const char* destination, ExceptionSink* xsink);

    //! Get archive path
    DLLLOCAL QoreStringNode* getPath() const;

    //! Get compression method
    DLLLOCAL int getCompressionMethod() const { return compression_method; }

    //! Get archive format
    DLLLOCAL int getFormat() const { return format; }

    //! Open an input stream for reading an entry
    DLLLOCAL QoreObject* openInputStream(const char* name, ExceptionSink* xsink);

    //! Open an output stream for writing an entry
    DLLLOCAL QoreObject* openOutputStream(const char* name, const QoreHashNode* opts, ExceptionSink* xsink);

    //! Checks if an archive in memory can have more data; an archive in a file or a stream always can
    /** @param size the size of the data

        @return 0 for OK, -1 for an exception
    */
    DLLLOCAL int checkMemory(size_t size, ExceptionSink* xsink) const;

    //! Refuses a call from Qore code that runs in the middle of another one: a closure or a method of the stream
    /** @return 0 for OK, -1 for an exception
    */
    DLLLOCAL int checkProgress(ExceptionSink* xsink) const;

    //! Returns the lock, for an output stream that takes the archive before it changes itself
    DLLLOCAL TarLock& getLock() { return lock; }

private:
    class InUse;
    class CodeCall;
    class WriteGuard;

    //! For one call at a time
    TarLock lock;

    std::string filepath;
    TarMode mode;
    struct archive* write_archive;
    int compression_method;
    int compression_level;  // -1 = default, 1-9 for gzip/bzip2/xz
    int format;
    bool in_memory;
    bool closed;

    //! True if a call has written only a part of what it adds; nothing more is written then
    bool incomplete = false;
    //! What the archive does while it calls Qore code, such as a method of its stream; nullptr if it calls none
    const char* in_progress = nullptr;

    //! True if a file was opened for reading
    bool readable = false;

    //! An archive in memory; a new one is used if it changes while a stream reads it
    std::shared_ptr<TarBuffer> memory_buffer = std::make_shared<TarBuffer>();
    //! The size that the archive in memory would have, if that is more than the limit; nothing more is written then
    int64 memory_needed = 0;
    //! The exception of the output stream, until raiseWriteError() gives it to the caller
    mutable ExceptionSink stream_error;
    //! For the pointer and the size of the buffer
    mutable QoreThreadLock buffer_lock;

    //! The file of the archive that is written
    TarFd file;
    //! For an archive that entries are added to: the new file until it gets the name of the archive
    std::unique_ptr<TarNewFile> new_file;
    //! The real path of this archive
    std::string target;
    //! Its owner and mode
    struct stat old_file = {};
    //! The files that are never added: the one that is written, and the one that it replaces
    std::vector<std::pair<dev_t, ino_t>> archives;

    //! Limits for each call
    TarLimitValues limits;
    //! For the limits only: a callback can set them
    mutable QoreThreadLock limits_lock;

    //! Extracts the entry with the given name (the first one), or all entries if it is null, to a directory
    DLLLOCAL QoreListNode* extractEntries(const char* destPath, const QoreHashNode* opts, const char* only_name,
                                          ExceptionSink* xsink,
                                          ResolvedCallReferenceNode* progress_callback = nullptr,
                                          int64 total_entries = -1);

    // For stream-based archives
    InputStream* input_stream;
    OutputStream* output_stream;

    //! Writes the end of the archive, if it is open for writing
    /** @return 0 for OK, -1 for an exception
    */
    DLLLOCAL int finishWrite(ExceptionSink* xsink);

    //! Gives the new file the owner, the mode and the name of the archive
    DLLLOCAL void replaceFile(ExceptionSink* xsink);

    //! Raises the exception for an error of the write archive
    /** @param what what has failed
    */
    DLLLOCAL void raiseWriteError(const char* what, ExceptionSink* xsink) const;

    //! Returns the number of bytes that were written before they are compressed
    DLLLOCAL int64 getWritten() const {
        return write_archive ? archive_filter_bytes(write_archive, 0) : 0;
    }

    //! Returns true if a file is the archive that is written, or the one that it replaces
    DLLLOCAL bool isArchive(const struct stat& st) const;

    //! Returns the information about a new entry, or nullptr for an exception
    /** @param type the type, or 0 if it is set later
        @param perm the permissions, unless there is an option for them
    */
    DLLLOCAL static struct archive_entry* newEntry(const char* name, unsigned type, int perm, const QoreHashNode* opts,
                                                   ExceptionSink* xsink);

    //! Sets the options that are in a TarAddOptions hash
    DLLLOCAL static void setOptions(struct archive_entry* entry, const QoreHashNode* opts);

    //! Writes an entry
    /** @param size the size of the data, which is also in the entry
        @param what what has failed, for messages
        @param read returns the next block with the given number of bytes at most: sets the pointer, and returns the
        size, or -1 for an exception

        @return 0 for OK, -1 for an exception
    */
    template <class Read>
    DLLLOCAL int writeEntry(struct archive_entry* entry, int64 size, const char* what, TarCounter& counter,
                            Read&& read, ExceptionSink* xsink);

    //! Writes an entry with data in memory
    DLLLOCAL int writeEntry(struct archive_entry* entry, const void* data, size_t size, const char* what,
                            ExceptionSink* xsink);

    //! Writes an entry with the content of an open file
    /** @param size the size that the entry has: what is added to the file meanwhile is not read, and it is an error if
        it gets shorter
    */
    DLLLOCAL int writeFile(struct archive_entry* entry, int fd, int64 size, const char* path, TarCounter& counter,
                           ExceptionSink* xsink);

    //! Writes the current entry of an archive to the file system
    /** @param disk the libarchive object that writes it, at the path that is set in the entry
        @param path the path that the entry gets
        @param file if it is not null, the entry is written under another path of this object first
        @param overwrite false if what is at the path stays
        @param directories finds the directories that are made

        @return 0 for OK, -1 for an exception
    */
    DLLLOCAL static int writeEntry(TarReader& reader, struct archive* disk, const std::string& path, TarNewFile* file,
                                   bool overwrite, TarDirectories& directories, ExceptionSink* xsink);

    //! Create TarEntryInfo hash from archive_entry
    DLLLOCAL QoreHashNode* createEntryInfo(struct archive_entry* entry, ExceptionSink* xsink) const;

    //! Parse extract options
    DLLLOCAL void parseExtractOptions(const QoreHashNode* opts, std::string& destination,
                                       bool& preserve_permissions, bool& preserve_ownership,
                                       bool& preserve_times, bool& overwrite, bool& create_directories,
                                       int& strip_count, std::vector<GlobPattern>& include_patterns,
                                       std::vector<GlobPattern>& exclude_patterns,
                                       ExceptionSink* xsink) const;

    //! Check if an entry name matches the include/exclude filter patterns
    /** @return 1 if it does, 0 if not, -1 for an exception
    */
    DLLLOCAL static int matchesFilters(const std::string& name, const std::vector<GlobPattern>& include_patterns,
                                       const std::vector<GlobPattern>& exclude_patterns, TarCounter& counter,
                                       ExceptionSink* xsink);

    //! Strip N leading path components from a path; returns empty string if too few components
    DLLLOCAL static std::string stripPathComponents(const std::string& path, int count);

    //! Check archive is open and in correct mode
    DLLLOCAL bool checkOpen(ExceptionSink* xsink, bool forWrite = false);

    //! Returns the archive in memory
    DLLLOCAL std::shared_ptr<const TarBuffer> getBuffer() const;

    //! Reads the input stream into memory
    /** @return 0 for OK, -1 for an exception
    */
    DLLLOCAL int readStream(ExceptionSink* xsink);

    //! Opens the archive for a call (file, memory, or stream)
    /** @return 0 for OK, -1 for an exception
    */
    DLLLOCAL int openRead(TarReader& reader, ExceptionSink* xsink);

    //! Checks if the archive can be opened for reading
    DLLLOCAL void checkRead(ExceptionSink* xsink);

    //! Goes to the first entry with the given name, and raises an exception if there is none
    /** @return 0 for OK, -1 for an exception
    */
    DLLLOCAL static int findEx(TarReader& reader, const char* name, ExceptionSink* xsink);

    //! Returns the memory for the information of the current entry
    DLLLOCAL static int64 getInfoSize(const TarReader& reader);

    //! Open for writing (file or memory)
    DLLLOCAL void openWrite(ExceptionSink* xsink);

    //! Open for appending (reads existing, prepares for writing)
    DLLLOCAL void openAppend(ExceptionSink* xsink);

    //! Copy entries from an archive to the write archive
    /** @param without the names in NFC of entries that are not copied, or nullptr

        @return the number of entries that were copied, or -1 for an exception
    */
    DLLLOCAL int64 copyEntries(TarReader& reader, const std::unordered_set<std::string>* without,
                               ExceptionSink* xsink);

    //! Setup compression filter for writing
    DLLLOCAL void setupCompressionFilter(ExceptionSink* xsink);

    //! libarchive callbacks for memory operations
    static int memory_close_callback(struct archive*, void* client_data);
    static la_ssize_t memory_write_callback(struct archive*, void* client_data, const void* buffer, size_t length);

    //! libarchive callbacks for stream operations
    static la_ssize_t file_write_callback(struct archive*, void* client_data, const void* buffer, size_t length);
    static la_ssize_t stream_write_callback(struct archive*, void* client_data, const void* buffer, size_t length);
    static int stream_close_callback(struct archive*, void* client_data);
};

//! QoreTarEntry - private data class for TarEntry Qore class
class QoreTarEntry : public AbstractPrivateData {
public:
    DLLLOCAL QoreTarEntry(const std::string& name, int64 size, int64 modified, int64 accessed,
                          int64 created, int mode, int uid, int gid, const std::string& uname,
                          const std::string& gname, const std::string& type, const std::string& link_target,
                          int devmajor, int devminor);

    DLLLOCAL virtual ~QoreTarEntry();

    DLLLOCAL QoreStringNode* getName() const;
    DLLLOCAL int64 getSize() const { return size; }
    DLLLOCAL DateTimeNode* getModified() const;
    DLLLOCAL DateTimeNode* getAccessed() const;
    DLLLOCAL DateTimeNode* getCreated() const;
    DLLLOCAL int getMode() const { return mode; }
    DLLLOCAL int getUid() const { return uid; }
    DLLLOCAL int getGid() const { return gid; }
    DLLLOCAL QoreStringNode* getUname() const;
    DLLLOCAL QoreStringNode* getGname() const;
    DLLLOCAL QoreStringNode* getType() const;
    DLLLOCAL QoreStringNode* getLinkTarget() const;
    DLLLOCAL bool isDirectory() const { return type == "directory"; }
    DLLLOCAL bool isSymlink() const { return type == "symlink"; }
    DLLLOCAL bool isHardlink() const { return type == "hardlink"; }
    DLLLOCAL int getDevmajor() const { return devmajor; }
    DLLLOCAL int getDevminor() const { return devminor; }

private:
    std::string name;
    int64 size;
    int64 modified;
    int64 accessed;
    int64 created;
    int mode;
    int uid;
    int gid;
    std::string uname;
    std::string gname;
    std::string type;
    std::string link_target;
    int devmajor;
    int devminor;
};

#endif // _QORE_TAR_QORETARFILE_H
