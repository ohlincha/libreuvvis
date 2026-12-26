#include "gui/loginpage.h"

#include "core/usage.h"
#include "gui/theme.h"
#include "gui/widgets.h"

#include <QAction>
#include <QToolTip>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPainter>
#include <QPushButton>
#include <QStyledItemDelegate>
#include <QVBoxLayout>

using namespace uvvis;

namespace {
// a user in the list: the name, then " · group" in the muted colour; the chosen one with an accent bar
class UserDelegate : public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;
    QSize sizeHint(const QStyleOptionViewItem&, const QModelIndex&) const override { return {200, 44}; }
    void paint(QPainter* p, const QStyleOptionViewItem& opt, const QModelIndex& i) const override {
        const Theme& th = Theme::current();
        p->save();
        const QRect r = opt.rect;
        const bool sel = opt.state & QStyle::State_Selected;
        if (sel) {
            QColor bg = th.accent;
            bg.setAlphaF(th.name == "dark" ? 0.14 : 0.16);
            p->fillRect(r, bg);
            p->fillRect(QRect(r.left(), r.top(), 3, r.height()), th.accent);
        } else if (opt.state & QStyle::State_MouseOver) {
            p->fillRect(r, th.panel2);
        }
        QFont bold = Theme::ui(15, QFont::DemiBold), normal = Theme::ui(15);
        const QString name = i.data(Qt::DisplayRole).toString(), group = i.data(Qt::UserRole + 1).toString();
        int x = r.left() + 16;
        p->setFont(bold);
        p->setPen(th.text);
        p->drawText(QRect(x, r.top(), r.width() - 20, r.height()), Qt::AlignVCenter | Qt::AlignLeft, name);
        x += QFontMetrics(bold).horizontalAdvance(name);
        if (!group.isEmpty()) {
            p->setFont(normal);
            p->setPen(th.muted);
            p->drawText(QRect(x, r.top(), r.right() - x, r.height()), Qt::AlignVCenter | Qt::AlignLeft, "  ·  " + group);
        }
        p->restore();
    }
};

QString when(const QDateTime& a, const QDateTime& b) {
    const QDate d = a.date(), today = QDate::currentDate();
    const QString day = d == today ? QStringLiteral("today") : d == today.addDays(-1) ? QStringLiteral("yesterday")
                                                                                     : d.toString("yyyy-MM-dd");
    return day + " " + a.toString("HH:mm") + (b.isValid() ? "–" + b.toString("HH:mm") : QString());
}
}  // namespace

LoginPage::LoginPage(QWidget* parent) : QWidget(parent) {
    setObjectName("loginPage");
    auto* outer = new QVBoxLayout(this);
    outer->setContentsMargins(16, 16, 16, 16);
    auto* col = new QWidget;
    col->setFixedWidth(560);
    auto* v = new QVBoxLayout(col);
    v->setContentsMargins(0, 0, 0, 0);
    v->setSpacing(10);
    auto* title = new QLabel("Who is measuring?");
    title->setObjectName("loginTitle");
    v->addWidget(title);
    m_last = new QLabel;
    m_last->setProperty("role", "info");
    m_last->setTextFormat(Qt::RichText);
    v->addWidget(m_last);
    v->addSpacing(6);
    m_search = new QLineEdit;
    m_search->setObjectName("userSearch");
    m_search->setPlaceholderText("Type to find your name");
    m_search->addAction(searchIcon(Theme::current().muted), QLineEdit::LeadingPosition);
    m_search->installEventFilter(this);
    connect(m_search, &QLineEdit::textChanged, this, &LoginPage::filter);
    connect(m_search, &QLineEdit::returnPressed, this, &LoginPage::start);
    v->addWidget(m_search);
    m_list = new QListWidget;
    m_list->setObjectName("userList");
    m_list->setAccessibleName("Users");
    m_list->setItemDelegate(new UserDelegate(m_list));
    m_list->setMouseTracking(true);
    m_list->setFixedHeight(5 * 44 + 4);
    m_list->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    connect(m_list, &QListWidget::itemDoubleClicked, this, &LoginPage::start);
    v->addWidget(m_list);
    v->addSpacing(4);
    auto* row = new QHBoxLayout;
    row->setSpacing(10);
    m_start = new QPushButton("Start");
    m_start->setObjectName("start");
    m_start->setProperty("primary", true);
    m_start->setCursor(Qt::PointingHandCursor);
    connect(m_start, &QPushButton::clicked, this, &LoginPage::start);
    auto* add = new QPushButton("New user…");
    add->setCursor(Qt::PointingHandCursor);
    connect(add, &QPushButton::clicked, this, &LoginPage::newUser);
    row->addWidget(m_start, 1);
    row->addWidget(add);
    v->addLayout(row);
    v->addSpacing(6);
    auto* foot = new QHBoxLayout;
    m_notes = new QLabel;
    m_notes->setProperty("role", "muted");
    m_notes->setTextFormat(Qt::RichText);
    m_notes->setWordWrap(true);
    m_notes->setAlignment(Qt::AlignLeft | Qt::AlignTop);
    foot->addWidget(m_notes, 1);
    v->addLayout(foot);
    outer->addStretch(2);
    outer->addWidget(col, 0, Qt::AlignHCenter);
    outer->addStretch(3);
}

void LoginPage::reload(const QString& dataRoot, const QString& instrument) {
    m_root = dataRoot;
    m_store = UserStore(dataRoot);
    QString e;
    if (!m_store.load(&e)) QMessageBox::warning(this, "Users", e);
    const QVector<UsageRow> rows = usage::read(dataRoot);
    const Theme& th = Theme::current();
    QString lastSlug;
    if (rows.isEmpty()) {
        m_last->setText(instrument.toHtmlEscaped());
        m_notes->setText("Notes from the last user: none");
    } else {
        const UsageRow& r = rows.last();
        lastSlug = r.slug;
        m_last->setText(QStringLiteral("%1 · last used by <b style='color:%2'>%3</b>, %4")
                            .arg(instrument.toHtmlEscaped(), th.text.name(), r.user.toHtmlEscaped(), when(r.start, r.end)));
        QStringList q;
        for (const QString& p : r.problems) q << "“" + p.toHtmlEscaped() + "”";
        m_notes->setText(q.isEmpty() ? QStringLiteral("Notes from the last user: none")
                                     : QStringLiteral("Notes from the last user: <span style='color:%1'>%2</span>")
                                           .arg(th.accentHover.name(), q.join(" · ")));
    }
    m_search->clear();
    filter();
    for (int i = 0; i < m_list->count(); ++i)
        if (m_list->item(i)->data(Qt::UserRole).toString() == lastSlug) m_list->setCurrentRow(i);
    m_search->setFocus();
}

void LoginPage::filter() {
    const QString q = nameKey(m_search->text());
    const QString keep = m_list->currentItem() ? m_list->currentItem()->data(Qt::UserRole).toString() : QString();
    m_list->clear();
    for (const User& u : m_store.active()) {
        QStringList keys{nameKey(u.name), nameKey(u.group)};
        for (const QString& a : u.aliases) keys << nameKey(a);
        bool hit = q.isEmpty();
        for (const QString& k : keys) hit |= !q.isEmpty() && (k.contains(q) || QString(k).remove(' ').contains(QString(q).remove(' ')));
        if (!hit) continue;
        auto* it = new QListWidgetItem(u.name, m_list);
        it->setData(Qt::UserRole, u.slug);
        it->setData(Qt::UserRole + 1, u.group);
        if (u.slug == keep) m_list->setCurrentItem(it);
    }
    if (!m_list->currentItem() && m_list->count() && !q.isEmpty()) m_list->setCurrentRow(0);
    m_start->setEnabled(m_list->count() > 0);
}

bool LoginPage::eventFilter(QObject* o, QEvent* e) {
    if (o == m_search && e->type() == QEvent::KeyPress) {   // up and down move in the list while typing
        const int k = static_cast<QKeyEvent*>(e)->key();
        if ((k == Qt::Key_Down || k == Qt::Key_Up) && m_list->count()) {
            const int i = std::clamp(m_list->currentRow() + (k == Qt::Key_Down ? 1 : -1), 0, m_list->count() - 1);
            m_list->setCurrentRow(i);
            return true;
        }
    }
    return QWidget::eventFilter(o, e);
}

void LoginPage::start() {
    // the highlighted (selected) name: a click, the keyboard or assistive tools all select; the current row alone
    // is not shown, so it never counts
    if (m_list->count() == 0) return;   // (Enter in the search field with no match)
    QListWidgetItem* item = !m_list->selectedItems().isEmpty() ? m_list->selectedItems().first() : nullptr;
    if (!item && m_list->count() == 1) item = m_list->item(0);
    if (!item) {
        QToolTip::showText(m_list->mapToGlobal(QPoint(12, 12)), QStringLiteral("Choose your name first."), m_list);
        m_list->setFocus();
        return;
    }
    m_list->setCurrentItem(item);
    const User* u = m_store.find(item->data(Qt::UserRole).toString());
    if (u) emit signIn(*u);
}

void LoginPage::newUser() {
    QDialog d(this);
    d.setWindowTitle("New user");
    auto* v = new QVBoxLayout(&d);
    auto* f = new QFormLayout;
    auto* name = new QLineEdit(m_search->text().trimmed());
    name->setPlaceholderText("First and last name");
    name->setMinimumWidth(320);
    auto* group = new QComboBox;
    group->setEditable(true);
    group->addItems(m_store.groups());
    group->setCurrentText({});
    group->lineEdit()->setPlaceholderText("Research group");
    f->addRow("Name", name);
    f->addRow("Group", group);
    v->addLayout(f);
    auto* err = new QLabel;
    err->setProperty("role", "warn");
    err->setWordWrap(true);
    err->hide();
    v->addWidget(err);
    auto* bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    bb->button(QDialogButtonBox::Ok)->setText("Create");
    v->addWidget(bb);
    connect(bb, &QDialogButtonBox::rejected, &d, &QDialog::reject);
    User chosen;
    bool existing = false;
    connect(bb, &QDialogButtonBox::accepted, &d, [&] {
        const QString n = name->text().simplified();
        if (const User* same = m_store.findByName(n)) {   // exactly this name: that's them
            err->setText("This name is already in the list as " + same->name + ".");
            err->show();
            return;
        }
        const QVector<User> like = m_store.similar(n);
        if (!like.isEmpty()) {
            QDialog q(&d);
            q.setWindowTitle("Is this you?");
            auto* qv = new QVBoxLayout(&q);
            auto* t = new QLabel("These names are already in the list. Is one of them you?");
            t->setWordWrap(true);
            qv->addWidget(t);
            auto* list = new QListWidget;
            list->setAccessibleName("Users");
            list->setItemDelegate(new UserDelegate(list));
            for (const User& u : like) {
                auto* it = new QListWidgetItem(u.name, list);
                it->setData(Qt::UserRole, u.slug);
                it->setData(Qt::UserRole + 1, u.group + (u.retired ? QStringLiteral(" (retired)") : QString()));
            }
            list->setCurrentRow(0);
            list->setFixedHeight(std::min(5, int(like.size())) * 44 + 4);
            qv->addWidget(list);
            auto* qb = new QDialogButtonBox;
            QPushButton* me = qb->addButton("Yes, sign in as this user", QDialogButtonBox::AcceptRole);
            QPushButton* other = qb->addButton("No, create " + n, QDialogButtonBox::ActionRole);
            qb->addButton(QDialogButtonBox::Cancel);
            me->setProperty("primary", true);
            int choice = 0;
            connect(me, &QPushButton::clicked, &q, [&] { choice = 1; q.accept(); });
            connect(other, &QPushButton::clicked, &q, [&] { choice = 2; q.accept(); });
            connect(qb, &QDialogButtonBox::rejected, &q, &QDialog::reject);
            connect(list, &QListWidget::itemDoubleClicked, &q, [&] { choice = 1; q.accept(); });
            qv->addWidget(qb);
            if (q.exec() != QDialog::Accepted || choice == 0) return;
            if (choice == 1 && list->currentItem()) {
                const QString slug = list->currentItem()->data(Qt::UserRole).toString();
                if (const User* u = m_store.find(slug)) {
                    if (u->retired) m_store.setRetired(slug, false, nullptr);
                    chosen = *m_store.find(slug);
                    existing = true;
                    d.accept();
                }
                return;
            }
        }
        QString e;
        if (!m_store.add(n, group->currentText(), &chosen, &e)) {
            err->setText(e);
            err->show();
            return;
        }
        d.accept();
    });
    if (d.exec() != QDialog::Accepted) return;
    Q_UNUSED(existing);
    emit signIn(chosen);
}
