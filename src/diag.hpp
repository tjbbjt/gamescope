#pragma once

// Local diagnostics (diag branch). Counters are bumped from several threads and
// summarised every 5 s by gsdiag::MaybePrint() on the steamcompmgr thread.

#include <atomic>
#include <cstdint>

namespace gsdiag
{
    // Running sum / count / max of a duration in nanoseconds, reset at each print.
    struct Stat
    {
        std::atomic<uint64_t> ulSum{ 0 }, ulCount{ 0 }, ulMax{ 0 };

        void Add( uint64_t ulValue )
        {
            ulSum += ulValue;
            ulCount++;
            uint64_t ulPrev = ulMax.load( std::memory_order_relaxed );
            while ( ulValue > ulPrev && !ulMax.compare_exchange_weak( ulPrev, ulValue ) )
                ;
        }

        // Average and maximum in milliseconds; resets the stat.
        void Take( double &flAvgMs, double &flMaxMs )
        {
            uint64_t ulS = ulSum.exchange( 0 ), ulC = ulCount.exchange( 0 ), ulM = ulMax.exchange( 0 );
            flAvgMs = ulC ? double( ulS ) / double( ulC ) / 1e6 : 0.0;
            flMaxMs = double( ulM ) / 1e6;
        }
    };

    inline void StoreMax( std::atomic<uint64_t> &a, uint64_t ulValue )
    {
        uint64_t ulPrev = a.load( std::memory_order_relaxed );
        while ( ulValue > ulPrev && !a.compare_exchange_weak( ulPrev, ulValue ) )
            ;
    }

    // --- Wayland backend: buffers handed to the host compositor (COSMIC) ---
    inline std::atomic<int64_t>  nFbAlive{ 0 }, nFbHeld{ 0 };
    inline std::atomic<uint64_t> nAcquire{ 0 }, nRelease{ 0 }, nStrayRelease{ 0 };
    inline std::atomic<uint64_t> nPresentCalls{ 0 }, nNoBuffer{ 0 };
    inline std::atomic<uint64_t> nFeedbackReq{ 0 }, nPresented{ 0 }, nDiscarded{ 0 };
    inline std::atomic<uint64_t> nHostVRR{ 0 }, nHostFixed{ 0 };
    inline std::atomic<uint64_t> ulCycleMin{ 0 }, ulCycleMax{ 0 };   // host refresh cycle, ns
    inline Stat presentGap;      // time between frames the host says reached the screen
    inline Stat feedbackLatency; // our commit -> host "presented" timestamp

    // --- vblank timer ---
    inline std::atomic<uint64_t> nWakeups{ 0 }, nLateVBlank{ 0 };
    inline Stat wakeLate;        // timer fired after its scheduled point by
    inline Stat drawTime;        // last measured draw time fed to the scheduler
    inline Stat rollingDraw;     // scheduler's rolling max draw time
    inline Stat wakeOffset;      // how long before vblank the scheduler wakes
    inline Stat vblankError;     // |reported vblank - vblank we targeted|
    inline std::atomic<uint64_t> ulInterval{ 0 };

    // --- steamcompmgr ---
    inline std::atomic<uint64_t> nLoops{ 0 }, nVBlankPasses{ 0 }, nPaints{ 0 }, nVBlankNoPaint{ 0 };
    inline std::atomic<uint64_t> nFrameDone{ 0 }, nCommits{ 0 }, nDupCommits{ 0 };
    inline std::atomic<uint64_t> nCommitBlocked{ 0 }, nFifoDeferred{ 0 }, ulBacklogMax{ 0 };
    inline Stat paintTime;       // CPU time inside paint_all
    inline Stat commitGap;       // time between commits from the same window

    void MaybePrint();                       // steamcompmgr.cpp
    void OnPresentedSpike( double flGapMs ); // steamcompmgr.cpp, rate-limited event line
}
