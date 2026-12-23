Name:           alpha
Epoch:          2
Version:        1.0
Release:        1
Summary:        Alpha test package & <friends>
License:        MIT
URL:            https://example.org/alpha
Vendor:         repoctl tests
Packager:       Tester <tester@example.org>
BuildArch:      noarch
Requires:       beta >= 0.9
Requires:       libbeta
Requires(pre):  /bin/sh
Provides:       alpha-api = 1
Conflicts:      oldalpha < 1
Obsoletes:      alpha-legacy <= 0.5
Recommends:     gamma
Suggests:       delta

%description
Alpha is a test package.
It has two lines.

%install
mkdir -p %{buildroot}/usr/bin %{buildroot}/etc %{buildroot}/usr/share/doc/alpha %{buildroot}/var/lib/alpha %{buildroot}/var/log
printf '#!/bin/sh\necho alpha\n' > %{buildroot}/usr/bin/alpha
chmod 755 %{buildroot}/usr/bin/alpha
echo "conf=1" > %{buildroot}/etc/alpha.conf
echo "readme" > %{buildroot}/usr/share/doc/alpha/README
ln -s alpha %{buildroot}/usr/bin/alpha-link

%files
/usr/bin/alpha
/usr/bin/alpha-link
%config(noreplace) /etc/alpha.conf
/usr/share/doc/alpha/README
%dir /var/lib/alpha
%ghost /var/log/alpha.log

%changelog
* Tue Mar 05 2024 Tester <tester@example.org> - 2:1.0-1
- Second entry
* Mon Jan 01 2024 Tester <tester@example.org> - 2:0.9-1
- First entry
