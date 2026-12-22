#pragma once
// Reading recorded traffic (LibreTap session folders: a serial tap, or Tick on the instrument PC; also LibreUVVis's
// own traffic logs, which use the same format) and checking it with the drivers' parsers and allowlists:
// what the PC sent (and whether LibreUVVis would send that form), frames and checksums, and the scans in it.
// For troubleshooting: compare what the vendor software did with what LibreUVVis does.
#include "core/spectrum.h"

#include <QJsonObject>
#include <QVector>

namespace uvvis {

struct RecordedChunk {
    double t = 0;
    bool fromPc = false;
    QByteArray bytes;
};

// path: a session folder or its events.jsonl. Tick/LibreUVVis: dir out = PC. Serial tap: dir a = the side named
// "PC" in session.json (else a). swap reverses the directions.
bool readRecording(const QString& path, QVector<RecordedChunk>* out, QString* error, bool swap = false);

// kind: lambda750, uv2101pc or gbc920. Scans found are returned in scans (UV-2101PC and GBC 920: absorbance; Lambda: raw energy).
QJsonObject analyzeRecording(const QString& kind, const QVector<RecordedChunk>& chunks, QVector<Spectrum>* scans);

}  // namespace uvvis
