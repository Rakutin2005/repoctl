# rpmbuild -ba packaging/rpm/repoctl.spec (Source0: repoctl-%{version}.tar.gz
# with the prebuilt web UI in ui/dist)
Name:           repoctl
Version:        1.8.1
Release:        1%{?dist}
Summary:        Static repository filesystem and metadata generator (rpm, deb, pacman, docker)
License:        Proprietary
URL:            https://repo.srv.int/
Source0:        %{name}-%{version}.tar.gz

BuildRequires:  gcc
BuildRequires:  cmake >= 3.20
BuildRequires:  make
BuildRequires:  pkgconf-pkg-config
BuildRequires:  expat-devel
BuildRequires:  libarchive-devel
BuildRequires:  zlib-devel
BuildRequires:  openssl-devel
BuildRequires:  libxcrypt-devel
BuildRequires:  pam-devel
BuildRequires:  krb5-devel
BuildRequires:  systemd-rpm-macros

Requires(pre):  shadow-utils
%{?systemd_requires}

%description
repoctl organizes packages into a static filesystem layout with native
repository metadata (rpm repodata, apt dists, pacman db, docker registry v2)
that nginx serves directly; downloads keep working while the daemon is down.
Contains repoctld (UNIX-socket daemon), repoctl (CLI and local package
utility), repoctlws (REST gateway with Basic/OAuth/Kerberos, RBAC, ACL),
the format modules and the static web UI.

%package devel
Summary:        Headers of packlib and repolib for writing repoctl format modules
Requires:       %{name}%{?_isa} = %{version}-%{release}

%description devel
Headers of packlib (package abstraction) and repolib (repository
abstraction) for building custom repoctl format modules.

%prep
%autosetup -p1

%build
%cmake -DCMAKE_BUILD_TYPE=Release -DREPOCTL_WERROR=OFF
%cmake_build

%install
%cmake_install
install -d -m 0755 %{buildroot}%{_sharedstatedir}/repoctl/repos
# modules live in %{_libdir}/repoctl (lib64 on EL)
sed -i 's|/usr/lib/repoctl/|%{_libdir}/repoctl/|g' %{buildroot}%{_sysconfdir}/repoctl/repoctld.conf

%pre
getent group repoctl >/dev/null || groupadd -r repoctl
getent passwd repoctl >/dev/null || \
    useradd -r -g repoctl -d %{_sharedstatedir}/repoctl -s /sbin/nologin \
            -c "repoctl daemon" repoctl
getent passwd repoctlws >/dev/null || \
    useradd -r -g repoctl -M -d / -s /sbin/nologin -c "repoctl REST gateway" repoctlws
exit 0

%post
%systemd_post repoctld.service repoctlws.service

%preun
%systemd_preun repoctld.service repoctlws.service

%postun
%systemd_postun_with_restart repoctld.service repoctlws.service

%files
%doc %{_docdir}/%{name}
%dir %{_sysconfdir}/repoctl
%config(noreplace) %{_sysconfdir}/repoctl/repoctld.conf
%config(noreplace) %attr(0640,root,repoctl) %{_sysconfdir}/repoctl/repoctlws.conf
%dir %attr(0775,root,repoctl) %{_sysconfdir}/repoctl/repos.d
%{_sysconfdir}/repoctl/repos.d/README
%config(noreplace) %{_sysconfdir}/pam.d/repoctlws
%{_unitdir}/repoctld.service
%{_unitdir}/repoctlws.service
%{_bindir}/repoctl
%{_sbindir}/repoctld
%{_sbindir}/repoctlws
%{_libdir}/libpacklib.so.1*
%{_libdir}/librepolib.so.1*
%dir %{_libdir}/repoctl
%{_libdir}/repoctl/*.so
%{_datadir}/repoctl
%dir %attr(0755,repoctl,repoctl) %{_sharedstatedir}/repoctl
%dir %attr(0755,repoctl,repoctl) %{_sharedstatedir}/repoctl/repos

%files devel
%{_includedir}/repoctl
%{_libdir}/libpacklib.so
%{_libdir}/librepolib.so

%changelog
* Wed Dec 09 2026 repoctl maintainers - 1.8.1-1
- LOAD: no false stale records; tools/docker-legacy-convert
* Wed Dec 09 2026 repoctl maintainers - 1.8.0-1
- repoctlws login cache (auth.cache)
* Wed Dec 09 2026 repoctl maintainers - 1.7.0-2
- repoctld.conf: modules from %{_libdir}/repoctl
* Wed Dec 09 2026 repoctl maintainers - 1.7.0-1
- start_from auto|metadata|pool, LOAD command (see CHANGELOG.md)
