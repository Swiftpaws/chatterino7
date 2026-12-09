// SPDX-FileCopyrightText: 2026 Contributors to Chatterino <https://chatterino.com>
//
// SPDX-License-Identifier: MIT

#include "widgets/TeamsSidebar.hpp"

#include "Application.hpp"
#include "common/Channel.hpp"
#include "common/Common.hpp"
#include "common/Literals.hpp"
#include "messages/Message.hpp"
#include "providers/twitch/TwitchBadge.hpp"
#include "singletons/Theme.hpp"
#include "singletons/WindowManager.hpp"
#include "util/TeamsAvatar.hpp"
#include "widgets/dialogs/switcher/QuickSwitcherPopup.hpp"
#include "widgets/helper/ChannelView.hpp"
#include "widgets/helper/NotebookTab.hpp"
#include "widgets/Notebook.hpp"
#include "widgets/splits/Split.hpp"
#include "widgets/splits/SplitContainer.hpp"
#include "widgets/Window.hpp"

#include <QDateTime>
#include <QInputDialog>
#include <QListView>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPointer>
#include <QScrollBar>
#include <QStandardItemModel>
#include <QStyledItemDelegate>
#include <QVBoxLayout>

#include <unordered_set>

namespace chatterino::teams_detail {

using namespace chatterino::teams;

/// "⌄ Chats" / "Teams and channels" section header with optional "+" button
class SectionHeader : public BaseWidget
{
public:
    SectionHeader(QString title, bool bold, bool topLine, bool showAdd,
                  QWidget *parent)
        : BaseWidget(parent)
        , title_(std::move(title))
        , bold_(bold)
        , topLine_(topLine)
        , showAdd_(showAdd)
    {
        this->setMouseTracking(true);
        this->setCursor(Qt::PointingHandCursor);
    }

    std::function<void()> onToggle;
    std::function<void()> onAdd;

    bool collapsed() const
    {
        return this->collapsed_;
    }

    int preferredHeight() const
    {
        return int((this->topLine_ ? 48 : 34) * this->scale());
    }

protected:
    void paintEvent(QPaintEvent * /*event*/) override
    {
        const auto &t = getTheme()->teams;
        const auto s = this->scale();
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setRenderHint(QPainter::TextAntialiasing);
        painter.fillRect(this->rect(), t.sidebarBackground);

        qreal top = 0;
        if (this->topLine_)
        {
            painter.fillRect(QRectF(16 * s, 4 * s, this->width() - 32 * s, 1),
                             t.divider);
            top = 10 * s;
        }
        QRectF row(16 * s, top, this->width() - 32 * s, this->height() - top);

        if (this->hovered_)
        {
            painter.setPen(Qt::NoPen);
            painter.setBrush(t.sidebarHover);
            painter.drawRoundedRect(row, 4 * s, 4 * s);
        }

        qreal textX = 34 * s;
        if (!this->bold_)
        {
            paintIcon(painter, QRectF(16 * s, row.top(), 16 * s, row.height()),
                      this->collapsed_ ? icon::ChevronRight : icon::ChevronDown,
                      t.sidebarText, 9 * s);
        }
        else
        {
            textX = 32 * s;
        }

        painter.setFont(uiFont(14 * s, this->bold_ ? 700 : 400));
        painter.setPen(t.sidebarText);
        painter.drawText(QRectF(textX, row.top(), row.width(), row.height()),
                         Qt::AlignVCenter | Qt::AlignLeft, this->title_);

        if (this->showAdd_)
        {
            this->addRect_ = QRectF(row.right() - 28 * s,
                                    row.center().y() - 14 * s, 28 * s, 28 * s);
            if (this->addHovered_)
            {
                painter.setPen(Qt::NoPen);
                painter.setBrush(t.divider);
                painter.drawRoundedRect(this->addRect_, 4 * s, 4 * s);
            }
            paintIcon(painter, this->addRect_, icon::Add, t.sidebarText,
                      14 * s);
        }
    }

    void mouseMoveEvent(QMouseEvent *event) override
    {
        bool add = this->showAdd_ && this->addRect_.contains(event->position());
        if (!this->hovered_ || add != this->addHovered_)
        {
            this->hovered_ = true;
            this->addHovered_ = add;
            this->setToolTip(add ? QStringLiteral("Add a channel") : QString());
            this->update();
        }
    }

    void leaveEvent(QEvent * /*event*/) override
    {
        this->hovered_ = false;
        this->addHovered_ = false;
        this->update();
    }

    void mousePressEvent(QMouseEvent *event) override
    {
        if (event->button() != Qt::LeftButton)
        {
            return;
        }
        if (this->showAdd_ && this->addRect_.contains(event->position()))
        {
            if (this->onAdd)
            {
                this->onAdd();
            }
            return;
        }
        this->collapsed_ = !this->collapsed_;
        this->update();
        if (this->onToggle)
        {
            this->onToggle();
        }
    }

private:
    QString title_;
    bool bold_;
    bool topLine_;
    bool showAdd_;
    bool collapsed_ = false;
    bool hovered_ = false;
    bool addHovered_ = false;
    QRectF addRect_;
};

}  // namespace chatterino::teams_detail

namespace {

using namespace chatterino;
using namespace chatterino::literals;
using namespace chatterino::teams;

constexpr int LOGIN_ROLE = Qt::UserRole + 1;
constexpr int TIME_ROLE = Qt::UserRole + 2;
constexpr int SQUARE_ROLE = Qt::UserRole + 3;
constexpr int BOLD_ROLE = Qt::UserRole + 4;
constexpr int LIVE_ROLE = Qt::UserRole + 5;
constexpr int PAGE_ROLE = Qt::UserRole + 6;
constexpr int MAX_CHATTERS = 200;
constexpr int ROW_HEIGHT = 32;

class RowDelegate : public QStyledItemDelegate
{
public:
    explicit RowDelegate(BaseWidget *owner)
        : QStyledItemDelegate(owner)
        , owner_(owner)
    {
    }

    QSize sizeHint(const QStyleOptionViewItem & /*option*/,
                   const QModelIndex & /*index*/) const override
    {
        return {1, int(ROW_HEIGHT * this->owner_->scale())};
    }

    void paint(QPainter *painter, const QStyleOptionViewItem &option,
               const QModelIndex &index) const override
    {
        const auto &t = getTheme()->teams;
        const auto s = this->owner_->scale();
        painter->save();
        painter->setRenderHint(QPainter::Antialiasing);
        painter->setRenderHint(QPainter::TextAntialiasing);

        const QRectF row = QRectF(option.rect).adjusted(16 * s, 0, -16 * s, 0);
        const bool selected = option.state.testFlag(QStyle::State_Selected);
        const bool hovered = option.state.testFlag(QStyle::State_MouseOver);
        if (selected || hovered)
        {
            painter->setPen(Qt::NoPen);
            painter->setBrush(selected ? t.sidebarSelected : t.sidebarHover);
            painter->drawRoundedRect(row, 4 * s, 4 * s);
        }

        const QString name = index.data(Qt::DisplayRole).toString();
        const bool square = index.data(SQUARE_ROLE).toBool();
        const qreal avatarSize = 20 * s;
        QRectF avatar(row.left() + 16 * s, row.center().y() - avatarSize / 2,
                      avatarSize, avatarSize);
        if (square)
        {
            paintSquareAvatar(*painter, avatar, name);
        }
        else
        {
            paintAvatar(*painter, avatar, name, true);
        }

        // right side: time, or a live dot for channels
        qreal rightEdge = row.right() - 8 * s;
        const QString time = index.data(TIME_ROLE).toString();
        if (!time.isEmpty())
        {
            auto timeFont = uiFont(12 * s);
            QFontMetricsF fm(timeFont);
            const qreal w = fm.horizontalAdvance(time);
            QRectF timeRect(rightEdge - w, row.top(), w + 1, row.height());
            painter->setFont(timeFont);
            painter->setPen(t.metaText);
            painter->drawText(timeRect, Qt::AlignVCenter | Qt::AlignRight,
                              time);
            rightEdge = timeRect.left() - 8 * s;
        }
        if (index.data(LIVE_ROLE).toBool())
        {
            const qreal d = 8 * s;
            painter->setPen(Qt::NoPen);
            painter->setBrush(QColor(0xc4, 0x31, 0x4b));
            painter->drawEllipse(
                QRectF(rightEdge - d, row.center().y() - d / 2, d, d));
            rightEdge -= d + 8 * s;
        }

        const bool bold = index.data(BOLD_ROLE).toBool();
        auto nameFont = uiFont(14 * s, bold ? 700 : 400);
        QFontMetricsF nameMetrics(nameFont);
        QRectF nameRect(avatar.right() + 12 * s, row.top(),
                        rightEdge - avatar.right() - 12 * s, row.height());
        painter->setFont(nameFont);
        painter->setPen(t.sidebarText);
        painter->drawText(
            nameRect, Qt::AlignVCenter | Qt::AlignLeft,
            nameMetrics.elidedText(name, Qt::ElideRight, nameRect.width()));

        painter->restore();
    }

private:
    BaseWidget *owner_;
};

bool hasBadge(const Message &message, std::initializer_list<QStringView> keys)
{
    return std::ranges::any_of(message.twitchBadges, [&](const auto &badge) {
        return std::ranges::any_of(keys, [&](QStringView key) {
            return badge.key_ == key;
        });
    });
}

QListView *makeList(QWidget *parent, QStandardItemModel *model,
                    BaseWidget *owner)
{
    auto *list = new QListView(parent);
    list->setModel(model);
    list->setItemDelegate(new RowDelegate(owner));
    list->setFrameShape(QFrame::NoFrame);
    // mouse-only: a focusable list would steal Tab (and tab-completion)
    // from the chat input through Qt's focus chain
    list->setFocusPolicy(Qt::NoFocus);
    list->setMouseTracking(true);
    list->viewport()->setAttribute(Qt::WA_Hover);
    list->setEditTriggers(QAbstractItemView::NoEditTriggers);
    list->setSelectionMode(QAbstractItemView::SingleSelection);
    list->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    list->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    list->setAutoFillBackground(false);
    list->viewport()->setAutoFillBackground(false);
    return list;
}

}  // namespace

namespace chatterino {

using namespace literals;
using teams_detail::SectionHeader;

TeamsSidebar::TeamsSidebar(Window *window)
    : BaseWidget(window)
    , window_(window)
    , chatsModel_(new QStandardItemModel(this))
    , channelsModel_(new QStandardItemModel(this))
{
    this->setMouseTracking(true);

    this->chatsHeader_ =
        new SectionHeader(u"Chats"_s, false, false, false, this);
    this->chatsList_ = makeList(this, this->chatsModel_, this);
    this->channelsHeader_ =
        new SectionHeader(u"Teams and channels"_s, true, true, true, this);
    this->channelsList_ = makeList(this, this->channelsModel_, this);
    this->channelsList_->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);

    auto *layout = new QVBoxLayout(this);
    layout->setSpacing(0);
    layout->setContentsMargins(0, this->topHeight(), 0, 0);
    layout->addWidget(this->chatsHeader_);
    layout->addWidget(this->chatsList_, 1);
    layout->addWidget(this->channelsHeader_);
    layout->addWidget(this->channelsList_);

    this->chatsHeader_->onToggle = [this] {
        this->chatsList_->setVisible(!this->chatsHeader_->collapsed());
        this->updateChannelsHeight();
    };
    this->channelsHeader_->onToggle = [this] {
        this->updateChannelsHeight();
    };
    this->channelsHeader_->onAdd = [this] {
        this->addChannel();
    };

    // chatters: open the user card
    QObject::connect(this->chatsList_, &QListView::clicked, this,
                     [this](const QModelIndex &idx) {
                         auto *split = this->currentSplit();
                         if (split == nullptr)
                         {
                             return;
                         }
                         split->getChannelView().showUserInfoPopup(
                             idx.data(LOGIN_ROLE).toString(),
                             MessagePlatform::AnyOrTwitch);
                     });

    // channels: select / rename / close
    QObject::connect(this->channelsList_, &QListView::clicked, this,
                     [this](const QModelIndex &idx) {
                         if (auto *page = this->pageAt(idx))
                         {
                             this->window_->getNotebook().select(page);
                         }
                         this->refreshChannels(true);
                         this->refreshChatters(true);
                     });
    QObject::connect(this->channelsList_, &QListView::doubleClicked, this,
                     [this](const QModelIndex &idx) {
                         if (auto *page = this->pageAt(idx))
                         {
                             renameTab(this, page->getTab());
                             this->refreshChannels(true);
                         }
                     });
    this->channelsList_->setContextMenuPolicy(Qt::CustomContextMenu);
    QObject::connect(
        this->channelsList_, &QListView::customContextMenuRequested, this,
        [this](const QPoint &pos) {
            auto idx = this->channelsList_->indexAt(pos);
            if (idx.isValid())
            {
                this->showChannelMenu(
                    idx, this->channelsList_->viewport()->mapToGlobal(pos));
            }
        });

    // Only ticks while the sidebar is shown (see showEvent/hideEvent)
    this->refreshTimer_.setInterval(500);
    QObject::connect(&this->refreshTimer_, &QTimer::timeout, this, [this] {
        if (!this->isVisible() || this->window()->isMinimized())
        {
            return;
        }
        this->refreshChatters();
        this->refreshChannels();
    });

    this->themeChangedEvent();
    this->scaleChangedEvent(this->scale());
}

void TeamsSidebar::renameTab(QWidget *parent, NotebookTab *tab)
{
    if (tab == nullptr)
    {
        return;
    }
    bool ok = false;
    auto name = QInputDialog::getText(
        parent, u"Rename chat"_s,
        u"Name for this chat (leave empty to use the channel name):"_s,
        QLineEdit::Normal, tab->hasCustomTitle() ? tab->getCustomTitle() : "",
        &ok);
    if (!ok)
    {
        return;
    }
    name = name.trimmed();
    if (name.isEmpty())
    {
        tab->resetCustomTitle();
    }
    else
    {
        tab->setCustomTitle(name);
    }
    getApp()->getWindows()->queueSave();
    // the Teams header paints the custom title
    if (parent != nullptr)
    {
        parent->window()->update();
    }
}

SplitContainer *TeamsSidebar::pageAt(const QModelIndex &index) const
{
    // The row only remembers the page's address: match it against the live
    // pages instead of dereferencing it, the page may already be deleted.
    const auto *stored = index.data(PAGE_ROLE).value<void *>();
    if (stored == nullptr)
    {
        return nullptr;
    }
    auto &notebook = this->window_->getNotebook();
    for (int i = 0; i < notebook.getPageCount(); i++)
    {
        auto *page = notebook.getPageAt(i);
        if (static_cast<const void *>(page) == stored)
        {
            return dynamic_cast<SplitContainer *>(page);
        }
    }
    return nullptr;
}

void TeamsSidebar::showEvent(QShowEvent *event)
{
    // BaseWidget::showEvent runs themeChangedEvent, which refreshes the lists
    BaseWidget::showEvent(event);
    this->refreshTimer_.start();
}

void TeamsSidebar::hideEvent(QHideEvent *event)
{
    BaseWidget::hideEvent(event);
    this->refreshTimer_.stop();
}

int TeamsSidebar::topHeight() const
{
    return int(146 * this->scale());
}

Split *TeamsSidebar::currentSplit() const
{
    auto *page = this->window_->getNotebook().getSelectedPage();
    if (page == nullptr)
    {
        return nullptr;
    }
    if (auto *split = page->getSelectedSplit())
    {
        return split;
    }
    auto splits = page->getSplits();
    return splits.empty() ? nullptr : splits.front();
}

void TeamsSidebar::addChannel()
{
    auto *container = this->window_->getNotebook().addPage(true);
    container->appendNewSplit(true);
    this->refreshChannels(true);
}

void TeamsSidebar::showChannelMenu(const QModelIndex &index, QPoint globalPos)
{
    QPointer<SplitContainer> page = this->pageAt(index);
    if (page.isNull())
    {
        return;
    }

    auto *menu = new QMenu(this);
    menu->setAttribute(Qt::WA_DeleteOnClose);
    menu->addAction(u"Rename"_s, this, [this, page] {
        if (page.isNull())
        {
            return;
        }
        renameTab(this, page->getTab());
        this->refreshChannels(true);
    });
    menu->addAction(u"Add channel"_s, this, [this] {
        this->addChannel();
    });
    menu->addSeparator();
    menu->addAction(u"Close"_s, this, [this, page] {
        auto &nb = this->window_->getNotebook();
        if (!page.isNull() && nb.indexOf(page) >= 0)
        {
            nb.removePage(page);
        }
        this->refreshChannels(true);
    });
    menu->popup(globalPos);
}

void TeamsSidebar::updateChannelsHeight()
{
    const auto s = this->scale();
    int rows = this->channelsHeader_->collapsed()
                   ? 0
                   : this->channelsModel_->rowCount();
    int wanted = rows * int(ROW_HEIGHT * s) + (rows > 0 ? int(8 * s) : 0);
    // never taller than what is left below the top area and both headers
    // (the headers have fixed heights; minimumHeight() is already updated
    // when the scale changes, height() only after the next layout pass)
    const int chatsMin = this->chatsHeader_->collapsed()
                             ? 0
                             : this->chatsList_->minimumSizeHint().height();
    const int available =
        std::max(0, this->height() - this->topHeight() -
                        this->chatsHeader_->minimumHeight() -
                        this->channelsHeader_->minimumHeight() - chatsMin);
    int maxHeight = this->chatsHeader_->collapsed()
                        ? available
                        : std::min(available, int(this->height() * 0.4));
    this->channelsList_->setFixedHeight(std::min(wanted, maxHeight));
    this->channelsList_->setVisible(rows > 0);
}

void TeamsSidebar::refreshChannels(bool force)
{
    if (!this->isVisible())
    {
        return;
    }
    auto &notebook = this->window_->getNotebook();
    const auto *selected = notebook.getSelectedPage();

    QString signature;
    for (int i = 0; i < notebook.getPageCount(); i++)
    {
        auto *page = dynamic_cast<SplitContainer *>(notebook.getPageAt(i));
        if (page == nullptr || page->getTab() == nullptr)
        {
            continue;
        }
        auto *tab = page->getTab();
        // page identity too: a replaced page can share every visible trait
        signature += QString::number(quintptr(page), 16) + '\x1f' +
                     tab->getTitle() + '\x1f' +
                     QString::number(int(tab->highlightState())) +
                     (tab->isLive() ? u"L"_s : u"-"_s) +
                     (page == selected ? u"S"_s : u"-"_s) + '\x1e';
    }
    if (!force && signature == this->channelsSignature_)
    {
        return;
    }
    this->channelsSignature_ = signature;

    this->channelsModel_->clear();
    for (int i = 0; i < notebook.getPageCount(); i++)
    {
        auto *page = dynamic_cast<SplitContainer *>(notebook.getPageAt(i));
        if (page == nullptr || page->getTab() == nullptr)
        {
            continue;
        }
        auto *tab = page->getTab();
        auto *item = new QStandardItem(tab->getTitle());
        item->setData(true, SQUARE_ROLE);
        item->setData(
            page != selected && tab->highlightState() != HighlightState::None,
            BOLD_ROLE);
        item->setData(tab->isLive(), LIVE_ROLE);
        item->setData(QVariant::fromValue(static_cast<void *>(page)),
                      PAGE_ROLE);
        this->channelsModel_->appendRow(item);
        if (page == selected)
        {
            this->channelsList_->setCurrentIndex(item->index());
        }
    }
    this->updateChannelsHeight();
}

void TeamsSidebar::refreshChatters(bool force)
{
    if (!this->isVisible())
    {
        return;
    }

    auto *split = this->currentSplit();
    auto channel = split != nullptr ? split->getChannel() : nullptr;
    // cheap check first; only copy the snapshot when something changed
    auto last = channel ? channel->getLastMessage() : nullptr;
    const void *newest = last.get();
    const size_t count = channel ? channel->countMessages() : 0;

    const bool sameChannel = channel == this->channel_.lock();
    if (!force && sameChannel && newest == this->newestMessage_ &&
        count == this->messageCount_)
    {
        return;
    }
    // busy chats: rebuild at most every 2 seconds
    if (!force && sameChannel && this->lastChatsRefresh_.isValid() &&
        this->lastChatsRefresh_.elapsed() < 2000)
    {
        return;
    }
    // Don't rebuild under the user's cursor (keeps hover and scroll stable),
    // but never hold back for more than a few seconds or while empty
    if (!force && sameChannel && this->chatsList_->underMouse() &&
        this->chatsModel_->rowCount() > 0 &&
        this->lastChatsRefresh_.isValid() &&
        this->lastChatsRefresh_.elapsed() < 5000)
    {
        return;
    }
    auto snapshot =
        channel ? channel->getMessageSnapshot() : std::vector<MessagePtr>{};
    this->lastChatsRefresh_.start();
    const int scrollValue = this->chatsList_->verticalScrollBar()->value();
    if (!sameChannel)
    {
        this->chatsList_->clearSelection();
    }
    this->channel_ = channel;
    this->newestMessage_ = newest;
    this->messageCount_ = count;

    const QString selectedLogin =
        sameChannel
            ? this->chatsList_->currentIndex().data(LOGIN_ROLE).toString()
            : QString();
    const auto today = QDate::currentDate();

    this->chatsModel_->clear();
    std::unordered_set<QString> seen;
    for (auto it = snapshot.rbegin(); it != snapshot.rend(); ++it)
    {
        const auto &msg = **it;
        if (msg.loginName.isEmpty() ||
            msg.flags.hasAny({MessageFlag::System, MessageFlag::Timeout,
                              MessageFlag::ModerationAction,
                              MessageFlag::Subscription}))
        {
            continue;
        }
        const auto login = msg.loginName.toLower();
        if (seen.contains(login))
        {
            continue;
        }

        bool include = true;
        switch (this->filter_)
        {
            case Filter::Mods:
                include = hasBadge(
                    msg, {u"moderator", u"broadcaster", u"lead_moderator"});
                break;
            case Filter::VIPs:
                include = hasBadge(msg, {u"vip"});
                break;
            case Filter::Subs:
                include = hasBadge(msg, {u"subscriber", u"founder"});
                break;
            case Filter::FirstTime:
                include = msg.flags.has(MessageFlag::FirstMessage);
                break;
            case Filter::All:
                break;
        }
        if (!include)
        {
            continue;
        }
        seen.insert(login);

        const auto local = msg.serverReceivedTime.toLocalTime();
        auto *item = new QStandardItem(
            msg.displayName.isEmpty() ? msg.loginName : msg.displayName);
        item->setData(msg.loginName, LOGIN_ROLE);
        item->setData(local.date() == today ? local.toString(u"HH:mm"_s)
                                            : local.toString(u"dd.MM"_s),
                      TIME_ROLE);
        this->chatsModel_->appendRow(item);

        if (!selectedLogin.isEmpty() && login == selectedLogin.toLower())
        {
            this->chatsList_->setCurrentIndex(item->index());
        }
        if (this->chatsModel_->rowCount() >= MAX_CHATTERS)
        {
            break;
        }
    }

    if (sameChannel)
    {
        this->chatsList_->verticalScrollBar()->setValue(scrollValue);
    }
}

void TeamsSidebar::paintEvent(QPaintEvent * /*event*/)
{
    const auto &t = this->theme->teams;
    const auto s = this->scale();
    const qreal w = this->width();
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setRenderHint(QPainter::TextAntialiasing);

    painter.fillRect(this->rect(), t.sidebarBackground);
    // right divider and the titlebar's bottom border
    painter.fillRect(QRectF(w - 1, 0, 1, this->height()), t.divider);
    painter.fillRect(QRectF(0, 0, w, 1), t.titlebarBorder);

    this->hits_.clear();
    auto addHit = [&](QRectF rect, std::function<void()> action,
                      QString tooltip = {}) {
        this->hits_.push_back({rect, std::move(action), std::move(tooltip)});
        return int(this->hits_.size()) - 1;
    };
    auto hoverBg = [&](int hitIndex, const QRectF &rect, const QColor &color) {
        if (hitIndex == this->hovered_)
        {
            painter.setPen(Qt::NoPen);
            painter.setBrush(color);
            painter.drawRoundedRect(rect, 4 * s, 4 * s);
        }
    };

    // ---- header: "Chat" + icons
    const qreal headerH = 60 * s;
    painter.setFont(uiFont(20 * s, 700));
    painter.setPen(t.sidebarText);
    painter.drawText(QRectF(32 * s, 0, w, headerH),
                     Qt::AlignVCenter | Qt::AlignLeft, u"Chat"_s);

    auto headerIcon = [&](qreal cx, char16_t glyph, qreal size,
                          std::function<void()> action, QString tooltip,
                          qreal width = 32) {
        QRectF r(cx - width / 2 * s, headerH / 2 - 16 * s, width * s, 32 * s);
        int hit = addHit(r, std::move(action), std::move(tooltip));
        hoverBg(hit, r, t.divider);
        paintIcon(painter, r, glyph, t.sidebarText, size * s);
    };
    headerIcon(w - 110 * s, icon::More, 18, [] {}, u"More options"_s);
    headerIcon(
        w - 78 * s, icon::Search, 17,
        [this] {
            auto *popup = new QuickSwitcherPopup(this->window_);
            popup->show();
        },
        u"Search channels"_s);
    headerIcon(
        w - 46 * s, icon::Compose, 18,
        [this] {
            this->addChannel();
        },
        u"New chat"_s);
    headerIcon(w - 26 * s, icon::ChevronDown, 10, [] {}, {}, 16);

    painter.fillRect(QRectF(0, headerH - 1, w, 1), t.divider);

    // ---- filter pills
    const std::array<std::pair<QString, Filter>, 4> pills{{
        {u"Mods"_s, Filter::Mods},
        {u"VIPs"_s, Filter::VIPs},
        {u"Subs"_s, Filter::Subs},
        {u"First-time chats"_s, Filter::FirstTime},
    }};
    auto pillFont = uiFont(12.5 * s);
    QFontMetricsF pillMetrics(pillFont);
    qreal x = 32 * s;
    const qreal pillY = 70 * s;
    const qreal pillH = 22 * s;
    for (const auto &[label, filter] : pills)
    {
        const qreal pw = pillMetrics.horizontalAdvance(label) + 18 * s;
        QRectF rect(x, pillY, pw, pillH);
        const bool active = filter == this->filter_;
        const Filter f = filter;
        int hit = addHit(rect, [this, f] {
            this->filter_ = this->filter_ == f ? Filter::All : f;
            this->update();
            this->refreshChatters(true);
        });
        painter.setPen(QPen(active ? t.composerAccent : t.pillBorder, 1));
        painter.setBrush(active                  ? t.ownBubble
                         : hit == this->hovered_ ? t.sidebarSelected
                                                 : t.sidebarBackground);
        painter.drawRoundedRect(rect.adjusted(0.5, 0.5, -0.5, -0.5), pillH / 2,
                                pillH / 2);
        painter.setFont(pillFont);
        painter.setPen(active ? t.composerAccent : t.sidebarText);
        painter.drawText(rect, Qt::AlignCenter, label);
        x += pw + 4 * s;
    }

    painter.fillRect(QRectF(0, 101 * s, w, 1), t.divider);

    // ---- Drafts
    {
        QRectF row(16 * s, 103 * s, w - 32 * s, 30 * s);
        int hit = addHit(row, [] {});
        hoverBg(hit, row, t.sidebarHover);
        paintIcon(painter, QRectF(32 * s, row.top(), 20 * s, row.height()),
                  icon::Edit, t.sidebarText, 16 * s);
        painter.setFont(uiFont(14 * s));
        painter.setPen(t.sidebarText);
        painter.drawText(QRectF(64 * s, row.top(), row.width(), row.height()),
                         Qt::AlignVCenter | Qt::AlignLeft, u"Drafts"_s);
    }

    painter.fillRect(QRectF(16 * s, 140 * s, w - 32 * s, 1), t.divider);
}

void TeamsSidebar::mousePressEvent(QMouseEvent *event)
{
    if (event->button() == Qt::LeftButton)
    {
        for (const auto &hit : this->hits_)
        {
            if (hit.rect.contains(event->position()))
            {
                if (hit.action)
                {
                    hit.action();
                }
                return;
            }
        }
    }
    BaseWidget::mousePressEvent(event);
}

void TeamsSidebar::mouseMoveEvent(QMouseEvent *event)
{
    int hovered = -1;
    for (size_t i = 0; i < this->hits_.size(); i++)
    {
        if (this->hits_[i].rect.contains(event->position()))
        {
            hovered = int(i);
            break;
        }
    }
    if (hovered != this->hovered_)
    {
        this->hovered_ = hovered;
        this->setCursor(hovered >= 0 ? Qt::PointingHandCursor
                                     : Qt::ArrowCursor);
        this->setToolTip(hovered >= 0 ? this->hits_[hovered].tooltip
                                      : QString());
        this->update();
    }
    BaseWidget::mouseMoveEvent(event);
}

void TeamsSidebar::leaveEvent(QEvent *event)
{
    if (this->hovered_ != -1)
    {
        this->hovered_ = -1;
        this->update();
    }
    BaseWidget::leaveEvent(event);
}

void TeamsSidebar::resizeEvent(QResizeEvent *event)
{
    BaseWidget::resizeEvent(event);
    this->updateChannelsHeight();
}

void TeamsSidebar::scaleChangedEvent(float newScale)
{
    this->setFixedWidth(int(320 * newScale));
    if (auto *layout = this->layout())
    {
        layout->setContentsMargins(0, this->topHeight(), 0, 0);
    }
    this->chatsHeader_->setFixedHeight(this->chatsHeader_->preferredHeight());
    this->channelsHeader_->setFixedHeight(
        this->channelsHeader_->preferredHeight());
    this->refreshChatters(true);
    this->refreshChannels(true);
}

void TeamsSidebar::themeChangedEvent()
{
    const auto &teams = this->theme->teams;
    this->setVisible(teams.enabled);

    const auto style = uR"(
        QListView { background: transparent; border: none; outline: none; }
        QScrollBar:vertical { background: transparent; width: 6px; margin: 0; }
        QScrollBar::handle:vertical { background: %1; border-radius: 3px;
                                      min-height: 24px; }
        QScrollBar::add-line, QScrollBar::sub-line { height: 0; }
        QScrollBar::add-page, QScrollBar::sub-page { background: none; }
    )"_s.arg(this->theme->scrollbars.thumb.name(QColor::HexArgb));
    this->chatsList_->setStyleSheet(style);
    this->channelsList_->setStyleSheet(style);
    this->update();
    this->refreshChatters(true);
    this->refreshChannels(true);
}

// ---------------------------------------------------------------------------

TeamsSearchButton::TeamsSearchButton(BaseWidget *parent)
    : Button(parent)
{
    this->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    this->setCursor(Qt::IBeamCursor);
}

QSize TeamsSearchButton::sizeHint() const
{
    return {int(664 * this->scale()), this->height()};
}

QSize TeamsSearchButton::minimumSizeHint() const
{
    return {int(140 * this->scale()), this->height()};
}

void TeamsSearchButton::scaleChangedEvent(float scale)
{
    Button::scaleChangedEvent(scale);
    this->updateGeometry();
}

void TeamsSearchButton::paintContent(QPainter &painter)
{
    const auto &t = getTheme()->teams;
    const auto s = this->scale();
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setRenderHint(QPainter::TextAntialiasing);

    const qreal fieldH = 32 * s;
    QRectF field(0.5, (this->height() - fieldH) / 2, this->width() - 1, fieldH);
    painter.setPen(QPen(t.divider, 1));
    painter.setBrush(t.searchBackground);
    painter.drawRoundedRect(field, 4 * s, 4 * s);

    paintIcon(
        painter,
        QRectF(field.left() + 10 * s, field.top(), 20 * s, field.height()),
        icon::Search, t.metaText, 15 * s);

    painter.setFont(uiFont(14 * s));
    painter.setPen(t.metaText);
    const auto textRect = field.adjusted(40 * s, 0, -8 * s, 0);
    painter.drawText(textRect, Qt::AlignVCenter | Qt::AlignLeft,
                     painter.fontMetrics().elidedText(
                         u"Search or switch channel (Ctrl+K)"_s, Qt::ElideRight,
                         int(textRect.width())));
}

TeamsAvatarButton::TeamsAvatarButton(BaseWidget *parent)
    : Button(parent)
{
}

void TeamsAvatarButton::setName(const QString &name)
{
    this->name_ = name;
    this->setToolTip(name);
    this->update();
}

void TeamsAvatarButton::paintContent(QPainter &painter)
{
    const auto s = this->scale();
    const qreal size = 28 * s;
    QRectF rect((this->width() - size) / 2, (this->height() - size) / 2, size,
                size);
    paintAvatar(painter, rect, this->name_, true);
}

TeamsIconButton::TeamsIconButton(char16_t glyph, qreal glyphSize,
                                 BaseWidget *parent)
    : Button(parent)
    , glyph_(glyph)
    , glyphSize_(glyphSize)
{
}

void TeamsIconButton::paintContent(QPainter &painter)
{
    paintIcon(painter, QRectF(this->rect()), this->glyph_,
              getTheme()->teams.sidebarText, this->glyphSize_ * this->scale());
}

}  // namespace chatterino
