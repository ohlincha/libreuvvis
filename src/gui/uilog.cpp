#include "gui/uilog.h"

#include "core/applog.h"

#include <QAbstractButton>
#include <QAbstractSpinBox>
#include <QAction>
#include <QActionEvent>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QInputDialog>
#include <QJsonArray>
#include <QLabel>
#include <QMessageBox>
#include <QShortcut>
#include <QStatusBar>
#include <QTabBar>
#include <QTextDocumentFragment>

using uvvis::AppLog;

static QString plain(QString s) {
    if (Qt::mightBeRichText(s)) s = QTextDocumentFragment::fromHtml(s).toPlainText();
    return s.remove('&').trimmed();
}

// What the operator would call the control: its text, else its tooltip, else its accessible or object name.
static QString label(QWidget* w) {
    QString s;
    if (auto* b = qobject_cast<QAbstractButton*>(w)) s = plain(b->text());
    if (s.isEmpty()) s = plain(w->toolTip()).section('\n', 0, 0);
    if (s.isEmpty()) s = w->accessibleName();
    if (s.isEmpty()) s = w->objectName();
    return s;
}

static QJsonObject where(QWidget* w, QJsonObject o) {
    if (QWidget* top = w->window()) o["window"] = top->windowTitle();
    return o;
}

static bool once(QObject* o) {
    if (o->property("uvvisLogged").toBool()) return false;
    o->setProperty("uvvisLogged", true);
    return true;
}

QString UiLog::dialogText(QWidget* d) {
    if (auto* m = qobject_cast<QMessageBox*>(d)) {
        QString t = plain(m->text());
        if (!m->informativeText().isEmpty()) t += "\n" + plain(m->informativeText());
        return t;
    }
    QStringList parts;
    for (QLabel* l : d->findChildren<QLabel*>())
        if (l->isVisibleTo(d) && !l->text().trimmed().isEmpty()) parts << plain(l->text());
    return parts.join('\n');
}

static QString answer(QDialog* d, int result) {
    if (auto* m = qobject_cast<QMessageBox*>(d))
        return m->clickedButton() ? plain(m->clickedButton()->text()) : QStringLiteral("closed");
    if (result != QDialog::Accepted) return QStringLiteral("cancelled");
    if (auto* f = qobject_cast<QFileDialog*>(d)) return f->selectedFiles().join("; ");
    if (auto* i = qobject_cast<QInputDialog*>(d)) return i->textValue();
    return QStringLiteral("accepted");
}

bool UiLog::eventFilter(QObject* o, QEvent* e) {
    switch (e->type()) {
    case QEvent::Polish: {
        auto* w = qobject_cast<QWidget*>(o);
        if (!w || !once(w)) break;
        if (auto* b = qobject_cast<QAbstractButton*>(w)) {
            // a dialog's own buttons are logged as its answer
            if (qobject_cast<QDialogButtonBox*>(b->parentWidget()) || qobject_cast<QMessageBox*>(b->window())) break;
            connect(b, &QAbstractButton::clicked, b, [b](bool checked) {
                QJsonObject a{{"control", "button"}, {"text", label(b)}};
                if (b->isCheckable()) a["checked"] = checked;
                AppLog::instance().write("ui", where(b, a));
            });
        } else if (auto* c = qobject_cast<QComboBox*>(w)) {
            connect(c, qOverload<int>(&QComboBox::activated), c, [c](int i) {
                AppLog::instance().write("ui", where(c, {{"control", "list"}, {"text", label(c)}, {"value", c->itemText(i)}}));
            });
        } else if (auto* s = qobject_cast<QAbstractSpinBox*>(w)) {
            connect(s, &QAbstractSpinBox::editingFinished, s, [s] {
                if (s->property("uvvisLast").toString() == s->text()) return;   // focus left, nothing changed
                s->setProperty("uvvisLast", s->text());
                AppLog::instance().write("ui", where(s, {{"control", "number"}, {"text", label(s)}, {"value", s->text()}}));
            });
        } else if (auto* t = qobject_cast<QTabBar*>(w)) {
            connect(t, &QTabBar::tabBarClicked, t, [t](int i) {
                if (i >= 0) AppLog::instance().write("ui", where(t, {{"control", "tab"}, {"text", plain(t->tabText(i))}}));
            });
        } else if (auto* sb = qobject_cast<QStatusBar*>(w)) {
            connect(sb, &QStatusBar::messageChanged, sb, [](const QString& m) {
                if (!m.isEmpty()) AppLog::instance().write("message", {{"text", m}});
            });
        } else if (auto* d = qobject_cast<QDialog*>(w)) {
            connect(d, &QDialog::finished, d, [d](int r) {
                AppLog::instance().write("dialog_answer", {{"title", d->windowTitle()}, {"answer", answer(d, r)}});
            });
        }
        break;
    }
    case QEvent::Show:
        if (auto* d = qobject_cast<QDialog*>(o); d && !e->spontaneous())
            AppLog::instance().write("dialog", {{"title", d->windowTitle()}, {"text", dialogText(d)}});
        break;
    case QEvent::ActionAdded: {
        QAction* a = static_cast<QActionEvent*>(e)->action();
        if (!a || a->isSeparator() || !once(a)) break;
        connect(a, &QAction::triggered, a, [a](bool checked) {
            QJsonObject x{{"control", "menu"}, {"text", plain(a->text())}};
            if (!a->shortcut().isEmpty()) x["shortcut"] = a->shortcut().toString(QKeySequence::PortableText);
            if (a->isCheckable()) x["checked"] = checked;
            AppLog::instance().write("ui", x);
        });
        break;
    }
    case QEvent::Shortcut:
        if (auto* s = qobject_cast<QShortcut*>(o))
            AppLog::instance().write("ui", {{"control", "key"}, {"key", s->key().toString(QKeySequence::PortableText)}});
        break;
    default:
        break;
    }
    return false;
}
