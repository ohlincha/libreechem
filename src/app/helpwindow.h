#pragma once
// The help: one page per method (how to measure, the calculation, what is checked, references), from resources.
#include <QWidget>

class QListWidget;
class QTextBrowser;

class HelpWindow : public QWidget {
    Q_OBJECT
public:
    static void show(const QString &topic, QWidget *parent);   // e.g. "macmullin"; empty: getting started

private:
    explicit HelpWindow(QWidget *parent);
    void open(const QString &topic);
    QListWidget *list_;
    QTextBrowser *text_;
    QStringList ids_;
};
