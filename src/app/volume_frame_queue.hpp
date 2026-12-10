#pragma once

// One request at a time, one reply at a time, with per-request monotonic
// tickets. Extracted from VolumeCanvas's resident GPU thread so the ticket
// ordering (AUDIT_REPORT.md P0-8) can be exercised without a GPU: the queue is
// the whole concurrency protocol, the renderer is just the producer behind it.
//
// Invariants:
//  * Every submit() takes a unique, increasing ticket under the mutex.
//  * A submitter may only copy the reply whose replyTicket_ equals its own
//    ticket, so two waiters can never hand each other the wrong frame.
//  * A reply with no reader (the caller timed out) is dropped by publish()
//    instead of blocking the next caller behind an answer nobody will take.
//  * A caller waiting for its own request still claims nothing if it times
//    out; it leaves abandonedTicket_ set and the producer discards that reply.
//
// The queue does not own a thread. GpuFrameThread::run() calls waitTake() and
// publish(); tests do the same with a synthetic producer.

#include <QMutex>
#include <QWaitCondition>

#include <cstdint>
#include <utility>

namespace cappedweather {

template <typename Request, typename Reply>
class FrameTicketQueue {
public:
    // Waits behind an in-flight frame and an unconsumed reply, then submits and
    // blocks for the reply carrying this caller's ticket. timeoutReply() is
    // returned on timeout (including while queued); notRunningReply() when the
    // producer is no longer alive. Both factories run with the queue mutex held.
    template <typename RunningFn, typename TimeoutFn, typename NotRunningFn>
    Reply submit(Request request, const int timeoutMs, RunningFn&& running,
                 TimeoutFn&& timeoutReply, NotRunningFn&& notRunningReply) {
        QMutexLocker locker(&mutex_);
        const std::uint64_t ticket = ++nextTicket_;
        while ((inFlight_ || replyPending_) && running()) {
            if (!wake_.wait(&mutex_, timeoutMs)) {
                if (!inFlight_ && !replyPending_) break;
                return timeoutReply();
            }
        }
        if (!running()) return notRunningReply();
        request_ = std::move(request);
        requestTicket_ = ticket;
        haveRequest_ = true;
        inFlight_ = true;
        wake_.wakeAll();
        while (replyTicket_ != ticket) {
            if (!wake_.wait(&mutex_, timeoutMs)) {
                if (replyTicket_ == ticket) break;
                // The producer may still finish this request. Mark the reply
                // reader-less so publish() drops it.
                abandonedTicket_ = ticket;
                return timeoutReply();
            }
        }
        Reply reply = std::move(reply_);
        replyPending_ = false;
        wake_.wakeAll();
        return reply;
    }

    // Producer side: blocks until a request is queued. Returns the ticket the
    // submitter is waiting on.
    void waitTake(Request* request, std::uint64_t* ticket) {
        QMutexLocker locker(&mutex_);
        while (!haveRequest_) wake_.wait(&mutex_);
        *request = std::move(request_);
        *ticket = requestTicket_;
        haveRequest_ = false;
    }

    // Producer side: publishes one completed request. A ticket whose caller
    // timed out is dropped; every other ticket becomes the next reply.
    void publish(const std::uint64_t ticket, Reply reply) {
        QMutexLocker locker(&mutex_);
        inFlight_ = false;
        if (abandonedTicket_ == ticket) {
            abandonedTicket_ = 0;
        } else {
            reply_ = std::move(reply);
            replyTicket_ = ticket;
            replyPending_ = true;
        }
        wake_.wakeAll();
    }

    // Number of tickets handed out. Tests use it to prove tickets are monotonic
    // and one per submit; the renderer does not need it.
    [[nodiscard]] std::uint64_t issuedTickets() const {
        QMutexLocker locker(&mutex_);
        return nextTicket_;
    }

private:
    mutable QMutex mutex_;
    QWaitCondition wake_;
    bool haveRequest_ = false;
    bool inFlight_ = false;
    bool replyPending_ = false;
    std::uint64_t nextTicket_ = 0;
    std::uint64_t requestTicket_ = 0;
    std::uint64_t replyTicket_ = 0;
    std::uint64_t abandonedTicket_ = 0;
    Request request_{};
    Reply reply_{};
};

} // namespace cappedweather
