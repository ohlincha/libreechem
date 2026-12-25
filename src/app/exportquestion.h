// What a text export of a curve does not say (core/xytext.h), asked once when the file is opened.
#pragma once

#include <QStringList>

class QWidget;

// one dialog for all of these files that have an open question; the answers are kept for the session. Files of other
// kinds, and files already asked about, are passed over. Closing it keeps the likelier reading, said in the notes.
void askAboutExports(QWidget *parent, const QStringList &files);
