Name:           gamma
Version:        3.0
Release:        1
Summary:        Gamma arch package
License:        BSD-3-Clause

%description
Gamma package for x86_64.

%install
mkdir -p %{buildroot}/usr/sbin
echo gamma > %{buildroot}/usr/sbin/gammad

%files
/usr/sbin/gammad
