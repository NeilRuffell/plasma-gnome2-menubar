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
#include <KPluginMetaData>
#include <KRuntimePlatform>
#include <Plasma/Plasma>

#include <QAction>
#include <QCoreApplication>
#include <QDateTime>
#include <QDebug>
#include <QDir>
#include <QEnterEvent>
#include <QEvent>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QIcon>
#include <QKeyEvent>
#include <QMenu>
#include <QMouseEvent>
#include <QQuickItem>
#include <QQuickWindow>
#include <QScreen>
#include <QStandardPaths>
#include <QTimer>
#include <QWidget>
#include <QWindow>

#include <algorithm>
#include <functional>
#include <utility>

namespace
{
// Explicit opt-in: create this user-owned file before starting Plasma.
// Write directly rather than relying on journal formatting or Qt log rules.
template<typename... Args>
void traceSwitch(const Args &...args)
{
    const QString path = QDir::homePath() + QStringLiteral("/.cache/gnome2-menubar-switch.log");
    if (!QFileInfo::exists(path)) {
        return;
    }
    QString line;
    {
        QDebug stream(&line);
        stream.noquote();
        ((stream << args), ...);
    }
    QFile file(path);
    if (file.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::ExistingOnly)) {
        file.write((QDateTime::currentDateTime().toString(Qt::ISODateWithMs)
                    + QLatin1Char(' ') + line + QLatin1Char('\n')).toUtf8());
    }
}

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
    traceSwitch("trace ready", "file diagnostics revision 2", "platform", QGuiApplication::platformName());
    connect(qGuiApp, &QGuiApplication::focusWindowChanged, this, [this](QWindow *window) {
        traceSwitch("focusWindowChanged", window, "active heading", m_currentIndex, "popup visible", (m_currentMenu && m_currentMenu->isVisible()));
    });
    connect(qGuiApp, &QGuiApplication::applicationStateChanged, this, [this](Qt::ApplicationState state) {
        traceSwitch("applicationStateChanged", state, "active heading", m_currentIndex, "popup visible", (m_currentMenu && m_currentMenu->isVisible()));
    });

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
                                         bool enabled)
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
    traceSwitch("aboutToHide", "heading", m_currentIndex, "focus", QGuiApplication::focusWindow(), "application state", QGuiApplication::applicationState());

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
    if (m_currentIndex == idx) {
        return;
    }

    if (!ctx || !ctx->window() || !ctx->window()->screen()) {
        return;
    }

    QMenu *actionMenu = sourceMenu(idx);
    if (!actionMenu) {
        return;
    }

    traceSwitch("trigger", m_currentIndex, "->", idx, "popup visible", (m_currentMenu && m_currentMenu->isVisible()), "focus", QGuiApplication::focusWindow());

    // Same mouse-ungrab workaround used by Plasma Global Menu.
    auto ungrabMouseHack = [ctx]() {
        if (ctx && ctx->window() && ctx->window()->mouseGrabberItem()) {
            ctx->window()->mouseGrabberItem()->ungrabMouse();
        }
    };

    // Keep the persistent native popup, as in Global Menu.
    if (!m_currentMenu) {
        m_currentMenu = new QMenu(qobject_cast<QWidget *>(actionMenu->parent()));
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
        traceSwitch("holding popup geometry", m_currentMenu->size());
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
        traceSwitch("released popup geometry", m_currentMenu->size(), "incoming sizeHint", incomingSize);
    }

    QTimer::singleShot(0, ctx, ungrabMouseHack);

    const auto &geo = ctx->window()->screen()->availableVirtualGeometry();
    QPoint pos = ctx->window()->mapToGlobal(ctx->mapToScene(QPointF()).toPoint());

    const Qt::Edges edges = edgeFromLocation(location());
    m_currentMenu->setProperty("_breeze_menu_seamless_edges", QVariant::fromValue(edges));

    // Plasma Global Menu 6.6.5 only applies the explicit panel-edge offset for
    // TopEdge. Keep this exact rather than maintaining a second positioning
    // policy in this applet.
    if (location() == Plasma::Types::TopEdge) {
        pos.setY(pos.y() + ctx->height());
    }

    // Apply the final size and position together for a visible popup, rather
    // than issuing separate native resize and move requests.
    const QSize targetSize = switchingVisibleMenu
        ? incomingSize.expandedTo(m_currentMenu->minimumSize()).boundedTo(m_currentMenu->maximumSize()).expandedTo(QSize(1, 1))
        : (m_currentMenu->adjustSize(), m_currentMenu->size());
    pos = QPoint(qBound(geo.x(), pos.x(), qMax(geo.x(), geo.x() + geo.width() - targetSize.width())),
                 qBound(geo.y(), pos.y(), qMax(geo.y(), geo.y() + geo.height() - targetSize.height())));

    if (m_currentMenu->isVisible()) {
        m_currentMenu->setGeometry(QRect(pos, targetSize));
    } else {
        QCoreApplication::instance()->installEventFilter(this);
        m_currentMenu->winId(); // create window handle, as Global Menu does
        m_currentMenu->windowHandle()->setTransientParent(ctx->window());
        m_currentMenu->popup(pos);
    }

    setCurrentIndex(idx);
    traceSwitch("trigger finished", idx, "popup visible", (m_currentMenu && m_currentMenu->isVisible()), "focus", QGuiApplication::focusWindow());
}

bool Gnome2MenuBarApplet::eventFilter(QObject *watched, QEvent *event)
{
    if (!validTopIndex(m_currentIndex) || !m_currentMenu || !m_currentMenu->isVisible()) {
        return false;
    }

    auto *menu = qobject_cast<QMenu *>(watched);
    if (event->type() == QEvent::MouseMove
        && (menu == m_currentMenu.data() || watched == m_currentMenu->windowHandle()
            || (m_buttonGrid && watched == m_buttonGrid->window()))) {
        const auto *mouse = static_cast<QMouseEvent *>(event);
        traceSwitch("mouse move", watched, "local", mouse->position(),
                    "global", mouse->globalPosition(), "heading", m_currentIndex);
    }
    if (menu == m_currentMenu.data() || watched == m_currentMenu->windowHandle()
        || (m_buttonGrid && watched == m_buttonGrid->window())) {
        switch (event->type()) {
        case QEvent::FocusIn:
        case QEvent::FocusOut:
        case QEvent::WindowActivate:
        case QEvent::WindowDeactivate:
        case QEvent::Close:
        case QEvent::Hide:
        case QEvent::Enter:
        case QEvent::Leave:
        case QEvent::MouseButtonPress:
        case QEvent::MouseButtonRelease:
            traceSwitch("popup/panel event", event->type(), watched, "heading", m_currentIndex);
            break;
        default:
            break;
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

        bool ownedMenu = false;
        for (QObject *owner = menu; owner; owner = owner->parent()) {
            if (owner == m_menuRoot.data()) {
                ownedMenu = true;
                break;
            }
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

        traceSwitch("heading hit", buttonIndex, "receiver", watched, "event", event->type());

        // Use the same trigger as clicking a heading. Consume a successful
        // switch so the old popup does not process the same mouse event
        // against the replacement action list.
        trigger(item, buttonIndex);
        return m_currentIndex == buttonIndex;
    }

    return false;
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
