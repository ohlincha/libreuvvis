#include "core/zipwriter.h"

#include <QDateTime>
#include <QFile>

namespace uvvis {

quint32 crc32(const QByteArray& data) {
    static quint32 table[256];
    static bool ready = false;
    if (!ready) {
        for (quint32 i = 0; i < 256; ++i) {
            quint32 c = i;
            for (int k = 0; k < 8; ++k) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            table[i] = c;
        }
        ready = true;
    }
    quint32 c = 0xFFFFFFFFu;
    for (const char ch : data) c = table[(c ^ uchar(ch)) & 0xFF] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}

static void le16(QByteArray& b, quint32 v) { b.append(char(v & 0xFF)).append(char((v >> 8) & 0xFF)); }
static void le32(QByteArray& b, quint32 v) { le16(b, v & 0xFFFF); le16(b, v >> 16); }

bool writeZip(const QString& path, const QList<QPair<QString, QByteArray>>& files, QString* error) {
    const QDateTime now = QDateTime::currentDateTime();
    const quint32 dosTime = quint32(now.time().hour() << 11 | now.time().minute() << 5 | now.time().second() / 2);
    const quint32 dosDate = quint32((std::max(now.date().year(), 1980) - 1980) << 9 | now.date().month() << 5 | now.date().day());
    QByteArray out, central;
    for (const auto& f : files) {
        const QByteArray name = f.first.toUtf8();
        const quint32 crc = crc32(f.second), size = quint32(f.second.size()), offset = quint32(out.size());
        // local file header: version 2.0, flag 0x0800 (UTF-8 name), method 0 (stored)
        le32(out, 0x04034b50); le16(out, 20); le16(out, 0x0800); le16(out, 0);
        le16(out, dosTime); le16(out, dosDate); le32(out, crc); le32(out, size); le32(out, size);
        le16(out, quint32(name.size())); le16(out, 0);
        out += name;
        out += f.second;
        // central directory entry
        le32(central, 0x02014b50); le16(central, 20); le16(central, 20); le16(central, 0x0800); le16(central, 0);
        le16(central, dosTime); le16(central, dosDate); le32(central, crc); le32(central, size); le32(central, size);
        le16(central, quint32(name.size())); le16(central, 0); le16(central, 0); le16(central, 0); le16(central, 0);
        le32(central, 0); le32(central, offset);
        central += name;
    }
    const quint32 cdOffset = quint32(out.size());
    out += central;
    le32(out, 0x06054b50); le16(out, 0); le16(out, 0); le16(out, quint32(files.size())); le16(out, quint32(files.size()));
    le32(out, quint32(central.size())); le32(out, cdOffset); le16(out, 0);
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate) || f.write(out) != out.size()) {
        if (error) *error = QStringLiteral("can't write %1: %2").arg(path, f.errorString());
        return false;
    }
    return true;
}

}  // namespace uvvis
