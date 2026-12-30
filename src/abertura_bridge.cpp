#include "abertura_bridge.h"

#ifdef FOLIO_ABERTURA

#include "abertura/AberturaServer.h"
#include "backend.h"
#include "fileops.h"
#include "foldermodel.h"
#include "windows.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonObject>

namespace AberturaBridge {

void registerOn(Windows *windows) {
    auto *server = new abertura::AberturaServer(
        QStringLiteral("folio"), QStringLiteral("Files"), windows);
    server->setDesktopFile(QStringLiteral("folio.desktop"));
    server->addTrait(QStringLiteral("org.abertura.trait.navigator.v1"));

    server->setContextProvider([windows]() -> QJsonObject {
        Backend *b = windows->latest();
        if (!b) {
            return QJsonObject{{QStringLiteral("open_window"), false}};
        }
        FolderModel *m = b->folder();
        return QJsonObject{
            {QStringLiteral("open_window"), true},
            {QStringLiteral("location"), b->path()},
            {QStringLiteral("title"), b->title()},
            {QStringLiteral("item_count"), m ? m->count() : 0},
            {QStringLiteral("selected"),
             m ? QJsonArray::fromStringList(m->selectedPaths()) : QJsonArray{}},
            {QStringLiteral("can_back"), b->canBack()},
            {QStringLiteral("can_forward"), b->canForward()},
            {QStringLiteral("show_hidden"), m ? m->showHidden() : false},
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

    server->registerTool(
        QStringLiteral("get_location"),
        QStringLiteral("Return the current folder path and navigation state of the active Folio window"),
        QJsonObject{{QStringLiteral("type"), QStringLiteral("object")}},
        readOnly,
        [windows](const QJsonObject &) -> QJsonObject {
            Backend *b = windows->latest();
            if (!b) {
                return QJsonObject{{QStringLiteral("error"), QStringLiteral("no open Folio window")}};
            }
            return QJsonObject{
                {QStringLiteral("location"), b->path()},
                {QStringLiteral("title"), b->title()},
                {QStringLiteral("can_back"), b->canBack()},
                {QStringLiteral("can_forward"), b->canForward()},
            };
        });

    server->registerTool(
        QStringLiteral("navigate"),
        QStringLiteral("Navigate the active Folio window to a folder path"),
        QJsonObject{
            {QStringLiteral("type"), QStringLiteral("object")},
            {QStringLiteral("required"), QJsonArray{QStringLiteral("path")}},
            {QStringLiteral("properties"),
             QJsonObject{
                 {QStringLiteral("path"),
                  QJsonObject{{QStringLiteral("type"), QStringLiteral("string")},
                              {QStringLiteral("description"),
                               QStringLiteral("Absolute or ~-prefixed folder path")}}},
             }},
        },
        mutating,
        [windows](const QJsonObject &args) -> QJsonObject {
            Backend *b = windows->latest();
            if (!b) {
                return QJsonObject{{QStringLiteral("error"), QStringLiteral("no open Folio window")}};
            }
            const QString target = args.value(QStringLiteral("path")).toString();
            b->navigate(target);
            return QJsonObject{
                {QStringLiteral("ok"), true},
                {QStringLiteral("location"), b->path()},
            };
        });

    server->registerTool(
        QStringLiteral("list_items"),
        QStringLiteral("List entries currently shown in the active Folio folder view"),
        QJsonObject{
            {QStringLiteral("type"), QStringLiteral("object")},
            {QStringLiteral("properties"),
             QJsonObject{
                 {QStringLiteral("limit"),
                  QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")},
                              {QStringLiteral("description"),
                               QStringLiteral("Max entries to return (default 100)")}}},
             }},
        },
        readOnly,
        [windows](const QJsonObject &args) -> QJsonObject {
            Backend *b = windows->latest();
            if (!b || !b->folder()) {
                return QJsonObject{{QStringLiteral("items"), QJsonArray{}}};
            }
            FolderModel *m = b->folder();
            const int limit = args.value(QStringLiteral("limit")).toInt(100);
            const int n = qMin(m->count(), limit);
            QJsonArray items;
            for (int i = 0; i < n; ++i) {
                const QVariantMap row = m->get(i);
                items.append(QJsonObject{
                    {QStringLiteral("name"), row.value(QStringLiteral("name")).toString()},
                    {QStringLiteral("path"), row.value(QStringLiteral("path")).toString()},
                    {QStringLiteral("is_dir"), row.value(QStringLiteral("isDir")).toBool()},
                    {QStringLiteral("size"), row.value(QStringLiteral("size")).toLongLong()},
                    {QStringLiteral("kind"), row.value(QStringLiteral("kind")).toString()},
                });
            }
            return QJsonObject{
                {QStringLiteral("location"), b->path()},
                {QStringLiteral("total"), m->count()},
                {QStringLiteral("items"), items},
            };
        });

    server->registerTool(
        QStringLiteral("get_selection"),
        QStringLiteral("Return the currently selected file and folder paths in Folio"),
        QJsonObject{{QStringLiteral("type"), QStringLiteral("object")}},
        readOnly,
        [windows](const QJsonObject &) -> QJsonObject {
            Backend *b = windows->latest();
            if (!b || !b->folder()) {
                return QJsonObject{{QStringLiteral("selected"), QJsonArray{}}};
            }
            return QJsonObject{
                {QStringLiteral("location"), b->path()},
                {QStringLiteral("selected"), QJsonArray::fromStringList(b->folder()->selectedPaths())},
            };
        });

    server->registerTool(
        QStringLiteral("open_item"),
        QStringLiteral("Open a file or folder path from Folio"),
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
            Backend *b = windows->latest();
            if (!b) {
                return QJsonObject{{QStringLiteral("error"), QStringLiteral("no open Folio window")}};
            }
            const QString target = args.value(QStringLiteral("path")).toString();
            b->open(target);
            return QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("path"), target}};
        });

    server->registerTool(
        QStringLiteral("go_up"),
        QStringLiteral("Navigate to the parent folder in Folio"),
        QJsonObject{{QStringLiteral("type"), QStringLiteral("object")}},
        mutating,
        [windows](const QJsonObject &) -> QJsonObject {
            Backend *b = windows->latest();
            if (!b) {
                return QJsonObject{{QStringLiteral("error"), QStringLiteral("no open Folio window")}};
            }
            b->goUp();
            return QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("location"), b->path()}};
        });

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
            QString folder = args.value(QStringLiteral("folder")).toString().trimmed();
            if (folder.isEmpty()) {
                folder = b->path();
            } else if (folder.startsWith(QStringLiteral("~/"))) {
                folder = QDir::homePath() + folder.mid(1);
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
            QString folder = args.value(QStringLiteral("folder")).toString().trimmed();
            if (folder.isEmpty()) {
                folder = b->path();
            } else if (folder.startsWith(QStringLiteral("~/"))) {
                folder = QDir::homePath() + folder.mid(1);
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
            const QString path = args.value(QStringLiteral("path")).toString();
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
            QStringList paths;
            for (const QJsonValue &v : args.value(QStringLiteral("paths")).toArray()) {
                if (v.isString()) {
                    paths.append(v.toString());
                }
            }
            if (paths.isEmpty()) {
                return QJsonObject{{QStringLiteral("ok"), false},
                                   {QStringLiteral("error"), QStringLiteral("paths must not be empty")}};
            }
            ops->trash(paths);
            return QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("count"), paths.size()}};
        });

    server->start();
}

} // namespace AberturaBridge

#else

namespace AberturaBridge {
void registerOn(Windows *) {}
} // namespace AberturaBridge

#endif
