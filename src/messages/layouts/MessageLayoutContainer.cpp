// SPDX-FileCopyrightText: 2018 Contributors to Chatterino <https://chatterino.com>
//
// SPDX-License-Identifier: MIT

#include "messages/layouts/MessageLayoutContainer.hpp"

#include "Application.hpp"
#include "messages/layouts/MessageLayoutContext.hpp"
#include "messages/layouts/MessageLayoutElement.hpp"
#include "messages/Message.hpp"
#include "messages/MessageElement.hpp"
#include "messages/Selection.hpp"
#include "singletons/Fonts.hpp"
#include "singletons/Settings.hpp"
#include "singletons/Theme.hpp"
#include "util/Helpers.hpp"

#include <QDebug>
#include <QMargins>
#include <QPainter>
#include <QVarLengthArray>

#include <algorithm>
#include <limits>
#include <optional>

namespace {

using namespace chatterino;

constexpr QMargins MARGIN{8, 4, 8, 4};

// Teams-style bubble geometry (unscaled pixels)
constexpr int BUBBLE_AVATAR_X = 12;
constexpr int BUBBLE_AVATAR_SIZE = 32;
constexpr int BUBBLE_LEFT = 56;           // x of the bubble's left edge
constexpr int BUBBLE_RIGHT_GAP = 48;      // free space right of other bubbles
constexpr int BUBBLE_SELF_LEFT_GAP = 96;  // free space left of own bubbles
constexpr int BUBBLE_SELF_RIGHT = 28;     // own bubble distance from the edge
constexpr int BUBBLE_PAD_X = 14;
constexpr int BUBBLE_PAD_Y = 8;
constexpr int BUBBLE_HEADER_GAP = 3;
constexpr int BUBBLE_TOP = 10;
constexpr int BUBBLE_BOTTOM = 4;
constexpr qreal COMPACT_EMOTES_OFFSET = 4;
/// Target width used to match Twitch's desktop chat layout.
constexpr qreal ASCII_ART_WIDTH = 300.0;

int maxUncollapsedLines()
{
    return getSettings()->collpseMessagesMinLines.getValue();
}

}  // namespace

namespace chatterino {

void MessageLayoutContainer::beginLayout(qreal width, float scale,
                                         float imageScale, MessageFlags flags)
{
    this->elements_.clear();
    this->lines_.clear();

    this->line_ = 0;
    this->currentX_ = 0;
    this->currentY_ = 0;
    this->lineStart_ = 0;
    this->lineHeight_ = 0;
    this->charIndex_ = 0;

    const auto horizontalMargin =
        int(MARGIN.left() * scale) + int(MARGIN.right() * scale);
    this->width_ =
        flags.has(MessageFlag::AsciiArt)
            ? std::min(width, (ASCII_ART_WIDTH * scale) + horizontalMargin)
            : width;
    this->height_ = 0;
    this->scale_ = scale;
    this->imageScale_ = imageScale;
    this->flags_ = flags;
    auto mediumFontMetrics =
        getApp()->getFonts()->getFontMetrics(FontStyle::ChatMedium, scale);
    this->textLineHeight_ = mediumFontMetrics.height();
    this->spaceWidth_ = mediumFontMetrics.horizontalAdvance(' ');
    this->dotdotdotWidth_ = mediumFontMetrics.horizontalAdvance("...");
    this->currentWordId_ = 0;
    this->canAddMessages_ = true;
    this->isCollapsed_ = false;
    this->lineContainsRTL_ = false;
    this->anyReorderingDone_ = false;
    this->margin_ = MARGIN;
    this->bubble_ = false;
    this->selfBubble_ = false;
    this->inBubbleHeader_ = false;
    this->headerLines_ = 0;
    this->bubbleRect_ = {};
    this->avatarRect_ = {};
}

void MessageLayoutContainer::beginBubble(bool self)
{
    this->bubble_ = true;
    this->selfBubble_ = self;
    this->inBubbleHeader_ = true;

    // Teams keeps the conversation in a centered column on wide windows
    const qreal unscaledWidth = this->width_ / this->scale_;
    const qreal extra = std::max(0.0, (unscaledWidth - 900.0) / 2.0);
    const int leftInset = int(std::min(extra, 72.0));
    const int rightInset = int(std::min(extra, 100.0));
    this->avatarX_ = BUBBLE_AVATAR_X + leftInset;

    // narrow splits give the free space next to bubbles back to the text
    const qreal narrow = std::clamp((unscaledWidth - 220.0) / 180.0, 0.0, 1.0);
    const int rightGap = int(BUBBLE_RIGHT_GAP * narrow);
    const int selfLeftGap = 16 + int((BUBBLE_SELF_LEFT_GAP - 16) * narrow);

    if (self)
    {
        this->margin_ = QMargins(
            selfLeftGap + leftInset + BUBBLE_PAD_X, BUBBLE_TOP,
            BUBBLE_SELF_RIGHT + rightInset + BUBBLE_PAD_X, BUBBLE_BOTTOM);
    }
    else
    {
        this->margin_ = QMargins(
            BUBBLE_LEFT + leftInset + BUBBLE_PAD_X, BUBBLE_TOP,
            rightGap + int(rightInset * 1.75) + BUBBLE_PAD_X, BUBBLE_BOTTOM);
    }
}

void MessageLayoutContainer::endBubbleHeader()
{
    if (!this->bubble_)
    {
        return;
    }
    if (!this->atStartOfLine())
    {
        this->breakLine();
    }
    this->inBubbleHeader_ = false;
    this->headerLines_ = this->line_;
}

bool MessageLayoutContainer::isBubble() const
{
    return this->bubble_;
}

bool MessageLayoutContainer::isSelfBubble() const
{
    return this->selfBubble_;
}

QRectF MessageLayoutContainer::bubbleRect() const
{
    return this->bubbleRect_;
}

QRectF MessageLayoutContainer::avatarRect() const
{
    return this->avatarRect_;
}

size_t MessageLayoutContainer::bodyLine() const
{
    return this->line_ >= this->headerLines_ ? this->line_ - this->headerLines_
                                             : 0;
}

void MessageLayoutContainer::finishBubble()
{
    const auto s = this->scale_;
    const qreal padX = BUBBLE_PAD_X * s;
    const qreal padY = BUBBLE_PAD_Y * s;
    const qreal gap = BUBBLE_HEADER_GAP * s;

    size_t bodyStart = this->elements_.size();
    for (size_t i = 0; i < this->elements_.size(); i++)
    {
        if (this->elements_[i]->getLine() >= this->headerLines_)
        {
            bodyStart = i;
            break;
        }
    }
    if (bodyStart == this->elements_.size())
    {
        // Nothing to put into a bubble - lay it out like a regular message
        this->bubble_ = false;
        return;
    }

    // Measure the body
    qreal left = std::numeric_limits<qreal>::max();
    qreal right = std::numeric_limits<qreal>::lowest();
    qreal top = std::numeric_limits<qreal>::max();
    qreal bottom = std::numeric_limits<qreal>::lowest();
    for (size_t i = bodyStart; i < this->elements_.size(); i++)
    {
        auto r = this->elements_[i]->getRect();
        left = std::min(left, r.left());
        right = std::max(right, r.right());
        top = std::min(top, r.top());
        bottom = std::max(bottom, r.bottom());
    }

    const qreal dy = (this->headerLines_ > 0 ? gap : 0) + padY;
    qreal dx = 0;
    if (this->selfBubble_)
    {
        // right-align the bubble, but never push it past the left edge when
        // an element overflows the line
        // overflowing elements may use the free space left of the bubble
        const qreal minDx = std::min(0.0, (4 * s + padX) - left);
        dx =
            std::max(minDx, (this->width_ - this->margin_.right() * s) - right);
    }

    for (size_t i = bodyStart; i < this->elements_.size(); i++)
    {
        auto pos = this->elements_[i]->getRect().topLeft();
        this->elements_[i]->setPosition({pos.x() + dx, pos.y() + dy});
    }
    for (size_t li = this->headerLines_; li < this->lines_.size(); li++)
    {
        this->lines_[li].rect.translate(0, dy);
    }
    // keep the line rects contiguous so presses in the bubble's top padding
    // hit the first body line instead of falling through to the last one
    if (this->headerLines_ > 0 && this->lines_.size() > this->headerLines_)
    {
        auto &first = this->lines_[this->headerLines_];
        const qreal headerBottom =
            this->lines_[this->headerLines_ - 1].rect.bottom();
        // selection highlights still start at the text, not in the padding
        first.selectionInset = std::max(0.0, first.rect.top() - headerBottom);
        first.rect.setTop(headerBottom);
    }

    this->bubbleRect_ = QRectF(QPointF(left + dx - padX, top + dy - padY),
                               QPointF(right + dx + padX, bottom + dy + padY));

    // Header: align with the bubble's edge, Teams puts a wider gap
    // between the name and the time
    qreal timeGap = 0;
    for (size_t i = 0; i < bodyStart; i++)
    {
        // a 12h timestamp is two words - only gap before its first one
        if (i > 0 && timeGap == 0 &&
            this->elements_[i]->getFlags().has(MessageElementFlag::Timestamp) &&
            !this->elements_[i - 1]->getFlags().has(
                MessageElementFlag::Timestamp) &&
            this->elements_[i]->getLine() == this->elements_[i - 1]->getLine())
        {
            timeGap = 10 * s;
        }
        auto pos = this->elements_[i]->getRect().topLeft();
        this->elements_[i]->setPosition({pos.x() - padX + timeGap, pos.y()});
    }
    if (this->selfBubble_ && bodyStart > 0)
    {
        qreal headerRight = std::numeric_limits<qreal>::lowest();
        for (size_t i = 0; i < bodyStart; i++)
        {
            headerRight =
                std::max(headerRight, this->elements_[i]->getRect().right());
        }
        const qreal hdx = this->bubbleRect_.right() - headerRight;
        for (size_t i = 0; i < bodyStart; i++)
        {
            auto pos = this->elements_[i]->getRect().topLeft();
            this->elements_[i]->setPosition({pos.x() + hdx, pos.y()});
        }
    }

    if (!this->selfBubble_)
    {
        const qreal size = BUBBLE_AVATAR_SIZE * s;
        qreal avatarTop = this->bubbleRect_.top();
        if (bodyStart > 0)
        {
            avatarTop = this->elements_[0]->getRect().top() + 2 * s;
        }
        this->avatarRect_ = QRectF(this->avatarX_ * s, avatarTop, size, size);
    }

    this->height_ =
        std::max(this->bubbleRect_.bottom(), this->avatarRect_.isNull()
                                                 ? 0.0
                                                 : this->avatarRect_.bottom()) +
        BUBBLE_BOTTOM * s;
}

void MessageLayoutContainer::endLayout()
{
    if (!this->canAddElements())
    {
        static TextElement dotdotdot("...", MessageElementFlag::Collapsed,
                                     MessageColor::Link);
        static QString dotdotdotText("...");

        auto *element = new TextLayoutElement(
            dotdotdot, dotdotdotText,
            QSizeF(this->dotdotdotWidth_, this->textLineHeight_),
            QColor("#00D80A"), FontStyle::ChatMediumBold, MessageColor::Text,
            this->scale_);

        if (this->isRTL())
        {
            // Shift all elements in the next line to the left
            for (auto i = this->lines_.back().startIndex;
                 i < this->elements_.size(); i++)
            {
                QPointF prevPos = this->elements_[i]->getRect().topLeft();
                this->elements_[i]->setPosition(QPointF{
                    prevPos.x() + this->dotdotdotWidth_,
                    prevPos.y(),
                });
            }
        }
        this->addElement(element, true, -2);
        this->isCollapsed_ = true;
    }

    if (!this->atStartOfLine())
    {
        this->breakLine();
    }

    this->height_ += this->lineHeight_;

    if (!this->lines_.empty())
    {
        this->lines_[0].rect.setTop(-100000);
        this->lines_.back().rect.setBottom(100000);
        this->lines_.back().endIndex = this->elements_.size();
        this->lines_.back().endCharIndex = this->charIndex_;
    }

    if (!this->elements_.empty())
    {
        this->elements_.back()->setTrailingSpace(false);
    }

    if (this->bubble_)
    {
        this->finishBubble();
    }

    if (this->anyReorderingDone_)
    {
        std::ranges::sort(this->elements_, [](const auto &a, const auto &b) {
            if (a->getLine() == b->getLine())
            {
                return a->getRect().x() < b->getRect().x();
            }
            return a->getLine() < b->getLine();
        });
    }
}

void MessageLayoutContainer::addElement(MessageLayoutElement *element)
{
    if (!this->fitsInLine(element->getRect().width()))
    {
        this->breakLine();
    }

    this->addElement(element, false, -2);
}

void MessageLayoutContainer::addElementNoLineBreak(
    MessageLayoutElement *element)
{
    this->addElement(element, false, -2);
}

void MessageLayoutContainer::breakLine()
{
    if (this->lineContainsRTL_ || this->isRTL())
    {
        if (this->bubble_ && this->inBubbleHeader_)
        {
            // the header (name, time) keeps its order
        }
        else if (this->bubble_)
        {
            // bubble body lines hold the message text (own bubbles have no
            // username at all). Reply quotes are never reordered, and a
            // leading channel name stays at the start of the line.
            size_t first = this->lineStart_;
            bool isReply = false;
            for (size_t i = this->lineStart_; i < this->elements_.size(); i++)
            {
                const auto &flags = this->elements_[i]->getFlags();
                if (flags.has(MessageElementFlag::RepliedMessage))
                {
                    isReply = true;
                    break;
                }
                if (flags.has(MessageElementFlag::ChannelName))
                {
                    first = i + 1;
                }
            }
            if (!isReply)
            {
                this->reorderRTL(first);
            }
        }
        else
        {
            for (size_t i = 0; i < this->elements_.size(); i++)
            {
                if (this->elements_[i]->getFlags().has(
                        MessageElementFlag::Username))
                {
                    this->reorderRTL(i + 1);
                    break;
                }
            }
        }
        this->lineContainsRTL_ = false;
        this->anyReorderingDone_ = true;
    }

    qreal xOffset = 0;

    if (this->flags_.has(MessageFlag::Centered) && this->elements_.size() > 0)
    {
        const int marginOffset = int(this->margin_.left() * this->scale_) +
                                 int(this->margin_.right() * this->scale_);
        xOffset = (this->width_ - marginOffset -
                   this->elements_.at(this->elements_.size() - 1)
                       ->getRect()
                       .right()) /
                  2;
    }

    for (size_t i = this->lineStart_; i < this->elements_.size(); i++)
    {
        MessageLayoutElement *element = this->elements_.at(i).get();

        bool isCompactEmote =
            !this->flags_.has(MessageFlag::DisableCompactEmotes) &&
            element->getCreator().getFlags().has(
                MessageElementFlag::EmoteImage);

        qreal yExtra = 0;
        if (isCompactEmote)
        {
            yExtra = (COMPACT_EMOTES_OFFSET / 2) * this->scale_;
        }

        element->setPosition(QPointF{
            element->getRect().x() + xOffset +
                (this->margin_.left() * this->scale_),
            element->getRect().y() + this->lineHeight_ + yExtra,
        });
    }

    if (!this->lines_.empty())
    {
        this->lines_.back().endIndex = this->lineStart_;
        this->lines_.back().endCharIndex = this->charIndex_;
    }
    this->lines_.push_back({
        .startIndex = this->lineStart_,
        .endIndex = 0,
        .startCharIndex = this->charIndex_,
        .endCharIndex = 0,
        .rect = QRectF(-100000, this->currentY_, 200000, this->lineHeight_),
    });

    for (auto i = this->lineStart_; i < this->elements_.size(); i++)
    {
        this->charIndex_ += this->elements_[i]->getSelectionIndexCount();
    }

    this->lineStart_ = this->elements_.size();
    //    this->currentX = (int)(this->scale * 8);

    // the bubble header never counts against the collapse limit
    if (this->canCollapse() && !this->inBubbleHeader_ &&
        static_cast<int>(this->bodyLine() + 1) >= maxUncollapsedLines())
    {
        this->canAddMessages_ = false;
        return;
    }

    this->currentX_ = 0;
    this->currentY_ += this->lineHeight_;
    this->height_ =
        this->currentY_ + int(this->margin_.bottom() * this->scale_);
    this->lineHeight_ = 0;
    this->line_++;
}

void MessageLayoutContainer::paintElements(QPainter &painter,
                                           const MessagePaintContext &ctx) const
{
#ifdef FOURTF
    static constexpr std::array<QColor, 5> lineColors{
        QColor{255, 0, 0, 60},    // RED
        QColor{0, 255, 0, 60},    // GREEN
        QColor{0, 0, 255, 60},    // BLUE
        QColor{255, 0, 255, 60},  // PINk
        QColor{0, 255, 255, 60},  // CYAN
    };

    int lineNum = 0;
    for (const auto &line : this->lines_)
    {
        const auto &color = lineColors[lineNum++ % 5];
        painter.fillRect(line.rect, color);
    }
#endif

    for (const auto &element : this->elements_)
    {
#ifdef FOURTF
        painter.setPen(QColor(0, 255, 0));
        painter.drawRect(element->getRect());
#endif

        painter.save();
        element->paint(painter, ctx.messageColors);
        painter.restore();
    }
}

bool MessageLayoutContainer::paintAnimatedElements(QPainter &painter,
                                                   qreal yOffset) const
{
    bool anyAnimatedElement = false;
    for (const auto &element : this->elements_)
    {
        anyAnimatedElement |= element->paintAnimated(painter, yOffset);
    }
    return anyAnimatedElement;
}

void MessageLayoutContainer::paintSelection(QPainter &painter,
                                            const size_t messageIndex,
                                            const Selection &selection,
                                            const qreal yOffset) const
{
    if (selection.selectionMin.messageIndex > messageIndex ||
        selection.selectionMax.messageIndex < messageIndex)
    {
        // This message is not part of the selection, don't draw anything
        return;
    }

    const auto selectionColor = getTheme()->messages.selection;

    if (selection.selectionMin.messageIndex < messageIndex &&
        selection.selectionMax.messageIndex > messageIndex)
    {
        // The selection fully covers this message
        // Paint all lines completely

        for (const Line &line : this->lines_)
        {
            // Fully paint a selection rectangle over all lines
            auto left = this->elements_[line.startIndex]->getRect().left();
            auto right = this->elements_[line.endIndex - 1]->getRect().right();
            this->paintSelectionRect(painter, line, left, right, yOffset,
                                     selectionColor);
        }

        return;
    }

    size_t lineIndex = 0;

    if (selection.selectionMin.messageIndex == messageIndex)
    {
        auto oLineIndex = this->paintSelectionStart(painter, messageIndex,
                                                    selection, yOffset);

        if (!oLineIndex)
        {
            // There's no more selection to be drawn in this message
            return;
        }

        // There's further selection to be painted in this message
        lineIndex = *oLineIndex;
    }

    // Paint the selection starting at lineIndex
    this->paintSelectionEnd(painter, lineIndex, selection, yOffset);
}

void MessageLayoutContainer::addSelectionText(QString &str, uint32_t from,
                                              uint32_t to,
                                              CopyMode copymode) const
{
    uint32_t index = 0;
    bool first = true;

    for (const auto &element : this->elements_)
    {
        if (copymode != CopyMode::Everything &&
            element->getCreator().getFlags().has(
                MessageElementFlag::RepliedMessage))
        {
            // Don't include the message being replied to
            continue;
        }

        if (copymode == CopyMode::OnlyTextAndEmotes)
        {
            if (element->getCreator().getFlags().hasAny({
                    MessageElementFlag::Timestamp,
                    MessageElementFlag::Username,
                    MessageElementFlag::Badges,
                    MessageElementFlag::ChannelName,
                }))
            {
                continue;
            }
        }

        auto indexCount = element->getSelectionIndexCount();

        if (first)
        {
            if (index + indexCount > from)
            {
                element->addCopyTextToString(str, from - index, to - index);
                first = false;

                if (index + indexCount >= to)
                {
                    break;
                }
            }
        }
        else
        {
            if (index + indexCount >= to)
            {
                element->addCopyTextToString(str, 0, to - index);
                break;
            }

            element->addCopyTextToString(str);
        }

        index += indexCount;
    }
}

MessageLayoutElement *MessageLayoutContainer::getElementAt(QPointF point) const
{
    for (const auto &element : this->elements_)
    {
        if (element->getRect().contains(point))
        {
            return element.get();
        }
    }

    return nullptr;
}

size_t MessageLayoutContainer::getSelectionIndex(QPointF point) const
{
    if (this->elements_.empty())
    {
        return 0;
    }

    auto line = this->lines_.begin();

    for (; line != this->lines_.end(); line++)
    {
        if (line->rect.contains(point))
        {
            break;
        }
    }

    auto lineStart = line == this->lines_.end() ? this->lines_.back().startIndex
                                                : line->startIndex;
    if (line != this->lines_.end())
    {
        line++;
    }
    auto lineEnd =
        line == this->lines_.end() ? this->elements_.size() : line->startIndex;

    size_t index = 0;

    for (size_t i = 0; i < lineEnd; i++)
    {
        auto &&element = this->elements_[i];

        // end of line
        if (i == lineEnd)
        {
            break;
        }

        // before line
        if (i < lineStart)
        {
            index += element->getSelectionIndexCount();
            continue;
        }

        // this is the word
        auto rightMargin = element->hasTrailingSpace() ? this->spaceWidth_ : 0;

        if (point.x() <= element->getRect().right() + rightMargin)
        {
            index += element->getMouseOverIndex(point);
            break;
        }

        index += element->getSelectionIndexCount();
    }

    return index;
}

size_t MessageLayoutContainer::getFirstMessageCharacterIndex() const
{
    static const FlagsEnum<MessageElementFlag> skippedFlags{
        MessageElementFlag::RepliedMessage, MessageElementFlag::Timestamp,
        MessageElementFlag::ModeratorTools, MessageElementFlag::Badges,
        MessageElementFlag::Username,
    };

    // Get the index of the first character of the real message
    size_t index = 0;
    for (const auto &element : this->elements_)
    {
        if (element->getFlags().hasAny(skippedFlags))
        {
            index += element->getSelectionIndexCount();
        }
        else
        {
            break;
        }
    }
    return index;
}

std::pair<int, int> MessageLayoutContainer::getWordBounds(
    const MessageLayoutElement *hoveredElement) const
{
    if (this->elements_.empty())
    {
        return {0, 0};
    }

    size_t index = 0;
    size_t wordStart = 0;

    for (; index < this->elements_.size(); index++)
    {
        const auto &element = this->elements_[index];
        if (element->getWordId() == hoveredElement->getWordId())
        {
            break;
        }

        wordStart += element->getSelectionIndexCount();
    }

    size_t wordEnd = wordStart;

    for (; index < this->elements_.size(); index++)
    {
        const auto &element = this->elements_[index];
        if (element->getWordId() != hoveredElement->getWordId())
        {
            break;
        }

        wordEnd += element->getSelectionIndexCount();
    }

    const auto *lastElementInSelection = this->elements_[index - 1].get();
    if (lastElementInSelection->hasTrailingSpace())
    {
        wordEnd--;
    }

    return {wordStart, wordEnd};
}

size_t MessageLayoutContainer::getLastCharacterIndex() const
{
    if (this->lines_.empty())
    {
        return 0;
    }

    return this->lines_.back().endCharIndex;
}

qreal MessageLayoutContainer::getWidth() const
{
    return this->width_;
}

qreal MessageLayoutContainer::getHeight() const
{
    return this->height_;
}

float MessageLayoutContainer::getScale() const
{
    return this->scale_;
}

float MessageLayoutContainer::getImageScale() const
{
    return this->imageScale_;
}

bool MessageLayoutContainer::isCollapsed() const
{
    return this->isCollapsed_;
}

bool MessageLayoutContainer::atStartOfLine() const
{
    return this->lineStart_ == this->elements_.size();
}

bool MessageLayoutContainer::fitsInLine(qreal width) const
{
    return width <= this->remainingWidth();
}

qreal MessageLayoutContainer::remainingWidth() const
{
    return (this->width_ - int(this->margin_.left() * this->scale_) -
            int(this->margin_.right() * this->scale_) -
            (!this->inBubbleHeader_ && static_cast<int>(this->bodyLine() + 1) ==
                                           maxUncollapsedLines()
                 ? this->dotdotdotWidth_
                 : 0)) -
           this->currentX_;
}

int MessageLayoutContainer::nextWordId()
{
    return this->currentWordId_++;
}

void MessageLayoutContainer::addElement(MessageLayoutElement *element,
                                        const bool forceAdd,
                                        const qsizetype prevIndex)
{
    if (!this->canAddElements() && !forceAdd)
    {
        assert(prevIndex == -2 &&
               "element is still referenced in this->elements_");
        delete element;
        return;
    }

    bool isAddingMode = prevIndex == -2;
    bool isRTLAdjusting = this->isRTL() && !isAddingMode;

    /// Returns `true` if a previously added `spaceWidth_` should be removed
    /// before the to be added emote. The space was inserted by the
    /// previous element but isn't desired as "removeSpacesBetweenEmotes" is
    /// enabled and both elements are emotes.
    auto shouldRemoveSpaceBetweenEmotes = [this, prevIndex,
                                           isAddingMode]() -> bool {
        if (prevIndex == -1 || this->elements_.empty())
        {
            // No previous element found
            return false;
        }

        const auto &lastElement =
            isAddingMode ? this->elements_.back() : this->elements_[prevIndex];

        if (!lastElement)
        {
            assert(false && "Empty element in container found");
            return false;
        }

        if (!lastElement->hasTrailingSpace())
        {
            // Last element did not have a trailing space, so we don't need to do anything.
            return false;
        }

        if (lastElement->getLine() != this->line_)
        {
            // Last element was not on the same line as us
            return false;
        }

        // Returns true if the last element was an emote image
        return lastElement->getFlags().has(MessageElementFlag::EmoteImage);
    };

    bool isRTLElement = element->getText().isRightToLeft();
    if (isRTLElement)
    {
        this->lineContainsRTL_ = true;
    }

    // check the first non-neutral word to see if we should render RTL or LTR
    if (isAddingMode && this->isNeutral() &&
        element->getFlags().has(MessageElementFlag::Text) &&
        !element->getFlags().has(MessageElementFlag::RepliedMessage))
    {
        if (isRTLElement)
        {
            this->textDirection_ = TextDirection::RTL;
        }
        else if (!chatterino::isNeutral(element->getText()))
        {
            this->textDirection_ = TextDirection::LTR;
        }
    }

    // top margin
    if (this->elements_.empty())
    {
        this->currentY_ = int(this->margin_.top() * this->scale_);
    }

    qreal elementLineHeight = element->getRect().height();

    // compact emote offset
    bool isCompactEmote =
        !this->flags_.has(MessageFlag::DisableCompactEmotes) &&
        element->getCreator().getFlags().has(MessageElementFlag::EmoteImage);

    if (isCompactEmote)
    {
        elementLineHeight -= COMPACT_EMOTES_OFFSET * this->scale_;
    }

    // update line height
    this->lineHeight_ = std::max(this->lineHeight_, elementLineHeight);

    qreal xOffset = 0;
    qreal yOffset = 0;

    if (element->getCreator().getFlags().has(
            MessageElementFlag::ChannelPointReward) &&
        element->getCreator().getFlags().hasNone(
            {MessageElementFlag::EmoteImage}))
    {
        yOffset -= (this->margin_.top() * this->scale_);
    }

    if (getSettings()->removeSpacesBetweenEmotes &&
        element->getFlags().hasAny({MessageElementFlag::EmoteImage}) &&
        shouldRemoveSpaceBetweenEmotes())
    {
        // Move cursor one 'space width' to the left (right in case of RTL) to combine hug the previous emote
        if (isRTLAdjusting)
        {
            this->currentX_ += this->spaceWidth_;
        }
        else
        {
            this->currentX_ -= this->spaceWidth_;
        }
    }

    if (isRTLAdjusting)
    {
        // shift by width since we are calculating according to top right in RTL mode
        // but setPosition wants top left
        xOffset -= element->getRect().width();
    }

    // set move element
    element->setPosition(
        QPointF(this->currentX_ + xOffset,
                this->currentY_ - element->getRect().height() + yOffset));

    element->setLine(this->line_);

    // add element
    if (isAddingMode)
    {
        this->elements_.push_back(
            std::unique_ptr<MessageLayoutElement>(element));
    }

    // set current x
    if (isRTLAdjusting)
    {
        this->currentX_ -= element->getRect().width();
    }
    else
    {
        this->currentX_ += element->getRect().width();
    }

    if (element->hasTrailingSpace())
    {
        if (isRTLAdjusting)
        {
            this->currentX_ -= this->spaceWidth_;
        }
        else
        {
            this->currentX_ += this->spaceWidth_;
        }
    }
}

void MessageLayoutContainer::reorderRTL(size_t firstTextIndex)
{
    if (this->elements_.empty())
    {
        return;
    }

    size_t startIndex = this->lineStart_;
    size_t endIndex = this->elements_.size() - 1;

    if (firstTextIndex >= endIndex || startIndex >= this->elements_.size())
    {
        return;
    }
    startIndex = std::max(startIndex, firstTextIndex);

    QVarLengthArray<size_t, 32> correctSequence;
    // temporary buffer to store elements in opposite order
    QVarLengthArray<size_t, 32> swappedSequence;

    bool isReversing = false;
    for (size_t i = startIndex; i <= endIndex; i++)
    {
        auto &element = this->elements_[i];

        const auto neutral = chatterino::isNeutral(element->getText());
        const auto neutralOrUsername =
            neutral || element->getFlags().has(MessageElementFlag::Mention);

        // check if neutral words are treated as RTL to add U+202B (RTL
        // embedding) which fixes punctuation marks
        if (neutral &&
            ((this->isRTL() && !isReversing) || (this->isLTR() && isReversing)))
        {
            element->reversedNeutral = true;
        }

        if ((element->getText().isRightToLeft() != this->isRTL() &&
             !neutralOrUsername) ||
            (neutralOrUsername && isReversing))
        {
            swappedSequence.append(i);
            isReversing = true;
        }
        else
        {
            while (!swappedSequence.empty())
            {
                correctSequence.push_back(swappedSequence.last());
                swappedSequence.pop_back();
            }
            correctSequence.push_back(i);
            isReversing = false;
        }
    }
    while (!swappedSequence.empty())
    {
        correctSequence.push_back(swappedSequence.last());
        swappedSequence.pop_back();
    }

    // render right to left if we are in RTL mode, otherwise LTR
    if (this->isRTL())
    {
        this->currentX_ = this->elements_[endIndex]->getRect().right();
    }
    else
    {
        this->currentX_ = this->elements_[startIndex]->getRect().left();
    }
    // manually do the first call with -1 as previous index
    if (this->canAddElements())
    {
        this->addElement(this->elements_[correctSequence[0]].get(), false, -1);
    }

    for (qsizetype i = 1; i < correctSequence.size() && this->canAddElements();
         i++)
    {
        this->addElement(this->elements_[correctSequence[i]].get(), false,
                         static_cast<qsizetype>(correctSequence[i - 1]));
    }
}

void MessageLayoutContainer::paintSelectionRect(
    QPainter &painter, const Line &line, const qreal left, const qreal right,
    const qreal yOffset, const QColor &color) const
{
    QRectF rect = line.rect;

    rect.setTop(std::max(rect.top() + line.selectionInset, 0.0) + yOffset);
    rect.setBottom(std::min(this->height_, rect.bottom()) + yOffset);
    rect.setLeft(left);
    rect.setRight(right);

    painter.fillRect(rect, color);
}

std::optional<size_t> MessageLayoutContainer::paintSelectionStart(
    QPainter &painter, const size_t messageIndex, const Selection &selection,
    const qreal yOffset) const
{
    const auto selectionColor = getTheme()->messages.selection;

    auto paintRemainingLines = [&](size_t startIndex) {
        for (size_t i = startIndex; i < this->lines_.size(); i++)
        {
            const auto &line = this->lines_[i];
            auto left = this->elements_[line.startIndex]->getRect().left();
            auto right = this->elements_[line.endIndex - 1]->getRect().right();

            this->paintSelectionRect(painter, line, left, right, yOffset,
                                     selectionColor);
        }
    };

    // The selection starts in this message
    for (size_t lineIndex = 0; lineIndex < this->lines_.size(); lineIndex++)
    {
        const Line &line = this->lines_[lineIndex];

        // Selection doesn't start in this line
        if (selection.selectionMin.charIndex >= line.endCharIndex)
        {
            continue;
        }

        if (selection.selectionMin.charIndex == line.endCharIndex - 1)
        {
            // Selection starts at the trailing newline
            // NOTE: Should this be included in the selection? Right now this is
            // painted since it's included in the copy action, but if it's trimmed we
            // should stop painting this
            auto right = this->elements_[line.endIndex - 1]->getRect().right();
            this->paintSelectionRect(painter, line, right, right, yOffset,
                                     selectionColor);

            if (selection.selectionMax.messageIndex != messageIndex)
            {
                // The selection does not end in this message
                paintRemainingLines(lineIndex + 1);

                return std::nullopt;
            }

            // The selection starts in this line, but ends in some next line or message
            return {lineIndex + 1};
        }

        qreal x = this->elements_[line.startIndex]->getRect().left();
        qreal r = this->elements_[line.endIndex - 1]->getRect().right();

        auto index = line.startCharIndex;
        for (auto i = line.startIndex; i < line.endIndex; i++)
        {
            auto indexCount = this->elements_[i]->getSelectionIndexCount();
            if (index + indexCount <= selection.selectionMin.charIndex)
            {
                index += indexCount;
                continue;
            }

            x = this->elements_[i]->getXFromIndex(
                selection.selectionMin.charIndex - index);

            if (selection.selectionMax.messageIndex == messageIndex &&
                selection.selectionMax.charIndex < line.endCharIndex)
            {
                // The selection ends in the same line it started
                index = line.startCharIndex;
                for (auto elementIdx = line.startIndex;
                     elementIdx < line.endIndex; elementIdx++)
                {
                    auto c =
                        this->elements_[elementIdx]->getSelectionIndexCount();

                    if (index + c > selection.selectionMax.charIndex)
                    {
                        r = this->elements_[elementIdx]->getXFromIndex(
                            selection.selectionMax.charIndex - index);
                        break;
                    }
                    index += c;
                }

                this->paintSelectionRect(painter, line, x, r, yOffset,
                                         selectionColor);

                return std::nullopt;
            }

            // doesn't end in this message -> paint the following lines of this message
            if (selection.selectionMax.messageIndex != messageIndex)
            {
                // The selection does not end in this message
                this->paintSelectionRect(painter, line, x, r, yOffset,
                                         selectionColor);
                paintRemainingLines(lineIndex + 1);

                return std::nullopt;
            }

            // The selection starts in this line, but ends in some next line or message
            this->paintSelectionRect(painter, line, x, r, yOffset,
                                     selectionColor);

            return {++lineIndex};
        }
    }

    return std::nullopt;
}

void MessageLayoutContainer::paintSelectionEnd(QPainter &painter,
                                               size_t lineIndex,
                                               const Selection &selection,
                                               const qreal yOffset) const
{
    const auto selectionColor = getTheme()->messages.selection;
    // [2] selection contains or ends in this message (starts before our message or line)
    for (; lineIndex < this->lines_.size(); lineIndex++)
    {
        const Line &line = this->lines_[lineIndex];
        size_t index = line.startCharIndex;

        // the whole line is included
        if (line.endCharIndex < selection.selectionMax.charIndex)
        {
            auto left = this->elements_[line.startIndex]->getRect().left();
            auto right = this->elements_[line.endIndex - 1]->getRect().right();
            this->paintSelectionRect(painter, line, left, right, yOffset,
                                     selectionColor);
            continue;
        }

        // find the right end of the selection
        qreal r = this->elements_[line.endIndex - 1]->getRect().right();

        for (auto i = line.startIndex; i < line.endIndex; i++)
        {
            size_t c = this->elements_[i]->getSelectionIndexCount();

            if (index + c > selection.selectionMax.charIndex)
            {
                r = this->elements_[i]->getXFromIndex(
                    selection.selectionMax.charIndex - index);
                break;
            }

            index += c;
        }

        auto left = this->elements_[line.startIndex]->getRect().left();
        this->paintSelectionRect(painter, line, left, r, yOffset,
                                 selectionColor);

        return;
    }
}

bool MessageLayoutContainer::canAddElements() const
{
    return this->canAddMessages_;
}

bool MessageLayoutContainer::canCollapse() const
{
    return getSettings()->collpseMessagesMinLines.getValue() > 0 &&
           this->flags_.has(MessageFlag::Collapsed);
}

bool MessageLayoutContainer::isRTL() const noexcept
{
    return this->textDirection_ == TextDirection::RTL;
}

bool MessageLayoutContainer::isLTR() const noexcept
{
    return this->textDirection_ == TextDirection::LTR;
}

bool MessageLayoutContainer::isNeutral() const noexcept
{
    return this->textDirection_ == TextDirection::Neutral;
}

}  // namespace chatterino
