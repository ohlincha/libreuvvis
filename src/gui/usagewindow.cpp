#include "gui/usagewindow.h"

#include "gui/theme.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPainter>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QStyledItemDelegate>
#include <QTableWidget>
#include <QTextBlock>
#include <QTextCharFormat>
#include <QTextCursor>
#include <QTimer>
#include <QVBoxLayout>
#include <algorithm>
#include <memory>

using namespace uvvis;

namespace {
// the stylesheet's item rule hides an item's own background: paint it first (flagged rows)
class RowDelegate : public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;
    void paint(QPainter* p, const QStyleOptionViewItem& opt, const QModelIndex& i) const override {
        const QVariant bg = i.data(Qt::BackgroundRole);
        if (bg.canConvert<QBrush>()) p->fillRect(opt.rect, bg.value<QBrush>());
        QStyledItemDelegate::paint(p, opt, i);
    }
};
}  // namespace

static QTableWidget* table(const QStringList& heads) {
    auto* t = new QTableWidget(0, int(heads.size()));
    t->setItemDelegate(new RowDelegate(t));
    t->setHorizontalHeaderLabels(heads);
    t->verticalHeader()->hide();
    t->verticalHeader()->setDefaultSectionSize(38);
    t->setSelectionBehavior(QAbstractItemView::SelectRows);
    t->setSelectionMode(QAbstractItemView::SingleSelection);
    t->setEditTriggers(QAbstractItemView::NoEditTriggers);
    t->setShowGrid(false);
    t->setFocusPolicy(Qt::NoFocus);
    t->setWordWrap(false);
    t->horizontalHeader()->setDefaultAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    t->horizontalHeader()->setHighlightSections(false);
    t->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
    t->horizontalHeader()->setStretchLastSection(true);
    return t;
}

static QTableWidgetItem* cell(const QString& text, bool bold = false) {
    auto* it = new QTableWidgetItem(text);
    it->setToolTip(text.size() > 40 ? text : QString());
    if (bold) {
        QFont f = it->font();
        f.setBold(true);
        it->setFont(f);
    }
    return it;
}

// a table cell that sorts by a number (Qt::UserRole + 1) when it has one
class SortItem : public QTableWidgetItem {
public:
    using QTableWidgetItem::QTableWidgetItem;
    bool operator<(const QTableWidgetItem& o) const override {
        const QVariant a = data(Qt::UserRole + 1), b = o.data(Qt::UserRole + 1);
        if (a.isValid() && b.isValid()) return a.toDouble() < b.toDouble();
        return QTableWidgetItem::operator<(o);
    }
};

static QTableWidgetItem* sortCell(const QString& text, double key) {
    auto* it = new SortItem(text);
    it->setData(Qt::UserRole + 1, key);
    return it;
}

// the traffic light: 0 normal (green), 1 warning (orange), 2 error (red)
static QColor levelColour(int level) {
    const Theme& th = Theme::current();
    return level >= 2 ? QColor("#E5484D") : level == 1 ? QColor(th.name == "dark" ? "#F5A524" : "#D97706") : th.green;
}

static QIcon levelDot(int level) {
    QPixmap pm(24, 24);
    pm.setDevicePixelRatio(2);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(Qt::NoPen);
    p.setBrush(levelColour(level));
    p.drawEllipse(QPointF(6, 6), 4.5, 4.5);
    return QIcon(pm);
}

static QString hmm(int minutes) { return QStringLiteral("%1:%2").arg(minutes / 60).arg(minutes % 60, 2, 10, QChar('0')); }

static QPushButton* button(const QString& text) {
    auto* b = new QPushButton(text);
    b->setCursor(Qt::PointingHandCursor);
    return b;
}

UsageWindow::UsageWindow(const QString& dataRoot, const QString& trafficDir, const QString& currentLog, QWidget* parent)
    : QDialog(parent), m_root(dataRoot), m_trafficDir(trafficDir), m_currentLog(currentLog) {
    setWindowTitle("Usage log");
    setObjectName("usageWindow");
    auto* v = new QVBoxLayout(this);
    v->setContentsMargins(16, 12, 16, 12);
    v->setSpacing(12);
    QWidget* page = buildUsage();
    auto* exp = button("Export CSV");
    exp->setToolTip("Save the usage log as a CSV file");
    connect(exp, &QPushButton::clicked, this, &UsageWindow::exportCsv);
    m_bar->addStretch(1);
    m_bar->addWidget(exp);
    v->addWidget(page, 1);
    reload();
    resize(1180, 660);
}

QWidget* UsageWindow::buildUsage() {
    m_usage = table({"Start", "End", "Duration", "User", "Group", "Instrument", "Spectra", "Ended", "Notes / errors"});
    m_usage->setAccessibleName("Sessions");
    m_usage->setCursor(Qt::PointingHandCursor);
    m_usage->setToolTip("Click a session to see its log. Green: normal; orange: warnings; red: errors.");
    m_usage->setSortingEnabled(true);
    m_usage->setIconSize(QSize(12, 12));
    connect(m_usage, &QTableWidget::cellClicked, this, [this](int r) {
        const QTableWidgetItem* it = m_usage->item(r, 0);
        const int i = it ? it->data(Qt::UserRole).toInt() : -1;
        if (i >= 0 && i < m_rows.size()) openSession(m_rows[i]);
    });
    auto* w = new QWidget;
    auto* v = new QVBoxLayout(w);
    v->setContentsMargins(0, 0, 0, 0);
    v->setSpacing(8);
    m_usageFilter = new QLineEdit;
    m_usageFilter->setAccessibleName("Filter");
    m_usageFilter->setPlaceholderText("Filter by user or group");
    m_usageFilter->setClearButtonEnabled(true);
    m_usageFilter->setMaximumWidth(360);
    connect(m_usageFilter, &QLineEdit::textChanged, this, &UsageWindow::filterUsage);
    m_bar = new QHBoxLayout;
    m_bar->setSpacing(8);
    m_bar->addWidget(m_usageFilter, 1);
    v->addLayout(m_bar);
    v->addWidget(m_usage, 1);
    m_usageTotal = new QLabel;
    m_usageTotal->setProperty("role", "muted");
    v->addWidget(m_usageTotal);
    return w;
}

void UsageWindow::reload() {
    const QString root = m_root;
    m_rows = usage::read(root, &m_usageReadable);
    std::reverse(m_rows.begin(), m_rows.end());
    const Theme& th = Theme::current();
    QColor flag("#E5484D");
    flag.setAlphaF(th.name == "dark" ? 0.16 : 0.12);
    QColor warnTint = levelColour(1);
    warnTint.setAlphaF(th.name == "dark" ? 0.14 : 0.12);
    m_usage->setSortingEnabled(false);
    m_usage->setRowCount(0);
    for (int ri = 0; ri < m_rows.size(); ++ri) {
        const UsageRow& r = m_rows[ri];
        const int i = m_usage->rowCount();
        m_usage->insertRow(i);
        QStringList notes;
        for (const QString& p : r.problems) notes << "⚠ “" + p + "”";
        if (r.errors) notes << QStringLiteral("%1 error%2").arg(r.errors).arg(r.errors == 1 ? "" : "s");
        const QString ended = !r.ended.isEmpty() ? r.ended : r.log == m_currentLog ? QStringLiteral("signed in")
                                                                                       : QStringLiteral("not signed out");
        const int level = r.level();
        auto* start = sortCell(r.start.toString("yyyy-MM-dd HH:mm"), double(r.start.toSecsSinceEpoch()));
        start->setIcon(levelDot(level));
        start->setData(Qt::UserRole, ri);
        start->setToolTip(level >= 2 ? QStringLiteral("Errors in this session") : level == 1 ? QStringLiteral("Warnings in this session")
                                                                                                : QString());
        const QList<QTableWidgetItem*> items = {
            start,
            sortCell(r.end.date() == r.start.date() ? r.end.toString("HH:mm") : r.end.toString("yyyy-MM-dd HH:mm"),
                     double(r.end.toSecsSinceEpoch())),
            sortCell(hmm(r.minutes()), r.minutes()),
            cell(r.user), cell(r.group), cell(r.instrument.isEmpty() ? "—" : r.instrument),
            sortCell(QString::number(r.spectra), r.spectra), cell(ended), cell(notes.join(" · "))};
        for (int c = 0; c < items.size(); ++c) {
            if (level >= 2 || (r.flagged() && !r.problems.isEmpty())) items[c]->setBackground(flag);
            else if (level == 1) items[c]->setBackground(warnTint);
            m_usage->setItem(i, c, items[c]);
        }
    }
    m_usage->setSortingEnabled(true);
    m_usage->sortItems(0, Qt::DescendingOrder);
    filterUsage();
}

void UsageWindow::filterUsage() {
    const QString f = m_usageFilter ? m_usageFilter->text().trimmed() : QString();
    int n = 0, minutes = 0;
    for (int i = 0; i < m_usage->rowCount(); ++i) {
        const int ri = m_usage->item(i, 0)->data(Qt::UserRole).toInt();
        const UsageRow& r = m_rows[ri];
        const bool show = f.isEmpty() || r.user.contains(f, Qt::CaseInsensitive) || r.group.contains(f, Qt::CaseInsensitive);
        m_usage->setRowHidden(i, !show);
        if (show) ++n, minutes += r.minutes();
    }
    m_usageTotal->setText(m_usageReadable ? QStringLiteral("%1 session%2 · %3 h:mm in total").arg(n).arg(n == 1 ? "" : "s", hmm(minutes)) : usage::unreadableText(m_root));
}

void UsageWindow::openSession(const UsageRow& r) {
    QDialog d(this);
    d.setWindowTitle("Session log");
    auto* v = new QVBoxLayout(&d);
    auto* title = new QLabel(QStringLiteral("<b>%1</b>%2 · %3–%4 · %5").arg(r.user.toHtmlEscaped(),
                             r.group.isEmpty() ? QString() : " (" + r.group.toHtmlEscaped() + ")",
                             r.start.toString("yyyy-MM-dd HH:mm"), r.end.toString("HH:mm"), r.log.toHtmlEscaped()));
    title->setTextFormat(Qt::RichText);
    title->setTextInteractionFlags(Qt::TextSelectableByMouse);
    v->addWidget(title);
    auto* bar = new QHBoxLayout;
    bar->setSpacing(12);
    auto* show = new QComboBox;
    show->addItems({"All", "Warnings and errors", "Errors"});
    show->setToolTip("Which entries are listed");
    bar->addWidget(new QLabel("Show"));
    bar->addWidget(show);
    auto* traffic = new QCheckBox("Instrument traffic");
    traffic->setChecked(true);
    bar->addWidget(traffic);
    auto* firstErr = button("First error");
    firstErr->setToolTip("Go to the first error in this session");
    bar->addWidget(firstErr);
    bar->addStretch(1);
    auto* counts = new QLabel;
    counts->setProperty("role", "muted");
    bar->addWidget(counts);
    v->addLayout(bar);
    auto* text = new QPlainTextEdit;
    text->setObjectName("trafficLog");
    text->setReadOnly(true);
    text->setLineWrapMode(QPlainTextEdit::NoWrap);
    v->addWidget(text, 1);
    const QVector<QJsonObject> ev = usage::readSession(m_root, r, m_trafficDir, true,
                                                       r.log == m_currentLog ? QDateTime::currentDateTime() : QDateTime());
    int nWarn = 0, nErr = 0;
    for (const QJsonObject& e : ev) {
        const int l = usage::level(e);
        if (l >= 2) ++nErr;
        else if (l == 1) ++nWarn;
    }
    counts->setText(QStringLiteral("%1 error%2 · %3 warning%4").arg(nErr).arg(nErr == 1 ? "" : "s").arg(nWarn).arg(nWarn == 1 ? "" : "s"));
    firstErr->setEnabled(nErr > 0);
    auto firstErrorLine = std::make_shared<int>(-1);
    auto fill = [=] {
        const int minLevel = show->currentIndex();   // 0 all, 1 warnings and errors, 2 errors
        text->clear();
        *firstErrorLine = -1;
        int line = 0;
        QTextCursor cur(text->document());
        QTextCharFormat plain;
        plain.setForeground(Theme::current().text);
        for (const QJsonObject& e : ev) {
            const bool tr = e["kind"].toString().startsWith("traffic");
            const int level = usage::level(e);
            if ((tr && !traffic->isChecked() && level < 2) || level < minLevel) continue;
            const QString when = QDateTime::fromMSecsSinceEpoch(qint64(e["t"].toDouble() * 1000)).toString("HH:mm:ss");
            if (line) cur.insertBlock();
            QTextCharFormat dot = plain, body = plain;
            dot.setForeground(levelColour(level));
            if (level >= 2) body.setForeground(levelColour(2));
            cur.insertText(QStringLiteral("● "), dot);
            cur.insertText(when + "  " + (tr ? "    " : ""), plain);
            cur.insertText(usage::describe(e), body);
            if (level >= 2 && *firstErrorLine < 0) *firstErrorLine = line;
            ++line;
        }
        if (line == 0) text->setPlainText(ev.isEmpty() ? QStringLiteral("This session's log is not in the logs folder.")
                                                       : QStringLiteral("Nothing to show."));
        text->moveCursor(QTextCursor::Start);
    };
    auto goFirstError = [=] {
        if (*firstErrorLine < 0) return;
        QTextCursor c(text->document()->findBlockByNumber(*firstErrorLine));
        text->setTextCursor(c);
        text->centerCursor();
    };
    fill();
    connect(traffic, &QCheckBox::toggled, &d, [=] { fill(); });
    connect(show, &QComboBox::currentIndexChanged, &d, [=] { fill(); });
    connect(firstErr, &QPushButton::clicked, &d, goFirstError);
    auto* bb = new QDialogButtonBox(QDialogButtonBox::Close);
    connect(bb, &QDialogButtonBox::rejected, &d, &QDialog::reject);
    v->addWidget(bb);
    d.resize(1080, 620);
    if (nErr) QTimer::singleShot(0, &d, goFirstError);   // opened from a session with errors: at the first one
    d.exec();
}

void UsageWindow::exportCsv() {
    bool readable = true;
    usage::read(m_root, &readable);
    if (!readable) {   // exporting would write an empty log (perhaps over the real one)
        QMessageBox::warning(this, "Export CSV", usage::unreadableText(m_root));
        return;
    }
    const QString f = QFileDialog::getSaveFileName(this, "Export the usage log", QDir::homePath() + "/usage.csv", "CSV (*.csv)");
    if (f.isEmpty()) return;
    QFile out(f);
    bool stillReadable = true;
    const QVector<UsageRow> now = usage::read(m_root, &stillReadable);   // read again: it may have changed while the dialog was open
    if (!stillReadable) {
        QMessageBox::warning(this, "Export CSV", usage::unreadableText(m_root));
        return;
    }
    const QByteArray b = usage::toCsv(now);
    if (!out.open(QIODevice::WriteOnly | QIODevice::Truncate) || out.write(b) != b.size())
        QMessageBox::warning(this, "Export CSV", "Can't write " + f);
}

