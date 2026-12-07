#pragma once
// The sign-in page (as in LibreIR, without an administrator): "Who is measuring?", the last user, time and notes,
// a search box over the user list, Start and New user… (with "Is this you?" for names that look alike). No password.
#include "core/users.h"

#include <QWidget>

class QLabel;
class QLineEdit;
class QListWidget;
class QPushButton;

class LoginPage : public QWidget {
    Q_OBJECT
public:
    explicit LoginPage(QWidget* parent = nullptr);
    void reload(const QString& dataRoot, const QString& instrument);   // the list, the last user and their notes
    bool eventFilter(QObject* o, QEvent* e) override;
    void start();                                      // sign in the selected user (Start, or Enter)

signals:
    void signIn(const uvvis::User& user);

private:
    void filter();
    void newUser();
    QString m_root;
    uvvis::UserStore m_store{QString()};
    QLabel *m_last = nullptr, *m_notes = nullptr;
    QLineEdit* m_search = nullptr;
    QListWidget* m_list = nullptr;
    QPushButton* m_start = nullptr;
};
