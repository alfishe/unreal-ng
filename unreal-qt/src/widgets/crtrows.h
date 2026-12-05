#pragma once

#include <algorithm>
#include <functional>
#include <thread>

#include "common/threadpool.h"

/// The workers of ForRows: started once, kept for the process (the screen composes every refresh; starting threads
/// per call cost more than the rows themselves)
inline ThreadPool& CrtRowsPool()
{
    static ThreadPool pool(static_cast<size_t>(std::min(8, static_cast<int>(std::max(1u, std::thread::hardware_concurrency()))) - 1),
                           "crt-rows", ThreadPool::Priority::Interactive);
    return pool;
}

/// Run fn(firstRow, endRow) over [0, rows) on a few threads: the CRT tables and compositions are per row
template <typename Fn>
void ForRows(int rows, const Fn& fn)
{
    const int parts = std::min(static_cast<int>(CrtRowsPool().Size()) + 1, std::max(1, rows / 64));
    if (parts <= 1)
    {
        fn(0, rows);
        return;
    }
    CrtRowsPool().ParallelFor(rows, parts, [&fn](int first, int end) { fn(first, end); });
}
