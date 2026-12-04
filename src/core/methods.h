#pragma once
// A method (as in LibreIR): every setting as JSON (scan parameters, instrument settings, the modes' set-up), with a
// name and a note. A user's methods are in <data>/<user>/methods/ (sign-in off: <data>/methods-<operator>/); shared
// methods in <data>/methods/, which anyone may write. Settings missing from a method take their default value.
#include <QJsonObject>
#include <QString>
#include <QVector>

namespace uvvis {

struct Method {
    QString name, note, path, savedBy, saved;
    QJsonObject settings;   // Workflow::methodSettings()
    bool shared = false;
};

bool saveMethod(const QString& path, const Method& m, QString* error);
bool readMethod(const QString& path, Method* m, QString* error);
QVector<Method> listMethods(const QString& dir, bool shared);   // by name
QString methodFileName(const QString& name);                 // "Polymer film" -> "polymer-film.json"

}  // namespace uvvis
