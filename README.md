# Plasma GNOME 2 Menubar

A Plasma 6 panel applet recreating the classic GNOME 2 top-left menubar:

```text
Applications   Places   System
```

The project stays KDE/Plasma-native. It does not run `mate-panel`, `gnome-panel`, maintain a hand-written application list, or implement a second popup/menu framework.

## Architecture

Version `0.9.3` is a native Plasma applet and deliberately follows Plasma's own **Global Menu** implementation for top-level menu presentation and switching.

### Menubar interaction and dropdowns

The C++ backend follows `plasma-workspace/applets/appmenu/appmenuapplet.cpp` from Plasma 6.6.5:

- the visible dropdown is a real Qt Widgets **`QMenu`**, the same menu foundation used by Plasma Global Menu;
- a single persistent visible `QMenu` remains alive while the pointer moves between **Applications / Places / System**;
- the three source menus are child `QMenu`s of one parentless root `QMenu`, matching the QWidget ownership hierarchy produced for Global Menu by `DBusMenuImporter`;
- the persistent visible menu is created with the source menu's QWidget parent, exactly as Global Menu creates `m_currentMenu`;
- each heading has a source `QMenu`; its `QAction`s are transferred into the persistent visible menu when that heading becomes active;
- switching headings returns the current actions to the previous source and transfers the next source's actions into the same visible menu;
- during traversal, the visible popup retains its geometry while actions are transferred, avoiding temporary zero-size native windows and loss of focus on Wayland; the replacement menu's natural size is measured before the transfer to prevent inherited width;
- **closing the popup does not remove/reinsert its actions inside `aboutToHide`**. As in Global Menu, `aboutToHide` only restores the source menu's `menuAction` relationship and clears the active index. This preserves Qt's native outside-click / mouse-replay lifecycle;
- when another heading becomes active, the existing visible `QMenu` is **moved and repopulated**, not closed and replaced by a second popup;
- while the native popup is open, an application event filter handles pointer movement from its QMenus (including submenus) and the panel window; hit-testing uses the actual heading bounds and the same native trigger as a click;
- source menus stay populated while inactive, so hover switching performs no menu-tree construction in the activation path;
- while a menu is open, the applet uses Plasma Global Menu's `NeedsAttentionStatus` host state;
- the same mouse-ungrab workaround, transient-parent handling, screen-boundary clamping, `_breeze_menu_seamless_edges` property, and top-panel popup offset used by Global Menu are retained;
- left/right keyboard movement uses the same active-index bridge.

`qml/MenuDelegate.qml` preserves Global Menu's press, hover-switching and mnemonic handling, but renders the headings with KDE's `org.kde.qqc2desktopstyle.private` `StyleItem` bridge (`menubaritem`). This delegates painting, font and size hints to the active Qt Widgets application style, and supplies application-palette menu colours rather than using the Plasma `widgets/menubaritem` SVG. The optional distribution icon is overlaid on the native heading with a single leading slot measured using the native menu font. The panel itself remains Plasma-themed. No particular application style, including HumanQt, is required. The desktop-style QML module must be installed at runtime.

The GridLayout retains zero spacing, RTL mirroring, panel-orientation flow, status handling and generic applet activation forwarding.

There is no `PC3.Menu`, Qt Quick `MenuBar`, custom hover timer, or alternate popup state machine in the active implementation.

Qt Widgets treats `&` in `QAction`/`QMenu` text as a mnemonic marker. KDE model labels are display strings, so literal ampersands are escaped when crossing into the native menu layer; labels such as `Input & Output`, `Appearance & Style`, and `Mouse & Touchpad` therefore display unchanged.

### Drag and drop applications

Application entries in Applications and System → Administration, plus installed
Control Center and Help Center shortcuts, support native Qt drag-and-drop. The
drag begins after Qt's configured movement threshold and carries the original
Kicker application URL as `text/uri-list`, with the same copy/link actions
as Plasma Kickoff. The destination (desktop, panel or task manager) controls
what launcher or file operation is created. No installed desktop file is moved.

The popup stays alive during the drag to preserve the Wayland origin surface,
and is dismissed when the drag finishes. Categories, Places, recent documents,
KCMs and session actions are not draggable.

Manual regression checklist (run in a Plasma session):

- Drag Dolphin from Applications to the desktop, an empty panel area, and the
  Icons-only Task Manager; verify that each destination behaves as it does with
  the native Kickoff launcher and that the resulting launcher opens Dolphin.
- Repeat from System → Administration with an installed application.
- Cancel a drag with Escape, or release over an invalid target; the application
  must not launch, and the menu must remain usable when reopened.
- Verify ordinary clicks, nested submenu hover, top-heading switching,
  keyboard navigation, hidden menu icons, and non-draggable menu entries.
- Check both Wayland and X11 where available, and both Folder View and Desktop
  containment layouts. Drop-target support and any confirmation dialogs are
  governed by the Plasma containment, not this applet.

### Editing applications

Right-click the menubar and select **Edit Applications Menu…** to open KDE's native KMenuEdit using the same Kicker process runner as Kickoff. The action respects Plasma's system immutability policy. Saved menu changes use the existing live application-model refresh. KMenuEdit must be installed for editing.

### Appearance configuration

Open the widget's configuration to choose an Applications icon (theme icon name or local image through KDE's icon chooser), set its size independently, and select dropdown icon and font sizes. The default settings preserve the original native style metrics and system font. Dropdown font size is relative to the system menu font. HumanQt supports the optional per-menu icon-size metric directly; other application styles may use Qt's scoped icon-size hint, depending on their rendering implementation. All dropdowns and nested submenus remain native QMenus.

Tall top-level menus use Qt's native popup positioning and scrolling on the panel's individual screen, including when traversing to or away from an oversized menu. Nested submenus continue to use Qt's own popup handling. The applet supplies a per-menu desktop safety inset derived from the panel screen's reserved edges and panel thickness; HumanQt honors this metric to initialize scrolling before Wayland placement, without altering unrelated applications.

## Menu data

- **Applications** — KDE Kicker `RootModel`, excluding entries classified as administrative tools. The existing category hierarchy and launch model are retained.
- **Places** — KDE Kicker `ComputerModel`, backed by `KFilePlacesModel`; model roles distinguish actual places from ComputerModel's non-place entries.
- **Recent Documents** — KDE Kicker `RecentUsageModel`; visible filenames come from the model's `Qt.DisplayRole`.
- **Preferences** — discovered in-process with KDE `KPluginMetaData`, KConfig, `KAuthorized`, runtime-platform/form-factor filtering, and the installed System Settings category metadata. Visible module labels come from KDE metadata display names; raw KCM plugin IDs are never shown as labels.
- **Administration** — a sorted, deduplicated partition of the live Kicker application hierarchy using KService desktop-entry categories. The original [GNOME 2.26 settings.menu](https://github.com/GNOME/gnome-menus/blob/GNOME_MENUS_2_26_0/layout/settings.menu) rule (`System` and `Settings`) is extended with registered `Monitor`, `Filesystem`, `PackageManager`, `HardwareSettings` and `Printing` categories in the appropriate System/Settings context. Entries whose metadata cannot establish an administrative role remain in Applications. No application-name matching or manually maintained application list is used.
- **Help and information** — Help and Support opens KHelpCenter from the installed application model when available, otherwise KDE UserBase in the browser. About KDE uses the standard KDE XmlGui dialog, and About this System opens the installed, authorized `kcm_about-distro` module. These entries are separate from optional session actions.
- **Session actions** — KDE Kicker `SystemModel`. Enabled by default; disable **Show session and power actions in System menu** in the widget's Appearance configuration when using a separate session applet. Preferences, Administration and Control Center are unaffected.

KCMs are launched with KDE Frameworks' `org.kde.kcmutils.KCMLauncher` API.

There is **no Python helper, `qtplugininfo`, distro-specific Qt path probing, or sidecar process**.

## Fedora build requirements

Fedora provides the required Plasma and KDE development packages directly:

```bash
sudo dnf install cmake ninja-build gcc-c++ extra-cmake-modules \
    libplasma-devel kf6-kconfig-devel kf6-kcoreaddons-devel kf6-kservice-devel kf6-kxmlgui-devel
```

`libplasma-devel` pulls the required Qt 6 base/declarative development dependencies.

## Build

```bash
bash build.sh
```

The build directory is `./build`.

## Install / update

This is a compiled Plasma applet, so install it through CMake rather than `kpackagetool6` or a `.plasmoid` ZIP:

```bash
sudo cmake --install build
```

### Important when upgrading from versions 0.8.x and earlier

Older versions were installed as a user KPackage under the same plugin ID. A user-local copy shadows the compiled system applet, so remove the old package directory after installing 0.9.x:

```bash
rm -rf ~/.local/share/plasma/plasmoids/org.local.plasma.gnome2menubar
```

Then restart Plasma Shell:

```bash
plasmashell --replace &
```

Existing panel configuration uses the same plugin ID (`org.local.plasma.gnome2menubar`), so Plasma can load the native implementation for the existing widget instance once the old user-local package is gone.

## Target layout

```text
Applications
├── Accessories
├── Graphics
├── Internet
├── Office
└── ...

Places
├── KDE places/bookmarks
├── devices/network locations
└── Recent Documents

System
├── Preferences
│   ├── Appearance & Style
│   ├── Workspace
│   ├── Personalization
│   ├── Apps & Windows
│   ├── Security & Privacy
│   ├── Network
│   ├── Input & Output
│   └── System
├── Administration
├──────────────
└── Plasma session/power actions
```

## License

GPL-2.0-or-later.
