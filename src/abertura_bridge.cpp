#include "abertura_bridge.h"

#ifdef FOLIO_ABERTURA

#include "abertura/AberturaServer.h"
#include "backend.h"
#include "foldermodel.h"
#include "windows.h"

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

    server->start();
}

} // namespace AberturaBridge

#else

namespace AberturaBridge {
void registerOn(Windows *) {}
} // namespace AberturaBridge

#endif
