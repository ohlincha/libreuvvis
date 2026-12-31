// VWR UV-3100PC: the data of the link command (09).
//
// From the vendor program's code.
#include "core/vwrlink.h"

#include "core/vwr.h"

#include <QFile>
#include <QMap>
#include <QRegularExpression>

namespace uvvis::vwr {

// Three text fields of 11, 9 and 7 bytes (a text, its NUL, then zeros) and 4 more bytes (zeros: a guess, the vendor
// program leaves whatever was there). Each byte has the next number of a linear congruential generator added
// (x * 0x41C64E6D + 0x3039, seed 0x1991, bits 16 to 30 of the state; only the low byte counts).
QByteArray linkData(const QString& text1, const QString& text2, const QString& text3) {
    QByteArray d(kLinkBytes, '\0');
    const auto put = [&d](int at, int field, const QString& t) {
        const QByteArray b = t.toLatin1().left(field - 1);
        for (int i = 0; i < b.size(); ++i) d[at + i] = b[i];
    };
    put(0, 11, text1);
    put(11, 9, text2);
    put(20, 7, text3);
    quint32 state = 0x1991;
    for (int i = 0; i < kLinkBytes; ++i) {
        state = state * 0x41C64E6Du + 0x3039u;
        d[i] = char(quint8(quint8(d[i]) + quint8((state >> 16) & 0x7FFF)));
    }
    return d;
}

bool readKeyTexts(const QString& iniPath, int entry, QStringList* texts, QString* error) {
    QByteArray bytes;
    if (!readKeyFile(iniPath, &bytes, error)) return false;
    return keyTextsOf(readIni(bytes), iniPath, entry, texts, error);
}

bool keyTextsOf(const QMap<QString, QMap<QString, QString>>& ini, const QString& iniPath, int entry, QStringList* texts,
                QString* error) {
    const auto fail = [error](const QString& e) {
        if (error) *error = e;
        return false;
    };
    bool ok = false;
    const int index = ini.value("instrument").value("index").toInt(&ok);
    const int n = entry > 0 ? entry : ok && index >= 0 ? index + 1 : 1;
    const QString section = QStringLiteral("instrument %1").arg(n);
    if (!ini.contains(section)) return fail(QStringLiteral("The key file %1 has no entry %2.").arg(iniPath).arg(n));
    QStringList t;
    for (const char* k : {"pass1", "pass2", "pass3"}) {
        const QString v = ini.value(section).value(k);
        if (v.isEmpty()) return fail(QStringLiteral("The key file %1 has no link texts for the instrument.").arg(iniPath));
        t << v;
    }
    *texts = t;
    return true;
}

}  // namespace uvvis::vwr
