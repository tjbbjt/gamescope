#pragma once

#include <sys/types.h>

namespace gamescope
{
    // "Game mode": while a game window has focus, hold system performance settings that keep the
    // frame pipeline responsive, and drop them again when the game loses focus or gamescope exits:
    //   - CPU wake-up latency limit (keeps cores out of deep sleep states)     cpu_wake_latency_us
    //   - a power-profiles-daemon "performance" profile hold                  game_power_profile
    //   - the amdgpu "3D_FULL_SCREEN" power profile                           gpu_power_profile
    //   - optional CPU affinity for the game's threads (e.g. one CCD)          game_cpu_affinity
    // All work happens on a worker thread; Update() is cheap and called from the compositor loop.
    void GamePerformanceUpdate( bool bGameFocused, pid_t gamePid );
    void GamePerformanceShutdown();
}
