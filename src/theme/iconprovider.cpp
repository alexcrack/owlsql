// SPDX-License-Identifier: GPL-3.0-or-later
#include "iconprovider.h"

#include <QColor>
#include <QFile>
#include <QLoggingCategory>
#include <QPainter>
#include <QQmlEngine>
#include <QRegularExpression>
#include <QSvgRenderer>
#include <QUrlQuery>

Q_STATIC_LOGGING_CATEGORY(lcIcons, "owlsql.icons")

namespace owl::theme {

namespace {
constexpr int defaultSize = 16;
// "stacked-<name>": <name> drawn twice, offset, for a group of such objects.
constexpr auto stackedPrefix = "stacked-";
constexpr double stackScale = 0.78;
} // namespace

IconProvider::IconProvider()
    : QQuickImageProvider(QQuickImageProvider::Image)
{ }

void IconProvider::install(QQmlEngine &engine)
{
    const QString id = QLatin1String(providerId);
    if (!engine.imageProvider(id))
        engine.addImageProvider(id, new IconProvider); // engine takes ownership
}

QImage IconProvider::requestImage(const QString &id, QSize *size, const QSize &requestedSize)
{
    const qsizetype queryStart = id.indexOf(QLatin1Char('?'));
    QString name = id.left(queryStart);
    const QUrlQuery query(queryStart < 0 ? QString() : id.mid(queryStart + 1));

    // Only plain icon names: no paths into other resources.
    static const QRegularExpression validName(QStringLiteral("^[a-z0-9]+(-[a-z0-9]+)*$"));
    if (!validName.match(name).hasMatch()) {
        qCWarning(lcIcons) << "Invalid icon name" << name;
        return {};
    }
    const bool stacked = name.startsWith(QLatin1String(stackedPrefix));
    if (stacked)
        name = name.mid(qsizetype(qstrlen(stackedPrefix)));

    QFile file(QStringLiteral(":/owlsql/icons/tabler/%1.svg").arg(name));
    if (!file.open(QIODevice::ReadOnly)) {
        qCWarning(lcIcons) << "Unknown icon" << name;
        return {};
    }
    QByteArray svg = file.readAll();

    QColor color
        = QColor::fromString(query.queryItemValue(QStringLiteral("color"), QUrl::FullyDecoded));
    if (!color.isValid())
        color = Qt::black;
    svg.replace("currentColor", color.name(QColor::HexRgb).toLatin1());

    bool strokeOk = false;
    double stroke = query.queryItemValue(QStringLiteral("stroke")).toDouble(&strokeOk);
    if (!strokeOk || stroke <= 0 || stroke > 4)
        stroke = 2;
    // The copies of a stacked icon are drawn smaller: thicken their lines to match.
    const double drawnStroke = stacked ? qMin(4.0, stroke / stackScale) : stroke;
    svg.replace("stroke-width=\"2\"",
                QByteArray(QByteArray("stroke-width=\"") + QByteArray::number(drawnStroke) + '"'));

    const QSize target(requestedSize.width() > 0 ? requestedSize.width() : defaultSize,
                       requestedSize.height() > 0 ? requestedSize.height() : defaultSize);

    QImage image(target, QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);
    QSvgRenderer renderer(svg);
    if (!renderer.isValid()) {
        qCWarning(lcIcons) << "Cannot render icon" << name;
        return {};
    }
    QPainter painter(&image);
    painter.setRenderHint(QPainter::Antialiasing);
    if (stacked) {
        // Two copies: one up and right, one down and left in front of it. The front copy's box
        // (plus a gap) is cleared first, so the back one shows only around it.
        const QSizeF box = QSizeF(target) * stackScale;
        const QPointF shift(target.width() - box.width(), target.height() - box.height());
        const QRectF back(QPointF(shift.x(), 0), box);
        const QRectF front(QPointF(0, shift.y()), box);
        renderer.render(&painter, back);
        // Tabler draws inside 2..22 of its 24-unit box; the gap is about one line wide.
        const double unit = box.width() / 24;
        const double gap = drawnStroke * unit * 1.25;
        painter.setCompositionMode(QPainter::CompositionMode_Clear);
        painter.fillRect(
            front.adjusted(2 * unit - gap, 2 * unit - gap, -2 * unit + gap, -2 * unit + gap),
            Qt::transparent);
        painter.setCompositionMode(QPainter::CompositionMode_SourceOver);
        renderer.render(&painter, front);
    } else {
        renderer.render(&painter);
    }
    painter.end();
    if (color.alpha() < 255) {
        // Applied to the whole image, so overlapping copies do not add up.
        QImage faded(target, QImage::Format_ARGB32_Premultiplied);
        faded.fill(Qt::transparent);
        QPainter p(&faded);
        p.setOpacity(color.alphaF());
        p.drawImage(0, 0, image);
        p.end();
        image = faded;
    }

    if (size)
        *size = target;
    return image;
}

} // namespace owl::theme
