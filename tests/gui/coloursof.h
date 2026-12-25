#pragma once
// Every colour written into the texts, style sheets, items and plots of a window, in order: a window whose theme was
// changed while it ran must have the same ones as a window that began in that theme.
#include "app/plot.h"
#include <QAbstractItemView>
#include <QLabel>
#include <QRegularExpression>
#include <QTextBlock>
#include <QTextEdit>

inline QStringList coloursOf(QWidget &w) {
    static const QRegularExpression re("#[0-9a-fA-F]{6,8}\\b");
    QStringList out;
    const auto put = [&](const QObject *o, const QString &what, const QString &c) {
        out << QString::fromLatin1(o->metaObject()->className()) + ' ' + o->objectName() + ' ' + what + ' ' + c.toLower();
    };
    for (auto *c : w.findChildren<QWidget *>()) {
        for (auto i = re.globalMatch(c->styleSheet()); i.hasNext();) put(c, "style", i.next().captured());
        if (auto *l = qobject_cast<QLabel *>(c)) {
            if (l->text().contains("style="))
                for (auto i = re.globalMatch(l->text()); i.hasNext();) put(l, "text", i.next().captured());
            put(l, "palette", l->palette().color(l->foregroundRole()).name());
        } else if (auto *e = qobject_cast<QTextEdit *>(c)) {
            for (QTextBlock b = e->document()->begin(); b.isValid(); b = b.next())
                for (auto i = b.begin(); !i.atEnd(); ++i)
                    if (i.fragment().charFormat().hasProperty(QTextFormat::ForegroundBrush))
                        put(e, QString(), i.fragment().charFormat().foreground().color().name());
        } else if (auto *p = qobject_cast<Plot *>(c)) {
            for (const Plot::Series &s : p->series()) put(p, QString(s.label).remove(QRegularExpression("[0-9.]")), s.color.name());
        } else if (auto *v = qobject_cast<QAbstractItemView *>(c); v && v->model()) {
            for (int r = 0; r < v->model()->rowCount(); ++r)
                for (int k = 0; k < v->model()->columnCount(); ++k)
                    if (const QVariant f = v->model()->index(r, k).data(Qt::ForegroundRole); f.isValid())
                        put(v, QString("%1,%2").arg(r).arg(k), f.value<QBrush>().color().name());
        }
    }
    return out;
}

inline QString differ(const QStringList &a, const QStringList &b) {
    for (int k = 0; k < std::max(a.size(), b.size()); ++k)
        if (a.value(k) != b.value(k)) return QStringLiteral("%1: \"%2\" and \"%3\"").arg(k).arg(a.value(k), b.value(k));
    return QString();
}
