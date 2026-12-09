Name:           reedbrowser
Version:        0.7.0
Release:        1%{?dist}
Summary:        A fast, quiet WebKitGTK browser
License:        AGPL-3.0-only
URL:            https://github.com/Reedman27/ReedBrowser
Source0:        %{name}-%{version}.tar.gz
BuildRequires:  gcc-c++
BuildRequires:  cmake >= 3.20
BuildRequires:  pkgconf-pkg-config
BuildRequires:  pkgconfig(gtk4)
BuildRequires:  pkgconfig(webkitgtk-6.0)
BuildRequires:  pkgconfig(webkitgtk-web-process-extension-6.0)
BuildRequires:  pkgconfig(libsoup-3.0)
BuildRequires:  sqlite-devel
BuildRequires:  pkgconfig(json-glib-1.0)
BuildRequires:  pkgconfig(libarchive)
BuildRequires:  pkgconfig(libcurl)
Requires:       webkitgtk6.0

%description
ReedBrowser is a lightweight desktop web browser using GTK4 and WebKitGTK.
It has a local-only new-tab page, tabs, bookmarks, history, downloads and
private tabs. WebKit handles rendering, GPU compositing and process isolation.

%prep
%autosetup -n %{name}-%{version}

%build
%cmake -DCMAKE_BUILD_TYPE=Release
%cmake_build

%install
%cmake_install

%files
%license LICENSE
%{_docdir}/reedbrowser/
%{_bindir}/reedbrowser
# web-process module: blocking webRequest (uBlock Origin) and extension iframes
%dir %{_libdir}/reedbrowser
%{_libdir}/reedbrowser/web-process-extensions/
%{_datadir}/applications/reedbrowser.desktop

%changelog
* Wed Dec 09 2026 ReedBrowser contributors - 0.7.0-1
- Blocking webRequest through a WebKit web-process module: full uBlock
  Origin (MV2) blocks, with primed listeners on start-up
- Bitwarden, Dark Reader and Proton Pass start and their popups work;
  extension iframes inside websites get the extension API
- Filter lists: entity-domain rules no longer hide content on every site,
  $generichide handled correctly, first page waits for the lists, old
  compiled lists are deleted
- Package the web-process module and the desktop file

* Wed Dec 09 2026 ReedBrowser contributors - 0.6.0-1
- Fix WebExtension host-permission matching (was always denied on WebKitGTK 2.52)
- Add permissions.request, commands, notifications, downloads, bookmarks,
  history, search and more tabs/windows APIs for extensions
- Popups and target=_blank open as real tabs with window.opener
- Site permission prompts, favicons, mute, TLS error page, per-site zoom,
  address-bar suggestions, search engine choice, session restore
- Audit fixes: hidden menu item, import wizard use-after-free, address bar
  overwrite while typing, Escape swallowing, CSS provider leaks

* Mon Nov 23 2026 ReedBrowser contributors - 0.5.2-1
- Add HTTPS installation from official Firefox Add-ons listing URLs
- Resolve current XPI through the AMO API and reuse permission confirmation

* Mon Nov 23 2026 ReedBrowser contributors - 0.5.1-1
- First compiled and runtime-tested build (GTK 4.14 / WebKitGTK 2.52, Xvfb)
- Fix find-in-page: search as you type, Enter/Ctrl+G next, Ctrl+Shift+G previous,
  match count, highlights cleared on Esc
- Show an empty address bar on the local new-tab page instead of about:blank

* Sun Nov 22 2026 ReedBrowser contributors - 0.5.0-1
- WebExtensions runtime preview (content scripts, background pages, storage, tabs)
- Rebuild browser shell on native GTK4 and WebKitGTK 6.0
