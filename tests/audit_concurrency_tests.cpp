// P0-8 GPU frame-queue ticket regressions.
// Worker lane: memory & concurrency.
//
// The producer is a synthetic thread, not a QRhi device: FrameTicketQueue is
// the whole request/reply protocol the resident renderer uses, so ticket
// ordering and the timeout/abandon path are exercised without a GPU.

#include "app/volume_frame_queue.hpp"

#include <QCoreApplication>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <iostream>
#include <mutex>
#include <thread>

namespace {

int failures = 0;

void checkImpl(const bool condition, const char* expression, const int line) {
    if (condition) return;
    std::cerr << "audit_concurrency_tests.cpp:" << line << ": check failed: " << expression
              << '\n';
    ++failures;
}

#define CHECK(expression) checkImpl(static_cast<bool>(expression), #expression, __LINE__)

struct TestRequest {
    int id = 0;
};

struct TestReply {
    int id = -1;
    std::uint64_t ticket = 0;
    bool timeout = false;
};

constexpr int kTestTimeoutMs = 5000;

TestReply timeoutReply() { return TestReply{-1000, 0, true}; }
TestReply notRunningReply() { return TestReply{-2000, 0, false}; }

// Two concurrent submitters, distinguishable requests. Each caller must get
// only the reply carrying its own ticket (and therefore its own payload); the
// old code could wake the second waiter and hand it the first waiter's frame.
void testConcurrentSubmittersGetTheirOwnReply() {
    cappedweather::FrameTicketQueue<TestRequest, TestReply> queue;
    std::atomic<int> ready{0};

    std::thread worker([&queue] {
        for (int index = 0; index < 2; ++index) {
            TestRequest request;
            std::uint64_t ticket = 0;
            queue.waitTake(&request, &ticket);
            // Widen the window in which both callers are waiting.
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            queue.publish(ticket, TestReply{request.id * 10, ticket, false});
        }
    });

    TestReply first;
    TestReply second;
    std::thread a([&] {
        ready.fetch_add(1);
        while (ready.load() < 2) std::this_thread::yield();
        first = queue.submit(TestRequest{1}, kTestTimeoutMs, [] { return true; }, timeoutReply,
                             notRunningReply);
    });
    std::thread b([&] {
        ready.fetch_add(1);
        while (ready.load() < 2) std::this_thread::yield();
        second = queue.submit(TestRequest{2}, kTestTimeoutMs, [] { return true; }, timeoutReply,
                              notRunningReply);
    });
    a.join();
    b.join();
    worker.join();

    CHECK(!first.timeout);
    CHECK(!second.timeout);
    CHECK(first.id == 10);
    CHECK(second.id == 20);
    CHECK(first.ticket != 0);
    CHECK(second.ticket != 0);
    CHECK(first.ticket != second.ticket);
    CHECK(queue.issuedTickets() == 2);
}

// A caller that times out while its frame is in flight abandons that ticket.
// The late reply must be dropped, not handed to the next caller, whose own
// ticket is the only one it may wait for.
void testTimeoutAbandonDoesNotCrossDeliver() {
    cappedweather::FrameTicketQueue<TestRequest, TestReply> queue;
    std::mutex gateMutex;
    std::condition_variable gate;
    bool taken = false;
    bool release = false;

    std::thread worker([&] {
        TestRequest request;
        std::uint64_t ticket = 0;
        queue.waitTake(&request, &ticket);
        {
            const std::lock_guard<std::mutex> lock(gateMutex);
            taken = true;
        }
        gate.notify_all();
        {
            std::unique_lock<std::mutex> lock(gateMutex);
            gate.wait(lock, [&] { return release; });
        }
        // This reply has no reader: the submitter above timed out.
        queue.publish(ticket, TestReply{request.id * 10, ticket, false});

        TestRequest secondRequest;
        std::uint64_t secondTicket = 0;
        queue.waitTake(&secondRequest, &secondTicket);
        queue.publish(secondTicket, TestReply{secondRequest.id * 10, secondTicket, false});
    });

    // The first submit must run on its own thread: the worker only takes the
    // request inside submit(), so waiting for `taken` before submitting would
    // deadlock. It times out while the worker deliberately holds the request.
    TestReply abandoned;
    std::thread firstSubmit([&] {
        abandoned = queue.submit(TestRequest{1}, 100, [] { return true; }, timeoutReply,
                                 notRunningReply);
    });
    {
        std::unique_lock<std::mutex> lock(gateMutex);
        gate.wait(lock, [&] { return taken; });
    }
    firstSubmit.join();
    CHECK(abandoned.timeout);
    CHECK(abandoned.id == -1000);

    {
        const std::lock_guard<std::mutex> lock(gateMutex);
        release = true;
    }
    gate.notify_all();

    const TestReply served =
        queue.submit(TestRequest{2}, kTestTimeoutMs, [] { return true; }, timeoutReply,
                     notRunningReply);
    worker.join();

    CHECK(!served.timeout);
    CHECK(served.id == 20); // not the abandoned request's 10
    CHECK(served.ticket != 0);
    CHECK(queue.issuedTickets() == 2);
}

} // namespace

int runAuditConcurrencyTests() {
    testConcurrentSubmittersGetTheirOwnReply();
    testTimeoutAbandonDoesNotCrossDeliver();
    if (failures != 0) {
        std::cerr << "audit concurrency lane: " << failures << " failure(s)\n";
        return 1;
    }
    std::cout << "audit concurrency lane passed\n";
    return 0;
}

int main(int argc, char** argv) {
    // The queue is Qt-Core-only; no windowing system is needed, so the test
    // does not depend on an offscreen platform plugin being installed.
    QCoreApplication app(argc, argv);
    return runAuditConcurrencyTests();
}
