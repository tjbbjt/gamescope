# Local diagnostic build of gamescope from github.com/tjbbjt/gamescope (diag branch).
# Built by .github/workflows/rpm.yml; not for redistribution.
%global debug_package %{nil}
%global _unpackaged_files_terminate_build 0

Name:           gamescope
Version:        3.17.3
Release:        0.diag%{?gitrev:.%{gitrev}}%{?dist}
Summary:        Micro-compositor for video games (local diagnostic build)
License:        BSD-2-Clause
URL:            https://github.com/tjbbjt/gamescope
Source0:        gamescope.tar.gz

%description
gamescope with local diagnostic logging of the frame hand-off to the host
compositor. Built from the diag branch of a personal fork.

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
%{_bindir}/gamescope*
%{_libdir}/libVkLayer*.so
%{_datadir}/gamescope/
%{_datadir}/vulkan/implicit_layer.d/*
/usr/lib/udev/rules.d/70-gamescope-game-mode.rules
/usr/lib/sysusers.d/gamescope-perf.conf

%changelog
* Wed Dec 23 2026 Local Build <local@localhost> - 3.17.3-0.diag
- Game mode: CPU wake latency, power profile, GPU profile and affinity while a game is focused

* Mon Dec 21 2026 Local Build <local@localhost> - 3.17.3-0.diag
- Local diagnostic build from the diag branch
