// SPDX-FileCopyrightText: 2026 Contributors to Chatterino <https://chatterino.com>
//
// SPDX-License-Identifier: MIT

#pragma once

#include <QColor>
#include <QFont>
#include <QRectF>
#include <QString>

#include <utility>

class QPainter;

namespace chatterino::teams {

/// Up to two initials for a name, e.g. "Avery Lane" -> "AL",
/// "cool_dude42" -> "CD", "xQcOW" -> "XQ", "forsen" -> "FO".
QString initialsFor(const QString &name);

/// Stable (background, foreground) colors for a name from the theme palette
std::pair<QColor, QColor> avatarColorsFor(const QString &name);

/// Paint a round initials avatar into `rect`, with an optional presence dot
void paintAvatar(QPainter &painter, const QRectF &rect, const QString &name,
                 bool presence = false);

/// Rounded-square avatar (used for channels, like Teams uses for teams)
void paintSquareAvatar(QPainter &painter, const QRectF &rect,
                       const QString &name);

/// Paint a "Segoe Fluent Icons" glyph centered in `rect`
void paintIcon(QPainter &painter, const QRectF &rect, char16_t glyph,
               const QColor &color, qreal pixelSize);

/// Segoe UI at the given pixel size
QFont uiFont(qreal pixelSize, int weight = 400);

namespace icon {
inline constexpr char16_t PanelLeft = 0xE90C;
inline constexpr char16_t ChevronLeft = 0xE76B;
inline constexpr char16_t ChevronRight = 0xE76C;
inline constexpr char16_t ChevronDown = 0xE70D;
inline constexpr char16_t Search = 0xE721;
inline constexpr char16_t More = 0xE712;
inline constexpr char16_t Edit = 0xE70F;
inline constexpr char16_t Compose = 0xE932;
inline constexpr char16_t Add = 0xE710;
inline constexpr char16_t Video = 0xE714;
inline constexpr char16_t People = 0xE716;
inline constexpr char16_t Chat = 0xE8F2;
inline constexpr char16_t PanelRight = 0xE90D;
inline constexpr char16_t OpenInNew = 0xE8A7;
inline constexpr char16_t Format = 0xE8D2;
inline constexpr char16_t Emoji = 0xE76E;
inline constexpr char16_t Sticker = 0xE899;
inline constexpr char16_t Loop = 0xE8BD;
inline constexpr char16_t Send = 0xE724;
inline constexpr char16_t Check = 0xE73E;
inline constexpr char16_t CheckCircle = 0xE930;
}  // namespace icon

}  // namespace chatterino::teams
