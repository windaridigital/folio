#include "abertura_bridge.h"

#ifdef FOLIO_ABERTURA

#include "abertura/AberturaServer.h"
#include "backend.h"
#include "fileops.h"
#include "foldermodel.h"
#include "mounter.h"
#include "places.h"
#include "plugins.h"
#include "windows.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QMetaObject>
#include <QMimeDatabase>
#include <QQuickWindow>
#include <QVariant>

namespace AberturaBridge {

namespace {

QString expandUserPath(const QString &raw) {
    const QString s = raw.trimmed();
    if (s == QStringLiteral("~")) {
        return QDir::homePath();
    }
    if (s.startsWith(QStringLiteral("~/"))) {
        return QDir::homePath() + s.mid(1);
    }
    return s;
}

QStringList extractPaths(const QJsonObject &args, const QString &key = QStringLiteral("paths")) {
    QStringList out;
    for (const QJsonValue &v : args.value(key).toArray()) {
        if (v.isString()) {
            const QString p = expandUserPath(v.toString());
            if (!p.isEmpty()) {
                out.append(p);
            }
        }
    }
    return out;
}

struct TargetPane {
    int windowIndex = 0;
    bool split = false;
    Backend *backend = nullptr;
    FileOps *fileOps = nullptr;
    QObject *windowObj = nullptr;
};

TargetPane resolvePane(Windows *windows, const QJsonObject &args) {
    TargetPane t;
    t.windowIndex = args.value(QStringLiteral("window_index")).toInt(0);
    t.split = args.value(QStringLiteral("pane")).toString().toLower() == QStringLiteral("split");
    t.backend = windows->backendAt(t.windowIndex, t.split);
    t.fileOps = windows->fileOpsAt(t.windowIndex, t.split);
    t.windowObj = windows->windowObjectAt(t.windowIndex);
    return t;
}

QJsonObject noWindowError(const TargetPane &t) {
    return QJsonObject{
        {QStringLiteral("ok"), false},
        {QStringLiteral("error"),
         t.split ? QStringLiteral("no open split pane on that Folio window")
                 : QStringLiteral("no open Folio window at that index")},
    };
}

QJsonValue variantToJson(const QVariant &v) {
    return QJsonValue::fromVariant(v);
}

} // namespace

void registerOn(Windows *windows) {
    auto *server = new abertura::AberturaServer(
        QStringLiteral("folio"), QStringLiteral("Files"), windows);
    server->setDesktopFile(QStringLiteral("folio.desktop"));
    server->addTrait(QStringLiteral("org.abertura.trait.navigator.v1"));
    server->enableUiInspector();

    // Wire live push notifications so subscribed agents receive updates without polling.
    auto hookWindowSignals = [server](Backend *b, FileOps *ops) {
        if (b) {
            QObject::connect(b, &Backend::pathChanged, server,
                             [server]() { server->scheduleContextChanged(QStringLiteral("path")); });
            QObject::connect(b, &Backend::busyChanged, server,
                             [server]() { server->scheduleContextChanged(QStringLiteral("busy")); });
            QObject::connect(b, &Backend::previewingChanged, server,
                             [server]() { server->scheduleContextChanged(QStringLiteral("preview")); });
            if (b->folder()) {
                QObject::connect(b->folder(), &FolderModel::selectionChanged, server,
                                 [server]() { server->scheduleContextChanged(QStringLiteral("selection")); });
            }
            if (b->mounter()) {
                QObject::connect(b->mounter(), &Mounter::askingChanged, server,
                                 [server]() { server->scheduleContextChanged(QStringLiteral("mount_prompt")); });
            }
        }
        if (ops) {
            QObject::connect(ops, &FileOps::busyChanged, server,
                             [server]() { server->scheduleContextChanged(QStringLiteral("file_job")); });
            QObject::connect(ops, &FileOps::clashChanged, server,
                             [server]() { server->scheduleContextChanged(QStringLiteral("clash")); });
            QObject::connect(ops, &FileOps::historyChanged, server,
                             [server]() { server->scheduleContextChanged(QStringLiteral("history")); });
        }
    };
    for (int i = 0; i < windows->windowCount(); ++i) {
        hookWindowSignals(windows->backendAt(i, false), windows->fileOpsAt(i, false));
    }
    QObject::connect(windows, &Windows::windowOpened, server,
                     [server, hookWindowSignals](Backend *b, FileOps *ops) {
                         hookWindowSignals(b, ops);
                         server->scheduleContextChanged(QStringLiteral("window_opened"));
                     });
    QObject::connect(windows, &Windows::windowClosed, server,
                     [server]() { server->scheduleContextChanged(QStringLiteral("window_closed")); });

    server->setContextProvider([windows]() -> QJsonObject {
        Backend *b = windows->latest();
        FileOps *ops = windows->latestFileOps();
        QObject *winObj = windows->windowObjectAt(0);
        if (!b) {
            return QJsonObject{{QStringLiteral("open_window"), false},
                               {QStringLiteral("window_count"), 0}};
        }
        FolderModel *m = b->folder();
        return QJsonObject{
            {QStringLiteral("open_window"), true},
            {QStringLiteral("window_count"), windows->windowCount()},
            {QStringLiteral("split_open"), windows->hasSplitAt(0)},
            {QStringLiteral("location"), b->path()},
            {QStringLiteral("title"), b->title()},
            {QStringLiteral("item_count"), m ? m->count() : 0},
            {QStringLiteral("selected"),
             m ? QJsonArray::fromStringList(m->selectedPaths()) : QJsonArray{}},
            {QStringLiteral("can_back"), b->canBack()},
            {QStringLiteral("can_forward"), b->canForward()},
            {QStringLiteral("show_hidden"), m ? m->showHidden() : false},
            {QStringLiteral("sort_mode"), m ? m->sortMode() : QString{}},
            {QStringLiteral("folders_first"), b->foldersFirst()},
            {QStringLiteral("query"), m ? m->query() : QString{}},
            {QStringLiteral("narrow"), m ? m->narrow() : QString{}},
            {QStringLiteral("view_mode"),
             winObj ? winObj->property("viewMode").toString() : QString{}},
            {QStringLiteral("previewing"), b->previewing()},
            {QStringLiteral("busy"), !b->busy().isEmpty() ? b->busy() : (ops ? ops->busy() : QString{})},
            {QStringLiteral("undo_name"), ops ? ops->undoName() : QString{}},
            {QStringLiteral("can_paste"), ops ? ops->canPaste() : false},
            {QStringLiteral("trash_count"), ops ? ops->trashCount() : 0},
        };
    });

    abertura::ToolAnnotations readOnly;
    readOnly.readOnly = true;
    readOnly.idempotent = true;

    abertura::ToolAnnotations mutating;
    mutating.readOnly = false;

    abertura::ToolAnnotations destructive;
    destructive.readOnly = false;
    destructive.destructive = true;

    const QJsonObject paneProps{
        {QStringLiteral("window_index"),
         QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")},
                     {QStringLiteral("description"),
                      QStringLiteral("Target window index (default 0, most recent)")}}},
        {QStringLiteral("pane"),
         QJsonObject{{QStringLiteral("type"), QStringLiteral("string")},
                     {QStringLiteral("enum"),
                      QJsonArray{QStringLiteral("main"), QStringLiteral("split")}},
                     {QStringLiteral("description"),
                      QStringLiteral("Target pane inside the window (default 'main')")}}},
    };

    // -------------------------------------------------------------------------
    // Navigation & Window Management
    // -------------------------------------------------------------------------

    server->registerTool(
        QStringLiteral("get_location"),
        QStringLiteral("Return the current folder path, view settings, and navigation state of a Folio window"),
        QJsonObject{{QStringLiteral("type"), QStringLiteral("object")},
                    {QStringLiteral("properties"), paneProps}},
        readOnly,
        [windows](const QJsonObject &args) -> QJsonObject {
            const TargetPane t = resolvePane(windows, args);
            if (!t.backend) {
                return noWindowError(t);
            }
            FolderModel *m = t.backend->folder();
            return QJsonObject{
                {QStringLiteral("ok"), true},
                {QStringLiteral("window_index"), t.windowIndex},
                {QStringLiteral("pane"), t.split ? QStringLiteral("split") : QStringLiteral("main")},
                {QStringLiteral("location"), t.backend->path()},
                {QStringLiteral("title"), t.backend->title()},
                {QStringLiteral("can_back"), t.backend->canBack()},
                {QStringLiteral("can_forward"), t.backend->canForward()},
                {QStringLiteral("sort_mode"), m ? m->sortMode() : QString{}},
                {QStringLiteral("folders_first"), t.backend->foldersFirst()},
                {QStringLiteral("show_hidden"), m ? m->showHidden() : false},
                {QStringLiteral("query"), m ? m->query() : QString{}},
                {QStringLiteral("narrow"), m ? m->narrow() : QString{}},
            };
        });

    server->registerTool(
        QStringLiteral("list_windows"),
        QStringLiteral("List all open Folio windows and split panes with their current paths and selection counts"),
        QJsonObject{{QStringLiteral("type"), QStringLiteral("object")}},
        readOnly,
        [windows](const QJsonObject &) -> QJsonObject {
            QJsonArray arr;
            const int n = windows->windowCount();
            for (int i = 0; i < n; ++i) {
                Backend *mainB = windows->backendAt(i, false);
                Backend *splitB = windows->backendAt(i, true);
                QObject *winObj = windows->windowObjectAt(i);
                QJsonObject entry{
                    {QStringLiteral("index"), i},
                    {QStringLiteral("location"), mainB ? mainB->path() : QString{}},
                    {QStringLiteral("title"), mainB ? mainB->title() : QString{}},
                    {QStringLiteral("selected_count"),
                     (mainB && mainB->folder()) ? mainB->folder()->selectedCount() : 0},
                    {QStringLiteral("view_mode"),
                     winObj ? winObj->property("viewMode").toString() : QString{}},
                    {QStringLiteral("split_open"), splitB != nullptr},
                };
                if (splitB) {
                    entry[QStringLiteral("split_location")] = splitB->path();
                    entry[QStringLiteral("split_selected_count")] =
                        splitB->folder() ? splitB->folder()->selectedCount() : 0;
                }
                arr.append(entry);
            }
            return QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("windows"), arr}};
        });

    server->registerTool(
        QStringLiteral("open_window"),
        QStringLiteral("Open a new Folio window at the given folder path (or Home)"),
        QJsonObject{
            {QStringLiteral("type"), QStringLiteral("object")},
            {QStringLiteral("properties"),
             QJsonObject{
                 {QStringLiteral("path"),
                  QJsonObject{{QStringLiteral("type"), QStringLiteral("string")},
                              {QStringLiteral("description"),
                               QStringLiteral("Folder or file path to open (default: Home)")}}},
             }},
        },
        mutating,
        [windows](const QJsonObject &args) -> QJsonObject {
            QString select;
            const QString raw = expandUserPath(args.value(QStringLiteral("path")).toString());
            const QString folder = Windows::startPath(raw, &select);
            Backend *b = windows->open(folder, select);
            if (!b) {
                return QJsonObject{{QStringLiteral("ok"), false},
                                   {QStringLiteral("error"), QStringLiteral("failed to open window")}};
            }
            return QJsonObject{
                {QStringLiteral("ok"), true},
                {QStringLiteral("window_index"), 0},
                {QStringLiteral("location"), b->path()},
            };
        });

    server->registerTool(
        QStringLiteral("toggle_split"),
        QStringLiteral("Open or close the right-hand split pane on a Folio window"),
        QJsonObject{
            {QStringLiteral("type"), QStringLiteral("object")},
            {QStringLiteral("properties"),
             QJsonObject{
                 {QStringLiteral("window_index"),
                  QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}}},
                 {QStringLiteral("open"),
                  QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")},
                              {QStringLiteral("description"),
                               QStringLiteral("Explicitly open (true) or close (false); omit to toggle")}}},
                 {QStringLiteral("path"),
                  QJsonObject{{QStringLiteral("type"), QStringLiteral("string")},
                              {QStringLiteral("description"),
                               QStringLiteral("Optional initial folder path when opening split pane")}}},
             }},
        },
        mutating,
        [windows](const QJsonObject &args) -> QJsonObject {
            const int wi = args.value(QStringLiteral("window_index")).toInt(0);
            QObject *winObj = windows->windowObjectAt(wi);
            if (!winObj) {
                return QJsonObject{{QStringLiteral("ok"), false},
                                   {QStringLiteral("error"), QStringLiteral("no Folio window at index")}};
            }
            const bool currentlyOpen = windows->hasSplitAt(wi);
            const bool wantOpen = args.contains(QStringLiteral("open"))
                                      ? args.value(QStringLiteral("open")).toBool()
                                      : !currentlyOpen;
            if (wantOpen && !currentlyOpen) {
                QMetaObject::invokeMethod(winObj, "openSplit", Qt::DirectConnection);
                const QString path = expandUserPath(args.value(QStringLiteral("path")).toString());
                if (!path.isEmpty()) {
                    if (Backend *splitB = windows->backendAt(wi, true)) {
                        splitB->navigate(path);
                    }
                }
            } else if (!wantOpen && currentlyOpen) {
                QMetaObject::invokeMethod(winObj, "closeSplit", Qt::DirectConnection);
            }
            Backend *splitB = windows->backendAt(wi, true);
            return QJsonObject{
                {QStringLiteral("ok"), true},
                {QStringLiteral("split_open"), splitB != nullptr},
                {QStringLiteral("split_location"), splitB ? splitB->path() : QString{}},
            };
        });

    server->registerTool(
        QStringLiteral("navigate"),
        QStringLiteral("Navigate a Folio pane to a folder path, 'recent:', or server URL"),
        QJsonObject{
            {QStringLiteral("type"), QStringLiteral("object")},
            {QStringLiteral("required"), QJsonArray{QStringLiteral("path")}},
            {QStringLiteral("properties"),
             QJsonObject{
                 {QStringLiteral("path"),
                  QJsonObject{{QStringLiteral("type"), QStringLiteral("string")},
                              {QStringLiteral("description"),
                               QStringLiteral("Absolute path, ~-prefixed path, 'recent:', or server URI")}}},
                 {QStringLiteral("window_index"),
                  QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}}},
                 {QStringLiteral("pane"),
                  QJsonObject{{QStringLiteral("type"), QStringLiteral("string")},
                              {QStringLiteral("enum"),
                               QJsonArray{QStringLiteral("main"), QStringLiteral("split")}}}},
             }},
        },
        mutating,
        [windows](const QJsonObject &args) -> QJsonObject {
            const TargetPane t = resolvePane(windows, args);
            if (!t.backend) {
                return noWindowError(t);
            }
            const QString target = args.value(QStringLiteral("path")).toString().trimmed();
            if (target.startsWith(QStringLiteral("sftp://")) ||
                target.startsWith(QStringLiteral("smb://")) ||
                target.startsWith(QStringLiteral("nfs://")) ||
                target.startsWith(QStringLiteral("dav://")) ||
                target.startsWith(QStringLiteral("davs://"))) {
                t.backend->goTyped(target);
            } else {
                t.backend->navigate(expandUserPath(target));
            }
            return QJsonObject{
                {QStringLiteral("ok"), true},
                {QStringLiteral("location"), t.backend->path()},
            };
        });

    server->registerTool(
        QStringLiteral("go_up"),
        QStringLiteral("Navigate to the parent folder in Folio"),
        QJsonObject{{QStringLiteral("type"), QStringLiteral("object")},
                    {QStringLiteral("properties"), paneProps}},
        mutating,
        [windows](const QJsonObject &args) -> QJsonObject {
            const TargetPane t = resolvePane(windows, args);
            if (!t.backend) {
                return noWindowError(t);
            }
            t.backend->goUp();
            return QJsonObject{{QStringLiteral("ok"), true},
                               {QStringLiteral("location"), t.backend->path()}};
        });

    server->registerTool(
        QStringLiteral("go_back"),
        QStringLiteral("Navigate back in Folio's folder history"),
        QJsonObject{{QStringLiteral("type"), QStringLiteral("object")},
                    {QStringLiteral("properties"), paneProps}},
        mutating,
        [windows](const QJsonObject &args) -> QJsonObject {
            const TargetPane t = resolvePane(windows, args);
            if (!t.backend) {
                return noWindowError(t);
            }
            if (!t.backend->canBack()) {
                return QJsonObject{{QStringLiteral("ok"), false},
                                   {QStringLiteral("error"), QStringLiteral("no previous folder in history")},
                                   {QStringLiteral("location"), t.backend->path()}};
            }
            t.backend->back();
            return QJsonObject{{QStringLiteral("ok"), true},
                               {QStringLiteral("location"), t.backend->path()},
                               {QStringLiteral("can_back"), t.backend->canBack()},
                               {QStringLiteral("can_forward"), t.backend->canForward()}};
        });

    server->registerTool(
        QStringLiteral("go_forward"),
        QStringLiteral("Navigate forward in Folio's folder history"),
        QJsonObject{{QStringLiteral("type"), QStringLiteral("object")},
                    {QStringLiteral("properties"), paneProps}},
        mutating,
        [windows](const QJsonObject &args) -> QJsonObject {
            const TargetPane t = resolvePane(windows, args);
            if (!t.backend) {
                return noWindowError(t);
            }
            if (!t.backend->canForward()) {
                return QJsonObject{{QStringLiteral("ok"), false},
                                   {QStringLiteral("error"), QStringLiteral("no forward folder in history")},
                                   {QStringLiteral("location"), t.backend->path()}};
            }
            t.backend->forward();
            return QJsonObject{{QStringLiteral("ok"), true},
                               {QStringLiteral("location"), t.backend->path()},
                               {QStringLiteral("can_back"), t.backend->canBack()},
                               {QStringLiteral("can_forward"), t.backend->canForward()}};
        });

    // -------------------------------------------------------------------------
    // Listing, Search, Filter, View & Selection
    // -------------------------------------------------------------------------

    server->registerTool(
        QStringLiteral("list_items"),
        QStringLiteral("List entries currently shown in a Folio folder view (supports pagination)"),
        QJsonObject{
            {QStringLiteral("type"), QStringLiteral("object")},
            {QStringLiteral("properties"),
             QJsonObject{
                 {QStringLiteral("limit"),
                  QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")},
                              {QStringLiteral("description"),
                               QStringLiteral("Max entries to return (default 100)")}}},
                 {QStringLiteral("offset"),
                  QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")},
                              {QStringLiteral("description"),
                               QStringLiteral("Starting row offset (default 0)")}}},
                 {QStringLiteral("window_index"),
                  QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}}},
                 {QStringLiteral("pane"),
                  QJsonObject{{QStringLiteral("type"), QStringLiteral("string")},
                              {QStringLiteral("enum"),
                               QJsonArray{QStringLiteral("main"), QStringLiteral("split")}}}},
             }},
        },
        readOnly,
        [windows](const QJsonObject &args) -> QJsonObject {
            const TargetPane t = resolvePane(windows, args);
            if (!t.backend || !t.backend->folder()) {
                return QJsonObject{{QStringLiteral("ok"), false},
                                   {QStringLiteral("items"), QJsonArray{}}};
            }
            FolderModel *m = t.backend->folder();
            const int total = m->count();
            const int offset = qMax(0, args.value(QStringLiteral("offset")).toInt(0));
            const int limit = qBound(1, args.value(QStringLiteral("limit")).toInt(100), 500);
            const int end = qMin(total, offset + limit);
            QJsonArray items;
            for (int i = offset; i < end; ++i) {
                const QVariantMap row = m->get(i);
                items.append(QJsonObject{
                    {QStringLiteral("name"), row.value(QStringLiteral("name")).toString()},
                    {QStringLiteral("path"), row.value(QStringLiteral("path")).toString()},
                    {QStringLiteral("is_dir"), row.value(QStringLiteral("isDir")).toBool()},
                    {QStringLiteral("size"), row.value(QStringLiteral("size")).toLongLong()},
                    {QStringLiteral("kind"), row.value(QStringLiteral("kind")).toString()},
                    {QStringLiteral("selected"), row.value(QStringLiteral("selected")).toBool()},
                });
            }
            return QJsonObject{
                {QStringLiteral("ok"), true},
                {QStringLiteral("location"), t.backend->path()},
                {QStringLiteral("total"), total},
                {QStringLiteral("offset"), offset},
                {QStringLiteral("items"), items},
            };
        });

    server->registerTool(
        QStringLiteral("search"),
        QStringLiteral("Set or clear Folio's recursive search query or instant in-folder narrow filter"),
        QJsonObject{
            {QStringLiteral("type"), QStringLiteral("object")},
            {QStringLiteral("properties"),
             QJsonObject{
                 {QStringLiteral("query"),
                  QJsonObject{{QStringLiteral("type"), QStringLiteral("string")},
                              {QStringLiteral("description"),
                               QStringLiteral("Recursive search text under current folder (empty string clears)")}}},
                 {QStringLiteral("narrow"),
                  QJsonObject{{QStringLiteral("type"), QStringLiteral("string")},
                              {QStringLiteral("description"),
                               QStringLiteral("Instant live filter on items already in current folder (empty string clears)")}}},
                 {QStringLiteral("window_index"),
                  QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}}},
                 {QStringLiteral("pane"),
                  QJsonObject{{QStringLiteral("type"), QStringLiteral("string")},
                              {QStringLiteral("enum"),
                               QJsonArray{QStringLiteral("main"), QStringLiteral("split")}}}},
             }},
        },
        mutating,
        [windows](const QJsonObject &args) -> QJsonObject {
            const TargetPane t = resolvePane(windows, args);
            if (!t.backend || !t.backend->folder()) {
                return noWindowError(t);
            }
            FolderModel *m = t.backend->folder();
            if (args.contains(QStringLiteral("query"))) {
                m->setQuery(args.value(QStringLiteral("query")).toString());
            }
            if (args.contains(QStringLiteral("narrow"))) {
                m->setNarrow(args.value(QStringLiteral("narrow")).toString());
            }
            return QJsonObject{
                {QStringLiteral("ok"), true},
                {QStringLiteral("location"), t.backend->path()},
                {QStringLiteral("query"), m->query()},
                {QStringLiteral("narrow"), m->narrow()},
                {QStringLiteral("item_count"), m->count()},
                {QStringLiteral("loading"), m->loading()},
            };
        });

    server->registerTool(
        QStringLiteral("set_view"),
        QStringLiteral("Update Folio's view mode (columns/list/grid), sort order, folders-first, hidden files, or zoom"),
        QJsonObject{
            {QStringLiteral("type"), QStringLiteral("object")},
            {QStringLiteral("properties"),
             QJsonObject{
                 {QStringLiteral("view_mode"),
                  QJsonObject{{QStringLiteral("type"), QStringLiteral("string")},
                              {QStringLiteral("enum"),
                               QJsonArray{QStringLiteral("columns"), QStringLiteral("list"),
                                          QStringLiteral("grid")}}}},
                 {QStringLiteral("sort_mode"),
                  QJsonObject{{QStringLiteral("type"), QStringLiteral("string")},
                              {QStringLiteral("enum"),
                               QJsonArray{QStringLiteral("name"), QStringLiteral("kind"),
                                          QStringLiteral("modified"), QStringLiteral("oldest"),
                                          QStringLiteral("size")}}}},
                 {QStringLiteral("folders_first"),
                  QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")}}},
                 {QStringLiteral("show_hidden"),
                  QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")}}},
                 {QStringLiteral("zoom"),
                  QJsonObject{{QStringLiteral("type"), QStringLiteral("number")},
                              {QStringLiteral("description"),
                               QStringLiteral("Grid zoom factor (0.75, 1, 1.25, 1.5, 2)")}}},
                 {QStringLiteral("window_index"),
                  QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}}},
                 {QStringLiteral("pane"),
                  QJsonObject{{QStringLiteral("type"), QStringLiteral("string")},
                              {QStringLiteral("enum"),
                               QJsonArray{QStringLiteral("main"), QStringLiteral("split")}}}},
             }},
        },
        mutating,
        [windows](const QJsonObject &args) -> QJsonObject {
            const TargetPane t = resolvePane(windows, args);
            if (!t.backend || !t.backend->folder()) {
                return noWindowError(t);
            }
            FolderModel *m = t.backend->folder();
            if (args.contains(QStringLiteral("sort_mode"))) {
                const QString sort = args.value(QStringLiteral("sort_mode")).toString();
                if (!FolderModel::sortModes().contains(sort)) {
                    return QJsonObject{{QStringLiteral("ok"), false},
                                       {QStringLiteral("error"), QStringLiteral("invalid sort_mode")}};
                }
                t.backend->chooseSort(sort);
            }
            if (args.contains(QStringLiteral("folders_first"))) {
                t.backend->setFoldersFirst(args.value(QStringLiteral("folders_first")).toBool());
            }
            if (args.contains(QStringLiteral("show_hidden"))) {
                m->setShowHidden(args.value(QStringLiteral("show_hidden")).toBool());
            }
            if (t.windowObj) {
                if (args.contains(QStringLiteral("view_mode"))) {
                    const QString mode = args.value(QStringLiteral("view_mode")).toString();
                    if (mode == QStringLiteral("columns") || mode == QStringLiteral("list") ||
                        mode == QStringLiteral("grid")) {
                        t.windowObj->setProperty("viewMode", mode);
                    }
                }
                if (args.contains(QStringLiteral("zoom"))) {
                    const double z = qBound(0.75, args.value(QStringLiteral("zoom")).toDouble(1.0), 2.0);
                    t.windowObj->setProperty("zoom", z);
                }
            }
            return QJsonObject{
                {QStringLiteral("ok"), true},
                {QStringLiteral("view_mode"),
                 t.windowObj ? t.windowObj->property("viewMode").toString() : QString{}},
                {QStringLiteral("sort_mode"), m->sortMode()},
                {QStringLiteral("folders_first"), t.backend->foldersFirst()},
                {QStringLiteral("show_hidden"), m->showHidden()},
                {QStringLiteral("zoom"),
                 t.windowObj ? t.windowObj->property("zoom").toDouble() : 1.0},
            };
        });

    server->registerTool(
        QStringLiteral("get_selection"),
        QStringLiteral("Return the currently selected file and folder paths in Folio"),
        QJsonObject{{QStringLiteral("type"), QStringLiteral("object")},
                    {QStringLiteral("properties"), paneProps}},
        readOnly,
        [windows](const QJsonObject &args) -> QJsonObject {
            const TargetPane t = resolvePane(windows, args);
            if (!t.backend || !t.backend->folder()) {
                return QJsonObject{{QStringLiteral("ok"), false},
                                   {QStringLiteral("selected"), QJsonArray{}}};
            }
            return QJsonObject{
                {QStringLiteral("ok"), true},
                {QStringLiteral("location"), t.backend->path()},
                {QStringLiteral("selected"),
                 QJsonArray::fromStringList(t.backend->folder()->selectedPaths())},
            };
        });

    server->registerTool(
        QStringLiteral("set_selection"),
        QStringLiteral("Select specific files/folders in the active Folio view, select all, or clear selection"),
        QJsonObject{
            {QStringLiteral("type"), QStringLiteral("object")},
            {QStringLiteral("properties"),
             QJsonObject{
                 {QStringLiteral("paths"),
                  QJsonObject{{QStringLiteral("type"), QStringLiteral("array")},
                              {QStringLiteral("items"),
                               QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}},
                              {QStringLiteral("description"),
                               QStringLiteral("Paths or entry names in the current folder to select")}}},
                 {QStringLiteral("all"),
                  QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")},
                              {QStringLiteral("description"),
                               QStringLiteral("Select all entries in the current view")}}},
                 {QStringLiteral("clear"),
                  QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")},
                              {QStringLiteral("description"),
                               QStringLiteral("Clear the current selection")}}},
                 {QStringLiteral("window_index"),
                  QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}}},
                 {QStringLiteral("pane"),
                  QJsonObject{{QStringLiteral("type"), QStringLiteral("string")},
                              {QStringLiteral("enum"),
                               QJsonArray{QStringLiteral("main"), QStringLiteral("split")}}}},
             }},
        },
        mutating,
        [windows](const QJsonObject &args) -> QJsonObject {
            const TargetPane t = resolvePane(windows, args);
            if (!t.backend || !t.backend->folder()) {
                return noWindowError(t);
            }
            FolderModel *m = t.backend->folder();
            if (args.value(QStringLiteral("clear")).toBool(false)) {
                m->clearSelection();
            } else if (args.value(QStringLiteral("all")).toBool(false)) {
                m->selectAll();
            } else {
                QList<int> rows;
                for (const QString &p : extractPaths(args)) {
                    int row = m->indexOfPath(p);
                    if (row < 0) {
                        row = m->indexOf(p);
                    }
                    if (row >= 0) {
                        rows.append(row);
                    }
                }
                m->selectRows(rows);
            }
            return QJsonObject{
                {QStringLiteral("ok"), true},
                {QStringLiteral("selected"), QJsonArray::fromStringList(m->selectedPaths())},
            };
        });

    server->registerTool(
        QStringLiteral("open_item"),
        QStringLiteral("Open a file or folder path from Folio using the default application"),
        QJsonObject{
            {QStringLiteral("type"), QStringLiteral("object")},
            {QStringLiteral("required"), QJsonArray{QStringLiteral("path")}},
            {QStringLiteral("properties"),
             QJsonObject{
                 {QStringLiteral("path"),
                  QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}},
                 {QStringLiteral("window_index"),
                  QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}}},
                 {QStringLiteral("pane"),
                  QJsonObject{{QStringLiteral("type"), QStringLiteral("string")},
                              {QStringLiteral("enum"),
                               QJsonArray{QStringLiteral("main"), QStringLiteral("split")}}}},
             }},
        },
        mutating,
        [windows](const QJsonObject &args) -> QJsonObject {
            const TargetPane t = resolvePane(windows, args);
            if (!t.backend) {
                return noWindowError(t);
            }
            const QString target = expandUserPath(args.value(QStringLiteral("path")).toString());
            t.backend->open(target);
            return QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("path"), target}};
        });

    server->registerTool(
        QStringLiteral("open_with"),
        QStringLiteral("List apps that can open a file, or open it with a specific desktop app ID"),
        QJsonObject{
            {QStringLiteral("type"), QStringLiteral("object")},
            {QStringLiteral("required"), QJsonArray{QStringLiteral("path")}},
            {QStringLiteral("properties"),
             QJsonObject{
                 {QStringLiteral("path"),
                  QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}},
                 {QStringLiteral("app_id"),
                  QJsonObject{{QStringLiteral("type"), QStringLiteral("string")},
                              {QStringLiteral("description"),
                               QStringLiteral("Desktop app ID (e.g. 'org.omarchy.omawrite.desktop'); omit to list available apps")}}},
             }},
        },
        mutating,
        [windows](const QJsonObject &args) -> QJsonObject {
            FileOps *ops = windows->latestFileOps();
            if (!ops) {
                return QJsonObject{{QStringLiteral("ok"), false},
                                   {QStringLiteral("error"), QStringLiteral("no open Folio window")}};
            }
            const QString path = expandUserPath(args.value(QStringLiteral("path")).toString());
            const QString appId = args.value(QStringLiteral("app_id")).toString().trimmed();
            if (appId.isEmpty()) {
                return QJsonObject{
                    {QStringLiteral("ok"), true},
                    {QStringLiteral("path"), path},
                    {QStringLiteral("apps"), variantToJson(ops->appsFor(path))},
                };
            }
            ops->openWith(path, appId);
            return QJsonObject{{QStringLiteral("ok"), true},
                               {QStringLiteral("path"), path},
                               {QStringLiteral("app_id"), appId}};
        });

    server->registerTool(
        QStringLiteral("open_terminal"),
        QStringLiteral("Open the user's terminal in the active Folio folder (or a specified folder)"),
        QJsonObject{
            {QStringLiteral("type"), QStringLiteral("object")},
            {QStringLiteral("properties"),
             QJsonObject{
                 {QStringLiteral("folder"),
                  QJsonObject{{QStringLiteral("type"), QStringLiteral("string")},
                              {QStringLiteral("description"),
                               QStringLiteral("Optional folder path; defaults to active Folio directory")}}},
                 {QStringLiteral("window_index"),
                  QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}}},
             }},
        },
        mutating,
        [windows](const QJsonObject &args) -> QJsonObject {
            const TargetPane t = resolvePane(windows, args);
            if (!t.backend || !t.fileOps) {
                return noWindowError(t);
            }
            QString folder = expandUserPath(args.value(QStringLiteral("folder")).toString());
            if (folder.isEmpty()) {
                folder = t.backend->path();
            }
            t.fileOps->openTerminal(folder);
            return QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("folder"), folder}};
        });

    server->registerTool(
        QStringLiteral("preview_item"),
        QStringLiteral("Toggle Folio's Spacebar Quick Preview window on a file path"),
        QJsonObject{
            {QStringLiteral("type"), QStringLiteral("object")},
            {QStringLiteral("required"), QJsonArray{QStringLiteral("path")}},
            {QStringLiteral("properties"),
             QJsonObject{
                 {QStringLiteral("path"),
                  QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}},
                 {QStringLiteral("window_index"),
                  QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}}},
             }},
        },
        mutating,
        [windows](const QJsonObject &args) -> QJsonObject {
            const TargetPane t = resolvePane(windows, args);
            if (!t.backend) {
                return noWindowError(t);
            }
            const QString path = expandUserPath(args.value(QStringLiteral("path")).toString());
            t.backend->togglePreview(path);
            return QJsonObject{{QStringLiteral("ok"), true},
                               {QStringLiteral("path"), path},
                               {QStringLiteral("previewing"), t.backend->previewing()}};
        });

    // -------------------------------------------------------------------------
    // Native File Operations (with Ctrl+Z Undo / Redo)
    // -------------------------------------------------------------------------

    server->registerTool(
        QStringLiteral("create_folder"),
        QStringLiteral("Create a new folder in the active Folio directory (or specified folder) using Folio's native FileOps with undo support"),
        QJsonObject{
            {QStringLiteral("type"), QStringLiteral("object")},
            {QStringLiteral("required"), QJsonArray{QStringLiteral("name")}},
            {QStringLiteral("properties"),
             QJsonObject{
                 {QStringLiteral("name"),
                  QJsonObject{{QStringLiteral("type"), QStringLiteral("string")},
                              {QStringLiteral("description"),
                               QStringLiteral("New folder name (must not contain path separators)")}}},
                 {QStringLiteral("folder"),
                  QJsonObject{{QStringLiteral("type"), QStringLiteral("string")},
                              {QStringLiteral("description"),
                               QStringLiteral("Optional parent directory; defaults to the currently open Folio folder")}}},
             }},
        },
        mutating,
        [windows](const QJsonObject &args) -> QJsonObject {
            Backend *b = windows->latest();
            FileOps *ops = windows->latestFileOps();
            if (!b || !ops) {
                return QJsonObject{{QStringLiteral("ok"), false},
                                   {QStringLiteral("error"), QStringLiteral("no open Folio window")}};
            }
            const QString name = args.value(QStringLiteral("name")).toString().trimmed();
            if (name.isEmpty() || name == QStringLiteral(".") || name == QStringLiteral("..") ||
                name.contains(QLatin1Char('/')) || name.contains(QLatin1Char('\\'))) {
                return QJsonObject{{QStringLiteral("ok"), false},
                                   {QStringLiteral("error"), QStringLiteral("invalid folder name")}};
            }
            QString folder = expandUserPath(args.value(QStringLiteral("folder")).toString());
            if (folder.isEmpty()) {
                folder = b->path();
            }
            const QString err = ops->createFolder(folder, name);
            if (!err.isEmpty()) {
                return QJsonObject{{QStringLiteral("ok"), false}, {QStringLiteral("error"), err}};
            }
            if (folder == b->path() && b->folder()) {
                b->expectSelection(name);
                b->folder()->reload();
            }
            return QJsonObject{
                {QStringLiteral("ok"), true},
                {QStringLiteral("path"), QDir(folder).filePath(name)},
                {QStringLiteral("name"), name},
            };
        });

    server->registerTool(
        QStringLiteral("create_file"),
        QStringLiteral("Create a new file in the active Folio directory (or specified folder) without overwriting existing files"),
        QJsonObject{
            {QStringLiteral("type"), QStringLiteral("object")},
            {QStringLiteral("required"), QJsonArray{QStringLiteral("name")}},
            {QStringLiteral("properties"),
             QJsonObject{
                 {QStringLiteral("name"),
                  QJsonObject{{QStringLiteral("type"), QStringLiteral("string")},
                              {QStringLiteral("description"),
                               QStringLiteral("New file name (must not contain path separators)")}}},
                 {QStringLiteral("folder"),
                  QJsonObject{{QStringLiteral("type"), QStringLiteral("string")},
                              {QStringLiteral("description"),
                               QStringLiteral("Optional parent directory; defaults to the currently open Folio folder")}}},
                 {QStringLiteral("content"),
                  QJsonObject{{QStringLiteral("type"), QStringLiteral("string")},
                              {QStringLiteral("description"),
                               QStringLiteral("Optional initial UTF-8 text content (default empty)")}}},
             }},
        },
        mutating,
        [windows](const QJsonObject &args) -> QJsonObject {
            Backend *b = windows->latest();
            if (!b) {
                return QJsonObject{{QStringLiteral("ok"), false},
                                   {QStringLiteral("error"), QStringLiteral("no open Folio window")}};
            }
            const QString name = args.value(QStringLiteral("name")).toString().trimmed();
            if (name.isEmpty() || name == QStringLiteral(".") || name == QStringLiteral("..") ||
                name.contains(QLatin1Char('/')) || name.contains(QLatin1Char('\\'))) {
                return QJsonObject{{QStringLiteral("ok"), false},
                                   {QStringLiteral("error"), QStringLiteral("invalid file name")}};
            }
            QString folder = expandUserPath(args.value(QStringLiteral("folder")).toString());
            if (folder.isEmpty()) {
                folder = b->path();
            }
            const QFileInfo dirInfo(folder);
            if (!dirInfo.exists() || !dirInfo.isDir()) {
                return QJsonObject{{QStringLiteral("ok"), false},
                                   {QStringLiteral("error"), QStringLiteral("target folder does not exist")}};
            }
            const QString fullPath = QDir(folder).filePath(name);
            QFile file(fullPath);
            if (!file.open(QIODevice::WriteOnly | QIODevice::NewOnly)) {
                return QJsonObject{
                    {QStringLiteral("ok"), false},
                    {QStringLiteral("error"),
                     file.exists() ? QStringLiteral("file already exists (refusing to overwrite)")
                                   : file.errorString()},
                };
            }
            const QByteArray bytes = args.value(QStringLiteral("content")).toString().toUtf8();
            if (!bytes.isEmpty() && file.write(bytes) != bytes.size()) {
                const QString writeErr = file.errorString();
                file.close();
                return QJsonObject{{QStringLiteral("ok"), false}, {QStringLiteral("error"), writeErr}};
            }
            file.close();
            if (folder == b->path() && b->folder()) {
                b->expectSelection(name);
                b->folder()->reload();
            }
            return QJsonObject{
                {QStringLiteral("ok"), true},
                {QStringLiteral("path"), fullPath},
                {QStringLiteral("name"), name},
                {QStringLiteral("bytes_written"), bytes.size()},
            };
        });

    server->registerTool(
        QStringLiteral("rename_item"),
        QStringLiteral("Rename a file or folder using Folio's native FileOps with undo support"),
        QJsonObject{
            {QStringLiteral("type"), QStringLiteral("object")},
            {QStringLiteral("required"),
             QJsonArray{QStringLiteral("path"), QStringLiteral("new_name")}},
            {QStringLiteral("properties"),
             QJsonObject{
                 {QStringLiteral("path"),
                  QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}},
                 {QStringLiteral("new_name"),
                  QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}},
             }},
        },
        mutating,
        [windows](const QJsonObject &args) -> QJsonObject {
            Backend *b = windows->latest();
            FileOps *ops = windows->latestFileOps();
            if (!b || !ops) {
                return QJsonObject{{QStringLiteral("ok"), false},
                                   {QStringLiteral("error"), QStringLiteral("no open Folio window")}};
            }
            const QString path = expandUserPath(args.value(QStringLiteral("path")).toString());
            const QString newName = args.value(QStringLiteral("new_name")).toString().trimmed();
            const QString err = ops->rename(path, newName);
            if (!err.isEmpty()) {
                return QJsonObject{{QStringLiteral("ok"), false}, {QStringLiteral("error"), err}};
            }
            if (b->folder()) {
                b->expectSelection(newName);
                b->folder()->reload();
            }
            return QJsonObject{
                {QStringLiteral("ok"), true},
                {QStringLiteral("path"), QFileInfo(path).dir().filePath(newName)},
            };
        });

    server->registerTool(
        QStringLiteral("duplicate_item"),
        QStringLiteral("Create a duplicate copy of a file or folder beside the original"),
        QJsonObject{
            {QStringLiteral("type"), QStringLiteral("object")},
            {QStringLiteral("required"), QJsonArray{QStringLiteral("path")}},
            {QStringLiteral("properties"),
             QJsonObject{
                 {QStringLiteral("path"),
                  QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}},
             }},
        },
        mutating,
        [windows](const QJsonObject &args) -> QJsonObject {
            FileOps *ops = windows->latestFileOps();
            if (!ops) {
                return QJsonObject{{QStringLiteral("ok"), false},
                                   {QStringLiteral("error"), QStringLiteral("no open Folio window")}};
            }
            const QString path = expandUserPath(args.value(QStringLiteral("path")).toString());
            ops->duplicate(path);
            return QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("path"), path}};
        });

    server->registerTool(
        QStringLiteral("copy_items"),
        QStringLiteral("Copy one or more files/folders to the clipboard for pasting"),
        QJsonObject{
            {QStringLiteral("type"), QStringLiteral("object")},
            {QStringLiteral("required"), QJsonArray{QStringLiteral("paths")}},
            {QStringLiteral("properties"),
             QJsonObject{
                 {QStringLiteral("paths"),
                  QJsonObject{{QStringLiteral("type"), QStringLiteral("array")},
                              {QStringLiteral("items"),
                               QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}}}},
             }},
        },
        mutating,
        [windows](const QJsonObject &args) -> QJsonObject {
            FileOps *ops = windows->latestFileOps();
            if (!ops) {
                return QJsonObject{{QStringLiteral("ok"), false},
                                   {QStringLiteral("error"), QStringLiteral("no open Folio window")}};
            }
            const QStringList paths = extractPaths(args);
            if (paths.isEmpty()) {
                return QJsonObject{{QStringLiteral("ok"), false},
                                   {QStringLiteral("error"), QStringLiteral("paths must not be empty")}};
            }
            ops->copy(paths);
            return QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("count"), paths.size()}};
        });

    server->registerTool(
        QStringLiteral("cut_items"),
        QStringLiteral("Cut one or more files/folders to the clipboard so paste_items moves them"),
        QJsonObject{
            {QStringLiteral("type"), QStringLiteral("object")},
            {QStringLiteral("required"), QJsonArray{QStringLiteral("paths")}},
            {QStringLiteral("properties"),
             QJsonObject{
                 {QStringLiteral("paths"),
                  QJsonObject{{QStringLiteral("type"), QStringLiteral("array")},
                              {QStringLiteral("items"),
                               QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}}}},
             }},
        },
        mutating,
        [windows](const QJsonObject &args) -> QJsonObject {
            FileOps *ops = windows->latestFileOps();
            if (!ops) {
                return QJsonObject{{QStringLiteral("ok"), false},
                                   {QStringLiteral("error"), QStringLiteral("no open Folio window")}};
            }
            const QStringList paths = extractPaths(args);
            if (paths.isEmpty()) {
                return QJsonObject{{QStringLiteral("ok"), false},
                                   {QStringLiteral("error"), QStringLiteral("paths must not be empty")}};
            }
            ops->cut(paths);
            return QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("count"), paths.size()}};
        });

    server->registerTool(
        QStringLiteral("paste_items"),
        QStringLiteral("Paste copied or cut files from the clipboard into the active (or specified) folder"),
        QJsonObject{
            {QStringLiteral("type"), QStringLiteral("object")},
            {QStringLiteral("properties"),
             QJsonObject{
                 {QStringLiteral("folder"),
                  QJsonObject{{QStringLiteral("type"), QStringLiteral("string")},
                              {QStringLiteral("description"),
                               QStringLiteral("Destination folder (defaults to active Folio folder)")}}},
             }},
        },
        mutating,
        [windows](const QJsonObject &args) -> QJsonObject {
            Backend *b = windows->latest();
            FileOps *ops = windows->latestFileOps();
            if (!b || !ops) {
                return QJsonObject{{QStringLiteral("ok"), false},
                                   {QStringLiteral("error"), QStringLiteral("no open Folio window")}};
            }
            if (!ops->canPaste()) {
                return QJsonObject{{QStringLiteral("ok"), false},
                                   {QStringLiteral("error"), QStringLiteral("clipboard has no files to paste")}};
            }
            QString folder = expandUserPath(args.value(QStringLiteral("folder")).toString());
            if (folder.isEmpty()) {
                folder = b->path();
            }
            ops->paste(folder);
            return QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("folder"), folder}};
        });

    server->registerTool(
        QStringLiteral("compress_items"),
        QStringLiteral("Compress one or more files/folders into a .zip archive beside them"),
        QJsonObject{
            {QStringLiteral("type"), QStringLiteral("object")},
            {QStringLiteral("required"), QJsonArray{QStringLiteral("paths")}},
            {QStringLiteral("properties"),
             QJsonObject{
                 {QStringLiteral("paths"),
                  QJsonObject{{QStringLiteral("type"), QStringLiteral("array")},
                              {QStringLiteral("items"),
                               QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}}}},
             }},
        },
        mutating,
        [windows](const QJsonObject &args) -> QJsonObject {
            FileOps *ops = windows->latestFileOps();
            if (!ops) {
                return QJsonObject{{QStringLiteral("ok"), false},
                                   {QStringLiteral("error"), QStringLiteral("no open Folio window")}};
            }
            const QStringList paths = extractPaths(args);
            if (paths.isEmpty()) {
                return QJsonObject{{QStringLiteral("ok"), false},
                                   {QStringLiteral("error"), QStringLiteral("paths must not be empty")}};
            }
            ops->compress(paths);
            return QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("count"), paths.size()}};
        });

    server->registerTool(
        QStringLiteral("extract_archives"),
        QStringLiteral("Extract one or more archives (.zip, .tar.*, .7z, .rar) beside themselves"),
        QJsonObject{
            {QStringLiteral("type"), QStringLiteral("object")},
            {QStringLiteral("required"), QJsonArray{QStringLiteral("paths")}},
            {QStringLiteral("properties"),
             QJsonObject{
                 {QStringLiteral("paths"),
                  QJsonObject{{QStringLiteral("type"), QStringLiteral("array")},
                              {QStringLiteral("items"),
                               QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}}}},
             }},
        },
        mutating,
        [windows](const QJsonObject &args) -> QJsonObject {
            FileOps *ops = windows->latestFileOps();
            if (!ops) {
                return QJsonObject{{QStringLiteral("ok"), false},
                                   {QStringLiteral("error"), QStringLiteral("no open Folio window")}};
            }
            const QStringList paths = extractPaths(args);
            if (paths.isEmpty() || !ops->canExtract(paths)) {
                return QJsonObject{{QStringLiteral("ok"), false},
                                   {QStringLiteral("error"),
                                    QStringLiteral("paths must be non-empty supported archives")}};
            }
            ops->extract(paths);
            return QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("count"), paths.size()}};
        });

    server->registerTool(
        QStringLiteral("undo"),
        QStringLiteral("Undo the most recent file operation made in Folio"),
        QJsonObject{{QStringLiteral("type"), QStringLiteral("object")}},
        mutating,
        [windows](const QJsonObject &) -> QJsonObject {
            FileOps *ops = windows->latestFileOps();
            if (!ops) {
                return QJsonObject{{QStringLiteral("ok"), false},
                                   {QStringLiteral("error"), QStringLiteral("no open Folio window")}};
            }
            const QString label = ops->undoName();
            if (label.isEmpty()) {
                return QJsonObject{{QStringLiteral("ok"), false},
                                   {QStringLiteral("error"), QStringLiteral("nothing to undo")}};
            }
            ops->undo();
            return QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("undone"), label}};
        });

    server->registerTool(
        QStringLiteral("redo"),
        QStringLiteral("Redo the most recently undone file operation in Folio"),
        QJsonObject{{QStringLiteral("type"), QStringLiteral("object")}},
        mutating,
        [windows](const QJsonObject &) -> QJsonObject {
            FileOps *ops = windows->latestFileOps();
            if (!ops) {
                return QJsonObject{{QStringLiteral("ok"), false},
                                   {QStringLiteral("error"), QStringLiteral("no open Folio window")}};
            }
            ops->redo();
            return QJsonObject{{QStringLiteral("ok"), true}};
        });

    server->registerTool(
        QStringLiteral("trash_items"),
        QStringLiteral("Move one or more files or folders to the system Trash (destructive)"),
        QJsonObject{
            {QStringLiteral("type"), QStringLiteral("object")},
            {QStringLiteral("required"), QJsonArray{QStringLiteral("paths")}},
            {QStringLiteral("properties"),
             QJsonObject{
                 {QStringLiteral("paths"),
                  QJsonObject{{QStringLiteral("type"), QStringLiteral("array")},
                              {QStringLiteral("items"),
                               QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}}}},
             }},
        },
        destructive,
        [windows](const QJsonObject &args) -> QJsonObject {
            FileOps *ops = windows->latestFileOps();
            if (!ops) {
                return QJsonObject{{QStringLiteral("ok"), false},
                                   {QStringLiteral("error"), QStringLiteral("no open Folio window")}};
            }
            const QStringList paths = extractPaths(args);
            if (paths.isEmpty()) {
                return QJsonObject{{QStringLiteral("ok"), false},
                                   {QStringLiteral("error"), QStringLiteral("paths must not be empty")}};
            }
            ops->trash(paths);
            return QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("count"), paths.size()}};
        });

    server->registerTool(
        QStringLiteral("restore_from_trash"),
        QStringLiteral("Restore one or more trashed files/folders back to their original locations"),
        QJsonObject{
            {QStringLiteral("type"), QStringLiteral("object")},
            {QStringLiteral("required"), QJsonArray{QStringLiteral("paths")}},
            {QStringLiteral("properties"),
             QJsonObject{
                 {QStringLiteral("paths"),
                  QJsonObject{{QStringLiteral("type"), QStringLiteral("array")},
                              {QStringLiteral("items"),
                               QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}}}},
             }},
        },
        mutating,
        [windows](const QJsonObject &args) -> QJsonObject {
            FileOps *ops = windows->latestFileOps();
            if (!ops) {
                return QJsonObject{{QStringLiteral("ok"), false},
                                   {QStringLiteral("error"), QStringLiteral("no open Folio window")}};
            }
            const QStringList paths = extractPaths(args);
            if (paths.isEmpty()) {
                return QJsonObject{{QStringLiteral("ok"), false},
                                   {QStringLiteral("error"), QStringLiteral("paths must not be empty")}};
            }
            ops->restore(paths);
            return QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("count"), paths.size()}};
        });

    server->registerTool(
        QStringLiteral("empty_trash"),
        QStringLiteral("Permanently empty the system Trash (destructive)"),
        QJsonObject{{QStringLiteral("type"), QStringLiteral("object")}},
        destructive,
        [windows](const QJsonObject &) -> QJsonObject {
            FileOps *ops = windows->latestFileOps();
            if (!ops) {
                return QJsonObject{{QStringLiteral("ok"), false},
                                   {QStringLiteral("error"), QStringLiteral("no open Folio window")}};
            }
            const int count = ops->trashCount();
            ops->emptyTrash();
            return QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("previous_count"), count}};
        });

    // -------------------------------------------------------------------------
    // Sidebar Places & Plugins
    // -------------------------------------------------------------------------

    server->registerTool(
        QStringLiteral("list_places"),
        QStringLiteral("List Folio sidebar places, pinned bookmarks, views, and attached devices"),
        QJsonObject{{QStringLiteral("type"), QStringLiteral("object")}},
        readOnly,
        [windows](const QJsonObject &) -> QJsonObject {
            Places *places = windows->places();
            if (!places) {
                return QJsonObject{{QStringLiteral("ok"), false},
                                   {QStringLiteral("error"), QStringLiteral("places unavailable")}};
            }
            return QJsonObject{
                {QStringLiteral("ok"), true},
                {QStringLiteral("home"), places->home()},
                {QStringLiteral("places"), variantToJson(places->places())},
                {QStringLiteral("pinned"), variantToJson(places->pinned())},
                {QStringLiteral("views"), variantToJson(places->views())},
                {QStringLiteral("devices"), variantToJson(places->devices())},
            };
        });

    server->registerTool(
        QStringLiteral("pin_folder"),
        QStringLiteral("Pin a folder to Folio's sidebar bookmarks"),
        QJsonObject{
            {QStringLiteral("type"), QStringLiteral("object")},
            {QStringLiteral("required"), QJsonArray{QStringLiteral("path")}},
            {QStringLiteral("properties"),
             QJsonObject{
                 {QStringLiteral("path"),
                  QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}},
             }},
        },
        mutating,
        [windows](const QJsonObject &args) -> QJsonObject {
            Places *places = windows->places();
            if (!places) {
                return QJsonObject{{QStringLiteral("ok"), false},
                                   {QStringLiteral("error"), QStringLiteral("places unavailable")}};
            }
            const QString path = expandUserPath(args.value(QStringLiteral("path")).toString());
            const QString err = places->pin(path);
            if (!err.isEmpty()) {
                return QJsonObject{{QStringLiteral("ok"), false}, {QStringLiteral("error"), err}};
            }
            return QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("path"), path}};
        });

    server->registerTool(
        QStringLiteral("unpin_folder"),
        QStringLiteral("Remove a pinned folder from Folio's sidebar bookmarks"),
        QJsonObject{
            {QStringLiteral("type"), QStringLiteral("object")},
            {QStringLiteral("required"), QJsonArray{QStringLiteral("path")}},
            {QStringLiteral("properties"),
             QJsonObject{
                 {QStringLiteral("path"),
                  QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}},
             }},
        },
        mutating,
        [windows](const QJsonObject &args) -> QJsonObject {
            Places *places = windows->places();
            if (!places) {
                return QJsonObject{{QStringLiteral("ok"), false},
                                   {QStringLiteral("error"), QStringLiteral("places unavailable")}};
            }
            const QString path = expandUserPath(args.value(QStringLiteral("path")).toString());
            places->unpin(path);
            return QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("path"), path}};
        });

    server->registerTool(
        QStringLiteral("list_plugin_actions"),
        QStringLiteral("List available Folio plugin actions (Dropbox, LocalSend, Tailscale, Transcode) for given paths or current selection"),
        QJsonObject{
            {QStringLiteral("type"), QStringLiteral("object")},
            {QStringLiteral("properties"),
             QJsonObject{
                 {QStringLiteral("paths"),
                  QJsonObject{{QStringLiteral("type"), QStringLiteral("array")},
                              {QStringLiteral("items"),
                               QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}}}},
             }},
        },
        readOnly,
        [windows](const QJsonObject &args) -> QJsonObject {
            Plugins *plugins = windows->plugins();
            if (!plugins) {
                return QJsonObject{{QStringLiteral("ok"), false},
                                   {QStringLiteral("error"), QStringLiteral("plugins unavailable")}};
            }
            QStringList paths = extractPaths(args);
            if (paths.isEmpty()) {
                if (Backend *b = windows->latest(); b && b->folder()) {
                    paths = b->folder()->selectedPaths();
                }
            }
            return QJsonObject{
                {QStringLiteral("ok"), true},
                {QStringLiteral("paths"), QJsonArray::fromStringList(paths)},
                {QStringLiteral("actions"), variantToJson(plugins->actionsFor(paths))},
                {QStringLiteral("sections"), variantToJson(plugins->sections())},
            };
        });

    server->registerTool(
        QStringLiteral("run_plugin_action"),
        QStringLiteral("Run a Folio plugin action on one or more paths (discover plugin/action IDs with list_plugin_actions)"),
        QJsonObject{
            {QStringLiteral("type"), QStringLiteral("object")},
            {QStringLiteral("required"),
             QJsonArray{QStringLiteral("plugin"), QStringLiteral("action"), QStringLiteral("paths")}},
            {QStringLiteral("properties"),
             QJsonObject{
                 {QStringLiteral("plugin"),
                  QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}},
                 {QStringLiteral("action"),
                  QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}},
                 {QStringLiteral("paths"),
                  QJsonObject{{QStringLiteral("type"), QStringLiteral("array")},
                              {QStringLiteral("items"),
                               QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}}}},
                 {QStringLiteral("target"),
                  QJsonObject{{QStringLiteral("type"), QStringLiteral("string")},
                              {QStringLiteral("description"),
                               QStringLiteral("Optional submenu target ID (e.g. a device/peer ID)")}}},
             }},
        },
        mutating,
        [windows](const QJsonObject &args) -> QJsonObject {
            Backend *b = windows->latest();
            if (!b) {
                return QJsonObject{{QStringLiteral("ok"), false},
                                   {QStringLiteral("error"), QStringLiteral("no open Folio window")}};
            }
            const QString plugin = args.value(QStringLiteral("plugin")).toString();
            const QString action = args.value(QStringLiteral("action")).toString();
            const QStringList paths = extractPaths(args);
            const QString target = args.value(QStringLiteral("target")).toString();
            if (plugin.isEmpty() || action.isEmpty() || paths.isEmpty()) {
                return QJsonObject{{QStringLiteral("ok"), false},
                                   {QStringLiteral("error"),
                                    QStringLiteral("plugin, action, and paths are required")}};
            }
            b->perform(plugin, action, paths, target);
            return QJsonObject{{QStringLiteral("ok"), true},
                               {QStringLiteral("plugin"), plugin},
                               {QStringLiteral("action"), action},
                               {QStringLiteral("count"), paths.size()}};
        });

    // -------------------------------------------------------------------------
    // File Details, Jobs, Clashes, Drives, Permissions, Tree & Window Control
    // -------------------------------------------------------------------------

    server->registerTool(
        QStringLiteral("describe_item"),
        QStringLiteral("Inspect rich file/folder metadata (MIME type, size, permissions, trash origin, and Folio details panel)"),
        QJsonObject{
            {QStringLiteral("type"), QStringLiteral("object")},
            {QStringLiteral("required"), QJsonArray{QStringLiteral("path")}},
            {QStringLiteral("properties"),
             QJsonObject{
                 {QStringLiteral("path"),
                  QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}},
                 {QStringLiteral("window_index"),
                  QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}}},
             }},
        },
        readOnly,
        [windows](const QJsonObject &args) -> QJsonObject {
            const TargetPane t = resolvePane(windows, args);
            if (!t.backend) {
                return noWindowError(t);
            }
            const QString path = expandUserPath(args.value(QStringLiteral("path")).toString());
            const QFileInfo fi(path);
            if (!fi.exists() && !fi.isSymLink()) {
                return QJsonObject{{QStringLiteral("ok"), false},
                                   {QStringLiteral("error"), QStringLiteral("path does not exist")}};
            }
            QMimeDatabase mimes;
            const FolderModel::Entry entry = FolderModel::entryFor(fi, mimes);
            const bool inTrash = FileOps::inTrash(path);
            t.backend->describe(FolderModel::toMap(entry), inTrash);

            QJsonObject out{
                {QStringLiteral("ok"), true},
                {QStringLiteral("path"), path},
                {QStringLiteral("name"), entry.name},
                {QStringLiteral("is_dir"), entry.isDir},
                {QStringLiteral("size"), entry.size},
                {QStringLiteral("kind"), entry.kind},
                {QStringLiteral("mime"), entry.mime},
                {QStringLiteral("type_name"), FolderModel::typeName(entry.mime)},
                {QStringLiteral("modified"), entry.modified.toString(Qt::ISODate)},
                {QStringLiteral("executable"), fi.isExecutable()},
                {QStringLiteral("symlink"), fi.isSymLink()},
                {QStringLiteral("in_trash"), inTrash},
                {QStringLiteral("describing"), t.backend->describing()},
                {QStringLiteral("details"), variantToJson(t.backend->details())},
            };
            if (inTrash) {
                out[QStringLiteral("original_path")] = FileOps::originalPath(path);
                out[QStringLiteral("deleted_at")] =
                    FileOps::deletedAt(path).toString(Qt::ISODate);
            }
            return out;
        });

    server->registerTool(
        QStringLiteral("get_jobs"),
        QStringLiteral("Inspect active file-transfer progress, queued copy/move jobs, and any active filename clash prompt"),
        QJsonObject{{QStringLiteral("type"), QStringLiteral("object")},
                    {QStringLiteral("properties"), paneProps}},
        readOnly,
        [windows](const QJsonObject &args) -> QJsonObject {
            const TargetPane t = resolvePane(windows, args);
            if (!t.fileOps) {
                return noWindowError(t);
            }
            return QJsonObject{
                {QStringLiteral("ok"), true},
                {QStringLiteral("busy"), t.fileOps->busy()},
                {QStringLiteral("progress"), t.fileOps->progress()},
                {QStringLiteral("queued"), t.fileOps->queued()},
                {QStringLiteral("queue"), QJsonArray::fromStringList(t.fileOps->queue())},
                {QStringLiteral("clash"), variantToJson(t.fileOps->clash())},
                {QStringLiteral("undo_name"), t.fileOps->undoName()},
            };
        });

    server->registerTool(
        QStringLiteral("cancel_job"),
        QStringLiteral("Cancel the currently running file job, or dequeue a specific waiting job by index"),
        QJsonObject{
            {QStringLiteral("type"), QStringLiteral("object")},
            {QStringLiteral("properties"),
             QJsonObject{
                 {QStringLiteral("queue_index"),
                  QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")},
                              {QStringLiteral("description"),
                               QStringLiteral("Optional 0-based index in queue to cancel before it starts; omit to cancel active job")}}},
                 {QStringLiteral("window_index"),
                  QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}}},
             }},
        },
        mutating,
        [windows](const QJsonObject &args) -> QJsonObject {
            const TargetPane t = resolvePane(windows, args);
            if (!t.fileOps) {
                return noWindowError(t);
            }
            if (args.contains(QStringLiteral("queue_index"))) {
                const int idx = args.value(QStringLiteral("queue_index")).toInt(-1);
                t.fileOps->dequeue(idx);
                return QJsonObject{{QStringLiteral("ok"), true},
                                   {QStringLiteral("dequeued_index"), idx}};
            }
            t.fileOps->cancel();
            return QJsonObject{{QStringLiteral("ok"), true},
                               {QStringLiteral("cancelled_active"), true}};
        });

    server->registerTool(
        QStringLiteral("clear_queue"),
        QStringLiteral("Clear all waiting copy/move jobs in Folio's queue (active job continues)"),
        QJsonObject{{QStringLiteral("type"), QStringLiteral("object")},
                    {QStringLiteral("properties"), paneProps}},
        mutating,
        [windows](const QJsonObject &args) -> QJsonObject {
            const TargetPane t = resolvePane(windows, args);
            if (!t.fileOps) {
                return noWindowError(t);
            }
            const int prev = t.fileOps->queued();
            t.fileOps->clearQueue();
            return QJsonObject{{QStringLiteral("ok"), true},
                               {QStringLiteral("cleared_count"), prev}};
        });

    server->registerTool(
        QStringLiteral("resolve_clash"),
        QStringLiteral("Answer an active filename collision prompt ('replace', 'skip', 'both', or 'cancel')"),
        QJsonObject{
            {QStringLiteral("type"), QStringLiteral("object")},
            {QStringLiteral("required"), QJsonArray{QStringLiteral("choice")}},
            {QStringLiteral("properties"),
             QJsonObject{
                 {QStringLiteral("choice"),
                  QJsonObject{{QStringLiteral("type"), QStringLiteral("string")},
                              {QStringLiteral("enum"),
                               QJsonArray{QStringLiteral("replace"), QStringLiteral("skip"),
                                          QStringLiteral("both"), QStringLiteral("cancel")}}}},
                 {QStringLiteral("for_all"),
                  QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")},
                              {QStringLiteral("description"),
                               QStringLiteral("Apply this choice to remaining collisions (default false)")}}},
                 {QStringLiteral("window_index"),
                  QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}}},
             }},
        },
        mutating,
        [windows](const QJsonObject &args) -> QJsonObject {
            const TargetPane t = resolvePane(windows, args);
            if (!t.fileOps) {
                return noWindowError(t);
            }
            if (t.fileOps->clash().isEmpty()) {
                return QJsonObject{{QStringLiteral("ok"), false},
                                   {QStringLiteral("error"), QStringLiteral("no active filename clash")}};
            }
            const QString choice = args.value(QStringLiteral("choice")).toString().toLower();
            if (choice == QStringLiteral("cancel")) {
                t.fileOps->dropClash();
            } else {
                t.fileOps->answerClash(choice, args.value(QStringLiteral("for_all")).toBool(false));
            }
            return QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("choice"), choice}};
        });

    server->registerTool(
        QStringLiteral("mount_drive"),
        QStringLiteral("Mount an unmounted drive listed in list_places (by its 'volume' object path)"),
        QJsonObject{
            {QStringLiteral("type"), QStringLiteral("object")},
            {QStringLiteral("required"), QJsonArray{QStringLiteral("volume")}},
            {QStringLiteral("properties"),
             QJsonObject{
                 {QStringLiteral("volume"),
                  QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}},
                 {QStringLiteral("identity"),
                  QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}},
                 {QStringLiteral("volume_key"),
                  QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}},
             }},
        },
        mutating,
        [windows](const QJsonObject &args) -> QJsonObject {
            Places *places = windows->places();
            if (!places) {
                return QJsonObject{{QStringLiteral("ok"), false},
                                   {QStringLiteral("error"), QStringLiteral("places unavailable")}};
            }
            const QString vol = args.value(QStringLiteral("volume")).toString();
            places->mount(vol, args.value(QStringLiteral("identity")).toString(),
                          args.value(QStringLiteral("volume_key")).toString());
            return QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("volume"), vol}};
        });

    server->registerTool(
        QStringLiteral("eject_drive"),
        QStringLiteral("Safely leave and eject/unmount a mounted drive at path"),
        QJsonObject{
            {QStringLiteral("type"), QStringLiteral("object")},
            {QStringLiteral("required"),
             QJsonArray{QStringLiteral("path"), QStringLiteral("identity")}},
            {QStringLiteral("properties"),
             QJsonObject{
                 {QStringLiteral("path"),
                  QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}},
                 {QStringLiteral("identity"),
                  QJsonObject{{QStringLiteral("type"), QStringLiteral("string")},
                              {QStringLiteral("description"),
                               QStringLiteral("Drive identity string from list_places")}}},
             }},
        },
        mutating,
        [windows](const QJsonObject &args) -> QJsonObject {
            Places *places = windows->places();
            if (!places) {
                return QJsonObject{{QStringLiteral("ok"), false},
                                   {QStringLiteral("error"), QStringLiteral("places unavailable")}};
            }
            const QString path = expandUserPath(args.value(QStringLiteral("path")).toString());
            const QString identity = args.value(QStringLiteral("identity")).toString();
            places->leave(path);
            places->eject(path, identity);
            return QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("path"), path}};
        });

    server->registerTool(
        QStringLiteral("get_mount_prompt"),
        QStringLiteral("Inspect any active remote-share (SFTP/SMB) mount question or connection prompt"),
        QJsonObject{{QStringLiteral("type"), QStringLiteral("object")},
                    {QStringLiteral("properties"), paneProps}},
        readOnly,
        [windows](const QJsonObject &args) -> QJsonObject {
            const TargetPane t = resolvePane(windows, args);
            if (!t.backend || !t.backend->mounter()) {
                return noWindowError(t);
            }
            Mounter *m = t.backend->mounter();
            return QJsonObject{
                {QStringLiteral("ok"), true},
                {QStringLiteral("busy"), m->busy()},
                {QStringLiteral("asking"), m->asking()},
                {QStringLiteral("prompt"), m->prompt()},
                {QStringLiteral("user"), m->user()},
                {QStringLiteral("needs_domain"), m->needsDomain()},
                {QStringLiteral("domain"), m->domain()},
                {QStringLiteral("guest_allowed"), m->guestAllowed()},
                {QStringLiteral("choices"), QJsonArray::fromStringList(m->choices())},
            };
        });

    server->registerTool(
        QStringLiteral("answer_mount_prompt"),
        QStringLiteral("Answer a non-password remote-mount prompt (guest connect, multiple-choice index, or cancel)"),
        QJsonObject{
            {QStringLiteral("type"), QStringLiteral("object")},
            {QStringLiteral("properties"),
             QJsonObject{
                 {QStringLiteral("guest"),
                  QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")}}},
                 {QStringLiteral("choice"),
                  QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")},
                              {QStringLiteral("description"),
                               QStringLiteral("0-based index into get_mount_prompt choices")}}},
                 {QStringLiteral("cancel"),
                  QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")}}},
                 {QStringLiteral("window_index"),
                  QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}}},
             }},
        },
        mutating,
        [windows](const QJsonObject &args) -> QJsonObject {
            const TargetPane t = resolvePane(windows, args);
            if (!t.backend || !t.backend->mounter()) {
                return noWindowError(t);
            }
            Mounter *m = t.backend->mounter();
            if (!m->asking()) {
                return QJsonObject{{QStringLiteral("ok"), false},
                                   {QStringLiteral("error"), QStringLiteral("no active mount prompt")}};
            }
            if (args.value(QStringLiteral("cancel")).toBool(false)) {
                m->cancel();
                return QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("action"), QStringLiteral("cancel")}};
            }
            if (args.value(QStringLiteral("guest")).toBool(false)) {
                m->connectAsGuest();
                return QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("action"), QStringLiteral("guest")}};
            }
            if (args.contains(QStringLiteral("choice"))) {
                const int idx = args.value(QStringLiteral("choice")).toInt(-1);
                m->choose(idx);
                return QJsonObject{{QStringLiteral("ok"), true},
                                   {QStringLiteral("action"), QStringLiteral("choice")},
                                   {QStringLiteral("choice"), idx}};
            }
            return QJsonObject{{QStringLiteral("ok"), false},
                               {QStringLiteral("error"), QStringLiteral("specify guest, choice, or cancel")}};
        });

    server->registerTool(
        QStringLiteral("set_executable"),
        QStringLiteral("Toggle executable permission (chmod +x / -x) on one or more regular files"),
        QJsonObject{
            {QStringLiteral("type"), QStringLiteral("object")},
            {QStringLiteral("required"),
             QJsonArray{QStringLiteral("paths"), QStringLiteral("executable")}},
            {QStringLiteral("properties"),
             QJsonObject{
                 {QStringLiteral("paths"),
                  QJsonObject{{QStringLiteral("type"), QStringLiteral("array")},
                              {QStringLiteral("items"),
                               QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}}}},
                 {QStringLiteral("executable"),
                  QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")}}},
             }},
        },
        mutating,
        [windows](const QJsonObject &args) -> QJsonObject {
            FileOps *ops = windows->latestFileOps();
            if (!ops) {
                return QJsonObject{{QStringLiteral("ok"), false},
                                   {QStringLiteral("error"), QStringLiteral("no open Folio window")}};
            }
            const QStringList paths = extractPaths(args);
            if (paths.isEmpty() || !ops->canSetExecutable(paths)) {
                return QJsonObject{{QStringLiteral("ok"), false},
                                   {QStringLiteral("error"),
                                    QStringLiteral("paths must be owned regular files")}};
            }
            const bool on = args.value(QStringLiteral("executable")).toBool();
            ops->setExecutable(paths, on);
            return QJsonObject{{QStringLiteral("ok"), true},
                               {QStringLiteral("count"), paths.size()},
                               {QStringLiteral("executable"), on}};
        });

    server->registerTool(
        QStringLiteral("set_default_app"),
        QStringLiteral("Set the default application for the MIME type of a file"),
        QJsonObject{
            {QStringLiteral("type"), QStringLiteral("object")},
            {QStringLiteral("required"),
             QJsonArray{QStringLiteral("path"), QStringLiteral("app_id")}},
            {QStringLiteral("properties"),
             QJsonObject{
                 {QStringLiteral("path"),
                  QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}},
                 {QStringLiteral("app_id"),
                  QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}},
             }},
        },
        mutating,
        [windows](const QJsonObject &args) -> QJsonObject {
            FileOps *ops = windows->latestFileOps();
            if (!ops) {
                return QJsonObject{{QStringLiteral("ok"), false},
                                   {QStringLiteral("error"), QStringLiteral("no open Folio window")}};
            }
            const QString path = expandUserPath(args.value(QStringLiteral("path")).toString());
            const QString appId = args.value(QStringLiteral("app_id")).toString().trimmed();
            if (path.isEmpty() || appId.isEmpty()) {
                return QJsonObject{{QStringLiteral("ok"), false},
                                   {QStringLiteral("error"), QStringLiteral("path and app_id are required")}};
            }
            ops->setDefaultApp(path, appId);
            return QJsonObject{{QStringLiteral("ok"), true},
                               {QStringLiteral("path"), path},
                               {QStringLiteral("app_id"), appId}};
        });

    server->registerTool(
        QStringLiteral("yank_paths"),
        QStringLiteral("Copy one or more file/folder paths as plain text onto the clipboard"),
        QJsonObject{
            {QStringLiteral("type"), QStringLiteral("object")},
            {QStringLiteral("required"), QJsonArray{QStringLiteral("paths")}},
            {QStringLiteral("properties"),
             QJsonObject{
                 {QStringLiteral("paths"),
                  QJsonObject{{QStringLiteral("type"), QStringLiteral("array")},
                              {QStringLiteral("items"),
                               QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}}}},
             }},
        },
        mutating,
        [windows](const QJsonObject &args) -> QJsonObject {
            FileOps *ops = windows->latestFileOps();
            if (!ops) {
                return QJsonObject{{QStringLiteral("ok"), false},
                                   {QStringLiteral("error"), QStringLiteral("no open Folio window")}};
            }
            const QStringList paths = extractPaths(args);
            if (paths.isEmpty()) {
                return QJsonObject{{QStringLiteral("ok"), false},
                                   {QStringLiteral("error"), QStringLiteral("paths must not be empty")}};
            }
            ops->yank(paths);
            return QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("count"), paths.size()}};
        });

    server->registerTool(
        QStringLiteral("expand_folder"),
        QStringLiteral("Expand or collapse a subfolder inline inside Folio's list tree view"),
        QJsonObject{
            {QStringLiteral("type"), QStringLiteral("object")},
            {QStringLiteral("required"),
             QJsonArray{QStringLiteral("path"), QStringLiteral("expanded")}},
            {QStringLiteral("properties"),
             QJsonObject{
                 {QStringLiteral("path"),
                  QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}},
                 {QStringLiteral("expanded"),
                  QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")}}},
                 {QStringLiteral("window_index"),
                  QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}}},
                 {QStringLiteral("pane"),
                  QJsonObject{{QStringLiteral("type"), QStringLiteral("string")},
                              {QStringLiteral("enum"),
                               QJsonArray{QStringLiteral("main"), QStringLiteral("split")}}}},
             }},
        },
        mutating,
        [windows](const QJsonObject &args) -> QJsonObject {
            const TargetPane t = resolvePane(windows, args);
            if (!t.backend || !t.backend->folder()) {
                return noWindowError(t);
            }
            FolderModel *m = t.backend->folder();
            const QString path = expandUserPath(args.value(QStringLiteral("path")).toString());
            int row = m->indexOfPath(path);
            if (row < 0) {
                row = m->indexOf(path);
            }
            if (row < 0) {
                return QJsonObject{{QStringLiteral("ok"), false},
                                   {QStringLiteral("error"), QStringLiteral("folder not visible in current view")}};
            }
            const bool expanded = args.value(QStringLiteral("expanded")).toBool();
            m->setExpanded(row, expanded);
            return QJsonObject{{QStringLiteral("ok"), true},
                               {QStringLiteral("path"), path},
                               {QStringLiteral("expanded"), expanded}};
        });

    server->registerTool(
        QStringLiteral("collapse_all"),
        QStringLiteral("Collapse all inline-expanded subfolders in Folio's list tree view"),
        QJsonObject{{QStringLiteral("type"), QStringLiteral("object")},
                    {QStringLiteral("properties"), paneProps}},
        mutating,
        [windows](const QJsonObject &args) -> QJsonObject {
            const TargetPane t = resolvePane(windows, args);
            if (!t.backend || !t.backend->folder()) {
                return noWindowError(t);
            }
            t.backend->folder()->collapseAll();
            return QJsonObject{{QStringLiteral("ok"), true}};
        });

    server->registerTool(
        QStringLiteral("reorder_pin"),
        QStringLiteral("Move a pinned sidebar folder to the position occupied by another pin"),
        QJsonObject{
            {QStringLiteral("type"), QStringLiteral("object")},
            {QStringLiteral("required"),
             QJsonArray{QStringLiteral("path"), QStringLiteral("destination")}},
            {QStringLiteral("properties"),
             QJsonObject{
                 {QStringLiteral("path"),
                  QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}},
                 {QStringLiteral("destination"),
                  QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}},
             }},
        },
        mutating,
        [windows](const QJsonObject &args) -> QJsonObject {
            Places *places = windows->places();
            if (!places) {
                return QJsonObject{{QStringLiteral("ok"), false},
                                   {QStringLiteral("error"), QStringLiteral("places unavailable")}};
            }
            const QString path = expandUserPath(args.value(QStringLiteral("path")).toString());
            const QString dest = expandUserPath(args.value(QStringLiteral("destination")).toString());
            const bool moved = places->movePin(path, dest);
            return QJsonObject{{QStringLiteral("ok"), moved},
                               {QStringLiteral("path"), path},
                               {QStringLiteral("destination"), dest}};
        });

    server->registerTool(
        QStringLiteral("set_hidden_from_home"),
        QStringLiteral("Hide or show a Home folder in Folio's sidebar Home section"),
        QJsonObject{
            {QStringLiteral("type"), QStringLiteral("object")},
            {QStringLiteral("required"),
             QJsonArray{QStringLiteral("path"), QStringLiteral("hidden")}},
            {QStringLiteral("properties"),
             QJsonObject{
                 {QStringLiteral("path"),
                  QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}}},
                 {QStringLiteral("hidden"),
                  QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")}}},
             }},
        },
        mutating,
        [windows](const QJsonObject &args) -> QJsonObject {
            Places *places = windows->places();
            if (!places) {
                return QJsonObject{{QStringLiteral("ok"), false},
                                   {QStringLiteral("error"), QStringLiteral("places unavailable")}};
            }
            const QString path = expandUserPath(args.value(QStringLiteral("path")).toString());
            const bool hidden = args.value(QStringLiteral("hidden")).toBool();
            if (hidden) {
                places->hideFromHome(path);
            } else {
                places->showInHome(path);
            }
            return QJsonObject{{QStringLiteral("ok"), true},
                               {QStringLiteral("path"), path},
                               {QStringLiteral("hidden"), places->hiddenFromHome(path)}};
        });

    server->registerTool(
        QStringLiteral("clear_recents"),
        QStringLiteral("Clear Folio's Recents file history list"),
        QJsonObject{{QStringLiteral("type"), QStringLiteral("object")}},
        mutating,
        [windows](const QJsonObject &) -> QJsonObject {
            Backend *b = windows->latest();
            if (!b) {
                return QJsonObject{{QStringLiteral("ok"), false},
                                   {QStringLiteral("error"), QStringLiteral("no open Folio window")}};
            }
            b->clearRecents();
            return QJsonObject{{QStringLiteral("ok"), true}};
        });

    server->registerTool(
        QStringLiteral("close_window"),
        QStringLiteral("Close a Folio window by index (refuses to close the last window unless allow_last=true)"),
        QJsonObject{
            {QStringLiteral("type"), QStringLiteral("object")},
            {QStringLiteral("properties"),
             QJsonObject{
                 {QStringLiteral("window_index"),
                  QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")}}},
                 {QStringLiteral("allow_last"),
                  QJsonObject{{QStringLiteral("type"), QStringLiteral("boolean")},
                              {QStringLiteral("description"),
                               QStringLiteral("Set true to allow closing the final remaining window (default false)")}}},
             }},
        },
        mutating,
        [windows](const QJsonObject &args) -> QJsonObject {
            const int wi = args.value(QStringLiteral("window_index")).toInt(0);
            const bool allowLast = args.value(QStringLiteral("allow_last")).toBool(false);
            if (windows->windowCount() <= 1 && !allowLast) {
                return QJsonObject{{QStringLiteral("ok"), false},
                                   {QStringLiteral("error"),
                                    QStringLiteral("refusing to close the last Folio window without allow_last=true")}};
            }
            auto *win = qobject_cast<QQuickWindow *>(windows->windowObjectAt(wi));
            if (!win) {
                return QJsonObject{{QStringLiteral("ok"), false},
                                   {QStringLiteral("error"), QStringLiteral("no Folio window at index")}};
            }
            win->close();
            return QJsonObject{{QStringLiteral("ok"), true},
                               {QStringLiteral("closed_index"), wi}};
        });

    server->start();
}

} // namespace AberturaBridge

#else

namespace AberturaBridge {
void registerOn(Windows *) {}
} // namespace AberturaBridge

#endif
