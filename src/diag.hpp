#pragma once

// Local diagnostics (diag branch). Counters are bumped from several threads and
// summarised every 5 s by gsdiag::MaybePrint() on the steamcompmgr thread.

#include <atomic>
#include <cstdint>
#include <time.h>
#include <sys/types.h>
#include <vector>

struct wlr_buffer;
struct wlr_surface;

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

    // --- Shared-memory (wl_shm) client buffers: who owns them and who still holds them ---
    // Implemented in wlserver.cpp. Buffers are keyed by wlr_buffer pointer.
    enum ShmOwnerKind : int { ShmOwnerUnknown = 0, ShmOwnerX11 = 1, ShmOwnerXdg = 2, ShmOwnerOther = 3 };
    struct ShmGroup
    {
        int eKind = ShmOwnerUnknown;
        uint32_t uX11Window = 0;   // X11 window id for ShmOwnerX11
        pid_t nPid = -1;           // Wayland client process (Xwayland for X11 windows)
        uint32_t uCount = 0;       // live buffers
        uint32_t uDropped = 0;     // ...that the client already destroyed but we still hold
        uint32_t uTexRefs = 0;     // ...held by a wlroots texture
        uint32_t uCommitRefs = 0;  // ...held by a gamescope commit
        uint32_t uLocks = 0;       // total wlr_buffer locks
        uint32_t uOldestAgeS = 0;  // age of the oldest live buffer in this group
        int32_t nWidth = 0, nHeight = 0;
    };
    inline uint64_t NowNs()
    {
        timespec ts;
        clock_gettime( CLOCK_MONOTONIC, &ts );
        return uint64_t( ts.tv_sec ) * 1'000'000'000ull + uint64_t( ts.tv_nsec );
    }

    // --- Life of each client frame inside gamescope ---
    inline Stat acquireWait;   // frame received -> client's GPU work finished (acquire fence)
    inline Stat commitLife;    // frame received -> gamescope drops it (implicit-sync buffer can go back)
    inline Stat releaseHold;   // explicit-sync release point created -> signalled (buffer given back)
    inline std::atomic<int64_t> nCommitsAlive{ 0 }, nReleasePointsAlive{ 0 };
    inline std::atomic<uint64_t> ulCommitsAliveMax{ 0 }, ulReleaseAliveMax{ 0 };

    // Commits queued for surfaces that have no window (yet); see wlserver.cpp.
    inline std::atomic<uint64_t> nPendingSuperseded{ 0 }, ulPendingMax{ 0 };
    // Frame callbacks waiting on windowless surfaces (e.g. Xwayland's cursor), which gamescope
    // never answers; and how many we answered when GAMESCOPE_DIAG_ORPHAN_FRAME_DONE=1.
    inline std::atomic<uint64_t> ulOrphanCallbacksMax{ 0 }, nOrphanFrameDone{ 0 };

    void ShmTextureRef( struct wlr_buffer *pBuffer, int nDelta );   // rendervulkan.cpp (wayland thread)
    void ShmTagOwner( struct wlr_buffer *pBuffer, struct wlr_surface *pSurface, int eKind, uint32_t uX11Window ); // wlserver.cpp
    void ShmCommitRef( struct wlr_buffer *pBuffer, int nDelta );    // commit lifetime (any thread)
    std::vector<ShmGroup> ShmSnapshot( uint32_t *puTotal, uint32_t *puCreated, uint32_t *puDestroyed );

    void MaybePrint();                       // steamcompmgr.cpp
    void OnPresentedSpike( double flGapMs ); // steamcompmgr.cpp, rate-limited event line
}
