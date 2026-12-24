#pragma once

namespace gamescope
{
    // "Game mode": while a game window has focus, hold system performance settings that keep the
    // frame pipeline responsive, and drop them again when the game loses focus or gamescope exits:
    //   - CPU wake-up latency limit (keeps cores out of deep sleep states)     cpu_wake_latency_us
    //   - a power-profiles-daemon "performance" profile hold                  game_power_profile
    //   - the amdgpu "3D_FULL_SCREEN" power profile                           gpu_power_profile
    // All work happens on a worker thread; Update() is cheap and called from the compositor loop.
    //
    // Permissions: the CPU limit needs write access to /dev/cpu_dma_latency, the profile hold needs
    // power-profiles-daemon (polkit normally allows the active session), and the GPU profile needs
    // write access to the card's pp_power_profile_mode and power_dpm_force_performance_level.
    // A setting without access logs one error and stays off; nothing else is affected.
    void GamePerformanceUpdate( bool bGameFocused );
    void GamePerformanceShutdown();
}
