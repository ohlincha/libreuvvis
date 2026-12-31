#pragma once
// VWR UV-3100PC: the data of the link command (09).
//
// The link data are made from three texts in the key file of the user's own installation of the vendor program. No
// key value is kept in this program: the texts are read from that file when connecting.
#include <QByteArray>
#include <QMap>
#include <QString>
#include <QStringList>

namespace uvvis::vwr {

constexpr int kLinkBytes = 31;

// The 31 bytes of the link command from the three key texts (each cut to its field).
QByteArray linkData(const QString& text1, const QString& text2, const QString& text3);

// The three key texts from the vendor's key file, section "Instrument <entry>". entry 0: N from [Instrument] Index (+1)
// in the same file, else 1. false (and a plain message) if the file, the entry or a text is missing.
bool readKeyTexts(const QString& iniPath, int entry, QStringList* texts, QString* error);
// The same from a file already read (readIni); iniPath only for the messages.
bool keyTextsOf(const QMap<QString, QMap<QString, QString>>& ini, const QString& iniPath, int entry, QStringList* texts,
                QString* error);

}  // namespace uvvis::vwr
