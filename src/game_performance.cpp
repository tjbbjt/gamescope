#include "game_performance.hpp"

#include "convar.h"
#include "log.hpp"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <unistd.h>

#if HAVE_SYSTEMD
#include <systemd/sd-bus.h>
#endif

static LogScope perf_log( "game_perf" );

namespace gamescope
{
    ConVar<int> cv_cpu_wake_latency_us( "cpu_wake_latency_us", -2,
        "While a game has focus, keep CPU wake-up latency at or below this many microseconds (PM QoS via "
        "/dev/cpu_dma_latency), so cores are not put into deep sleep states between frames. "
        "-2 = auto (allow only the shallowest idle state, e.g. C1; only when on AC power or without a battery), -1 = off." );

    ConVar<std::string> cv_game_power_profile( "game_power_profile", "auto",
        "power-profiles-daemon profile to hold while a game has focus: 'auto' (performance, only when on AC power "
        "or without a battery), 'off', or a profile name." );

    ConVar<std::string> cv_gpu_power_profile( "gpu_power_profile", "auto",
        "amdgpu power profile to select while a game has focus: 'auto' (3D_FULL_SCREEN, only when on AC power or "
        "without a battery), 'off', or a profile name from pp_power_profile_mode." );

    ConVar<std::string> cv_game_cpu_affinity( "game_cpu_affinity", "off",
        "CPU affinity for the focused game's threads: 'off', 'auto' (the first last-level-cache groups covering at "
        "least half of the CPUs, e.g. one CCD on multi-CCD Ryzen), or a CPU list like '0-5,12-17'." );

    // ------------------------------------------------------------------ helpers

    static std::string ReadFile( const std::string &path )
    {
        std::ifstream f( path );
        std::stringstream ss;
        ss << f.rdbuf();
        std::string s = ss.str();
        while ( !s.empty() && ( s.back() == '\n' || s.back() == ' ' ) )
            s.pop_back();
        return s;
    }

    static bool WriteFile( const std::string &path, const std::string &value )
    {
        int fd = open( path.c_str(), O_WRONLY | O_CLOEXEC );
        if ( fd < 0 )
            return false;
        bool ok = write( fd, value.c_str(), value.size() ) == (ssize_t)value.size();
        int saved = errno;
        close( fd );
        errno = saved;
        return ok;
    }

    static std::set<int> ParseCpuList( const std::string &list )
    {
        std::set<int> cpus;
        std::stringstream ss( list );
        std::string part;
        while ( std::getline( ss, part, ',' ) )
        {
            if ( part.empty() )
                continue;
            size_t dash = part.find( '-' );
            try
            {
                int a = std::stoi( part.substr( 0, dash ) );
                int b = dash == std::string::npos ? a : std::stoi( part.substr( dash + 1 ) );
                for ( int i = a; i <= b; i++ )
                    cpus.insert( i );
            }
            catch ( ... ) {}
        }
        return cpus;
    }

    static std::string FormatCpuList( const std::set<int> &cpus )
    {
        std::string out;
        auto it = cpus.begin();
        while ( it != cpus.end() )
        {
            int start = *it, end = *it;
            while ( std::next( it ) != cpus.end() && *std::next( it ) == end + 1 )
                end = *++it;
            if ( !out.empty() )
                out += ',';
            out += start == end ? std::to_string( start ) : std::to_string( start ) + "-" + std::to_string( end );
            ++it;
        }
        return out;
    }

    // Auto modes only engage when the machine is not running on battery.
    static bool OnACOrNoBattery()
    {
        bool bHasBattery = false, bOnAC = false;
        std::error_code ec;
        for ( auto &e : std::filesystem::directory_iterator( "/sys/class/power_supply", ec ) )
        {
            std::string type = ReadFile( e.path() / "type" );
            if ( type == "Battery" && ReadFile( e.path() / "scope" ) != "Device" )
                bHasBattery = true;
            else if ( ( type == "Mains" || type == "USB" ) && ReadFile( e.path() / "online" ) == "1" )
                bOnAC = true;
        }
        return !bHasBattery || bOnAC;
    }

    // ------------------------------------------------------------------ CPU wake-up latency (PM QoS)

    class CpuWakeLatency
    {
    public:
        // Allow only the shallowest real idle state (C1): a limit just below the next-deeper state's
        // wake-up latency. Returns -1 if the CPU has nothing deeper to block.
        static int AutoValue()
        {
            std::set<int> latencies;
            for ( int i = 0; ; i++ )
            {
                std::string base = "/sys/devices/system/cpu/cpu0/cpuidle/state" + std::to_string( i );
                std::string lat = ReadFile( base + "/latency" );
                if ( lat.empty() )
                    break;
                if ( ReadFile( base + "/name" ) == "POLL" )
                    continue;
                latencies.insert( atoi( lat.c_str() ) );
            }
            if ( latencies.size() < 2 )
                return -1;
            int shallowest = *latencies.begin();
            int next = *std::next( latencies.begin() );
            return std::max( shallowest, next - 1 );
        }

        void Set( int us )
        {
            if ( us < 0 )
                return Release();
            if ( m_fd >= 0 && m_current == us )
                return;
            Release();
            if ( m_bFailed )
                return;
            m_fd = open( "/dev/cpu_dma_latency", O_WRONLY | O_CLOEXEC );
            int32_t value = us;
            if ( m_fd < 0 || write( m_fd, &value, sizeof( value ) ) != (ssize_t)sizeof( value ) )
            {
                perf_log.errorf( "cpu wake latency: cannot use /dev/cpu_dma_latency: %s "
                                 "(is the gamescope udev rule installed?); not retrying", strerror( errno ) );
                if ( m_fd >= 0 )
                    close( m_fd );
                m_fd = -1;
                m_bFailed = true;
                return;
            }
            m_current = us;
            perf_log.infof( "cpu wake latency: limited to %d us", us );
        }

        void Release()
        {
            if ( m_fd < 0 )
                return;
            close( m_fd );
            m_fd = -1;
            perf_log.infof( "cpu wake latency: released" );
        }

    private:
        int m_fd = -1;
        int m_current = -1;
        bool m_bFailed = false;
    };

    // ------------------------------------------------------------------ power-profiles-daemon hold

    class PowerProfileHold
    {
    public:
        void Set( const std::string &profile )
        {
            if ( profile.empty() )
                return Release();
            if ( m_bHeld && m_profile == profile )
                return;
            Release();
#if HAVE_SYSTEMD
            if ( m_bFailed )
                return;
            int r = sd_bus_open_system( &m_bus );
            if ( r < 0 )
            {
                perf_log.errorf( "power profile: cannot connect to the system bus: %s; not retrying", strerror( -r ) );
                m_bFailed = true;
                return;
            }
            static const char *const k_Services[][2] = {
                { "org.freedesktop.UPower.PowerProfiles", "/org/freedesktop/UPower/PowerProfiles" },
                { "net.hadess.PowerProfiles", "/net/hadess/PowerProfiles" },
            };
            std::string lastError;
            for ( auto &svc : k_Services )
            {
                sd_bus_error err = SD_BUS_ERROR_NULL;
                sd_bus_message *reply = nullptr;
                r = sd_bus_call_method( m_bus, svc[0], svc[1], svc[0], "HoldProfile", &err, &reply, "sss",
                    profile.c_str(), "Game in focus", "gamescope" );
                if ( r >= 0 && sd_bus_message_read( reply, "u", &m_cookie ) >= 0 )
                {
                    sd_bus_message_unref( reply );
                    sd_bus_error_free( &err );
                    m_service = svc[0];
                    m_path = svc[1];
                    m_profile = profile;
                    m_bHeld = true;
                    perf_log.infof( "power profile: holding '%s' (%s)", profile.c_str(), svc[0] );
                    return;
                }
                lastError = err.message ? err.message : strerror( -r );
                sd_bus_message_unref( reply );
                sd_bus_error_free( &err );
            }
            perf_log.errorf( "power profile: could not hold '%s': %s; not retrying", profile.c_str(), lastError.c_str() );
            m_bus = sd_bus_flush_close_unref( m_bus );
            m_bFailed = true;
#else
            if ( !m_bFailed )
                perf_log.errorf( "power profile: built without libsystemd, cannot hold '%s'", profile.c_str() );
            m_bFailed = true;
#endif
        }

        void Release()
        {
#if HAVE_SYSTEMD
            if ( m_bHeld )
            {
                sd_bus_error err = SD_BUS_ERROR_NULL;
                sd_bus_call_method( m_bus, m_service.c_str(), m_path.c_str(), m_service.c_str(), "ReleaseProfile",
                    &err, nullptr, "u", m_cookie );
                sd_bus_error_free( &err );
                perf_log.infof( "power profile: released '%s'", m_profile.c_str() );
            }
            // Closing the connection also drops the hold, if the call above did not.
            if ( m_bus )
                m_bus = sd_bus_flush_close_unref( m_bus );
#endif
            m_bHeld = false;
        }

    private:
#if HAVE_SYSTEMD
        sd_bus *m_bus = nullptr;
#endif
        uint32_t m_cookie = 0;
        std::string m_service, m_path, m_profile;
        bool m_bHeld = false;
        bool m_bFailed = false;
    };

    // ------------------------------------------------------------------ amdgpu power profile

    class GpuPowerProfile
    {
    public:
        void Set( const std::string &profile )
        {
            if ( profile.empty() )
                return Release();
            if ( m_bActive && m_profile == profile )
                return;
            Release();
            if ( m_bFailed )
                return;

            std::set<std::string> seen;
            std::error_code ec;
            for ( auto &e : std::filesystem::directory_iterator( "/sys/class/drm", ec ) )
            {
                std::string name = e.path().filename();
                if ( name.rfind( "card", 0 ) != 0 || name.find( '-' ) != std::string::npos )
                    continue;
                std::string file = e.path() / "device/pp_power_profile_mode";
                std::string dev = std::filesystem::canonical( e.path() / "device", ec );
                if ( ec || !seen.insert( dev ).second || access( file.c_str(), F_OK ) != 0 )
                    continue;

                int target = -1, current = -1;
                std::stringstream ss( ReadFile( file ) );
                std::string line;
                while ( std::getline( ss, line ) )
                {
                    // Lines look like "  1 3D_FULL_SCREEN*:" (the * marks the active profile).
                    std::stringstream ls( line );
                    int idx;
                    std::string pname;
                    if ( !( ls >> idx >> pname ) )
                        continue;
                    bool active = pname.find( '*' ) != std::string::npos;
                    pname.erase( std::remove_if( pname.begin(), pname.end(), []( char c ) { return c == '*' || c == ':'; } ), pname.end() );
                    if ( pname == profile )
                        target = idx;
                    if ( active )
                        current = idx;
                }
                if ( target < 0 )
                {
                    perf_log.warnf( "gpu power profile: %s has no profile '%s'", file.c_str(), profile.c_str() );
                    continue;
                }
                if ( target == current )
                {
                    perf_log.infof( "gpu power profile: %s already '%s'", file.c_str(), profile.c_str() );
                    continue;
                }
                std::string levelFile = e.path() / "device/power_dpm_force_performance_level";
                std::string oldLevel;
                bool ok = WriteFile( file, std::to_string( target ) );
                if ( !ok && errno == EINVAL )
                {
                    // Older amdgpu power management (e.g. Vega 20) only accepts a profile in manual DPM mode.
                    // Manual mode on its own does not pin any clocks; the previous mode is restored on release.
                    oldLevel = ReadFile( levelFile );
                    if ( !oldLevel.empty() && oldLevel != "manual" && WriteFile( levelFile, "manual" ) )
                        ok = WriteFile( file, std::to_string( target ) );
                    if ( !ok && !oldLevel.empty() && oldLevel != "manual" )
                        WriteFile( levelFile, oldLevel );
                    if ( oldLevel == "manual" )
                        oldLevel.clear();
                }
                if ( !ok )
                {
                    perf_log.errorf( "gpu power profile: cannot write %s: %s (is your user in the gamescope-perf group?); not retrying",
                        file.c_str(), strerror( errno ) );
                    m_bFailed = true;
                    continue;
                }
                m_restore.push_back( { file, current, levelFile, oldLevel } );
                perf_log.infof( "gpu power profile: %s set to '%s' (was profile %d%s%s)", file.c_str(), profile.c_str(), current,
                    oldLevel.empty() ? "" : ", DPM level ", oldLevel.c_str() );
            }
            m_profile = profile;
            m_bActive = true;
        }

        void Release()
        {
            for ( auto &r : m_restore )
            {
                if ( r.profile >= 0 && WriteFile( r.file, std::to_string( r.profile ) ) )
                    perf_log.infof( "gpu power profile: %s restored to profile %d", r.file.c_str(), r.profile );
                if ( !r.level.empty() && WriteFile( r.levelFile, r.level ) )
                    perf_log.infof( "gpu power profile: DPM level restored to '%s'", r.level.c_str() );
            }
            m_restore.clear();
            m_bActive = false;
        }

    private:
        struct Restore { std::string file; int profile; std::string levelFile, level; };
        std::vector<Restore> m_restore;
        std::string m_profile;
        bool m_bActive = false;
        bool m_bFailed = false;
    };

    // ------------------------------------------------------------------ game thread affinity

    class GameAffinity
    {
    public:
        static std::set<int> OnlineCpus()
        {
            return ParseCpuList( ReadFile( "/sys/devices/system/cpu/online" ) );
        }

        // The first last-level-cache groups (in CPU order) covering at least half of the CPUs.
        static std::set<int> AutoCpus()
        {
            std::set<int> online = OnlineCpus(), chosen;
            std::vector<std::set<int>> groups;
            std::set<int> grouped;
            for ( int cpu : online )
            {
                if ( grouped.count( cpu ) )
                    continue;
                std::string base = "/sys/devices/system/cpu/cpu" + std::to_string( cpu ) + "/cache/";
                std::string shared;
                for ( int i = 3; i >= 2 && shared.empty(); i-- )
                    shared = ReadFile( base + "index" + std::to_string( i ) + "/shared_cpu_list" );
                std::set<int> g = shared.empty() ? std::set<int>{ cpu } : ParseCpuList( shared );
                groups.push_back( g );
                grouped.insert( g.begin(), g.end() );
            }
            for ( auto &g : groups )
            {
                if ( chosen.size() * 2 >= online.size() )
                    break;
                chosen.insert( g.begin(), g.end() );
            }
            return chosen;
        }

        void Set( const std::string &mode, pid_t pid )
        {
            if ( mode.empty() || mode == "off" || pid <= 0 )
                return Release();

            if ( mode != m_mode )
            {
                m_mode = mode;
                m_cpus = mode == "auto" ? AutoCpus() : ParseCpuList( mode );
                std::set<int> online = OnlineCpus();
                for ( auto it = m_cpus.begin(); it != m_cpus.end(); )
                    it = online.count( *it ) ? std::next( it ) : m_cpus.erase( it );
                if ( m_cpus.empty() || m_cpus.size() >= online.size() )
                {
                    perf_log.infof( "game affinity: '%s' covers all CPUs here; nothing to do", mode.c_str() );
                    m_cpus.clear();
                }
            }
            if ( m_cpus.empty() )
                return Release();

            if ( pid != m_pid )
            {
                Release();
                m_pid = pid;
                perf_log.infof( "game affinity: pinning pid %d to CPUs %s", pid, FormatCpuList( m_cpus ).c_str() );
            }

            cpu_set_t set;
            CPU_ZERO( &set );
            for ( int c : m_cpus )
                CPU_SET( c, &set );

            int changed = 0, failed = 0;
            std::error_code ec;
            for ( auto &e : std::filesystem::directory_iterator( "/proc/" + std::to_string( pid ) + "/task", ec ) )
            {
                pid_t tid = atoi( e.path().filename().c_str() );
                cpu_set_t cur;
                if ( sched_getaffinity( tid, sizeof( cur ), &cur ) == 0 && CPU_EQUAL( &cur, &set ) )
                    continue;
                if ( sched_setaffinity( tid, sizeof( set ), &set ) == 0 )
                {
                    changed++;
                    m_tids.insert( tid );
                }
                else
                    failed++;
            }
            if ( changed || failed )
                perf_log.infof( "game affinity: pid %d: %d threads pinned, %d failed", pid, changed, failed );
        }

        void Release()
        {
            if ( m_pid > 0 && !m_tids.empty() )
            {
                cpu_set_t all;
                CPU_ZERO( &all );
                for ( int c : OnlineCpus() )
                    CPU_SET( c, &all );
                for ( pid_t tid : m_tids )
                    sched_setaffinity( tid, sizeof( all ), &all );
                perf_log.infof( "game affinity: pid %d released", m_pid );
            }
            m_tids.clear();
            m_pid = -1;
        }

    private:
        std::string m_mode;
        std::set<int> m_cpus;
        std::set<pid_t> m_tids;
        pid_t m_pid = -1;
    };

    // ------------------------------------------------------------------ worker

    struct DesiredState
    {
        bool bGameFocused = false;
        pid_t pid = -1;
        int cpuLatency = -1;
        std::string powerProfile, gpuProfile, affinity;

        bool operator==( const DesiredState & ) const = default;
    };

    // Intentionally leaked: if gamescope exits without GamePerformanceShutdown() (e.g. exit() from an error
    // path), static destructors must not destroy a joinable std::thread or state the worker still uses.
    // The kernel drops the CPU latency request and the power-profile hold when the process exits anyway.
    struct Shared
    {
        std::mutex mutex;
        std::condition_variable cv;
        DesiredState desired;
        bool bChanged = false;
        bool bQuit = false;
        std::thread *pThread = nullptr;
    };
    static Shared &S()
    {
        static Shared *s = new Shared;
        return *s;
    }

    static void Worker()
    {
        pthread_setname_np( pthread_self(), "gamescope-perf" );
        CpuWakeLatency latency;
        PowerProfileHold power;
        GpuPowerProfile gpu;
        GameAffinity affinity;
        bool bWasActive = false;

        Shared &sh = S();
        std::unique_lock lock( sh.mutex );
        while ( !sh.bQuit )
        {
            DesiredState d = sh.desired;
            sh.bChanged = false;
            lock.unlock();

            bool bAC = OnACOrNoBattery();
            bool bActive = d.bGameFocused;
            if ( bActive != bWasActive )
                perf_log.infof( "game %s (pid %d)%s", bActive ? "focused" : "not focused", d.pid,
                    bActive && !bAC ? ", on battery: auto settings stay off" : "" );
            bWasActive = bActive;

            int us = d.cpuLatency == -2 ? ( bAC ? CpuWakeLatency::AutoValue() : -1 ) : d.cpuLatency;
            latency.Set( bActive ? us : -1 );

            std::string pp = d.powerProfile == "auto" ? ( bAC ? "performance" : "" ) : d.powerProfile == "off" ? "" : d.powerProfile;
            power.Set( bActive ? pp : "" );

            std::string gp = d.gpuProfile == "auto" ? ( bAC ? "3D_FULL_SCREEN" : "" ) : d.gpuProfile == "off" ? "" : d.gpuProfile;
            gpu.Set( bActive ? gp : "" );

            affinity.Set( bActive ? d.affinity : "off", d.pid );

            lock.lock();
            // Re-check every 5 s (new game threads, AC state) or as soon as something changes.
            sh.cv.wait_for( lock, std::chrono::seconds( 5 ), [ &sh ] { return sh.bChanged || sh.bQuit; } );
        }
        lock.unlock();

        latency.Release();
        power.Release();
        gpu.Release();
        affinity.Release();
    }

    void GamePerformanceUpdate( bool bGameFocused, pid_t gamePid )
    {
        DesiredState d;
        d.bGameFocused = bGameFocused;
        d.pid = bGameFocused ? gamePid : -1;
        d.cpuLatency = cv_cpu_wake_latency_us;
        d.powerProfile = cv_game_power_profile.Get();
        d.gpuProfile = cv_gpu_power_profile.Get();
        d.affinity = cv_game_cpu_affinity.Get();

        Shared &sh = S();
        std::lock_guard lock( sh.mutex );
        if ( !sh.pThread && !sh.bQuit )
            sh.pThread = new std::thread( Worker );
        if ( d == sh.desired )
            return;
        sh.desired = d;
        sh.bChanged = true;
        sh.cv.notify_one();
    }

    void GamePerformanceShutdown()
    {
        Shared &sh = S();
        std::thread *pThread;
        {
            std::lock_guard lock( sh.mutex );
            sh.bQuit = true;
            pThread = sh.pThread;
            sh.pThread = nullptr;
            sh.cv.notify_one();
        }
        if ( pThread )
        {
            pThread->join();
            delete pThread;
        }
    }
}
