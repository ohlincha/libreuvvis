#include "core/methods.h"

#include "core/users.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QSaveFile>
#include <algorithm>

namespace uvvis {

QString methodFileName(const QString& name) {
    const QString s = slugify(name);
    return (s.isEmpty() ? QStringLiteral("method") : s) + ".json";
}

bool saveMethod(const QString& path, const Method& m, QString* error) {
    if (m.name.trimmed().isEmpty()) {
        if (error) *error = "a method needs a name";
        return false;
    }
    const QJsonObject o{{"libreuvvis_method", 1}, {"name", m.name.trimmed()}, {"note", m.note}, {"settings", m.settings},
                        {"saved", QDateTime::currentDateTime().toString(Qt::ISODate)}, {"saved_by", m.savedBy},
                        {"software", "LibreUVVis " LIBREUVVIS_VERSION}};
    QDir().mkpath(QFileInfo(path).absolutePath());
    QSaveFile f(path);
    if (!f.open(QIODevice::WriteOnly) || f.write(QJsonDocument(o).toJson()) < 0 || !f.commit()) {
        if (error) *error = "can't write " + path;
        return false;
    }
    return true;
}

bool readMethod(const QString& path, Method* m, QString* error) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        if (error) *error = "can't read " + path;
        return false;
    }
    const QJsonObject o = QJsonDocument::fromJson(f.readAll()).object();
    if (!o.contains("libreuvvis_method") || !o["settings"].isObject()) {
        if (error) *error = QFileInfo(path).fileName() + " is not a LibreUVVis method";
        return false;
    }
    m->name = o["name"].toString(QFileInfo(path).completeBaseName());
    m->note = o["note"].toString();
    m->settings = o["settings"].toObject();
    m->saved = o["saved"].toString();
    m->savedBy = o["saved_by"].toString();
    m->path = QFileInfo(path).absoluteFilePath();
    return true;
}

QVector<Method> listMethods(const QString& dir, bool shared) {
    QVector<Method> v;
    for (const QFileInfo& fi : QDir(dir).entryInfoList({"*.json"}, QDir::Files)) {
        Method m;
        if (readMethod(fi.absoluteFilePath(), &m, nullptr)) {
            m.shared = shared;
            v << m;
        }
    }
    std::sort(v.begin(), v.end(), [](const Method& a, const Method& b) { return a.name.compare(b.name, Qt::CaseInsensitive) < 0; });
    return v;
}

}  // namespace uvvis
