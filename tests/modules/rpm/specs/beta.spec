Name:           beta
Version:        0.9.5
Release:        2
Summary:        Beta library
License:        GPL-2.0-or-later
BuildArch:      noarch
Provides:       libbeta = 0.9.5

%description
Beta library package.

%install
mkdir -p %{buildroot}/usr/lib/beta
echo beta > %{buildroot}/usr/lib/beta/beta.dat

%files
/usr/lib/beta/beta.dat
