#pragma once
// A minimal .zip writer (stored, not compressed; UTF-8 names), enough for a troubleshooting report.
#include <QByteArray>
#include <QList>
#include <QPair>
#include <QString>

namespace uvvis {

quint32 crc32(const QByteArray& data);
// files: (name inside the zip, contents). Returns false (and the reason) if the file can't be written.
bool writeZip(const QString& path, const QList<QPair<QString, QByteArray>>& files, QString* error = nullptr);

}  // namespace uvvis
