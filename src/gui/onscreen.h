#pragma once
// The window always opens fully on a screen: its frame is moved onto the screen it mostly lies on and shrunk to that
// screen's free area (never below its minimum size); a window on no screen at all is centred on the primary one.
#include <QGuiApplication>
#include <QList>
#include <QRect>
#include <QScreen>
#include <QWidget>
#include <algorithm>

namespace uvvis {

// frame: the window with its title bar; avail: each screen's free area; primary: the primary screen's free area
inline QRect onScreen(const QRect& frame, const QList<QRect>& avail, const QRect& primary, const QSize& minimum = {}) {
    QRect target;
    qint64 best = 0;
    for (const QRect& a : avail) {
        const QRect i = a.intersected(frame);
        const qint64 area = i.isEmpty() ? 0 : qint64(i.width()) * i.height();
        if (area > best) best = area, target = a;
    }
    const bool lost = target.isEmpty();
    if (lost) target = primary;
    if (target.isEmpty()) return frame;
    // only ever shrinks: to the screen, but not below the minimum
    const QSize size(std::min(frame.width(), std::max(target.width(), minimum.width())),
                     std::min(frame.height(), std::max(target.height(), minimum.height())));
    QRect r(lost ? target.center() - QPoint(size.width() / 2, size.height() / 2) : frame.topLeft(), size);
    // right and bottom edges in first, then left and top: a window still too large keeps its title bar on the screen
    r.moveLeft(std::max(target.left(), std::min(r.left(), target.left() + target.width() - r.width())));
    r.moveTop(std::max(target.top(), std::min(r.top(), target.top() + target.height() - r.height())));
    return r;
}

inline void keepOnScreen(QWidget* w) {
    if (w->isMaximized() || w->isFullScreen() || w->isMinimized()) return;   // (also before the first show)
    QList<QRect> avail;
    for (QScreen* s : QGuiApplication::screens()) avail << s->availableGeometry();
    QScreen* p = QGuiApplication::primaryScreen();
    const QRect frame = w->frameGeometry(), inner = w->geometry();
    const QSize edges = frame.size() - inner.size();   // title bar and borders (none before the window is shown)
    const QRect r = onScreen(frame, avail, p ? p->availableGeometry() : QRect(), w->minimumSizeHint() + edges);
    if (r == frame) return;
    w->resize(r.size() - edges);
    w->move(r.topLeft());   // (move() places the frame)
}

}  // namespace uvvis
