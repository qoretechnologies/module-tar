/* -*- mode: c++; indent-tabs-mode: nil -*- */
/** @file TarLock.cpp one call at a time for the object of an archive */
/** @file TarStreamCall.h defines the class for the calls of a stream */

#include "TarLock.h"

#include <functional>
#include <utility>

namespace {
//! A thread that waits for an archive
struct Waiting {
    int tid;
    //! The owner changes while the thread waits
    const int& owner;
    Waiting* next;
};

//! For the members of all locks and for the list; it is held for a few instructions only
QoreThreadLock state_lock;
Waiting* waiting = nullptr;

//! Returns true if a thread waits, also over other threads, for an archive that the given one uses
bool waits_for(int tid, int self) {
    // each thread waits for one archive at most, and there is no circle, as none is let in
    while (tid != self) {
        const Waiting* w = waiting;
        while (w && w->tid != tid) {
            w = w->next;
        }
        if (!w || w->owner < 0) {
            return false;
        }
        tid = w->owner;
    }
    return true;
}
}

TarCall::TarCall(TarLock& lock, ExceptionSink* xsink) {
    if (!take(lock, xsink)) {
        locks[0] = &lock;
        ok = true;
    }
}

TarCall::TarCall(TarLock& lock1, TarLock& lock2, ExceptionSink* xsink) {
    TarLock* first = &lock1;
    TarLock* second = &lock2;
    if (std::less<TarLock*>()(second, first)) {
        std::swap(first, second);
    }
    if (take(*first, xsink)) {
        return;
    }
    locks[0] = first;
    if (!take(*second, xsink)) {
        locks[1] = second;
        ok = true;
    }
}

TarCall::~TarCall() {
    for (TarLock* lock : {locks[1], locks[0]}) {
        if (lock) {
            give(*lock);
        }
    }
}

int TarCall::take(TarLock& lock, ExceptionSink* xsink) {
    const int tid = q_gettid();
    AutoLocker al(state_lock);
    if (lock.owner == tid) {
        ++lock.depth;
        return 0;
    }
    if (lock.owner >= 0) {
        Waiting self = {tid, lock.owner, waiting};
        waiting = &self;
        int rc = 0;
        while (!rc && lock.owner >= 0) {
            if (waits_for(lock.owner, tid)) {
                xsink->raiseException("TAR-ERROR", "the archive is used by another thread, which waits for an archive "
                    "that this thread uses");
                rc = -1;
            } else {
                rc = lock.free.waitWithInterrupt(state_lock, xsink);
            }
        }
        Waiting** w = &waiting;
        while (*w != &self) {
            w = &(*w)->next;
        }
        *w = self.next;
        if (rc) {
            // the signal can have been for this thread
            lock.free.signal();
            return -1;
        }
    }
    lock.owner = tid;
    lock.depth = 1;
    return 0;
}

void TarCall::give(TarLock& lock) {
    AutoLocker al(state_lock);
    if (!--lock.depth) {
        lock.owner = -1;
        lock.free.signal();
    }
}
