/* -*- mode: c++; indent-tabs-mode: nil -*- */
/** @file TarLock.h one call at a time for the object of an archive */

#ifndef _QORE_TAR_TARLOCK_H
#define _QORE_TAR_TARLOCK_H

#include "tar-module.h"

//! Lets one thread at a time use an archive
/** The thread that has it can take it again: Qore code that an archive calls, such as a callback or a method of its
    stream, can call the same archive. What such a call may do is decided by QoreTarFile::checkProgress().

    It is taken and given back with TarCall only.
*/
class TarLock {
public:
    DLLLOCAL TarLock() = default;
    TarLock(const TarLock&) = delete;
    TarLock& operator=(const TarLock&) = delete;

private:
    friend class TarCall;

    //! The thread that has it, or -1
    int owner = -1;
    //! How many calls of this thread are running
    unsigned depth = 0;
    //! For the threads that wait for it
    QoreCondition free;
};

//! Has one or two archives as long as a call is running
class TarCall {
public:
    /** Waits until no other thread uses the archive

        @param xsink an exception is raised here if the thread is cancelled while it waits, or if the wait could not
        end, as the other thread waits for an archive that this one uses; the caller must return then
    */
    DLLLOCAL TarCall(TarLock& lock, ExceptionSink* xsink);

    //! Takes two archives, always in the same order, so that two threads cannot wait for each other here
    DLLLOCAL TarCall(TarLock& lock1, TarLock& lock2, ExceptionSink* xsink);

    DLLLOCAL ~TarCall();

    TarCall(const TarCall&) = delete;
    TarCall& operator=(const TarCall&) = delete;

    //! Returns true if the call can go on
    DLLLOCAL explicit operator bool() const {
        return ok;
    }

private:
    //! The archives that this object has taken
    TarLock* locks[2] = {};
    bool ok = false;

    //! Returns 0 for OK, -1 for an exception
    DLLLOCAL static int take(TarLock& lock, ExceptionSink* xsink);
    DLLLOCAL static void give(TarLock& lock);
};

#endif // _QORE_TAR_TARLOCK_H
