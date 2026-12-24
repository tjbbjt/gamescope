# gamescope from github.com/tjbbjt/gamescope (master): upstream plus the fixes and game mode
# listed in README.md. Built by .github/workflows/rpm.yml.
%global debug_package %{nil}
%global _unpackaged_files_terminate_build 0

Name:           gamescope
Version:        3.17.3
Release:        1.fork%{?gitrev:.%{gitrev}}%{?dist}
Summary:        Micro-compositor for video games (fork with fixes and game mode)
License:        BSD-2-Clause
URL:            https://github.com/tjbbjt/gamescope
Source0:        gamescope.tar.gz

%description
gamescope from upstream master plus fixes for nested (Wayland backend) use and a game
mode that holds CPU wake-latency, power-profile and GPU-profile settings while a game
has focus.

%prep
%setup -q -n gamescope

%build
# Fedora's meson macro forbids downloads; gamescope fetches glm and stb through meson wrap files.
%meson --auto-features=auto --wrap-mode=default \
    -Dpipewire=enabled \
    -Dforce_fallback_for=stb,wlroots,libliftoff,vkroots \
    -Denable_tests=false \
    -Dbenchmark=disabled
%meson_build

%install
%meson_install
# Bundled libraries are linked in statically; drop their development files.
rm -rf %{buildroot}%{_includedir} %{buildroot}%{_libdir}/pkgconfig \
       %{buildroot}%{_datadir}/pkgconfig %{buildroot}%{_libdir}/*.a \
       %{buildroot}%{_bindir}/di-edid-decode

%files
%license LICENSE
# CAP_SYS_NICE lets gamescope use a high-priority GPU queue and raise its own thread priorities;
# without it, it logs "No CAP_SYS_NICE, falling back to regular-priority compute and threads".
%caps(cap_sys_nice=eip) %{_bindir}/gamescope
%{_bindir}/gamescopectl
%{_bindir}/gamescopestream
%{_bindir}/gamescopereaper
%{_bindir}/gamescope-type
%{_libdir}/libVkLayer*.so
%{_datadir}/gamescope/
%{_datadir}/vulkan/implicit_layer.d/*
/usr/lib/udev/rules.d/70-gamescope-game-mode.rules
/usr/lib/sysusers.d/gamescope-perf.conf

%changelog
* Thu Dec 24 2026 tjbbjt - 3.17.3-1.fork
- Upstream master plus pending-commit, pointer-relock and output-mode fixes and game mode
