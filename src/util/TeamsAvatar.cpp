// SPDX-FileCopyrightText: 2026 Contributors to Chatterino <https://chatterino.com>
//
// SPDX-License-Identifier: MIT

#include "util/TeamsAvatar.hpp"

#include "singletons/Theme.hpp"

#include <QFont>
#include <QFontDatabase>
#include <QPainter>
#include <QPainterPath>

#include <cmath>

namespace chatterino::teams {

QString initialsFor(const QString &name)
{
    // Split into words on separators, digits and camelCase boundaries
    QStringList words;
    QString current;
    QChar prev;
    for (const auto c : name)
    {
        if (!c.isLetter())
        {
            if (!current.isEmpty())
            {
                words.append(current);
                current.clear();
            }
            prev = c;
            continue;
        }
        if (c.isUpper() && !prev.isNull() && prev.isLower() &&
            !current.isEmpty())
        {
            words.append(current);
            current.clear();
        }
        current.append(c);
        prev = c;
    }
    if (!current.isEmpty())
    {
        words.append(current);
    }

    if (words.isEmpty())
    {
        return name.left(1).toUpper();
    }
    if (words.size() == 1)
    {
        return words.front().left(2).toUpper();
    }
    return (words.front().left(1) + words.back().left(1)).toUpper();
}

std::pair<QColor, QColor> avatarColorsFor(const QString &name)
{
    const auto &palette = getTheme()->teams.avatarPalette;
    if (palette.empty())
    {
        return {QColor("#e9e2fb"), QColor("#5b2fa6")};
    }
    // FNV-1a so colors stay the same across runs (qHash is seeded)
    uint32_t hash = 2166136261U;
    for (const auto c : name.toLower())
    {
        hash ^= c.unicode();
        hash *= 16777619U;
    }
    return palette[hash % palette.size()];
}

QFont uiFont(qreal pixelSize, int weight)
{
    QFont font(QStringLiteral("Segoe UI"));
    font.setPixelSize(std::max(1, int(std::round(pixelSize))));
    font.setWeight(QFont::Weight(weight));
    return font;
}

namespace {

bool hasIconFont()
{
    static const bool has = [] {
        const auto families = QFontDatabase::families();
        return families.contains(QStringLiteral("Segoe Fluent Icons")) ||
               families.contains(QStringLiteral("Segoe MDL2 Assets"));
    }();
    return has;
}

/// Plain Unicode stand-ins for systems without the Segoe icon fonts
QString fallbackGlyph(char16_t glyph)
{
    switch (glyph)
    {
        case icon::ChevronLeft:
            return QStringLiteral("‹");
        case icon::ChevronRight:
            return QStringLiteral("›");
        case icon::ChevronDown:
            return QStringLiteral("˅");
        case icon::More:
            return QStringLiteral("⋯");
        case icon::Add:
            return QStringLiteral("+");
        case icon::Send:
            return QStringLiteral("➤");
        case icon::Check:
        case icon::CheckCircle:
            return QStringLiteral("✓");
        case icon::Edit:
        case icon::Compose:
            return QStringLiteral("✎");
        case icon::Search:
            return QStringLiteral("⌕");
        case icon::Emoji:
            return QStringLiteral("☺");
        case icon::PanelLeft:
        case icon::PanelRight:
            return QStringLiteral("◫");
        case icon::People:
            return QStringLiteral("☻");
        default:
            return QStringLiteral("•");
    }
}

}  // namespace

void paintIcon(QPainter &painter, const QRectF &rect, char16_t glyph,
               const QColor &color, qreal pixelSize)
{
    if (!hasIconFont())
    {
        painter.save();
        painter.setFont(uiFont(pixelSize * 0.9));
        painter.setPen(color);
        painter.drawText(rect, Qt::AlignCenter, fallbackGlyph(glyph));
        painter.restore();
        return;
    }

    painter.save();
    QFont font(QStringLiteral("Segoe Fluent Icons"));
    font.setFamilies({QStringLiteral("Segoe Fluent Icons"),
                      QStringLiteral("Segoe MDL2 Assets")});
    font.setPixelSize(std::max(1, int(std::round(pixelSize))));
    painter.setFont(font);
    painter.setPen(color);
    painter.drawText(rect, Qt::AlignCenter, QString(QChar(glyph)));
    painter.restore();
}

void paintSquareAvatar(QPainter &painter, const QRectF &rect,
                       const QString &name)
{
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing);
    auto [bg, fg] = avatarColorsFor(name);
    painter.setPen(Qt::NoPen);
    painter.setBrush(bg);
    const qreal r = rect.width() * 0.22;
    painter.drawRoundedRect(rect, r, r);
    painter.setFont(uiFont(std::max(7.0, rect.height() * 0.42), 600));
    painter.setPen(fg);
    painter.drawText(rect, Qt::AlignCenter, initialsFor(name));
    painter.restore();
}

void paintAvatar(QPainter &painter, const QRectF &rect, const QString &name,
                 bool presence)
{
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing);

    auto [bg, fg] = avatarColorsFor(name);
    painter.setPen(Qt::NoPen);
    painter.setBrush(bg);
    painter.drawEllipse(rect);

    QFont font(QStringLiteral("Segoe UI"));
    font.setPixelSize(std::max(7, int(rect.height() * 0.4)));
    font.setWeight(QFont::DemiBold);
    painter.setFont(font);
    painter.setPen(fg);
    painter.drawText(rect, Qt::AlignCenter, initialsFor(name));

    if (presence)
    {
        const qreal d = rect.width() * 0.34;
        QRectF dot(rect.right() - d + rect.width() * 0.04,
                   rect.bottom() - d + rect.width() * 0.04, d, d);
        painter.setBrush(getTheme()->teams.presence);
        painter.setPen(QPen(getTheme()->teams.chatBackground,
                            std::max(1.0, rect.width() / 22)));
        painter.drawEllipse(dot);
        if (dot.width() >= 9)
        {
            paintIcon(painter, dot.adjusted(0, 0.5, 0, 0.5), icon::Check,
                      Qt::white, dot.width() * 0.62);
        }
    }

    painter.restore();
}

}  // namespace chatterino::teams
