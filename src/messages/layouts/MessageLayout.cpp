// SPDX-FileCopyrightText: 2018 Contributors to Chatterino <https://chatterino.com>
//
// SPDX-License-Identifier: MIT

#include "messages/layouts/MessageLayout.hpp"

#include "Application.hpp"
#include "controllers/accounts/AccountController.hpp"
#include "messages/layouts/MessageLayoutContainer.hpp"
#include "messages/layouts/MessageLayoutContext.hpp"
#include "messages/layouts/MessageLayoutElement.hpp"
#include "messages/Message.hpp"
#include "messages/MessageElement.hpp"
#include "messages/Selection.hpp"
#include "providers/colors/ColorProvider.hpp"
#include "providers/twitch/TwitchAccount.hpp"
#include "singletons/Settings.hpp"
#include "singletons/StreamerMode.hpp"
#include "singletons/Theme.hpp"
#include "singletons/WindowManager.hpp"
#include "util/DebugCount.hpp"
#include "util/TeamsAvatar.hpp"

#include <QApplication>
#include <QDebug>
#include <QPainter>
#include <QtGlobal>
#include <QThread>

#include <algorithm>
#include <array>

namespace chatterino {

namespace {

QColor blendColors(const QColor &base, const QColor &apply)
{
    const qreal &alpha = apply.alphaF();
    QColor result;
    result.setRgbF(base.redF() * (1 - alpha) + apply.redF() * alpha,
                   base.greenF() * (1 - alpha) + apply.greenF() * alpha,
                   base.blueF() * (1 - alpha) + apply.blueF() * alpha);
    return result;
}
}  // namespace

MessageLayout::MessageLayout(MessagePtr message)
    : message_(std::move(message))
{
    DebugCount::increase(DebugObject::MessageLayout);
}

MessageLayout::~MessageLayout()
{
    DebugCount::decrease(DebugObject::MessageLayout);
}

const Message *MessageLayout::getMessage()
{
    return this->message_.get();
}

const MessagePtr &MessageLayout::getMessagePtr() const
{
    return this->message_;
}

// Height
int MessageLayout::getHeight() const
{
    return static_cast<int>(this->container_.getHeight());
}

int MessageLayout::getWidth() const
{
    return static_cast<int>(this->container_.getWidth());
}

// Layout
// return true if redraw is required
bool MessageLayout::layout(const MessageLayoutContext &ctx,
                           bool shouldInvalidateBuffer)
{
    //    BenchmarkGuard benchmark("MessageLayout::layout()");

    bool layoutRequired = false;

    // check if width changed
    bool widthChanged = ctx.width != this->currentLayoutWidth_;
    layoutRequired |= widthChanged;
    this->currentLayoutWidth_ = ctx.width;

    // check if layout state changed
    const auto layoutGeneration = getApp()->getWindows()->getGeneration();
    if (this->layoutState_ != layoutGeneration)
    {
        layoutRequired = true;
        this->flags.set(MessageLayoutFlag::RequiresBufferUpdate);
        this->layoutState_ = layoutGeneration;
    }

    // check if work mask changed
    layoutRequired |= this->currentWordFlags_ != ctx.flags;
    this->currentWordFlags_ = ctx.flags;  // getSettings()->getWordTypeMask();

    // check if layout was requested manually
    layoutRequired |= this->flags.has(MessageLayoutFlag::RequiresLayout);
    this->flags.unset(MessageLayoutFlag::RequiresLayout);

    // check if dpi changed
    layoutRequired |= this->scale_ != ctx.scale;
    this->scale_ = ctx.scale;
    layoutRequired |= this->imageScale_ != ctx.imageScale;
    this->imageScale_ = ctx.imageScale;

    // Teams bubbles on/off (theme switch): ChannelView may update its colors
    // after the generation bump already ran, so compare it directly
    if (this->teamsBubbles_ != ctx.messageColors.teamsBubbles)
    {
        layoutRequired = true;
        this->flags.set(MessageLayoutFlag::RequiresBufferUpdate);
        this->teamsBubbles_ = ctx.messageColors.teamsBubbles;
    }

    if (!layoutRequired)
    {
        if (shouldInvalidateBuffer)
        {
            this->invalidateBuffer();
            return true;
        }
        return false;
    }

    qreal oldHeight = this->container_.getHeight();
    this->actuallyLayout(ctx);
    if (widthChanged || this->container_.getHeight() != oldHeight)
    {
        this->deleteBuffer();
    }
    this->invalidateBuffer();

    return true;
}

void MessageLayout::actuallyLayout(const MessageLayoutContext &ctx)
{
#ifdef FOURTF
    this->layoutCount_++;
#endif

    auto messageFlags = this->message_->flags;

    if (this->flags.has(MessageLayoutFlag::Expanded) ||
        (ctx.flags.has(MessageElementFlag::ModeratorTools) &&
         !this->message_->flags.has(MessageFlag::Disabled)))
    {
        messageFlags.unset(MessageFlag::Collapsed);
    }

    bool hideModerated = getSettings()->hideModerated;
    bool hideModerationActions = getSettings()->hideModerationActions;
    bool hideBlockedTermAutomodMessages =
        getSettings()->showBlockedTermAutomodMessages.getEnum() ==
        ShowModerationState::Never;
    bool hideSimilar = getSettings()->hideSimilar;
    bool hideReplies = !ctx.flags.has(MessageElementFlag::RepliedMessage);

    // Teams shows status lines (like its date separators) centered
    if (ctx.messageColors.teamsBubbles &&
        messageFlags.has(MessageFlag::System) &&
        this->message_->loginName.isEmpty())
    {
        messageFlags.set(MessageFlag::Centered);
    }

    this->container_.beginLayout(ctx.width, this->scale_, this->imageScale_,
                                 messageFlags);

    const auto shouldSkip =
        [&](const std::unique_ptr<MessageElement> &element) -> bool {
        if (hideModerated && this->message_->flags.has(MessageFlag::Disabled))
        {
            return true;
        }

        if (hideBlockedTermAutomodMessages &&
            this->message_->flags.has(MessageFlag::AutoModBlockedTerm))
        {
            // NOTE: This hides the message but it will make the message re-appear if moderation message hiding is no longer active, and the layout is re-laid-out.
            // This is only the case for the moderation messages that don't get filtered during creation.
            // We should decide which is the correct method & apply that everywhere
            return true;
        }

        if (this->message_->flags.has(MessageFlag::RestrictedMessage))
        {
            if (getApp()->getStreamerMode()->shouldHideRestrictedUsers())
            {
                // Message is being hidden because the source is a
                // restricted user
                return true;
            }
        }

        if (this->message_->flags.has(MessageFlag::ModerationAction))
        {
            if (hideModerationActions ||
                getApp()->getStreamerMode()->shouldHideModActions())
            {
                // Message is being hidden because we consider the message
                // a moderation action (something a streamer is unlikely to
                // want to share if they briefly show their chat on stream)
                return true;
            }
        }

        if (hideSimilar && this->message_->flags.has(MessageFlag::Similar))
        {
            return true;
        }

        if (hideReplies &&
            element->getFlags().has(MessageElementFlag::RepliedMessage))
        {
            return true;
        }

        return false;
    };

    const auto bubble = this->bubbleMode(ctx);
    if (!bubble)
    {
        for (const auto &element : this->message_->elements)
        {
            if (!shouldSkip(element))
            {
                element->addToContainer(this->container_, ctx);
            }
        }
    }
    else
    {
        const bool self = *bubble;
        this->container_.beginBubble(self);

        const auto isHeader = [](const MessageElementFlags &f) {
            return !f.has(MessageElementFlag::RepliedMessage) &&
                   f.hasAny({MessageElementFlag::Username,
                             MessageElementFlag::Badges,
                             MessageElementFlag::Timestamp,
                             MessageElementFlag::ModeratorTools});
        };

        // Header: "[mod buttons] Name   time" - badges are hidden like in
        // Teams (own messages: only the time)
        const std::array<MessageElementFlags, 3> groups{
            MessageElementFlags{MessageElementFlag::ModeratorTools},
            MessageElementFlags{MessageElementFlag::Username},
            MessageElementFlags{MessageElementFlag::Timestamp},
        };
        for (size_t g = self ? 2 : 0; g < groups.size(); g++)
        {
            for (const auto &element : this->message_->elements)
            {
                const auto &f = element->getFlags();
                if (!isHeader(f) || !f.hasAny(groups[g]) || shouldSkip(element))
                {
                    continue;
                }
                element->addToContainer(this->container_, ctx);
            }
        }
        this->container_.endBubbleHeader();

        for (const auto &element : this->message_->elements)
        {
            if (isHeader(element->getFlags()) || shouldSkip(element))
            {
                continue;
            }
            element->addToContainer(this->container_, ctx);
        }
    }

    if (this->height_ != this->container_.getHeight())
    {
        this->deleteBuffer();
    }

    this->container_.endLayout();
    this->height_ = this->container_.getHeight();

    // collapsed state
    this->flags.unset(MessageLayoutFlag::Collapsed);
    if (this->container_.isCollapsed())
    {
        this->flags.set(MessageLayoutFlag::Collapsed);
    }
}

// Painting
MessagePaintResult MessageLayout::paint(const MessagePaintContext &ctx)
{
    MessagePaintResult result;

    QPixmap *pixmap = this->ensureBuffer(ctx.painter, ctx.canvasWidth,
                                         ctx.messageColors.hasTransparency);

    if (!this->bufferValid_)
    {
        if (ctx.messageColors.hasTransparency)
        {
            pixmap->fill(Qt::transparent);
        }
        this->updateBuffer(pixmap, ctx);
    }

    // draw on buffer
    ctx.painter.drawPixmap(QPoint{0, ctx.y}, *pixmap);

    // draw gif emotes
    result.hasAnimatedElements =
        this->container_.paintAnimatedElements(ctx.painter, ctx.y);

    // draw disabled
    if (this->message_->flags.has(MessageFlag::Disabled))
    {
        ctx.painter.fillRect(
            QRect{
                0,
                ctx.y,
                pixmap->width(),
                pixmap->height(),
            },
            ctx.messageColors.disabled);
    }

    if (this->message_->flags.has(MessageFlag::RecentMessage) &&
        ctx.preferences.fadeMessageHistory && !ctx.messageColors.teamsBubbles)
    {
        ctx.painter.fillRect(
            QRect{
                0,
                ctx.y,
                pixmap->width(),
                pixmap->height(),
            },
            ctx.messageColors.disabled);
    }

    if (!ctx.isMentions &&
        (this->message_->flags.has(MessageFlag::RedeemedChannelPointReward) ||
         this->message_->flags.has(MessageFlag::RedeemedHighlight)) &&
        ctx.preferences.enableRedeemedHighlight)
    {
        ctx.painter.fillRect(
            QRect{
                0,
                ctx.y,
                static_cast<int>(this->scale_ * 4),
                pixmap->height(),
            },
            *ColorProvider::instance().color(ColorType::RedeemedHighlight));
    }

    // draw selection
    if (!ctx.selection.isEmpty())
    {
        this->container_.paintSelection(ctx.painter, ctx.messageIndex,
                                        ctx.selection, ctx.y);
    }

    // draw message seperation line
    if (ctx.preferences.separateMessages)
    {
        ctx.painter.fillRect(
            QRectF{
                0.0,
                static_cast<qreal>(ctx.y),
                static_cast<qreal>(ctx.canvasWidth),
                1.0,
            },
            ctx.messageColors.messageSeperator);
    }

    // draw last read message line
    if (ctx.isLastReadMessage)
    {
        QColor color;
        if (ctx.preferences.lastMessageColor.isValid())
        {
            color = ctx.preferences.lastMessageColor;
        }
        else
        {
            color = ctx.isWindowFocused
                        ? ctx.messageColors.focusedLastMessageLine
                        : ctx.messageColors.unfocusedLastMessageLine;
        }

        QBrush brush(color, ctx.preferences.lastMessagePattern);

        ctx.painter.fillRect(
            QRectF{
                0,
                ctx.y + this->container_.getHeight() - 1,
                static_cast<qreal>(pixmap->width()),
                1,
            },
            brush);
    }

    this->bufferValid_ = true;

    return result;
}

QPixmap *MessageLayout::ensureBuffer(QPainter &painter, qreal width, bool clear)
{
    if (this->buffer_ != nullptr)
    {
        return this->buffer_.get();
    }

    // Create new buffer
    this->buffer_ = std::make_unique<QPixmap>(
        static_cast<int>(width * painter.device()->devicePixelRatioF()),
        static_cast<int>(this->container_.getHeight() *
                         painter.device()->devicePixelRatioF()));
    this->buffer_->setDevicePixelRatio(painter.device()->devicePixelRatioF());

    if (clear)
    {
        this->buffer_->fill(Qt::transparent);
    }

    this->bufferValid_ = false;
    DebugCount::increase(DebugObject::MessageDrawingBuffer);
    return this->buffer_.get();
}
std::optional<bool> MessageLayout::bubbleMode(
    const MessageLayoutContext &ctx) const
{
    if (!ctx.messageColors.teamsBubbles)
    {
        return std::nullopt;
    }

    const auto &msg = *this->message_;
    if (msg.loginName.isEmpty() ||
        msg.flags.hasAny({
            MessageFlag::System,
            MessageFlag::Timeout,
            MessageFlag::Untimeout,
            MessageFlag::Centered,
            MessageFlag::Subscription,
            // reward redemptions carry their own header line and timestamp
            MessageFlag::RedeemedChannelPointReward,
            MessageFlag::ModerationAction,
            MessageFlag::AutoMod,
            MessageFlag::AutoModOffendingMessageHeader,
            MessageFlag::ClearChat,
            MessageFlag::ConnectedMessage,
            MessageFlag::DisconnectedMessage,
            MessageFlag::Debug,
            MessageFlag::LiveUpdatesAdd,
            MessageFlag::LiveUpdatesRemove,
            MessageFlag::LiveUpdatesUpdate,
            MessageFlag::Announcement,
            MessageFlag::UncategorizedNotification,
            MessageFlag::WatchStreak,
            MessageFlag::AsciiArt,
        }))
    {
        return std::nullopt;
    }

    const bool hasUsername =
        std::ranges::any_of(msg.elements, [](const auto &element) {
            const auto &f = element->getFlags();
            return f.has(MessageElementFlag::Username) &&
                   !f.has(MessageElementFlag::RepliedMessage);
        });
    if (!hasUsername)
    {
        return std::nullopt;
    }

    auto self = getApp()->getAccounts()->twitch.getCurrent()->getUserName();
    return !self.isEmpty() &&
           self.compare(msg.loginName, Qt::CaseInsensitive) == 0;
}

void MessageLayout::updateBuffer(QPixmap *buffer,
                                 const MessagePaintContext &ctx)
{
    if (buffer->isNull())
    {
        return;
    }

    QPainter painter(buffer);
    painter.setRenderHint(QPainter::SmoothPixmapTransform);

    // draw background
    QColor backgroundColor = [&] {
        if (ctx.preferences.alternateMessages &&
            this->flags.has(MessageLayoutFlag::AlternateBackground))
        {
            return ctx.messageColors.alternateBg;
        }

        return ctx.messageColors.regularBg;
    }();

    // the color a highlight blends in; bubbles are tinted with it instead
    std::optional<QColor> bubbleTint;
    auto blendIn = [&](const QColor &overlay) {
        bubbleTint = overlay;
        return blendColors(backgroundColor, overlay);
    };

    if (this->message_->flags.has(MessageFlag::FirstMessage) &&
        ctx.preferences.enableFirstMessageHighlight)
    {
        backgroundColor =
            blendIn(*ctx.colorProvider.color(ColorType::FirstMessageHighlight));
    }
    else if (this->message_->flags.has(MessageFlag::WatchStreak) &&
             ctx.preferences.enableWatchStreakHighlight)
    {
        backgroundColor =
            blendIn(*ctx.colorProvider.color(ColorType::WatchStreak));
    }
    else if ((this->message_->flags.has(MessageFlag::Highlighted) ||
              this->message_->flags.has(MessageFlag::HighlightedWhisper)) &&
             !this->flags.has(MessageLayoutFlag::IgnoreHighlights))
    {
        assert(this->message_->highlightColor);
        if (this->message_->highlightColor)
        {
            // Blend highlight color with usual background color
            backgroundColor = blendIn(*this->message_->highlightColor);
        }
    }
    else if (this->message_->flags.has(MessageFlag::Announcement) &&
             ctx.preferences.enableAnnouncementHighlight)
    {
        backgroundColor = blendIn(
            *ctx.colorProvider.color(colorTypeFromHelixAnnouncementColor(
                this->message_->announcementColor,
                ctx.preferences.enableColoredAnnouncementHighlight)));
    }
    else if (this->message_->flags.has(MessageFlag::Subscription) &&
             ctx.preferences.enableSubHighlight)
    {
        // Blend highlight color with usual background color
        backgroundColor =
            blendIn(*ctx.colorProvider.color(ColorType::Subscription));
    }
    else if ((this->message_->flags.has(MessageFlag::RedeemedHighlight) ||
              this->message_->flags.has(
                  MessageFlag::RedeemedChannelPointReward)) &&
             ctx.preferences.enableRedeemedHighlight)
    {
        // Blend highlight color with usual background color
        backgroundColor =
            blendIn(*ctx.colorProvider.color(ColorType::RedeemedHighlight));
    }
    else if (this->message_->flags.has(MessageFlag::AutoMod) ||
             this->message_->flags.has(MessageFlag::LowTrustUsers))
    {
        if (ctx.preferences.enableAutomodHighlight &&
            (this->message_->flags.has(MessageFlag::AutoModOffendingMessage) ||
             this->message_->flags.has(
                 MessageFlag::AutoModOffendingMessageHeader)))
        {
            backgroundColor =
                blendIn(*ctx.colorProvider.color(ColorType::AutomodHighlight));
        }
        else
        {
            backgroundColor = QColor("#404040");
            bubbleTint = QColor(0x40, 0x40, 0x40, 0x50);
        }
    }
    else if (this->message_->flags.has(MessageFlag::Debug))
    {
        backgroundColor = QColor("#4A273D");
        bubbleTint = QColor(0x4a, 0x27, 0x3d, 0x50);
    }
    else if (this->message_->flags.has(MessageFlag::UncategorizedNotification))
    {
        // TODO: Give this a better/its own color :-)
        backgroundColor =
            blendIn(*ctx.colorProvider.color(ColorType::Subscription));
    }

    if (this->container_.isBubble())
    {
        const auto &teams = getTheme()->teams;
        painter.fillRect(buffer->rect(), ctx.messageColors.regularBg);

        QColor bubbleColor =
            this->container_.isSelfBubble() ? teams.ownBubble : teams.bubble;
        if (bubbleTint)
        {
            // highlighted: tint the bubble instead of the whole row
            bubbleColor = blendColors(bubbleColor, *bubbleTint);
        }

        painter.save();
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(Qt::NoPen);
        painter.setBrush(bubbleColor);
        const qreal radius = 6 * this->scale_;
        painter.drawRoundedRect(this->container_.bubbleRect(), radius, radius);
        painter.restore();

        if (!this->container_.avatarRect().isNull())
        {
            teams::paintAvatar(painter, this->container_.avatarRect(),
                               this->message_->displayName.isEmpty()
                                   ? this->message_->loginName
                                   : this->message_->displayName,
                               true);
        }
        else if (this->container_.isSelfBubble())
        {
            // "seen" check next to own messages
            const auto bubble = this->container_.bubbleRect();
            const qreal size = 14 * this->scale_;
            teams::paintIcon(
                painter,
                QRectF(bubble.right() + 6 * this->scale_,
                       bubble.bottom() - size - 2 * this->scale_, size, size),
                teams::icon::CheckCircle, teams.composerAccent, size * 0.9);
        }
    }
    else
    {
        painter.fillRect(buffer->rect(), backgroundColor);
    }

    // draw message
    this->container_.paintElements(painter, ctx);

#ifdef FOURTF
    // debug
    painter.setPen(QColor(255, 0, 0));
    painter.drawRect(buffer->rect().x(), buffer->rect().y(),
                     buffer->rect().width() - 1, buffer->rect().height() - 1);

    QTextOption option;
    option.setAlignment(Qt::AlignRight | Qt::AlignTop);

    painter.drawText(QRectF(1, 1, this->container_.getWidth() - 3, 1000),
                     QString::number(this->layoutCount_) + ", " +
                         QString::number(++this->bufferUpdatedCount_),
                     option);
#endif
}

void MessageLayout::invalidateBuffer()
{
    this->bufferValid_ = false;
}

void MessageLayout::deleteBuffer()
{
    if (this->buffer_ != nullptr)
    {
        DebugCount::decrease(DebugObject::MessageDrawingBuffer);

        this->buffer_ = nullptr;
    }
}

void MessageLayout::deleteCache()
{
    this->deleteBuffer();

#ifdef XD
    this->container_.clear();
#endif
}

// Elements
//    assert(QThread::currentThread() == QApplication::instance()->thread());

// returns nullptr if none was found

// fourtf: this should return a MessageLayoutItem
const MessageLayoutElement *MessageLayout::getElementAt(QPointF point) const
{
    // go through all words and return the first one that contains the point.
    return this->container_.getElementAt(point);
}

std::pair<int, int> MessageLayout::getWordBounds(
    const MessageLayoutElement *hoveredElement, QPointF relativePos) const
{
    // An element with wordId != -1 can be multiline, so we need to check all
    // elements in the container
    if (hoveredElement->getWordId() != -1)
    {
        return this->container_.getWordBounds(hoveredElement);
    }

    const auto wordStart = this->getSelectionIndex(relativePos) -
                           hoveredElement->getMouseOverIndex(relativePos);
    const auto selectionLength = hoveredElement->getSelectionIndexCount();
    const auto length = hoveredElement->hasTrailingSpace() ? selectionLength - 1
                                                           : selectionLength;

    return {wordStart, wordStart + length};
}

size_t MessageLayout::getLastCharacterIndex() const
{
    return this->container_.getLastCharacterIndex();
}

size_t MessageLayout::getFirstMessageCharacterIndex() const
{
    return this->container_.getFirstMessageCharacterIndex();
}

size_t MessageLayout::getSelectionIndex(QPointF position) const
{
    return this->container_.getSelectionIndex(position);
}

void MessageLayout::addSelectionText(QString &str, uint32_t from, uint32_t to,
                                     CopyMode copymode)
{
    this->container_.addSelectionText(str, from, to, copymode);
}

}  // namespace chatterino
