#include "app/windowcommands.h"

#include "app/remote.h"

#include <QAbstractButton>
#include <QAbstractSpinBox>
#include <QAction>
#include <QApplication>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QHash>
#include <QGroupBox>
#include <QJsonArray>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMainWindow>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QScrollBar>
#include <QTabBar>
#include <QTabWidget>
#include <QTableWidget>
#include <QTimer>

namespace {
const QStringList kGeneral{QStringLiteral("commands"), QStringLiteral("state"), QStringLiteral("texts"), QStringLiteral("page"),
                           QStringLiteral("open"), QStringLiteral("simulator"), QStringLiteral("connect"), QStringLiteral("disconnect"),
                           QStringLiteral("start"), QStringLiteral("stop"), QStringLiteral("answer"), QStringLiteral("picture"),
                           QStringLiteral("quit")};

QJsonObject fail(const QString &e, int code = 1) {
    return {{QStringLiteral("ok"), false}, {QStringLiteral("error"), e}, {QStringLiteral("code"), code}};
}
QJsonObject ok() { return {{QStringLiteral("ok"), true}}; }

// controls a person operates; the parts Qt makes inside others (a spin box's field, a table's corner) are not
bool isControl(const QWidget *w) {
    if (w->objectName().startsWith(QLatin1String("qt_")) && !qobject_cast<const QTabBar *>(w)) return false;
    for (const QWidget *p = w->parentWidget(); p; p = p->parentWidget()) {
        if (qobject_cast<const QAbstractSpinBox *>(p) || qobject_cast<const QComboBox *>(p) || qobject_cast<const QMenu *>(p) ||
            qobject_cast<const QTabBar *>(p) || qobject_cast<const QLineEdit *>(p) || qobject_cast<const QFileDialog *>(p)) return false;
        if (qobject_cast<const QAbstractItemView *>(p) && qobject_cast<const QAbstractButton *>(w) && w->metaObject()->className() == QByteArray("QTableCornerButton")) return false;
        if (p->isWindow()) break;
    }
    if (auto *e = qobject_cast<const QLineEdit *>(w)) return !e->isReadOnly();
    if (auto *e = qobject_cast<const QPlainTextEdit *>(w)) return !e->isReadOnly();
    if (auto *t = qobject_cast<const QTextEdit *>(w)) return !t->isReadOnly();
    return qobject_cast<const QAbstractButton *>(w) || qobject_cast<const QComboBox *>(w) || qobject_cast<const QAbstractSpinBox *>(w) ||
           qobject_cast<const QTabBar *>(w) || qobject_cast<const QListWidget *>(w) || qobject_cast<const QTableWidget *>(w);
}

QString standardName(const QDialog *d, QAbstractButton *b) {   // yes, no, ok ...: the same in every language and system
    int s = 0;
    if (auto *m = qobject_cast<const QMessageBox *>(d)) s = int(m->standardButton(b));
    else
        for (const QDialogButtonBox *x : d->findChildren<QDialogButtonBox *>())
            if (x->buttons().contains(b)) s = int(x->standardButton(b));
    switch (s) {
    case QMessageBox::Ok: return QStringLiteral("ok");
    case QMessageBox::Yes: return QStringLiteral("yes");
    case QMessageBox::No: return QStringLiteral("no");
    case QMessageBox::Cancel: return QStringLiteral("cancel");
    case QMessageBox::Close: return QStringLiteral("close");
    default: return {};
    }
}
QDialog *openDialog() { return qobject_cast<QDialog *>(QApplication::activeModalWidget()); }
}  // namespace

WindowCommands::WindowCommands(QMainWindow *window, RemoteControl *remote) : QObject(window), window_(window), remote_(remote) {
    qApp->installEventFilter(this);
}

bool WindowCommands::eventFilter(QObject *o, QEvent *e) {
    if ((e->type() == QEvent::MouseButtonPress || e->type() == QEvent::KeyPress) && e->spontaneous()) person_ = true;
    if (e->type() == QEvent::Show && !e->spontaneous())
        if (auto *d = qobject_cast<QDialog *>(o)) d->setProperty("openedOutside", acted_ && !person_);
    return false;
}

void WindowCommands::forget() {
    person_ = true, acted_ = false;
    for (QWidget *w : QApplication::topLevelWidgets())
        if (qobject_cast<QDialog *>(w)) w->setProperty("openedOutside", false);
}

QString WindowCommands::refusal(QWidget *w) const {
    auto *d = qobject_cast<QDialog *>(w->window());
    if (!d || !d->isModal() || !real || !real() || d->property("openedOutside").toBool()) return {};
    if (auto *b = qobject_cast<QAbstractButton *>(w)) {
        const QString s = standardName(d, b), t = slug(b->text());
        if (s == QLatin1String("cancel") || s == QLatin1String("close") || t == QLatin1String("stop")) return {};
    }
    return QStringLiteral("A person opened this dialog, and a real instrument is connected: finish it at the window. From outside: stop, answer cancel.");
}

QString WindowCommands::slug(QString s) {
    if (Qt::mightBeRichText(s)) s.remove(QRegularExpression(QStringLiteral("<[^>]*>")));
    s.remove(QLatin1Char('&'));
    s.replace(QChar(0x0394), QStringLiteral("delta ")).replace(QChar(0x03A9), QStringLiteral(" ohm")).replace(QChar(0x03B1), QStringLiteral("alpha"))
        .replace(QChar(0x03B2), QStringLiteral("beta")).replace(QChar(0x03BD), QStringLiteral("scan rate")).replace(QChar(0x03C4), QStringLiteral("tau"))
        .replace(QChar(0x00B5), QStringLiteral("u")).replace(QChar(0x03BC), QStringLiteral("u")).replace(QChar(0x2212), QStringLiteral("minus "))
        .replace(QChar(0x2192), QStringLiteral(" to ")).replace(QLatin1Char('%'), QStringLiteral(" percent "));
    static const QRegularExpression brackets(QStringLiteral("\\([^)]*\\)")), other(QStringLiteral("[^a-z0-9]+")), step(QStringLiteral("^\\d+\\s+(?=\\D)"));
    s = s.normalized(QString::NormalizationForm_KD).toLower();
    s.remove(brackets);
    s = s.trimmed();
    s.remove(step);
    s.replace(other, QStringLiteral("-"));
    while (s.startsWith(QLatin1Char('-'))) s.remove(0, 1);
    while (s.endsWith(QLatin1Char('-'))) s.chop(1);
    return s;
}

QList<WindowCommands::Entry> WindowCommands::bind() {
    QList<Entry> out;
    QHash<QString, QObject *> used;
    auto add = [&](QObject *o, const QString &page, const QString &own, bool clear) {
        QString name = o->property("commandFull").toString();
        if (name.isEmpty()) {
            name = page + QLatin1Char('.') + (own.isEmpty() ? QStringLiteral("control") : own);
            bool plain = clear && !own.isEmpty();
            if (used.contains(name)) {
                plain = false;
                int n = 2;
                while (used.contains(QStringLiteral("%1-%2").arg(name).arg(n))) ++n;
                name += QStringLiteral("-%1").arg(n);
            }
            o->setProperty("commandFull", name);
            o->setProperty("commandUnclear", !plain);
        }
        used.insert(name, o);
        out << Entry{name, o};
    };
    std::function<void(const QList<QAction *> &, const QString &)> menus = [&](const QList<QAction *> &as, const QString &at) {
        for (QAction *a : as) {
            if (a->isSeparator()) continue;
            const QString own = slug(a->text());
            if (a->menu()) menus(a->menu()->actions(), at.isEmpty() ? own : at + QLatin1Char('.') + own);
            else add(a, at, own, true);
        }
    };
    menus(window_->menuBar()->actions(), {});
    QList<QWidget *> roots{window_};
    for (QWidget *w : QApplication::topLevelWidgets())
        if (qobject_cast<QDialog *>(w) && w->isVisible()) roots << w;
    for (QWidget *root : roots) {
        const QString base = root == window_ ? QStringLiteral("window")
                             : slug(root->windowTitle()).isEmpty() ? QStringLiteral("message") : slug(root->windowTitle());
        for (QWidget *w : root->findChildren<QWidget *>()) {
            if (w->window() != root || !isControl(w)) continue;
            QString page;
            for (QWidget *p = w->parentWidget(); p && page.isEmpty(); p = p->parentWidget()) page = p->property("commandPage").toString();
            if (page.isEmpty()) page = base;
            QString own = w->property("command").toString();
            if (own.isEmpty()) {
                const QLabel *l = qobject_cast<QAbstractButton *>(w) ? nullptr : RemoteControl::labelFor(w);
                if (l) own = slug(l->text());
                if (auto *b = qobject_cast<QAbstractButton *>(w)) own = slug(b->text().isEmpty() ? b->toolTip() : b->text());
                if (own.isEmpty()) own = slug(w->accessibleName());
                if (own.isEmpty() && !w->objectName().isEmpty() && !w->objectName().startsWith(QLatin1String("qt_"))) {
                    QString n = w->objectName();
                    own = slug(n.replace(QRegularExpression(QStringLiteral("([a-z])([A-Z])")), QStringLiteral("\\1-\\2")));
                }
                if (own.isEmpty())
                    if (auto *t = qobject_cast<QTabBar *>(w)) own = t->count() ? QStringLiteral("tab") : QString();
                if (own.isEmpty() && w->parentWidget())
                    if (auto *g = qobject_cast<QGroupBox *>(w->parentWidget())) own = slug(g->title());
            }
            if (own.isEmpty() && root != window_ && qobject_cast<QTableWidget *>(w)) own = QStringLiteral("table");
            add(w, page, own, true);
        }
    }
    return out;
}

QStringList WindowCommands::generalNames() { return kGeneral; }

QStringList WindowCommands::names() {
    QStringList n = kGeneral;
    for (const Entry &e : bind()) n << e.name;
    return n;
}

QStringList WindowCommands::unclear() {
    static const QRegularExpression good(QStringLiteral("^[a-z][a-z0-9-]*(\\.[a-z0-9][a-z0-9-]*)+$"));
    QStringList bad;
    for (const Entry &e : bind())
        if (e.object->property("commandUnclear").toBool() || !good.match(e.name).hasMatch() || e.name.size() > 64)
            bad << QStringLiteral("%1 (%2 \"%3\")").arg(e.name, QString::fromLatin1(e.object->metaObject()->className()), e.object->objectName());
    return bad;
}

QJsonObject WindowCommands::describe(const Entry &e) const {
    QJsonObject o{{QStringLiteral("name"), e.name}};
    if (auto *a = qobject_cast<QAction *>(e.object)) {
        if (a->isCheckable()) o[QStringLiteral("on")] = a->isChecked();
        if (!a->isEnabled()) o[QStringLiteral("enabled")] = false;
        return o;
    }
    auto *w = static_cast<QWidget *>(e.object);
    const QJsonObject c = remote_->describe(w);
    for (auto it = c.begin(); it != c.end(); ++it)
        if (it.key() != QLatin1String("name")) o[it.key()] = it.value();
    if (!w->isVisible()) o[QStringLiteral("shown")] = false;
    return o;
}

QJsonObject WindowCommands::question() const {
    QDialog *d = openDialog();
    if (!d) return {};
    QJsonObject o{{QStringLiteral("title"), d->windowTitle()}};
    if (auto *m = qobject_cast<QMessageBox *>(d)) o[QStringLiteral("text")] = QString(m->text() + QLatin1Char(' ') + m->informativeText()).trimmed();
    if (auto *f = qobject_cast<QFileDialog *>(d))
        o[QStringLiteral("text")] = f->acceptMode() == QFileDialog::AcceptSave ? QStringLiteral("answer FILE to save, or cancel") : QStringLiteral("answer FILE to open, or cancel");
    QJsonArray a;
    if (!qobject_cast<QFileDialog *>(d))
        for (QAbstractButton *b : d->findChildren<QAbstractButton *>())
            if (b->window() == d && b->isVisible() && qobject_cast<QPushButton *>(b)) a << (standardName(d, b).isEmpty() ? slug(b->text()) : standardName(d, b));
    o[QStringLiteral("answers")] = a;
    return o;
}

QJsonObject WindowCommands::answer(const QString &text, const QString &cwd) {
    QDialog *d = openDialog();
    if (!d) return fail(QStringLiteral("no dialog is open"));
    if (text.isEmpty()) {
        QJsonObject o = ok();
        o[QStringLiteral("dialog")] = question();
        return o;
    }
    QPointer<QDialog> p = d;
    if (auto *f = qobject_cast<QFileDialog *>(d)) {
        if (slug(text) != QLatin1String("cancel")) {
            if (const QString why = refusal(d); !why.isEmpty()) return fail(why);
            auto *name = f->findChild<QLineEdit *>(QStringLiteral("fileNameEdit"));
            if (!name) return fail(QStringLiteral("this file dialog belongs to the system: answer it at the window"));
            name->setText(QDir::toNativeSeparators(QDir(cwd).absoluteFilePath(text)));
        }
        acting();
        const bool cancel = slug(text) == QLatin1String("cancel");
        later(d, [p, cancel] {
            if (!p) return;
            if (cancel) p->reject();
            else QMetaObject::invokeMethod(p.data(), "accept");   // (protected there; asks before it replaces a file)
        });
        return ok();
    }
    for (QAbstractButton *b : d->findChildren<QAbstractButton *>()) {
        if (b->window() != d || !b->isVisible() || (slug(b->text()) != slug(text) && standardName(d, b) != slug(text))) continue;
        if (!b->isEnabled()) return fail(QStringLiteral("that button is disabled"));
        return remote_->handle({{QStringLiteral("cmd"), QStringLiteral("click")}}, b);
    }
    QJsonObject o = fail(QStringLiteral("no such answer"));
    o[QStringLiteral("dialog")] = question();
    return o;
}

QJsonObject WindowCommands::state() const {
    QJsonObject o = remote_->handle({{QStringLiteral("cmd"), QStringLiteral("status")}});
    o.remove(QStringLiteral("dialog"));
    if (const QJsonObject q = question(); !q.isEmpty()) o[QStringLiteral("dialog")] = q;
    return o;
}

QJsonObject WindowCommands::use(const Entry &e, const QStringList &args) {
    if (auto *a = qobject_cast<QAction *>(e.object)) {
        if (openDialog()) return fail(QStringLiteral("a dialog is open: answer it first"));
        if (!a->isEnabled()) return fail(QStringLiteral("not available now"));
        if (a->isCheckable() && !args.isEmpty()) {
            const QString v = args.first().toLower();
            if (v != QLatin1String("on") && v != QLatin1String("off")) return fail(QStringLiteral("on or off"), 2);
            if (a->isChecked() == (v == QLatin1String("on"))) return ok();
        }
        acting();
        later(a, [a] { a->trigger(); });
        return ok();
    }
    auto *w = static_cast<QWidget *>(e.object);
    if (QDialog *d = openDialog(); d && w->window() != d) return fail(QStringLiteral("a dialog is open: answer it first"));
    auto *b = qobject_cast<QAbstractButton *>(w);
    if (args.isEmpty() && (!b || b->isCheckable())) {
        QJsonObject o = describe(e);
        o[QStringLiteral("ok")] = true;
        return o;
    }
    if (const QString why = refusal(w); !why.isEmpty()) return fail(why);
    if (show && w->window() == window_) show(w);
    if (!w->isVisible()) return fail(QStringLiteral("not shown with the present settings"));
    if (!w->isEnabled()) return fail(QStringLiteral("not available now"));
    QJsonObject r{{QStringLiteral("cmd"), QStringLiteral("set")}};
    if (b && !b->isCheckable()) {
        r[QStringLiteral("cmd")] = QStringLiteral("click");
        if (auto *pb = qobject_cast<QPushButton *>(b); !args.isEmpty() && !(pb && pb->menu())) return fail(QStringLiteral("a button takes no value"), 2);
        if (!args.isEmpty()) r[QStringLiteral("item")] = args.join(QLatin1Char(' '));
    } else if (b) {
        const QString v = args.first().toLower();
        if (v != QLatin1String("on") && v != QLatin1String("off")) return fail(QStringLiteral("on or off"), 2);
        r[QStringLiteral("value")] = v == QLatin1String("on");
    } else if (qobject_cast<QTabBar *>(w)) {
        auto *t = static_cast<QTabBar *>(w);
        QStringList have;
        for (int k = 0; k < t->count(); ++k) have << slug(t->tabText(k));
        const int k = int(have.indexOf(slug(args.join(QLatin1Char(' ')))));
        if (k < 0) return fail(QStringLiteral("no such tab; there are: ") + have.join(QStringLiteral(", ")));
        r[QStringLiteral("cmd")] = QStringLiteral("click"), r[QStringLiteral("text")] = t->tabText(k);
    } else if (qobject_cast<QTableWidget *>(w)) {
        if (args.size() != 3) return fail(QStringLiteral("a table needs ROW COLUMN VALUE"), 2);
        r[QStringLiteral("row")] = args[0].toInt(), r[QStringLiteral("column")] = args[1].toInt();
        r[QStringLiteral("value")] = args[2] == QLatin1String("on") ? QJsonValue(true) : args[2] == QLatin1String("off") ? QJsonValue(false) : QJsonValue(args[2]);
    } else {
        const QString v = args.join(QLatin1Char(' '));
        bool number = false;
        const int n = v.toInt(&number);
        r[QStringLiteral("value")] = number && qobject_cast<QListWidget *>(w) ? QJsonValue(n) : QJsonValue(v);
    }
    return remote_->handle(r, w);
}

void WindowCommands::run(const QJsonObject &request, const Reply &reply) {
    const QString name = request.value(QStringLiteral("name")).toString(), cwd = request.value(QStringLiteral("cwd")).toString();
    QStringList args;
    for (const QJsonValue &v : request.value(QStringLiteral("args")).toArray()) args << v.toString();
    const QString first = args.value(0);
    auto file = [&](const QString &f) { return QDir(cwd).absoluteFilePath(f); };
    QJsonObject r = ok();
    if (name == QLatin1String("commands")) {
        QJsonArray a;
        for (const QString &g : kGeneral)
            if (g.contains(first)) a << QJsonObject{{QStringLiteral("name"), g}};
        for (const Entry &e : bind())
            if (e.name.contains(first)) a << describe(e);
        r[QStringLiteral("commands")] = a;
        return reply(r);
    }
    if (name == QLatin1String("state")) return reply(state());
    if (name == QLatin1String("texts")) return reply(remote_->handle({{QStringLiteral("cmd"), name}}));
    if (name == QLatin1String("answer") && args.isEmpty()) return reply(answer({}, cwd));
    if (name == QLatin1String("stop")) {   // always, also with a dialog open
        ++stops_;
        if (stop) stop();
        // answered when the run has ended: "ok" means the cell is off
        auto *t = new QTimer(this);
        connect(t, &QTimer::timeout, this, [this, t, reply, n = 0]() mutable {
            const QString c = cell ? cell() : QStringLiteral("off");
            if (c.isEmpty() && ++n < 600) return;
            t->deleteLater();
            t->stop();
            QJsonObject o = c == QLatin1String("not confirmed off") || c.isEmpty()
                                ? fail(QStringLiteral("Cell not confirmed off. Switch it off at the instrument.")) : ok();
            o[QStringLiteral("cell")] = c.isEmpty() ? QStringLiteral("not confirmed off") : c;
            reply(o);
        });
        t->start(50);
        return;
    }
    if (name == QLatin1String("page") && args.isEmpty()) {
        r[QStringLiteral("pages")] = QJsonArray::fromStringList(pages ? pages() : QStringList());
        return reply(r);
    }
    if (name == QLatin1String("picture")) {
        if (first.isEmpty() || !first.endsWith(QLatin1String(".png"), Qt::CaseInsensitive)) return reply(fail(QStringLiteral("picture FILE.png [WIDTHxHEIGHT]"), 2));
        if (const QStringList wh = args.value(1).split(QLatin1Char('x')); wh.size() == 2) window_->resize(wh[0].toInt(), wh[1].toInt());
        later(this, [this, reply, path = file(first)] {   // (not after Take over)
            reply(remote_->handle({{QStringLiteral("cmd"), QStringLiteral("screenshot")}, {QStringLiteral("path"), path}}));
        }, 150);
        return;
    }
    const bool general = kGeneral.contains(name);
    if (general && name != QLatin1String("answer") && openDialog()) {
        r = fail(QStringLiteral("a dialog is open: answer it first"));
        r[QStringLiteral("dialog")] = question();
        return reply(r);
    }
    // a file dialog that a command opens is Qt's own, not the system's: it can be answered from outside
    const bool native = !QCoreApplication::testAttribute(Qt::AA_DontUseNativeDialogs);
    if (native) QCoreApplication::setAttribute(Qt::AA_DontUseNativeDialogs, true);
    if (name == QLatin1String("answer")) r = answer(args.join(QLatin1Char(' ')), cwd);
    else if (name == QLatin1String("page")) {
        if (!goTo || !goTo(slug(args.join(QLatin1Char(' '))))) {
            r = fail(QStringLiteral("no such page"));
            r[QStringLiteral("pages")] = QJsonArray::fromStringList(pages ? pages() : QStringList());
        }
    } else if (name == QLatin1String("open")) {
        QJsonArray fs;
        for (const QString &f : args) {
            if (!QFileInfo::exists(file(f))) r = fail(QStringLiteral("no such file: ") + f);
            fs << file(f);
        }
        if (r.value(QStringLiteral("ok")).toBool()) r = remote_->handle({{QStringLiteral("cmd"), name}, {QStringLiteral("files"), fs}});
    } else if (name == QLatin1String("simulator")) {
        if (first != QLatin1String("on") && first != QLatin1String("off")) r = fail(QStringLiteral("simulator on or off"), 2);
        else if (const QString why = simulator ? simulator(first == QLatin1String("on")) : QString(); !why.isEmpty()) r = fail(why);
    } else {
        // connect, disconnect, start: the buttons a person presses
        QString want = name;
        if (name == QLatin1String("connect") || name == QLatin1String("disconnect")) want = QStringLiteral("window.connect");
        if (name == QLatin1String("start")) want = QStringLiteral("setup.start");
        if (name == QLatin1String("quit")) want = QStringLiteral("file.quit");
        r = fail(QStringLiteral("no such command: %1 (see: commands)").arg(name), 2);
        for (const Entry &e : bind())
            if (e.name == want) {
                auto *b = qobject_cast<QAbstractButton *>(e.object);
                const bool connected = b && b->property("connected").toBool();
                const QString why = busy && (name == QLatin1String("connect") || name == QLatin1String("disconnect")) ? busy() : QString();
                if (name == QLatin1String("connect") && connected) r = fail(QStringLiteral("already connected"));
                else if (name == QLatin1String("disconnect") && !connected) r = fail(QStringLiteral("not connected"));
                else if (!why.isEmpty()) r = fail(why);
                else r = use(e, general ? QStringList() : args);
                break;
            }
    }
    // answered when it is done, or when a dialog waits
    QTimer::singleShot(80, this, [this, reply, r, native] {
        if (native) QCoreApplication::setAttribute(Qt::AA_DontUseNativeDialogs, false);
        QJsonObject o = r;
        if (const QJsonObject q = question(); !q.isEmpty()) o[QStringLiteral("dialog")] = q;
        reply(o);
    });
}
