/*
 * SPDX-FileCopyrightText: 2016 Kai Uwe Broulik <kde@privat.broulik.de>
 * SPDX-FileCopyrightText: 2026 Neil Ruffell
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Popup switching/event handling is adapted from Plasma Global Menu.
 */

#include "gnome2menubarapplet.h"

#include <KAuthorized>
#include <KConfigGroup>
#include <KDesktopFile>
#include <KHelpMenu>
#include <KPluginMetaData>
#include <KRuntimePlatform>
#include <KService>
#include <Plasma/Plasma>

#include <QAbstractItemModel>
#include <QAction>
#include <QApplication>
#include <QCoreApplication>
#include <QDir>
#include <QDrag>
#include <QEnterEvent>
#include <QEvent>
#include <QFileInfo>
#include <QFont>
#include <QGuiApplication>
#include <QIcon>
#include <QKeyEvent>
#include <QMenu>
#include <QMimeData>
#include <QMouseEvent>
#include <QQuickItem>
#include <QQuickWindow>
#include <QResizeEvent>
#include <QScreen>
#include <QStandardPaths>
#include <QStyle>
#include <QTimer>
#include <QUrl>
#include <QWidget>
#include <QWindow>

#include <algorithm>
#include <functional>
#include <utility>

namespace
{
struct PreferenceCategory {
    QString id;
    QString name;
    QString icon;
    QString parent;
    int weight = 100;
};

struct PreferenceModule {
    QString id;
    QString name;
    QString icon;
    QString parent;
    int weight = 100;
};

Qt::Edges edgeFromLocation(Plasma::Types::Location location)
{
    switch (location) {
    case Plasma::Types::TopEdge:
        return Qt::TopEdge;
    case Plasma::Types::BottomEdge:
        return Qt::BottomEdge;
    case Plasma::Types::LeftEdge:
        return Qt::LeftEdge;
    case Plasma::Types::RightEdge:
        return Qt::RightEdge;
    case Plasma::Types::Floating:
    case Plasma::Types::Desktop:
    case Plasma::Types::FullScreen:
        break;
    }
    return {};
}

QVariantMap moduleMap(const PreferenceModule &module)
{
    return {
        {QStringLiteral("type"), QStringLiteral("item")},
        {QStringLiteral("kind"), QStringLiteral("kcm")},
        {QStringLiteral("id"), module.id},
        {QStringLiteral("name"), module.name},
        {QStringLiteral("icon"), module.icon},
        {QStringLiteral("weight"), module.weight},
    };
}

bool preferenceLess(const QVariant &left, const QVariant &right)
{
    const QVariantMap a = left.toMap();
    const QVariantMap b = right.toMap();
    const int aw = a.value(QStringLiteral("weight"), 100).toInt();
    const int bw = b.value(QStringLiteral("weight"), 100).toInt();
    if (aw != bw) {
        return aw < bw;
    }
    return a.value(QStringLiteral("name")).toString().localeAwareCompare(b.value(QStringLiteral("name")).toString()) < 0;
}
} // namespace

Gnome2MenuBarApplet::Gnome2MenuBarApplet(QObject *parent, const KPluginMetaData &data, const QVariantList &args)
    : Plasma::Applet(parent, data, args)
{
    // DBusMenuImporter creates a parentless root QMenu. Each top-level menu is
    // a child QMenu, while the QAction that points at it is owned by the root.
    // Do the same here instead of QMenu::addMenu(), whose default menuAction is
    // owned by the child menu and therefore has a different QObject graph.
    m_menuRoot = new QMenu;
    for (MenuState &state : m_menus) {
        state.root = new QMenu(m_menuRoot);
        auto *menuAction = new QAction(m_menuRoot);
        menuAction->setMenu(state.root);
        m_menuRoot->addAction(menuAction);
        state.handles.insert(0, state.root);
    }
}

Gnome2MenuBarApplet::~Gnome2MenuBarApplet()
{
    if (auto *app = QCoreApplication::instance()) {
        app->removeEventFilter(this);
    }
    // Match Global Menu's hide lifecycle: reconnect the visible menuAction to
    // its source without mutating the action list during popup teardown.
    if (m_currentMenu && m_sourceMenu) {
        QAction *menuAction = m_currentMenu->menuAction();
        menuAction->setMenu(m_sourceMenu);
    }

    delete m_menuRoot;
    m_menuRoot = nullptr;
    m_currentMenu = nullptr;
    m_sourceMenu = nullptr;

    for (MenuState &state : m_menus) {
        state.root = nullptr;
        state.handles.clear();
    }
}

bool Gnome2MenuBarApplet::validTopIndex(int index)
{
    return index >= 0 && index < 3;
}

int Gnome2MenuBarApplet::currentIndex() const
{
    return m_currentIndex;
}

void Gnome2MenuBarApplet::setCurrentIndex(int index)
{
    if (m_currentIndex == index) {
        return;
    }
    m_currentIndex = index;
    Q_EMIT currentIndexChanged();
}

QQuickItem *Gnome2MenuBarApplet::buttonGrid() const
{
    return m_buttonGrid;
}

void Gnome2MenuBarApplet::setButtonGrid(QQuickItem *buttonGrid)
{
    if (m_buttonGrid == buttonGrid) {
        return;
    }
    m_buttonGrid = buttonGrid;
    Q_EMIT buttonGridChanged();
}

bool Gnome2MenuBarApplet::showIcons() const
{
    return m_showIcons;
}

void Gnome2MenuBarApplet::setShowIcons(bool showIcons)
{
    if (m_showIcons == showIcons) {
        return;
    }
    m_showIcons = showIcons;
    Q_EMIT showIconsChanged();
}

void Gnome2MenuBarApplet::applyMenuAppearance(QMenu *menu)
{
    if (!menu) {
        return;
    }

    // Native style implementations (including HumanQt) can honor this
    // per-menu metric directly. A zero value restores their normal size.
    const bool iconSizeChanged = menu->property("menuIconSize").toInt() != m_menuIconSize;
    const bool desktopFrameChanged = menu->property("menuDesktopFrameWidth").toInt() != m_menuDesktopFrameWidth;
    menu->setProperty("menuIconSize", m_menuIconSize);
    menu->setProperty("menuDesktopFrameWidth", m_menuDesktopFrameWidth);

    if (m_menuFontPercent == 100) {
        menu->setFont(QFont());
    } else {
        QFont font = QApplication::font("QMenu");
        const qreal factor = m_menuFontPercent / 100.0;
        if (font.pointSizeF() > 0) {
            font.setPointSizeF(font.pointSizeF() * factor);
        } else if (font.pixelSize() > 0) {
            font.setPixelSize(qMax(1, qRound(font.pixelSize() * factor)));
        }
        menu->setFont(font);
    }

    if (iconSizeChanged || desktopFrameChanged) {
        // QMenu caches item geometry; notify it that the style metrics changed.
        QEvent change(QEvent::StyleChange);
        QCoreApplication::sendEvent(menu, &change);
    }
}

void Gnome2MenuBarApplet::setMenuAppearance(int iconSize, int fontPercent)
{
    iconSize = iconSize >= 8 && iconSize <= 64 ? iconSize : 0;
    fontPercent = qBound(100, fontPercent, 200);
    if (m_menuIconSize == iconSize && m_menuFontPercent == fontPercent) {
        return;
    }

    // Do not reconfigure a visible popup midway through a native menu grab.
    if (m_currentMenu && m_currentMenu->isVisible()) {
        m_currentMenu->hide();
    }

    m_menuIconSize = iconSize;
    m_menuFontPercent = fontPercent;
    m_menuRoot->setStyleSheet(QString());
    applyMenuAppearance(m_menuRoot);
    const auto menus = m_menuRoot->findChildren<QMenu *>();
    for (QMenu *menu : menus) {
        applyMenuAppearance(menu);
    }

    // For styles without the optional native metric, use Qt's standard
    // icon-size style hint, scoped to our menu tree. Do not specify any
    // colors, backgrounds, borders, padding, or menu-item painting rules.
    if (iconSize > 0 && m_menuRoot->style()->pixelMetric(QStyle::PM_SmallIconSize, nullptr, m_menuRoot) != iconSize) {
        m_menuRoot->setStyleSheet(QStringLiteral("QMenu { icon-size: %1px; }").arg(iconSize));
    }
}

QMenu *Gnome2MenuBarApplet::sourceMenu(int index) const
{
    if (!validTopIndex(index)) {
        return nullptr;
    }
    return m_menus.at(static_cast<std::size_t>(index)).root;
}

QMenu *Gnome2MenuBarApplet::menuForHandle(int topIndex, int handle) const
{
    if (!validTopIndex(topIndex)) {
        return nullptr;
    }
    return m_menus.at(static_cast<std::size_t>(topIndex)).handles.value(handle);
}

QIcon Gnome2MenuBarApplet::iconFromVariant(const QVariant &value) const
{
    if (!m_showIcons || !value.isValid() || value.isNull()) {
        return {};
    }

    if (value.canConvert<QIcon>()) {
        const QIcon icon = qvariant_cast<QIcon>(value);
        if (!icon.isNull()) {
            return icon;
        }
    }

    const QString iconName = value.toString();
    if (!iconName.isEmpty()) {
        return QIcon::fromTheme(iconName);
    }

    return {};
}

QVariantMap Gnome2MenuBarApplet::applicationMetadata(QObject *model, int row) const
{
    const auto *source = qobject_cast<QAbstractItemModel *>(model);
    if (!source) {
        return {};
    }
    const QModelIndex index = source->index(row, 0);
    if (!index.isValid()) {
        return {};
    }

    // Resolve the actual Kicker entry, never its translated display name.
    // Named model roles avoid depending on private Kicker enum offsets.
    const auto roles = source->roleNames();
    const int idRole = roles.key(QByteArrayLiteral("favoriteId"), -1);
    const int urlRole = roles.key(QByteArrayLiteral("url"), -1);
    const QString id = idRole >= 0 ? source->data(index, idRole).toString() : QString();
    KService::Ptr service;
    if (!id.isEmpty()) {
        service = KService::serviceByStorageId(id);
    }
    if (!service && urlRole >= 0) {
        const QUrl url = source->data(index, urlRole).toUrl();
        if (url.isLocalFile()) {
            service = KService::serviceByDesktopPath(url.toLocalFile());
        }
    }
    if (!service || !service->isApplication()) {
        return {};
    }

    const QStringList categories = service->categories();
    const bool system = categories.contains(QStringLiteral("System"));
    const bool settings = categories.contains(QStringLiteral("Settings"));

    // GNOME 2.26 settings.menu selected System AND Settings.
    // Extend it with current registered categories for administrative
    // utilities, including monitor/log tools and filesystem management.
    // Generic System, Security, FileManager, TerminalEmulator and
    // Documentation alone do not identify an administrative application.
    const bool management = categories.contains(QStringLiteral("PackageManager"))
        || categories.contains(QStringLiteral("HardwareSettings"))
        || categories.contains(QStringLiteral("Printing"));
    const bool diagnostics = categories.contains(QStringLiteral("Monitor"))
        || categories.contains(QStringLiteral("Filesystem"));
    const bool administration = (system && (settings || management || diagnostics))
        || (settings && management);

    return {
        {QStringLiteral("id"), service->storageId()},
        {QStringLiteral("administration"), administration},
    };
}

void Gnome2MenuBarApplet::clearMenu(int topIndex)
{
    if (!validTopIndex(topIndex)) {
        return;
    }

    // Source actions are temporarily moved into m_currentMenu while that top
    // menu is visible, exactly like Plasma's Global Menu applet. Do not mutate
    // the currently displayed source menu underneath the popup.
    if (m_currentIndex == topIndex && m_currentMenu && m_currentMenu->isVisible()) {
        return;
    }

    MenuState &state = m_menus.at(static_cast<std::size_t>(topIndex));
    if (!state.root) {
        return;
    }

    // Global Menu deliberately leaves the last source's actions in the shared
    // visible QMenu after aboutToHide. If our dynamic source became dirty while
    // it was active, restore those actions only now, after the popup event has
    // fully completed, before rebuilding that inactive source menu.
    if (m_sourceMenu == state.root && m_currentMenu && !m_currentMenu->isVisible()) {
        restoreCurrentMenuActions();
    }

    state.root->clear();
    state.handles.clear();
    state.handles.insert(0, state.root);
    state.nextHandle = 1;
}

int Gnome2MenuBarApplet::addSubmenu(int topIndex, int parentHandle, const QString &text, const QVariant &icon)
{
    QMenu *parentMenu = menuForHandle(topIndex, parentHandle);
    if (!parentMenu) {
        return -1;
    }

    MenuState &state = m_menus.at(static_cast<std::size_t>(topIndex));
    const int handle = state.nextHandle++;

    // Match DBusMenuImporterPrivate::createAction(): the action is owned by the
    // parent menu, the submenu is also parented to that menu, and QAction::setMenu
    // makes that parent-owned action the submenu's override menuAction.
    auto *submenu = new QMenu(parentMenu);
    applyMenuAppearance(submenu);
    auto *submenuAction = new QAction(parentMenu);
    submenuAction->setText(text);
    const QIcon menuIcon = iconFromVariant(icon);
    if (!menuIcon.isNull()) {
        submenuAction->setIcon(menuIcon);
    }
    submenuAction->setMenu(submenu);
    parentMenu->addAction(submenuAction);

    state.handles.insert(handle, submenu);
    return handle;
}

void Gnome2MenuBarApplet::addAction(int topIndex,
                                    int parentHandle,
                                    const QString &text,
                                    const QVariant &icon,
                                    const QString &actionId,
                                    bool enabled)
{
    QMenu *parentMenu = menuForHandle(topIndex, parentHandle);
    if (!parentMenu) {
        return;
    }

    QAction *action = nullptr;
    const QIcon actionIcon = iconFromVariant(icon);
    if (actionIcon.isNull()) {
        action = parentMenu->addAction(text);
    } else {
        action = parentMenu->addAction(actionIcon, text);
    }

    action->setEnabled(enabled);
    action->setData(actionId);

    if (!actionId.isEmpty()) {
        connect(action, &QAction::triggered, this, [this, actionId]() {
            Q_EMIT actionTriggered(actionId);
        });
    }
}

void Gnome2MenuBarApplet::addModelAction(int topIndex,
                                         int parentHandle,
                                         const QString &text,
                                         const QVariant &icon,
                                         QObject *model,
                                         int row,
                                         bool enabled,
                                         bool draggableApplication)
{
    QMenu *parentMenu = menuForHandle(topIndex, parentHandle);
    if (!parentMenu || !model) {
        return;
    }

    QAction *action = nullptr;
    const QIcon actionIcon = iconFromVariant(icon);
    if (actionIcon.isNull()) {
        action = parentMenu->addAction(text);
    } else {
        action = parentMenu->addAction(actionIcon, text);
    }

    action->setEnabled(enabled);

    // Use Kicker's application URL verbatim, just as Kickoff does. Only
    // application-tree leaves (including the installed System shortcuts)
    // opt in; Places, documents, KCMs and session actions do not.
    if (draggableApplication) {
        if (const auto *source = qobject_cast<QAbstractItemModel *>(model)) {
            const QModelIndex index = source->index(row, 0);
            const int urlRole = source->roleNames().key(QByteArrayLiteral("url"), -1);
            if (index.isValid() && urlRole >= 0) {
                const QUrl url = source->data(index, urlRole).toUrl();
                if (url.isLocalFile() && !url.toLocalFile().isEmpty()) {
                    action->setProperty("_gnome2DragUrl", url);
                    // Preserve the drag icon even when menu icons are hidden.
                    const QVariant decoration = source->data(index, Qt::DecorationRole);
                    QIcon dragIcon = qvariant_cast<QIcon>(decoration);
                    if (dragIcon.isNull()) {
                        dragIcon = QIcon::fromTheme(decoration.toString());
                    }
                    action->setProperty("_gnome2DragIcon", dragIcon);
                }
            }
        }
    }

    const QPointer<QObject> modelGuard(model);
    connect(action, &QAction::triggered, this, [modelGuard, row]() {
        if (!modelGuard) {
            return;
        }

        bool triggered = false;
        QMetaObject::invokeMethod(modelGuard.data(),
                                  "trigger",
                                  Qt::DirectConnection,
                                  Q_RETURN_ARG(bool, triggered),
                                  Q_ARG(int, row),
                                  Q_ARG(QString, QString()),
                                  Q_ARG(QVariant, QVariant()));
    });
}

void Gnome2MenuBarApplet::addSeparator(int topIndex, int parentHandle)
{
    QMenu *parentMenu = menuForHandle(topIndex, parentHandle);
    if (parentMenu && !parentMenu->isEmpty()) {
        parentMenu->addSeparator();
    }
}

void Gnome2MenuBarApplet::restoreCurrentMenuActions()
{
    if (!m_currentMenu || !m_sourceMenu) {
        return;
    }

    // This is the exact action hand-off Global Menu performs when switching
    // from one top-level source menu to another. It is intentionally *not*
    // called synchronously from aboutToHide.
    QAction *menuAction = m_currentMenu->menuAction();
    const QList<QAction *> actions = m_currentMenu->actions();
    for (QAction *action : actions) {
        m_currentMenu->removeAction(action);
        m_sourceMenu->addAction(action);
    }
    menuAction->setMenu(m_sourceMenu);
}

void Gnome2MenuBarApplet::onMenuAboutToHide()
{

    m_dragAction.clear();
    m_currentMenuWasConstrained = false;

    // Watch application-level pointer events only while our popup is open.
    if (auto *app = QCoreApplication::instance()) {
        app->removeEventFilter(this);
    }
    // Match Plasma 6.6.5 Global Menu literally: do not remove/reinsert actions
    // from the QMenu while Qt is processing the outside click that hides it.
    // Only restore the menuAction relationship and clear the active index.
    if (m_currentMenu && m_sourceMenu) {
        QAction *menuAction = m_currentMenu->menuAction();
        menuAction->setMenu(m_sourceMenu);
    }
    setCurrentIndex(-1);
}

void Gnome2MenuBarApplet::trigger(QQuickItem *ctx, int idx)
{
    if (m_dragInProgress || m_currentIndex == idx) {
        return;
    }

    if (!ctx || !ctx->window() || !ctx->window()->screen()) {
        return;
    }

    QMenu *actionMenu = sourceMenu(idx);
    if (!actionMenu) {
        return;
    }


    // KDE's platform theme allows Qt menus to use the full screen, but
    // the compositor can constrain them to the work area. Reserve a
    // symmetric safety inset so native QMenu scrolling is initialized
    // before a tall submenu is placed. Qt exposes one desktop-frame
    // metric for both axes, so use the largest reserved edge.
    const QScreen *panelScreen = ctx->window()->screen();
    const QRect screenGeometry = panelScreen->geometry();
    const QRect workArea = panelScreen->availableGeometry();
    const bool horizontalPanel = location() == Plasma::Types::TopEdge
        || location() == Plasma::Types::BottomEdge;
    const bool verticalPanel = location() == Plasma::Types::LeftEdge
        || location() == Plasma::Types::RightEdge;
    const int panelThickness = horizontalPanel ? ctx->window()->height()
        : verticalPanel ? ctx->window()->width() : 0;
    const int reservedEdge = std::max({0, workArea.left() - screenGeometry.left(),
        workArea.top() - screenGeometry.top(), screenGeometry.right() - workArea.right(),
        screenGeometry.bottom() - workArea.bottom(), panelThickness});
    const int inset = qBound(0, reservedEdge + 1,
        qMax(0, (qMin(screenGeometry.width(), screenGeometry.height()) - 1) / 4));

    if (m_menuDesktopFrameWidth != inset) {
        m_menuDesktopFrameWidth = inset;
        applyMenuAppearance(m_menuRoot);
        for (QMenu *menu : m_menuRoot->findChildren<QMenu *>()) {
            if (!menu->isVisible()) {
                applyMenuAppearance(menu);
            }
        }
    }

    // Same mouse-ungrab workaround used by Plasma Global Menu.
    auto ungrabMouseHack = [ctx]() {
        if (ctx && ctx->window() && ctx->window()->mouseGrabberItem()) {
            ctx->window()->mouseGrabberItem()->ungrabMouse();
        }
    };

    // Keep the persistent native popup, as in Global Menu.
    if (!m_currentMenu) {
        m_currentMenu = new QMenu(qobject_cast<QWidget *>(actionMenu->parent()));
        applyMenuAppearance(m_currentMenu);
        connect(m_currentMenu, &QMenu::aboutToHide, this, &Gnome2MenuBarApplet::onMenuAboutToHide, Qt::UniqueConnection);
    }

    // QMenu::actionEvent() immediately calls resize(sizeHint()) for every
    // added/removed action while visible. Emptying the popup can produce a
    // zero dimension, causing QWidget to hide its native window even though
    // the QWidget itself remains logically visible. On Wayland this loses
    // the popup's grab/focus and Qt subsequently closes it when another
    // application was active. Keep its geometry stable during the transfer.
    const bool switchingVisibleMenu = m_currentMenu->isVisible();
    // The visible QMenu caches action widths using its minimumWidth().
    // Measure the incoming, populated source menu before fixing the old
    // popup's size, so that width cannot leak into the replacement's hint.
    const QSize incomingSize = switchingVisibleMenu ? actionMenu->sizeHint() : QSize();
    const QSize previousMinimum = m_currentMenu->minimumSize();
    const QSize previousMaximum = m_currentMenu->maximumSize();
    if (switchingVisibleMenu) {
        m_currentMenu->setFixedSize(m_currentMenu->size().expandedTo(QSize(1, 1)));
    }
    if (m_sourceMenu != actionMenu) {
        restoreCurrentMenuActions();
    }

    m_sourceMenu = actionMenu;
    QAction *menuAction = m_sourceMenu->menuAction();
    const QList<QAction *> sourceActions = m_sourceMenu->actions();
    for (QAction *action : sourceActions) {
        m_sourceMenu->removeAction(action);
        m_currentMenu->addAction(action);
    }
    menuAction->setMenu(m_currentMenu);

    if (switchingVisibleMenu) {
        // Restore both original constraints only after the replacement
        // actions are present. The final geometry uses the incoming menu's
        // unconstrained size hint, not the width cached during the transfer.
        m_currentMenu->setMaximumSize(previousMaximum);
        m_currentMenu->setMinimumSize(previousMinimum);
    }

    QTimer::singleShot(0, ctx, ungrabMouseHack);

    // A popup belongs to one output, not the bounding rectangle of all
    // monitors. The latter may include space outside the actual screen.
    const QRect geo = workArea;
    QPoint pos = ctx->window()->mapToGlobal(ctx->mapToScene(QPointF()).toPoint());

    const Qt::Edges edges = edgeFromLocation(location());
    m_currentMenu->setProperty("_breeze_menu_seamless_edges", QVariant::fromValue(edges));

    // Plasma Global Menu 6.6.5 only applies the explicit panel-edge offset for
    // TopEdge. Keep this exact rather than maintaining a second positioning
    // policy in this applet.
    if (location() == Plasma::Types::TopEdge) {
        pos.setY(pos.y() + ctx->height());
    }

    const QSize naturalSize = switchingVisibleMenu ? incomingSize : m_currentMenu->sizeHint();

    // PM_MenuDesktopFrameWidth is symmetric: reserving vertical panel space
    // also pushes a left-aligned popup away from the screen's left edge.
    // Ordinary top-level dropdowns do not need that safety inset. Keep it
    // for oversized dropdowns and leave the nested submenu protection intact.
    const QRect safeArea = workArea.intersected(screenGeometry.adjusted(
        inset, inset, -inset, -inset));
    const int popupInset = naturalSize.height() > safeArea.height() ? inset : 0;
    if (m_currentMenu->property("menuDesktopFrameWidth").toInt() != popupInset) {
        m_currentMenu->setProperty("menuDesktopFrameWidth", popupInset);
        // Invalidate QMenu's cached action rectangles without invoking the
        // automatic resize from a StyleChange during a live popup grab.
        QResizeEvent layoutRefresh(m_currentMenu->size(), m_currentMenu->size());
        QCoreApplication::sendEvent(m_currentMenu, &layoutRefresh);
    }
    const int desktopFrame = qMax(0, m_currentMenu->style()->pixelMetric(
        QStyle::PM_MenuDesktopFrameWidth, nullptr, m_currentMenu));
    // The style's desktop frame already reserves panel space against the
    // full screen. Do not subtract the same space again from the work area.
    const QRect bounds = geo.intersected(screenGeometry.adjusted(
        desktopFrame, desktopFrame, -desktopFrame, -desktopFrame));
    const bool oversized = naturalSize.height() > bounds.height()
        || naturalSize.width() > bounds.width();
    const bool nativePlacement = oversized || m_currentMenuWasConstrained;
    const QPoint anchor(qBound(bounds.left(), pos.x(), qMax(bounds.left(), bounds.right())),
                        qBound(bounds.top(), pos.y(), qMax(bounds.top(), bounds.bottom())));

    if (m_currentMenu->isVisible() && !nativePlacement) {
        // Keep the validated single geometry update for ordinary traversal.
        const QSize targetSize = incomingSize.expandedTo(m_currentMenu->minimumSize())
            .boundedTo(m_currentMenu->maximumSize()).expandedTo(QSize(1, 1));
        pos = QPoint(qBound(bounds.left(), pos.x(), qMax(bounds.left(), bounds.right() - targetSize.width() + 1)),
                     qBound(bounds.top(), pos.y(), qMax(bounds.top(), bounds.bottom() - targetSize.height() + 1)));
        m_currentMenu->setGeometry(QRect(pos, targetSize));
        m_currentMenuWasConstrained = false;
    } else {
        if (m_currentMenu->isVisible()) {
            // QMenu caches action rectangles using minimumWidth() during
            // the fixed-geometry transfer. Its resize handler recalculates
            // these now-unconstrained rectangles without moving the window.
            QResizeEvent layoutRefresh(m_currentMenu->size(), m_currentMenu->size());
            QCoreApplication::sendEvent(m_currentMenu, &layoutRefresh);
        } else {
            QCoreApplication::instance()->installEventFilter(this);
            m_currentMenu->winId();
            m_currentMenu->windowHandle()->setTransientParent(ctx->window());
        }

        // QMenu::popup() sets the native scroll flags, resets the previous
        // scroll offset and fits the contents to the screen. Merely clipping
        // or resizing an oversized visible QMenu would not initialize its
        // scrollers. The existing QWidget is reused, without calling hide().
        m_currentMenu->popup(anchor);
        m_currentMenuWasConstrained = oversized
            || m_currentMenu->height() < naturalSize.height();
    }

    setCurrentIndex(idx);
}

void Gnome2MenuBarApplet::startApplicationDrag(QAction *action)
{
    const QUrl url = action->property("_gnome2DragUrl").toUrl();
    if (!url.isLocalFile() || url.toLocalFile().isEmpty()) {
        return;
    }

    QIcon icon = qvariant_cast<QIcon>(action->property("_gnome2DragIcon"));
    if (icon.isNull()) {
        icon = QIcon::fromTheme(QStringLiteral("application-x-executable"));
    }

    // The applet, not a transient QAction or submenu, owns the drag. Copy
    // all entry data before entering Qt's nested drag event loop.
    m_dragAction.clear();
    m_dragInProgress = true;
    const QPointer<Gnome2MenuBarApplet> guard(this);
    auto *drag = new QDrag(this);
    auto *mimeData = new QMimeData;
    mimeData->setUrls({url});
    drag->setMimeData(mimeData);
    drag->setPixmap(icon.pixmap(32, 32));

    // Match Kickoff's copy/link actions; never move an installed launcher.
    // Keep the native popup alive until exec returns: on Wayland its
    // surface may be the origin of the active pointer grab.
    drag->exec(Qt::CopyAction | Qt::LinkAction, Qt::CopyAction);

    if (!guard) {
        return;
    }

    if (m_currentMenu && m_currentMenu->isVisible()) {
        m_currentMenu->hide();
    }
    m_dragInProgress = false;
}

bool Gnome2MenuBarApplet::eventFilter(QObject *watched, QEvent *event)
{
    if (!validTopIndex(m_currentIndex) || !m_currentMenu || !m_currentMenu->isVisible()) {
        return false;
    }

    auto *menu = qobject_cast<QMenu *>(watched);
    bool ownedMenu = false;
    for (QObject *owner = menu; owner; owner = owner->parent()) {
        if (owner == m_menuRoot.data()) {
            ownedMenu = true;
            break;
        }
    }
    const bool panelWindow = m_buttonGrid && watched == m_buttonGrid->window();

    // Observe normal presses without consuming them, so QMenu retains
    // native click/keyboard handling until an actual drag is recognized.
    if (ownedMenu || panelWindow) {
        const auto type = event->type();
        if (type == QEvent::MouseButtonPress || type == QEvent::MouseButtonRelease || type == QEvent::MouseMove) {
            auto *mouse = static_cast<QMouseEvent *>(event);
            if (m_dragInProgress) {
                // Do not let a release delivered during a drag launch an app
                // or switch the top-level menu underneath the drag source.
                return ownedMenu;
            }

            if (type == QEvent::MouseButtonPress) {
                m_dragAction.clear();
                if (ownedMenu && menu->isVisible() && mouse->button() == Qt::LeftButton) {
                    QAction *action = menu->actionAt(mouse->position().toPoint());
                    if (action && action->isEnabled() && !action->isSeparator() && !action->menu()
                        && action->property("_gnome2DragUrl").toUrl().isLocalFile()) {
                        m_dragAction = action;
                        m_dragStartPosition = mouse->globalPosition().toPoint();
                    }
                }
            } else if (type == QEvent::MouseButtonRelease) {
                m_dragAction.clear();
            } else if (m_dragAction) {
                if (!(mouse->buttons() & Qt::LeftButton)) {
                    m_dragAction.clear();
                } else if ((mouse->globalPosition().toPoint() - m_dragStartPosition).manhattanLength()
                           >= QApplication::startDragDistance()) {
                    startApplicationDrag(m_dragAction.data());
                    return true;
                } else {
                    // Do not switch headings while a possible drag is held.
                    return false;
                }
            }
        }
    }

    // Keep the root popup's native keyboard-navigation bridge. Submenus
    // retain QMenu's own keyboard navigation.
    if (event->type() == QEvent::KeyPress && menu == m_currentMenu.data()) {
        auto *e = static_cast<QKeyEvent *>(event);
        if (e->key() == Qt::Key_Left) {
            Q_EMIT requestActivateIndex(m_currentIndex - 1);
            return true;
        }
        if (e->key() == Qt::Key_Right) {
            if (menu->activeAction() && menu->activeAction()->menu()) {
                return false;
            }
            Q_EMIT requestActivateIndex(m_currentIndex + 1);
            return true;
        }
        return false;
    }

    if (!m_buttonGrid || !m_buttonGrid->window()) {
        return false;
    }

    const bool mouseMove = event->type() == QEvent::MouseMove;
    const bool panelEnter = event->type() == QEvent::Enter && watched == m_buttonGrid->window();
    if (!mouseMove && !panelEnter) {
        return false;
    }

    // Native popups may route pointer events through the current QMenu,
    // one of its child submenus, or the parent panel window. Use the
    // window's local position when it is the receiver (especially Wayland).
    QPointF panelPos;
    if (watched == m_buttonGrid->window()) {
        panelPos = panelEnter
            ? static_cast<QEnterEvent *>(event)->position()
            : static_cast<QMouseEvent *>(event)->position();
    } else {
        if (!menu) {
            return false;
        }

        if (!ownedMenu) {
            return false;
        }

        panelPos = m_buttonGrid->window()->mapFromGlobal(
            static_cast<QMouseEvent *>(event)->globalPosition());
    }

    // Search actual headings, not arbitrary childAt() results. This is
    // independent of the style's background/content items and supports RTL
    // and vertical panels using each heading's actual scene geometry.
    for (QQuickItem *item : m_buttonGrid->childItems()) {
        bool ok = false;
        const int buttonIndex = item->property("buttonIndex").toInt(&ok);
        if (!ok || !validTopIndex(buttonIndex) || !item->isVisible() || !item->isEnabled()) {
            continue;
        }
        if (!item->contains(item->mapFromScene(panelPos))) {
            continue;
        }
        if (buttonIndex == m_currentIndex) {
            return false;
        }


        // Use the same trigger as clicking a heading. Consume a successful
        // switch so the old popup does not process the same mouse event
        // against the replacement action list.
        trigger(item, buttonIndex);
        return m_currentIndex == buttonIndex;
    }

    return false;
}

bool Gnome2MenuBarApplet::hasAboutSystem() const
{
    if (!KAuthorized::authorizeControlModule(QStringLiteral("kcm_about-distro"))) {
        return false;
    }
    const auto filter = [](const KPluginMetaData &metadata) {
        return metadata.isValid() && !metadata.isHidden()
            && metadata.pluginId() == QLatin1String("kcm_about-distro");
    };
    return !KPluginMetaData::findPlugins(QStringLiteral("plasma/kcms"), filter).isEmpty()
        || !KPluginMetaData::findPlugins(QStringLiteral("plasma/kcms/systemsettings"), filter).isEmpty()
        || !KPluginMetaData::findPlugins(QStringLiteral("plasma/kcms/kinfocenter"), filter).isEmpty();
}

bool Gnome2MenuBarApplet::canShowAboutKde() const
{
    return KAuthorized::authorizeAction(QStringLiteral("help_about_kde"));
}

void Gnome2MenuBarApplet::showAboutKde()
{
    if (!canShowAboutKde()) return;
    if (!m_helpMenu) {
        m_helpMenu = new KHelpMenu;
        m_helpMenu->setParent(this);
    }
    m_helpMenu->aboutKDE();
}

QVariantList Gnome2MenuBarApplet::preferenceTree() const
{
    QHash<QString, PreferenceCategory> categories;

    const QStringList categoryDirs = QStandardPaths::locateAll(QStandardPaths::GenericDataLocation,
                                                                QStringLiteral("systemsettings/categories"),
                                                                QStandardPaths::LocateDirectory);
    for (const QString &directoryPath : categoryDirs) {
        const QDir directory(directoryPath);
        const QFileInfoList files = directory.entryInfoList({QStringLiteral("*.desktop")}, QDir::Files, QDir::Name);
        for (const QFileInfo &fileInfo : files) {
            KDesktopFile desktopFile(fileInfo.absoluteFilePath());
            const KConfigGroup group = desktopFile.desktopGroup();

            const QString id = group.readEntry(QStringLiteral("X-KDE-System-Settings-Category"));
            if (id.isEmpty() || categories.contains(id)) {
                continue;
            }

            QString parent = group.readEntry(QStringLiteral("X-KDE-System-Settings-Parent-Category-V2"));
            if (parent.isEmpty()) {
                parent = group.readEntry(QStringLiteral("X-KDE-System-Settings-Parent-Category"));
            }

            PreferenceCategory category;
            category.id = id;
            category.name = desktopFile.readName();
            if (category.name.isEmpty()) {
                category.name = id;
            }
            category.icon = desktopFile.readIcon();
            category.parent = parent;
            category.weight = group.readEntry(QStringLiteral("X-KDE-Weight"), 100);
            categories.insert(id, category);
        }
    }

    QHash<QString, PreferenceModule> modules;

    // Match System Settings' findKCMsMetaData(SystemSettings) discovery rules:
    // use KPluginMetaData namespaces, respect Qt platform/form-factor metadata,
    // and honor KAuthorized control-module policy. KPluginMetaData resolves Qt
    // library paths itself, so this is distro-independent.
    const auto systemSettingsFilter = [](const KPluginMetaData &metaData) {
        const QStringList supportedPlatforms = metaData.value(
            QStringLiteral("X-KDE-OnlyShowOnQtPlatforms"), QStringList());
        if (!supportedPlatforms.isEmpty()) {
            const QString platformName = qGuiApp->platformName();
            const bool platformMatches = std::any_of(
                supportedPlatforms.cbegin(),
                supportedPlatforms.cend(),
                [&platformName](const QString &platform) {
                    return platformName.startsWith(platform);
                });
            if (!platformMatches) {
                return false;
            }
        }

        QStringList runtimePlatforms = KRuntimePlatform::runtimePlatform();
        if (runtimePlatforms.isEmpty()) {
            runtimePlatforms.append(QStringLiteral("desktop"));
        }

        const QStringList formFactors = metaData.formFactors();
        if (formFactors.isEmpty() || formFactors.contains(QStringLiteral("all"))) {
            return true;
        }

        return std::any_of(
            formFactors.cbegin(),
            formFactors.cend(),
            [&runtimePlatforms](const QString &formFactor) {
                return runtimePlatforms.contains(formFactor);
            });
    };

    QList<KPluginMetaData> pluginList = KPluginMetaData::findPlugins(
        QStringLiteral("plasma/kcms"), systemSettingsFilter);
    pluginList += KPluginMetaData::findPlugins(
        QStringLiteral("plasma/kcms/systemsettings"), systemSettingsFilter);
    pluginList += KPluginMetaData::findPlugins(
        QStringLiteral("plasma/kcms/systemsettings_qwidgets"), systemSettingsFilter);

    for (const KPluginMetaData &metaData : std::as_const(pluginList)) {
        if (!metaData.isValid()
            || metaData.isHidden()
            || !KAuthorized::authorizeControlModule(metaData.pluginId())) {
            continue;
        }

        QString parent = metaData.value(
            QStringLiteral("X-KDE-System-Settings-Parent-Category-V2"), QString());
        if (parent.isEmpty()) {
            parent = metaData.value(
                QStringLiteral("X-KDE-System-Settings-Parent-Category"), QString());
        }
        if (parent.isEmpty() || parent == QLatin1String("rootcategory") || parent == QLatin1String("lost-and-found")) {
            continue;
        }

        const QString id = metaData.pluginId();
        const QString displayName = metaData.name();
        // System Settings uses KPluginMetaData::name() as the visible module
        // label. A raw plugin ID is an implementation detail, not a user-facing
        // fallback; if a metadata candidate has no display name, ignore it so a
        // named candidate from another System Settings namespace can win.
        if (id.isEmpty() || displayName.isEmpty() || modules.contains(id)) {
            continue;
        }

        PreferenceModule module;
        module.id = id;
        module.name = displayName;
        module.icon = metaData.iconName().isEmpty() ? QStringLiteral("preferences-system") : metaData.iconName();
        module.parent = parent;
        module.weight = metaData.value(QStringLiteral("X-KDE-Weight"), 100);
        modules.insert(id, module);
    }

    QMultiHash<QString, QString> childCategories;
    for (auto it = categories.cbegin(); it != categories.cend(); ++it) {
        const PreferenceCategory &category = it.value();
        if (!category.parent.isEmpty() && categories.contains(category.parent)) {
            childCategories.insert(category.parent, category.id);
        }
    }

    QMultiHash<QString, QString> childModules;
    QStringList looseModules;
    for (auto it = modules.cbegin(); it != modules.cend(); ++it) {
        if (categories.contains(it.value().parent)) {
            childModules.insert(it.value().parent, it.key());
        } else {
            looseModules.append(it.key());
        }
    }

    std::function<QVariantMap(const QString &)> serializeCategory;
    serializeCategory = [&](const QString &categoryId) -> QVariantMap {
        const PreferenceCategory category = categories.value(categoryId);
        QVariantList children;

        const QList<QString> categoryChildren = childCategories.values(categoryId);
        for (const QString &childId : categoryChildren) {
            const QVariantMap child = serializeCategory(childId);
            if (!child.value(QStringLiteral("children")).toList().isEmpty()) {
                children.append(child);
            }
        }

        const QList<QString> moduleChildren = childModules.values(categoryId);
        for (const QString &moduleId : moduleChildren) {
            children.append(moduleMap(modules.value(moduleId)));
        }

        std::sort(children.begin(), children.end(), preferenceLess);

        return {
            {QStringLiteral("type"), QStringLiteral("category")},
            {QStringLiteral("id"), category.id},
            {QStringLiteral("name"), category.name},
            {QStringLiteral("icon"), category.icon},
            {QStringLiteral("weight"), category.weight},
            {QStringLiteral("children"), children},
        };
    };

    QVariantList result;
    for (auto it = categories.cbegin(); it != categories.cend(); ++it) {
        const PreferenceCategory &category = it.value();
        const bool isRoot = category.parent.isEmpty() || category.parent == QLatin1String("rootcategory") || !categories.contains(category.parent);
        if (!isRoot || category.id == QLatin1String("rootcategory") || category.id == QLatin1String("lost-and-found")) {
            continue;
        }

        const QVariantMap serialized = serializeCategory(category.id);
        if (!serialized.value(QStringLiteral("children")).toList().isEmpty()) {
            result.append(serialized);
        }
    }

    if (!looseModules.isEmpty()) {
        QVariantList otherChildren;
        for (const QString &moduleId : std::as_const(looseModules)) {
            otherChildren.append(moduleMap(modules.value(moduleId)));
        }
        std::sort(otherChildren.begin(), otherChildren.end(), preferenceLess);
        result.append(QVariantMap{
            {QStringLiteral("type"), QStringLiteral("category")},
            {QStringLiteral("id"), QStringLiteral("other")},
            {QStringLiteral("name"), QStringLiteral("Other")},
            {QStringLiteral("icon"), QStringLiteral("preferences-other")},
            {QStringLiteral("weight"), 10000},
            {QStringLiteral("children"), otherChildren},
        });
    }

    std::sort(result.begin(), result.end(), preferenceLess);
    return result;
}

K_PLUGIN_CLASS_WITH_JSON(Gnome2MenuBarApplet, "../metadata.json")

#include "gnome2menubarapplet.moc"
#include "moc_gnome2menubarapplet.cpp"
