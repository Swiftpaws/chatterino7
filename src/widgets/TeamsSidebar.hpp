// SPDX-FileCopyrightText: 2026 Contributors to Chatterino <https://chatterino.com>
//
// SPDX-License-Identifier: MIT

#pragma once

#include "widgets/BaseWidget.hpp"
#include "widgets/buttons/Button.hpp"

#include <QElapsedTimer>
#include <QTimer>

#include <functional>
#include <memory>
#include <vector>

class QListView;
class QStandardItemModel;
class QModelIndex;

namespace chatterino {

class Channel;
class NotebookTab;
class Split;
class SplitContainer;
class Window;

namespace teams_detail {
class SectionHeader;
}  // namespace teams_detail

/// Teams-style left pane: a "Chat" header with filter pills, the recent
/// chatters of the focused channel ("Chats") and the open channels
/// ("Teams and channels", replacing the tab bar).
class TeamsSidebar : public BaseWidget
{
    Q_OBJECT

public:
    explicit TeamsSidebar(Window *window);

    /// Ask for a new name for a chat (stored as the tab's custom title)
    static void renameTab(QWidget *parent, NotebookTab *tab);

protected:
    void paintEvent(QPaintEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void leaveEvent(QEvent *event) override;
    void scaleChangedEvent(float newScale) override;
    void themeChangedEvent() override;
    void resizeEvent(QResizeEvent *event) override;
    void showEvent(QShowEvent *event) override;
    void hideEvent(QHideEvent *event) override;

private:
    enum class Filter : uint8_t { All, Mods, VIPs, Subs, FirstTime };

    struct HitArea {
        QRectF rect;
        std::function<void()> action;
        QString tooltip;
    };

    Split *currentSplit() const;
    /// The live page a channel row refers to, or nullptr if it's gone
    SplitContainer *pageAt(const QModelIndex &index) const;
    void refreshChatters(bool force = false);
    void refreshChannels(bool force = false);
    void addChannel();
    void updateChannelsHeight();
    void showChannelMenu(const QModelIndex &index, QPoint globalPos);
    int topHeight() const;

    Window *window_;
    teams_detail::SectionHeader *chatsHeader_;
    QListView *chatsList_;
    QStandardItemModel *chatsModel_;
    teams_detail::SectionHeader *channelsHeader_;
    QListView *channelsList_;
    QStandardItemModel *channelsModel_;
    QTimer refreshTimer_;

    std::weak_ptr<Channel> channel_;
    const void *newestMessage_ = nullptr;
    /// History is prepended, so the newest message alone misses it
    size_t messageCount_ = 0;
    QElapsedTimer lastChatsRefresh_;
    QString channelsSignature_;
    Filter filter_ = Filter::All;
    std::vector<HitArea> hits_;
    int hovered_ = -1;
};

/// Teams-style search field in the titlebar; opens the quick switcher
class TeamsSearchButton : public Button
{
    Q_OBJECT

public:
    explicit TeamsSearchButton(BaseWidget *parent = nullptr);

    /// 664px wide like Teams, but shrinks on narrow windows
    QSize sizeHint() const override;
    QSize minimumSizeHint() const override;

protected:
    void paintContent(QPainter &painter) override;
    void scaleChangedEvent(float scale) override;
};

/// Round initials avatar for the current account in the titlebar
class TeamsAvatarButton : public Button
{
    Q_OBJECT

public:
    explicit TeamsAvatarButton(BaseWidget *parent = nullptr);

    void setName(const QString &name);

protected:
    void paintContent(QPainter &painter) override;

private:
    QString name_;
};

/// A Fluent icon button for the Teams titlebar
class TeamsIconButton : public Button
{
    Q_OBJECT

public:
    explicit TeamsIconButton(char16_t glyph, qreal glyphSize = 16,
                             BaseWidget *parent = nullptr);

protected:
    void paintContent(QPainter &painter) override;

private:
    char16_t glyph_;
    qreal glyphSize_;
};

}  // namespace chatterino
