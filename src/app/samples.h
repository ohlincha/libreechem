#pragma once
// Saved results for comparing samples (e.g. the MacMullin numbers of several separators): a JSON file in the
// user's application data folder.
#include <QString>
#include <QStringList>
#include <QVector>

struct SavedResult {
    QString method, sample, quantity, unit, date;
    double value = 0, error = 0;
    QStringList files;
};

class SampleStore {
public:
    static SampleStore &instance();
    static QString currentName(const QString &name, const QString &unit);
    const QVector<SavedResult> &all() const { return items_; }
    QVector<SavedResult> forMethod(const QString &method) const;
    void add(const SavedResult &r);      // replaces a saved result of the same method and sample
    void remove(int index);
    bool exportCsv(const QString &path) const;
    QString path() const;

private:
    SampleStore();
    void save() const;
    QVector<SavedResult> items_;
};
