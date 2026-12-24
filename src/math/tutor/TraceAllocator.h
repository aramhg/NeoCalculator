// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstddef>
#include <cstdlib>
#include <new>
#include <vector>
#if defined(ARDUINO) && !defined(NATIVE_SIM)
#include <esp_heap_caps.h>
#endif
namespace numos::tutor {
struct AllocationStats {
    ptrdiff_t live = 0, peak = 0;
    size_t allocations = 0;
};
// Counters, not an arena; each allocation is freed with its vector. Steps are
// made by the task that calculates and freed by the task that showed them, so
// every task counts for itself. Only a difference within one task has a meaning:
// a task that frees what another one made goes below zero.
inline thread_local AllocationStats traceAllocations;
inline thread_local bool traceConstructionActive = false;
inline thread_local ptrdiff_t traceConstructionBaseline = 0;
struct ConstructionBudget {
    ConstructionBudget() {
        traceConstructionBaseline = traceAllocations.live;
        traceConstructionActive = true;
    }
    ~ConstructionBudget() {
        traceConstructionActive = false;
    }
};
template <class T> struct TraceAllocator {
    using value_type = T;
    TraceAllocator() noexcept = default;
    template <class U> TraceAllocator(const TraceAllocator<U> &) noexcept {}
    T *allocate(size_t n) {
        if (n > 65536 / sizeof(T))
            throw std::bad_alloc();
        const ptrdiff_t bytes = ptrdiff_t(n * sizeof(T));
        // Separate retained (64 KB) and transient vector-payload (128 KB) budgets.
        if (traceConstructionActive &&
            traceAllocations.live - traceConstructionBaseline + bytes > 128 * 1024)
            throw std::bad_alloc();
#if defined(ARDUINO) && !defined(NATIVE_SIM)
        // WHY: on-demand structural storage belongs in PSRAM; do not compete with
        // the independent 64 KB LVGL pool or reserve a large global arena.
        void *p = heap_caps_malloc(size_t(bytes), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
        void *p = std::malloc(size_t(bytes));
#endif
        if (!p)
            throw std::bad_alloc();
        traceAllocations.live += bytes;
        if (traceAllocations.live > traceAllocations.peak)
            traceAllocations.peak = traceAllocations.live;
        ++traceAllocations.allocations;
        return static_cast<T *>(p);
    }
    void deallocate(T *p, size_t n) noexcept {
        traceAllocations.live -= ptrdiff_t(n * sizeof(T));
#if defined(ARDUINO) && !defined(NATIVE_SIM)
        heap_caps_free(p);
#else
        std::free(p);
#endif
    }
    template <class U> bool operator==(const TraceAllocator<U> &) const noexcept {
        return true;
    }
    template <class U> bool operator!=(const TraceAllocator<U> &) const noexcept {
        return false;
    }
};
template <class T> using Vector = std::vector<T, TraceAllocator<T>>;
} // namespace numos::tutor
