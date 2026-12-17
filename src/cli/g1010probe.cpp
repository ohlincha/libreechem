// g1010probe: is the Interface 1010E there, and what does it say? Sends nothing to the instrument.
//   g1010probe            list the instrument(s) on USB, open the first, show its pipes, listen 5 s
//   g1010probe --listen S listen S seconds
//   g1010probe --connect  run the connect sequence (the vendor software's, message for message) and show the identity
#include "core/g1010.h"
#include "core/g1010dev.h"
#include "core/usblink.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <cstdio>

using namespace echem;

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    const QStringList a = app.arguments();
    double seconds = 5;
    if (int i = int(a.indexOf(QStringLiteral("--listen"))); i > 0 && i + 1 < a.size()) seconds = a[i + 1].toDouble();
    const QStringList found = UsbLink::find(0x0bd8, 0x0030);
    std::printf("Interface 1010E (USB 0bd8:0030): %s\n",
                found.isEmpty() ? "none plugged in" : qPrintable(found.join(QStringLiteral("; "))));
    if (found.isEmpty()) return 1;
    if (a.contains(QStringLiteral("--connect"))) {
        G1010Instrument inst;
        QString error;
        if (!inst.connectUsb(&error)) {
            std::printf("%s\n", qPrintable(error));
            return 2;
        }
        const G1010Identity &id = inst.identity();
        std::printf("%s: model %02x, serial %s, firmware %s\n", qPrintable(id.name), id.model, qPrintable(id.serial),
                    qPrintable(id.versions));
        return 0;
    }
    UsbLink link;
    QString error;
    if (!link.open(0x0bd8, 0x0030, &error)) {
        std::printf("%s\n", qPrintable(error));
        return 2;
    }
    std::printf("opened %s: version %04x, in pipe %02x, out pipe %02x\nlistening %.0f s (nothing is sent)\n", qPrintable(link.where()),
                link.release(), link.inEndpoint(), link.outEndpoint(), seconds);
    g1010::Reader r;
    QElapsedTimer t;
    t.start();
    int n = 0;
    while (t.elapsed() < seconds * 1000) {
        const QByteArray b = link.read(4096, 200, &error);
        if (!error.isEmpty()) {
            std::printf("%s\n", qPrintable(error));
            return 3;
        }
        r.feed(b);
        g1010::Message m;
        while (r.next(&m)) {
            ++n;
            std::printf("%8.3f  tag %02x  code %04x  %s\n", t.elapsed() / 1e3, m.tag, m.code, m.bytes.toHex(' ').constData());
        }
    }
    std::printf("%d messages, %d stray bytes\n", n, r.skipped() + r.pending());
    return 0;
}
