# ReedBrowser settings

Open **Settings** from the menu at the right end of the toolbar, or press Ctrl+,.

- **General:** search engine, whether the tabs from last time are reopened, where downloads are saved (shown, not
  changeable yet), and the keyboard shortcuts.
- **Appearance:** theme (system, light, dark), accent colour (presets or a HEX value such as `#8b5cf6`), toolbar density,
  toolbar text size (80% to 140%) and tab placement (left, top, right, bottom).
- **Extensions:** installed add-ons, and installing one from an addons.mozilla.org address or a local XPI/ZIP file.
  Extensions are active at once; reload open pages to apply their content scripts. Which APIs work is listed in
  [EXTENSIONS.md](EXTENSIONS.md); installing an add-on does not mean that all of it works.
- **Privacy:** filter lists and your own filters, sites with blocking switched off, remembered site permissions, and
  *Clear browsing data*.
- **About:** version numbers.

Appearance, start-up and search choices are stored in `~/.local/share/reedbrowser/preferences.ini`, the rest in
`browser.sqlite3` in the same folder.
