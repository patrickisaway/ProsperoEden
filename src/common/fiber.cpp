// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-License-Identifier: GPL-2.0-or-later

#include <atomic>
#include <cstring>
#include <thread>
#include <mutex>

#include "common/logging.h"

#include "common/assert.h"
#include "common/fiber.h"

#include <boost/context/detail/fcontext.hpp>

namespace Common {

// (PS5: its heap backs a stack whole where a PC backs the pages used, ~330 MiB for a game's ~150 threads at 2 MiB.
// The deepest any of T-44860's went in a session was 97 KiB; ~Fiber says when one passes half.)
#if defined(__OPENORBIS__) || defined(__PROSPERO__)
constexpr size_t DEFAULT_STACK_SIZE = 128 * 4096;
#else
constexpr size_t DEFAULT_STACK_SIZE = 512 * 4096;
#endif
constexpr u32 CANARY_VALUE = 0xDEADBEEF;

struct Fiber::FiberImpl {
    FiberImpl() {}

    u32 canary_1 = CANARY_VALUE;
    // Left uninitialized: the host gives a stack's pages memory only as they are used. Zero-filled
    // std::arrays (and a second stack nothing switched to) made every fiber, one per guest thread,
    // hold 4 MiB: ~750 MiB for title 1's ~190 threads.
    std::unique_ptr<u8[]> stack;
    u32 canary_2 = CANARY_VALUE;

    boost::context::detail::fcontext_t context{};
    boost::context::detail::fcontext_t rewind_context{};

    std::mutex guard;
    std::function<void()> entry_point;
    std::function<void()> rewind_point;
    std::shared_ptr<Fiber> previous_fiber;

    u8* stack_limit = nullptr;
    bool is_thread_fiber = false;
    bool released = false;
};

void Fiber::SetRewindPoint(std::function<void()>&& rewind_func) {
    impl->rewind_point = std::move(rewind_func);
}

Fiber::Fiber(std::function<void()>&& entry_point_func) : impl{std::make_unique<FiberImpl>()} {
    impl->entry_point = std::move(entry_point_func);
    impl->stack.reset(new u8[DEFAULT_STACK_SIZE]);
    impl->stack_limit = impl->stack.get();
#ifdef __PROSPERO__
    // (to see how deep it went, ~Fiber)
    std::memset(impl->stack_limit, 0xA5, DEFAULT_STACK_SIZE);
#endif
    u8* stack_base = impl->stack_limit + DEFAULT_STACK_SIZE;
    impl->context = boost::context::detail::make_fcontext(stack_base, DEFAULT_STACK_SIZE, [](boost::context::detail::transfer_t transfer) -> void {
        auto* fiber = static_cast<Fiber*>(transfer.data);
        ASSERT(fiber && fiber->impl && fiber->impl->previous_fiber && fiber->impl->previous_fiber->impl);
        ASSERT(fiber->impl->canary_1 == CANARY_VALUE);
        ASSERT(fiber->impl->canary_2 == CANARY_VALUE);
        fiber->impl->previous_fiber->impl->context = transfer.fctx;
        fiber->impl->previous_fiber->impl->guard.unlock();
        fiber->impl->previous_fiber.reset();
        fiber->impl->entry_point();
        UNREACHABLE();
    });
}

Fiber::Fiber() : impl{std::make_unique<FiberImpl>()} {}

Fiber::~Fiber() {
#ifdef __PROSPERO__
    if (impl->stack_limit != nullptr) {
        static std::atomic<size_t> deepest{0};
        size_t untouched = 0;
        while (untouched < DEFAULT_STACK_SIZE && impl->stack_limit[untouched] == 0xA5) {
            ++untouched;
        }
        const size_t used = DEFAULT_STACK_SIZE - untouched;
        size_t before = deepest.load(std::memory_order_relaxed);
        while (used > before && !deepest.compare_exchange_weak(before, used)) {
        }
        if (used > before && used > DEFAULT_STACK_SIZE / 8) {
            if (used > DEFAULT_STACK_SIZE / 2) {
                LOG_WARNING(Common, "Fiber stack: {} KiB of {} used: the stack is too small for this title",
                            used >> 10, DEFAULT_STACK_SIZE >> 10);
            } else {
                LOG_INFO(Common, "Fiber stack: {} KiB of {} used, the deepest so far", used >> 10,
                         DEFAULT_STACK_SIZE >> 10);
            }
        }
    }
#endif
    if (!impl->released) {
        // Make sure the Fiber is not being used
        const bool locked = impl->guard.try_lock();
        ASSERT_MSG(locked, "Destroying a fiber that's still running");
        if (locked) {
            impl->guard.unlock();
        }
    }
}

void Fiber::Exit() {
    ASSERT_MSG(impl->is_thread_fiber, "Exiting non main thread fiber");
    if (impl->is_thread_fiber) {
        impl->guard.unlock();
        impl->released = true;
    }
}

void Fiber::YieldTo(std::weak_ptr<Fiber> weak_from, Fiber& to) {
    to.impl->guard.lock();
    to.impl->previous_fiber = weak_from.lock();

    auto transfer = boost::context::detail::jump_fcontext(to.impl->context, &to);
    // "from" might no longer be valid if the thread was killed
    if (auto from = weak_from.lock()) {
        if (from->impl->previous_fiber == nullptr) {
            ASSERT(false && "previous_fiber is nullptr!");
        } else {
            from->impl->previous_fiber->impl->context = transfer.fctx;
            from->impl->previous_fiber->impl->guard.unlock();
            from->impl->previous_fiber.reset();
        }
    }
}

std::shared_ptr<Fiber> Fiber::ThreadToFiber() {
    std::shared_ptr<Fiber> fiber = std::shared_ptr<Fiber>{new Fiber()};
    fiber->impl->guard.lock();
    fiber->impl->is_thread_fiber = true;
    return fiber;
}

} // namespace Common
