#include "core/users.h"

#include <QDate>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSaveFile>
#include <algorithm>

namespace uvvis {

QJsonObject User::toJson() const {
    QJsonObject o{{"name", name}, {"group", group}, {"slug", slug}, {"created", created}};
    if (retired) o["retired"] = true;
    if (!aliases.isEmpty()) o["aliases"] = QJsonArray::fromStringList(aliases);
    return o;
}

User User::fromJson(const QJsonObject& o) {
    User u;
    u.name = o["name"].toString();
    u.group = o["group"].toString();
    u.slug = o["slug"].toString();
    if (u.slug.isEmpty()) u.slug = slugify(u.name);
    u.retired = o["retired"].toBool();
    u.created = o["created"].toString();
    for (const QJsonValue& v : o["aliases"].toArray()) u.aliases << v.toString();
    return u;
}

static QString plain(const QString& in) {   // lower case, no accents
    const QString d = in.toLower().normalized(QString::NormalizationForm_D);
    QString out;
    for (const QChar c : d) {
        if (c.category() == QChar::Mark_NonSpacing) continue;
        switch (c.unicode()) {   // letters that don't decompose
        case 0x00F8: out += 'o'; break;    // ø
        case 0x0142: out += 'l'; break;    // ł
        case 0x0111: out += 'd'; break;    // đ
        case 0x00E6: out += "ae"; break;   // æ
        case 0x0153: out += "oe"; break;   // œ
        case 0x00DF: out += "ss"; break;   // ß
        case 0x00FE: out += "th"; break;   // þ
        default: out += c;
        }
    }
    return out;
}

QString nameKey(const QString& name) {
    QString s = plain(name);
    for (QChar& c : s)
        if (!c.isLetterOrNumber()) c = ' ';
    return s.simplified();
}

QString slugify(const QString& name) { return nameKey(name).replace(' ', '-'); }

static int distance(const QString& a, const QString& b) {   // Levenshtein
    QVector<int> prev(b.size() + 1), cur(b.size() + 1);
    for (int j = 0; j <= b.size(); ++j) prev[j] = j;
    for (int i = 1; i <= a.size(); ++i) {
        cur[0] = i;
        for (int j = 1; j <= b.size(); ++j)
            cur[j] = std::min({prev[j] + 1, cur[j - 1] + 1, prev[j - 1] + (a[i - 1] == b[j - 1] ? 0 : 1)});
        std::swap(prev, cur);
    }
    return prev[b.size()];
}

bool namesLookAlike(const QString& a, const QString& b) {
    const QString ka = nameKey(a), kb = nameKey(b);
    if (ka.isEmpty() || kb.isEmpty()) return false;
    const QString ca = QString(ka).remove(' '), cb = QString(kb).remove(' ');
    if (ca == cb) return true;
    if (std::min(ca.size(), cb.size()) >= 3 && (ca.contains(cb) || cb.contains(ca))) return true;
    const QStringList ta = ka.split(' '), tb = kb.split(' ');
    for (const QString& x : ta)
        for (const QString& y : tb)
            if (x.size() >= 3 && y.size() >= 3 && x.left(3) == y.left(3)) return true;   // a shared word or start
    auto initials = [](const QStringList& t) {
        QString s;
        for (const QString& w : t) s += w.left(1);
        return s;
    };
    if (ta.size() > 1 && initials(ta) == cb) return true;
    if (tb.size() > 1 && initials(tb) == ca) return true;
    const int n = std::max(ca.size(), cb.size());
    return distance(ca, cb) <= (n >= 8 ? 2 : n >= 4 ? 1 : 0);
}

static const QStringList kReserved = {"logs", "sessions", "methods"};
static bool reservedSlug(const QString& slug) {   // also a date: the old <date>/<operator> folders
    static const QRegularExpression date(QStringLiteral("^\\d{4}-\\d{2}-\\d{2}"));
    return kReserved.contains(slug) || slug.startsWith("methods-") || date.match(slug).hasMatch();
}

UserStore::UserStore(const QString& dataRoot) : m_root(dataRoot) {}

bool UserStore::load(QString* error) {
    m_users.clear();
    QFile f(file());
    if (!f.exists()) {   // a new data folder: one shared guest
        m_users << User{"Guest", "visitor", "guest", false, QDate::currentDate().toString(Qt::ISODate), {}};
        return true;
    }
    if (!f.open(QIODevice::ReadOnly)) {
        if (error) *error = "can't read " + f.fileName();
        return false;
    }
    QJsonParseError pe;
    const QJsonDocument d = QJsonDocument::fromJson(f.readAll(), &pe);
    if (!d.isObject()) {
        if (error) *error = f.fileName() + ": " + pe.errorString();
        return false;
    }
    for (const QJsonValue& v : d.object()["users"].toArray()) {
        const User u = User::fromJson(v.toObject());
        if (!u.name.isEmpty()) m_users << u;
    }
    return true;
}

bool UserStore::save(QString* error) const {
    QDir().mkpath(m_root);
    QJsonArray a;
    for (const User& u : m_users) a.append(u.toJson());
    QSaveFile f(file());
    if (!f.open(QIODevice::WriteOnly) ||
        f.write(QJsonDocument(QJsonObject{{"users", a}}).toJson()) < 0 || !f.commit()) {
        if (error) *error = "can't write " + file();
        return false;
    }
    return true;
}

QVector<User> UserStore::active() const {
    QVector<User> v;
    for (const User& u : m_users)
        if (!u.retired) v << u;
    std::sort(v.begin(), v.end(), [](const User& a, const User& b) { return nameKey(a.name) < nameKey(b.name); });
    return v;
}

const User* UserStore::find(const QString& slug) const {
    for (const User& u : m_users)
        if (u.slug == slug) return &u;
    return nullptr;
}
User* UserStore::findMutable(const QString& slug) {
    for (User& u : m_users)
        if (u.slug == slug) return &u;
    return nullptr;
}
const User* UserStore::findByName(const QString& name) const {
    for (const User& u : m_users)
        if (u.name.compare(name.trimmed(), Qt::CaseInsensitive) == 0) return &u;
    return nullptr;
}

QStringList UserStore::groups() const {
    QStringList g;
    for (const User& u : m_users)
        if (!u.group.isEmpty() && !g.contains(u.group)) g << u.group;
    g.sort(Qt::CaseInsensitive);
    return g;
}

QVector<User> UserStore::similar(const QString& name) const {
    QVector<User> v;
    for (const User& u : m_users) {
        bool like = namesLookAlike(name, u.name);
        for (const QString& a : u.aliases) like |= namesLookAlike(name, a);
        if (like) v << u;
    }
    return v;
}

static bool checkName(const UserStore& s, const QString& name, const QString& exceptSlug, QString* error) {
    const QString slug = slugify(name);
    if (slug.isEmpty()) {
        if (error) *error = "Enter a name.";
        return false;
    }
    if (reservedSlug(slug)) {
        if (error) *error = "This name can't be used; choose another.";
        return false;
    }
    for (const User& u : s.users()) {
        if (u.slug == exceptSlug) continue;
        if (u.name.compare(name, Qt::CaseInsensitive) == 0 || u.slug == slug) {
            if (error) *error = "This name is already in the list as " + u.name + ".";
            return false;
        }
    }
    return true;
}

bool UserStore::add(const QString& name0, const QString& group, User* added, QString* error) {
    const QString name = name0.simplified();
    if (!checkName(*this, name, {}, error)) return false;
    User u{name, group.simplified(), slugify(name), false, QDate::currentDate().toString(Qt::ISODate), {}};
    m_users << u;
    if (!save(error)) {
        m_users.removeLast();
        return false;
    }
    if (added) *added = u;
    return true;
}

bool UserStore::rename(const QString& slug, const QString& newName0, QString* error) {
    const QString newName = newName0.simplified();
    User* u = findMutable(slug);
    if (!u) {
        if (error) *error = "No such user.";
        return false;
    }
    // the folder keeps its name; only a different person's name or folder is refused
    const QString s2 = slugify(newName);
    if (s2.isEmpty() || reservedSlug(s2)) {
        if (error) *error = "This name can't be used; choose another.";
        return false;
    }
    for (const User& o : m_users)
        if (o.slug != slug && (o.name.compare(newName, Qt::CaseInsensitive) == 0 || o.slug == s2)) {
            if (error) *error = "This name is already in the list as " + o.name + ".";
            return false;
        }
    if (!u->aliases.contains(u->name)) u->aliases << u->name;
    u->name = newName;
    return save(error);
}

bool UserStore::setGroup(const QString& slug, const QString& group, QString* error) {
    User* u = findMutable(slug);
    if (!u) {
        if (error) *error = "No such user.";
        return false;
    }
    u->group = group.simplified();
    return save(error);
}

bool UserStore::setRetired(const QString& slug, bool retired, QString* error) {
    User* u = findMutable(slug);
    if (!u) {
        if (error) *error = "No such user.";
        return false;
    }
    u->retired = retired;
    return save(error);
}

// moves one file; a clash gets "_<tag>" before the suffix; day logs (log.csv) are appended instead
static bool moveFile(const QString& from, const QString& to, const QString& tag, QString* error) {
    QDir().mkpath(QFileInfo(to).absolutePath());
    if (QFileInfo(to).fileName() == "log.csv" && QFile::exists(to)) {
        QFile a(from), b(to);
        if (!a.open(QIODevice::ReadOnly) || !b.open(QIODevice::Append)) {
            if (error) *error = "can't merge " + from + " into " + to;
            return false;
        }
        a.readLine();   // the header
        b.write(a.readAll());
        a.close();
        return QFile::remove(from);
    }
    QString dest = to;
    for (int k = 1; QFile::exists(dest); ++k) {
        const QFileInfo fi(to);
        dest = fi.absolutePath() + "/" + fi.completeBaseName() + "_" + tag + (k > 1 ? QString::number(k) : QString()) +
               (fi.suffix().isEmpty() ? QString() : "." + fi.suffix());
    }
    if (QFile::rename(from, dest)) return true;
    if (QFile::copy(from, dest) && QFile::remove(from)) return true;
    if (error) *error = "can't move " + from + " to " + dest;
    return false;
}

bool UserStore::merge(const QString& fromSlug, const QString& intoSlug, QString* error) {
    User* from = findMutable(fromSlug);
    User* into = findMutable(intoSlug);
    if (!from || !into || from == into) {
        if (error) *error = "Choose two different users.";
        return false;
    }
    const QString src = folder(fromSlug), dst = folder(intoSlug);
    if (QDir(src).exists()) {
        QDirIterator it(src, QDir::Files | QDir::Hidden, QDirIterator::Subdirectories);
        QStringList files;
        while (it.hasNext()) files << it.next();
        for (const QString& f : files)
            if (!moveFile(f, dst + f.mid(src.size()), fromSlug, error)) return false;
        QDir(src).removeRecursively();   // only empty folders are left
    }
    QStringList names = from->aliases;
    names.prepend(from->name);
    for (const QString& n : names)
        if (!into->aliases.contains(n) && n != into->name) into->aliases << n;
    if (into->group.isEmpty()) into->group = from->group;
    m_users.erase(m_users.begin() + (from - m_users.data()));
    return save(error);
}

int UserStore::importOperators(const QStringList& names, QString* error) {
    if (QFile::exists(file())) return 0;
    if (!load(error)) return 0;
    int n = 0;
    for (const QString& name0 : names) {
        const QString name = name0.simplified();
        const QString slug = slugify(name);
        if (slug.isEmpty() || reservedSlug(slug) || find(slug) || findByName(name)) continue;
        m_users << User{name, {}, slug, false, QDate::currentDate().toString(Qt::ISODate), {}};
        ++n;
    }
    return save(error) ? n : 0;
}

}  // namespace uvvis
