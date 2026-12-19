#include <QSettings>
#include <QApplication>
#include "app/plot.h"

#include <QFontDatabase>
#include <QMouseEvent>
#include <QWheelEvent>
#include <QFontInfo>
#include <QPainter>
#include <QPainterPath>
#include <algorithm>
#include <cmath>

Plot::Plot(QWidget *parent) : QWidget(parent) {
    setMouseTracking(true);
    setAutoFillBackground(false);
}

void Plot::setSeries(const QVector<Series> &s) {
    m_s = s;
    update();
}
void Plot::setRightLabel(const QString &label) {
    m_rightLabel = label;
    update();
}

void Plot::resetView() {
    m_view.reset();
    update();
}

void Plot::setLabels(const QString &x, const QString &y) {
    m_xl = x;
    m_yl = y;
    update();
}
void Plot::setLog(bool x, bool y) {
    if (m_logX != x || m_logY != y) m_view.reset();
    m_logX = x;
    m_logY = y;
    update();
}
void Plot::setEqualScale(bool on) {
    m_equal = on;
    update();
}
void Plot::setXMax(double x) {
    m_xMax = x;
    update();
}
void Plot::setPlaceholder(const QString &t) {
    m_placeholder = t;
    update();
}
void Plot::setXCategories(const QStringList &c) {
    m_cat = c;
    update();
}
void Plot::clear() {
    m_s.clear();
    update();
}

QRectF Plot::area() const {
    const int right = m_rightLabel.isEmpty() ? 18 : m_rightMargin;
    return QRectF(m_leftMargin, 16, std::max(10, width() - m_leftMargin - right), std::max(10, height() - 62));
}

void Plot::updateMargins() {
    // room for the widest tick label beside the rotated axis title (long labels, e.g. -0.040018, need more than 78 px);
    // worked out once per paint (area() is called for every point), never more than a third of the width
    const int cap = std::max(78, width() / 3);
    m_leftMargin = std::clamp(tickLabelWidth(m_y0, m_y1) + 8 + 30, 78, cap);
    m_rightMargin = std::clamp(tickLabelWidth(m_right0, m_right1) + 7 + 30, 78, cap);
}

bool Plot::usable(const QPointF &p) const {
    return std::isfinite(p.x()) && std::isfinite(p.y()) && (!m_logX || p.x() > 0) && (!m_logY || p.y() > 0);
}

void Plot::bounds() {
    if (m_view) {
        m_x0 = m_view->primary.left();
        m_x1 = m_view->primary.right();
        m_y0 = m_view->primary.top();
        m_y1 = m_view->primary.bottom();
        m_right0 = m_view->rightLo;
        m_right1 = m_view->rightHi;
        return;
    }
    double a = INFINITY, b = -INFINITY, c = INFINITY, d = -INFINITY;
    double rightLo = INFINITY, rightHi = -INFINITY;
    for (const Series &s : m_s)
        for (const QPointF &p : s.pts) {
            if (!usable(p) || (m_xMax > 0 && p.x() > m_xMax)) continue;
            a = std::min(a, tx(p.x()));
            b = std::max(b, tx(p.x()));
            double &lo = s.rightAxis ? rightLo : c;
            double &hi = s.rightAxis ? rightHi : d;
            lo = std::min(lo, ty(p.y()));
            hi = std::max(hi, ty(p.y()));
        }
    for (const Series &s : m_s)
        for (int i = 0; i < s.pts.size() && i < s.yErr.size(); ++i) {
            const QPointF p = s.pts[i];
            if (!usable(p) || !(s.yErr[i] > 0) || m_logY) continue;
            double &lo = s.rightAxis ? rightLo : c;
            double &hi = s.rightAxis ? rightHi : d;
            lo = std::min(lo, p.y() - s.yErr[i]);
            hi = std::max(hi, p.y() + s.yErr[i]);
        }
    if (!std::isfinite(a)) a = 0, b = 1;
    if (!std::isfinite(c)) c = 0, d = 1;
    if (!std::isfinite(rightLo)) rightLo = 0, rightHi = 1;
    if (rightHi - rightLo < 1e-12) rightLo -= 0.5, rightHi += 0.5;
    const double margin = (rightHi - rightLo) * 0.06;
    rightLo -= margin;
    rightHi += margin;
    if (m_xMax > 0) b = tx(m_xMax);
    if (b - a < 1e-12) a -= 0.5, b += 0.5;
    if (d - c < 1e-12) c -= 0.5, d += 0.5;
    if (m_equal) {   // Nyquist: from zero, same scale on both axes
        a = std::min(a, 0.0);
        c = std::min(c, 0.0);
        const QRectF r = area();
        if (m_xMax > 0) {   // zoomed: the x range sets the scale, y follows
            const double s = (b - a) / r.width();
            d = c + s * r.height();
        } else {
            const double sx = (b - a) / r.width(), sy = (d - c) / r.height(), s = std::max(sx, sy) * 1.06;
            b = a + s * r.width();
            d = c + s * r.height();
        }
    } else if (!m_cat.isEmpty()) {
        a = -0.5, b = m_cat.size() - 0.5;
        const double py = (d - c) * 0.08;
        c -= py, d += py;
    } else {
        const double px = (b - a) * 0.04, py = (d - c) * 0.06;
        a -= m_logX ? 0 : px, b += m_logX ? 0 : px;
        c -= py, d += py;
    }
    m_x0 = a;
    m_x1 = b;
    m_y0 = c;
    m_y1 = d;
    m_right0 = rightLo;
    m_right1 = rightHi;
}

void Plot::anchorView() {
    if (m_view) return;
    bounds();
    m_view = ViewBounds{QRectF(QPointF(m_x0, m_y0), QPointF(m_x1, m_y1)), m_right0, m_right1};
}

double Plot::px(double x) const {
    const QRectF r = area();
    return r.left() + (tx(x) - m_x0) / (m_x1 - m_x0) * r.width();
}
double Plot::py(double y, bool right) const {
    const QRectF r = area();
    const double lo = right ? m_right0 : m_y0, hi = right ? m_right1 : m_y1;
    return r.bottom() - (ty(y) - lo) / (hi - lo) * r.height();
}

static QVector<double> linTicks(double a, double b, int want, int &decimals) {
    if (!std::isfinite(a) || !std::isfinite(b) || !(b > a) || want < 1) return {};
    const double raw = (b - a) / want;
    const double power = std::floor(std::log10(raw)), mag = std::pow(10.0, power);
    if (!(mag > 0) || !std::isfinite(mag)) return {};
    double step = mag;
    for (double m : {1.0, 2.0, 2.5, 5.0, 10.0})
        if (m == 10.0 || m * mag >= raw) {
            step = m * mag;
            decimals = std::clamp(int(-power) + (m == 2.5 ? 1 : m == 10.0 ? -1 : 0), 0, 330);
            break;
        }
    QVector<double> t;
    const double start = std::ceil(a / step - 1e-9) * step;
    for (int j = 0; j <= want; ++j) {
        const double v = start + j * step;
        if (v > b + step * 1e-9) break;
        if (t.isEmpty() || v > t.last()) t << (std::abs(v) < step * 1e-9 ? 0 : v);
    }
    return t;
}

static QVector<QPair<double, bool>> logTicks(double lo, double hi) {
    QVector<QPair<double, bool>> ticks;
    const int first = int(std::clamp(std::floor(lo), -323.0, 308.0));
    const int last = int(std::clamp(std::ceil(hi), -323.0, 308.0));
    int labelled = 0;
    for (int e = first; e <= last; ++e)
        for (int m = 1; m < 10; ++m) {
            const double v = e + std::log10(m);
            if (v < lo - 1e-9 || v > hi + 1e-9) continue;
            ticks << qMakePair(v, m == 1);
            labelled += m == 1;
        }
    if (labelled < 2)
        for (auto &[v, label] : ticks) {
            const double mant = std::pow(10.0, v - std::floor(v + 1e-9));
            if (std::abs(mant - 2) < 1e-6 || std::abs(mant - 5) < 1e-6) label = true;
        }
    return ticks;
}

static QString fmt(double v) {
    const double a = std::abs(v);
    if (a == 0) return QStringLiteral("0");
    if (a >= 1e5 || a < 1e-3) return QString::number(v, 'e', 1);
    return QString::number(v, 'g', 4);
}

static QString tickLabel(double v, int decimals) {
    if (v == 0) return QStringLiteral("0");
    const int exponent = int(std::floor(std::log10(std::abs(v))));
    if (decimals > 7 || exponent > 6)
        return QString::number(v, 'e', std::clamp(decimals + exponent, 0, 15));
    return QString::number(v, 'f', decimals);
}

int Plot::tickLabelWidth(double lo, double hi) const {
    if (!(std::isfinite(lo) && std::isfinite(hi)) || hi <= lo) return 0;
    QFont small = font();
    small.setPixelSize(std::max(9, int(QFontInfo(font()).pixelSize() * 0.9)));
    const QFontMetrics fm(small);
    int w = 0, decimals = 0;
    if (m_logY) {
        for (const auto &t : logTicks(lo, hi))
            if (t.second) w = std::max(w, fm.horizontalAdvance(fmt(std::pow(10.0, t.first))));
    } else {
        for (double v : linTicks(lo, hi, 5, decimals)) w = std::max(w, fm.horizontalAdvance(tickLabel(v, decimals)));
    }
    return w;
}

void Plot::paintEvent(QPaintEvent *) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    const QPalette pal = palette();
    const QColor bg = pal.color(QPalette::Base), fg = pal.color(QPalette::Text);
    QColor grid = fg, muted = fg;
    grid.setAlphaF(0.12);
    muted.setAlphaF(0.65);
    p.fillRect(rect(), bg);
    bounds();
    updateMargins();
    const QRectF r = area();
    QFont small = font();
    small.setPixelSize(std::max(9, int(QFontInfo(font()).pixelSize() * 0.9)));
    p.setFont(small);
    // axes: ticks and grid
    auto axis = [&](bool horizontal) {
        const bool log = horizontal ? m_logX : m_logY;
        const double lo = horizontal ? m_x0 : m_y0, hi = horizontal ? m_x1 : m_y1;
        QVector<QPair<double, bool>> t;   // position in axis units, labelled
        int decimals = 0;
        if (log) {
            t = logTicks(lo, hi);
        } else if (horizontal && !m_cat.isEmpty()) {
            for (int k = 0; k < m_cat.size(); ++k) t << qMakePair(double(k), true);
        } else {
            for (double v : linTicks(lo, hi, horizontal ? std::clamp(int(r.width() / 62), 2, 8) : 5, decimals))
                t << qMakePair(v, true);
        }
        for (const auto &[v, lab] : t) {
            const double pos = horizontal ? r.left() + (v - lo) / (hi - lo) * r.width() : r.bottom() - (v - lo) / (hi - lo) * r.height();
            p.setPen(QPen(grid, lab ? 1 : 0.5));
            if (horizontal) p.drawLine(QPointF(pos, r.top()), QPointF(pos, r.bottom()));
            else p.drawLine(QPointF(r.left(), pos), QPointF(r.right(), pos));
            if (!lab) continue;
            p.setPen(muted);
            QString s = log ? fmt(std::pow(10.0, v)) : tickLabel(v, decimals);
            if (horizontal && !m_cat.isEmpty()) {
                const double w = r.width() / m_cat.size();
                s = p.fontMetrics().elidedText(m_cat.value(int(std::lround(v))), Qt::ElideRight, int(w) - 4);
                p.drawText(QRectF(pos - w / 2, r.bottom() + 4, w, 18), Qt::AlignHCenter | Qt::AlignTop, s);
                continue;
            }
            if (horizontal) p.drawText(QRectF(pos - 45, r.bottom() + 4, 90, 18), Qt::AlignHCenter | Qt::AlignTop, s);
            else p.drawText(QRectF(0, pos - 9, r.left() - 8, 18), Qt::AlignRight | Qt::AlignVCenter, s);
        }
    };
    axis(true);
    axis(false);
    if (!m_rightLabel.isEmpty()) {
        p.setPen(muted);
        QVector<QPair<double, bool>> ticks;
        int decimals = 0;
        if (m_logY) ticks = logTicks(m_right0, m_right1);
        else for (double v : linTicks(m_right0, m_right1, 5, decimals)) ticks << qMakePair(v, true);
        for (const auto &[v, labelled] : ticks) {
            const double y = r.bottom() - (v - m_right0) / (m_right1 - m_right0) * r.height();
            p.drawLine(QPointF(r.right(), y), QPointF(r.right() + 4, y));
            if (labelled)
                p.drawText(QRectF(r.right() + 7, y - 9, std::max(53.0, width() - r.right() - 37), 18), Qt::AlignLeft | Qt::AlignVCenter,
                           m_logY ? fmt(std::pow(10.0, v)) : tickLabel(v, decimals));
        }
    }
    p.setPen(QPen(muted, 1));
    p.setBrush(Qt::NoBrush);
    p.drawRect(r);
    p.setFont(font());
    p.drawText(QRectF(r.left(), r.bottom() + 22, r.width(), 22), Qt::AlignHCenter, m_xl);
    p.save();
    p.translate(16, r.center().y());
    p.rotate(-90);
    p.drawText(QRectF(-r.height() / 2, -11, r.height(), 22), Qt::AlignCenter, m_yl);
    p.restore();
    if (!m_rightLabel.isEmpty()) {
        p.save();
        p.translate(width() - 16, r.center().y());
        p.rotate(90);
        p.drawText(QRectF(-r.height() / 2, -11, r.height(), 22), Qt::AlignCenter, m_rightLabel);
        p.restore();
    }
    bool any = false;
    for (const Series &s : m_s) any |= !s.pts.isEmpty();
    if (!any) {
        p.setPen(muted);
        p.drawText(r, Qt::AlignCenter | Qt::TextWordWrap, m_placeholder);
        return;
    }
    p.setClipRect(r.adjusted(-5, -5, 5, 5));
    const QColor bad(200, 30, 30);
    for (const Series &s : m_s) {
        if (s.line && s.pts.size() > 1) {
            QPainterPath path;
            bool started = false;
            for (const QPointF &q : s.pts) {
                if (!usable(q)) {
                    started = false;
                    continue;
                }
                const QPointF z(px(q.x()), py(q.y(), s.rightAxis));
                if (!started) path.moveTo(z), started = true;
                else path.lineTo(z);
            }
            p.setPen(QPen(s.color, 2));
            p.setBrush(Qt::NoBrush);
            p.drawPath(path);
        }
        for (int i = 0; i < s.pts.size() && i < s.yErr.size(); ++i) {
            const QPointF q = s.pts[i];
            if (!usable(q) || !(s.yErr[i] > 0)) continue;
            const double x = px(q.x()), y0 = py(q.y() - s.yErr[i], s.rightAxis), y1 = py(q.y() + s.yErr[i], s.rightAxis);
            p.setPen(QPen(s.color, 1.4));
            p.drawLine(QPointF(x, y0), QPointF(x, y1));
            p.drawLine(QPointF(x - 5, y0), QPointF(x + 5, y0));
            p.drawLine(QPointF(x - 5, y1), QPointF(x + 5, y1));
        }
        for (int i = 0; i < s.pts.size() && i < s.text.size(); ++i) {
            const QPointF q = s.pts[i];
            if (!usable(q) || s.text[i].isEmpty()) continue;
            p.setPen(fg);
            p.drawText(QPointF(px(q.x()) + 10, py(q.y(), s.rightAxis) + 18), s.text[i]);
        }
        const bool asPoints = !s.markers && s.line && showPoints();   // Settings ▸ Show measured points
        if (!s.markers && !asPoints) continue;
        const double rad = s.size > 0 ? s.size : asPoints || s.pts.size() > 400 ? (s.pts.size() > 2000 ? 1.4 : 2.2) : 3.2;
        for (int i = 0; i < s.pts.size(); ++i) {
            const QPointF q = s.pts[i];
            if (!usable(q)) continue;
            const QPointF z(px(q.x()), py(q.y(), s.rightAxis));
            if (s.ring) {
                p.setPen(QPen(s.color, 2));
                p.setBrush(Qt::NoBrush);
                p.drawEllipse(z, rad, rad);
                continue;
            }
            const bool faded = i < s.faded.size() && s.faded[i];
            QColor c = s.color;
            if (faded) c.setAlphaF(0.3);
            p.setPen(QPen(c, 1.2));
            p.setBrush(faded ? QBrush(Qt::NoBrush) : QBrush(c));
            p.drawEllipse(z, rad, rad);
            if (i < s.flagged.size() && s.flagged[i]) {
                p.setPen(QPen(bad, 1.6));
                p.setBrush(Qt::NoBrush);
                p.drawEllipse(z, rad + 3, rad + 3);
            }
        }
    }
    if (m_latestOn && usable(m_latest)) {   // the latest point, on top of everything
        const QPointF z(px(m_latest.x()), py(m_latest.y(), m_latestRight));
        p.setPen(QPen(QColor(230, 40, 40), 2.2));
        p.setBrush(Qt::NoBrush);
        p.drawEllipse(z, 7, 7);
    }
    p.setClipping(false);
    // legend on a box, in the corner with the fewest data under it (top left when that is free); entries wrap onto
    // more rows when one row would be wider than the plot (never cut at its edge)
    struct Entry { const Series *s; QPoint at; };
    QVector<Entry> entries;
    int lw = 0, rows = 0;
    {
        const int room = std::max(60, int(r.width()) - 8);
        int x = 0;
        for (const Series &s : m_s) {
            if (s.label.isEmpty()) continue;
            const int w = p.fontMetrics().horizontalAdvance(s.label) + 46;
            if (x > 0 && x + w - 6 > room) x = 0, ++rows;
            entries.push_back({&s, QPoint(x, rows * 22)});
            x += w;
            lw = std::max(lw, x);
        }
        if (!entries.isEmpty()) ++rows;
        lw = std::min(lw, room + 6);
    }
    QPointF lo(r.left(), r.top());   // the legend's top left, less the inner margin
    if (lw > 0) {
        const QSizeF size(lw - 6, 8 + 22 * rows);
        const QPointF corners[4] = {r.topLeft(), QPointF(r.right() - size.width(), r.top()),
                                    QPointF(r.left(), r.bottom() - size.height()),
                                    QPointF(r.right() - size.width(), r.bottom() - size.height())};
        int bestHits = -1;
        for (const QPointF &c : corners) {
            const QRectF box(c, size);
            int hits = 0;
            for (const Series &s : m_s) {
                QPointF prev;
                bool havePrev = false;
                for (const QPointF &q : s.pts) {
                    if (!usable(q)) {
                        havePrev = false;
                        continue;
                    }
                    const QPointF z(px(q.x()), py(q.y(), s.rightAxis));
                    if (box.contains(z)) ++hits;
                    else if (s.line && havePrev) {   // a line crossing the box between two points
                        const int steps = std::min(200, int(QLineF(prev, z).length() / 4));
                        for (int k = 1; k < steps; ++k)
                            if (box.contains(prev + (z - prev) * (double(k) / steps))) {
                                ++hits;
                                break;
                            }
                    }
                    prev = z;
                    havePrev = true;
                }
            }
            if (bestHits < 0 || hits < bestHits) bestHits = hits, lo = c;
            if (hits == 0) break;
        }
        QColor box = bg;
        box.setAlphaF(0.88);
        p.setPen(Qt::NoPen);
        p.setBrush(box);
        p.drawRoundedRect(QRectF(lo.x() + 4, lo.y() + 3, lw - 10, 22 * rows), 3, 3);
    }
    for (const Entry &e : entries) {
        const Series &s = *e.s;
        const int lx = int(lo.x()) + 10 + e.at.x(), ly = int(lo.y()) + e.at.y();
        p.setPen(QPen(s.color, 2));
        if (s.line) p.drawLine(lx, ly + 14, lx + 18, ly + 14);
        else if (s.ring) {
            p.setBrush(Qt::NoBrush);
            p.drawEllipse(QPointF(lx + 9, ly + 14), 4.5, 4.5);
        } else {
            p.setBrush(s.color);
            p.drawEllipse(QPointF(lx + 9, ly + 14), 3.2, 3.2);
        }
        p.setPen(muted);
        // a single entry wider than the plot: shortened, not cut
        const int room = std::max(20, int(r.right()) - (lx + 24) - 4);
        p.drawText(lx + 24, ly + 19, p.fontMetrics().elidedText(s.label, Qt::ElideRight, room));
    }
    // readout
    if (r.contains(m_mouse)) {
        double best = 30;
        QString read;
        for (const Series &s : m_s) {
            if (!s.markers) continue;
            for (const QPointF &q : s.pts) {
                if (!usable(q)) continue;
                const double d = std::hypot(px(q.x()) - m_mouse.x(), py(q.y(), s.rightAxis) - m_mouse.y());
                if (d < best)
                    best = d, read = QStringLiteral("%1, %2").arg(m_cat.isEmpty() ? fmt(q.x()) : m_cat.value(int(std::lround(q.x()))), fmt(q.y()));
            }
        }
        if (!read.isEmpty()) {
            p.setPen(fg);
            p.drawText(QRectF(r.right() - 300, r.top() + 4, 294, 20), Qt::AlignRight, read);
        }
    }
}

void Plot::mouseMoveEvent(QMouseEvent *e) {
    if (m_dragging) {
        const QPointF delta = e->position() - m_mouse;
        const QRectF r = area();
        if (!delta.isNull()) {
            anchorView();
            auto &view = *m_view;
            const double y = delta.y() / r.height();
            view.primary.translate(-delta.x() * view.primary.width() / r.width(), y * view.primary.height());
            const double rightShift = y * (view.rightHi - view.rightLo);
            view.rightLo += rightShift;
            view.rightHi += rightShift;
        }
    }
    m_mouse = e->position();
    update();
}
void Plot::leaveEvent(QEvent *) {
    if (!m_dragging) m_mouse = QPointF(-1, -1);
    update();
}

void Plot::wheelEvent(QWheelEvent *e) {
    const QRectF r = area();
    if (!m_interactive || !r.contains(e->position()) || e->angleDelta().y() == 0) {
        QWidget::wheelEvent(e);
        return;
    }
    anchorView();
    auto &view = *m_view;
    const auto &p = view.primary;
    const double factor = std::pow(0.8, e->angleDelta().y() / 120.0);
    const double width = p.width() * factor, height = p.height() * factor;
    const double rightSpan = view.rightHi - view.rightLo, rightHeight = rightSpan * factor;
    const double x = (e->position().x() - r.left()) / r.width();
    const double y = (r.bottom() - e->position().y()) / r.height();
    const QRectF next(p.x() + x * (p.width() - width), p.y() + y * (p.height() - height), width, height);
    const double rightLo = view.rightLo + y * (rightSpan - rightHeight), rightHi = rightLo + rightHeight;
    if (std::isfinite(next.right()) && std::isfinite(next.bottom()) && std::isfinite(rightHi) &&
        next.right() > next.left() && next.bottom() > next.top() && rightHi > rightLo)
        view = {next, rightLo, rightHi};
    e->accept();
    update();
}

void Plot::mousePressEvent(QMouseEvent *e) {
    if (m_interactive && e->button() == Qt::LeftButton && area().contains(e->position())) {
        m_dragging = true;
        m_mouse = e->position();
        setCursor(Qt::ClosedHandCursor);
    } else {
        QWidget::mousePressEvent(e);
    }
}

void Plot::mouseReleaseEvent(QMouseEvent *e) {
    if (m_dragging && e->button() == Qt::LeftButton) {
        m_dragging = false;
        unsetCursor();
    } else {
        QWidget::mouseReleaseEvent(e);
    }
}

void Plot::mouseDoubleClickEvent(QMouseEvent *e) {
    if (m_interactive && e->button() == Qt::LeftButton && area().contains(e->position())) resetView();
    else QWidget::mouseDoubleClickEvent(e);
}

void Plot::setLatest(bool on, QPointF at, bool rightAxis) {
    m_latestOn = on;
    m_latest = at;
    m_latestRight = rightAxis;
    update();
}

namespace {
int g_points = -1;   // -1: not read yet
}

bool Plot::showPoints() {
    if (g_points < 0) g_points = QSettings().value(QStringLiteral("gui/showPoints"), false).toBool() ? 1 : 0;
    return g_points == 1;
}

void Plot::setShowPoints(bool on) {
    g_points = on ? 1 : 0;
    QSettings().setValue(QStringLiteral("gui/showPoints"), on);
    for (QWidget *w : QApplication::allWidgets())
        if (auto *pl = qobject_cast<Plot *>(w)) pl->update();
}
