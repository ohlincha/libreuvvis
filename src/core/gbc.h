#pragma once
// The saved spectra (.UVD) of GBC UV/Vis spectrophotometers (900 series, e.g. UV/VIS 920). The layout was worked out
// from the files themselves: protocols/gbc-920.md. Files only: there is no driver for the instrument yet.
#include "core/spectrum.h"

namespace uvvis {

// Does this start like a .UVD file? (the program also left such files under other names)
bool looksLikeGbcUvd(const QByteArray& head);

// name: what messages call the file
bool parseGbcUvd(const QByteArray& bytes, const QString& name, Spectrum* out, QString* error);
bool readGbcUvd(const QString& path, Spectrum* out, QString* error);

}  // namespace uvvis
