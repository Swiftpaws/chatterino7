// SPDX-FileCopyrightText: 2017 Contributors to Chatterino <https://chatterino.com>
//
// SPDX-License-Identifier: MIT

#include "widgets/splits/SplitHeader.hpp"

#include "Application.hpp"
#include "common/network/NetworkCommon.hpp"
#include "common/network/NetworkRequest.hpp"
#include "common/network/NetworkResult.hpp"
#include "controllers/accounts/AccountController.hpp"
#include "controllers/commands/CommandController.hpp"
#include "controllers/hotkeys/Hotkey.hpp"
#include "controllers/hotkeys/HotkeyCategory.hpp"
#include "controllers/hotkeys/HotkeyController.hpp"
#include "controllers/notifications/NotificationController.hpp"
#include "providers/kick/KickChannel.hpp"
#include "providers/twitch/api/Helix.hpp"
#include "providers/twitch/TwitchAccount.hpp"
#include "providers/twitch/TwitchChannel.hpp"
#include "providers/twitch/TwitchIrcServer.hpp"
#include "singletons/Settings.hpp"
#include "singletons/StreamerMode.hpp"
#include "singletons/Theme.hpp"
#include "singletons/WindowManager.hpp"
#include "util/FormatTime.hpp"
#include "util/Helpers.hpp"
#include "util/LayoutHelper.hpp"
#include "util/MultiChannel.hpp"
#include "util/TeamsAvatar.hpp"
#include "widgets/buttons/DrawnButton.hpp"
#include "widgets/buttons/LabelButton.hpp"
#include "widgets/buttons/SvgButton.hpp"
#include "widgets/dialogs/SettingsDialog.hpp"
#include "widgets/helper/CommonTexts.hpp"
#include "widgets/helper/NotebookTab.hpp"
#include "widgets/Label.hpp"
#include "widgets/splits/PinnedMessageWidget.hpp"
#include "widgets/splits/Split.hpp"
#include "widgets/splits/SplitContainer.hpp"
#include "widgets/TeamsSidebar.hpp"
#include "widgets/TooltipWidget.hpp"

#include <QDrag>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QMenu>
#include <QMimeData>
#include <QPainter>

#include <algorithm>
#include <cmath>

using namespace Qt::StringLiterals;

namespace {

using namespace chatterino;

/// The width of the standard button.
constexpr const int BUTTON_WIDTH = 28;

/// The width of the "Add split" button.
///
/// This matches the scrollbar's full width.
constexpr const int ADD_SPLIT_BUTTON_WIDTH = 16;

// 5 minutes
constexpr const qint64 THUMBNAIL_MAX_AGE_MS = 5LL * 60 * 1000;

auto formatRoomModeUnclean(const TwitchChannel::RoomModes &modes) -> QString
{
    QString text;

    if (modes.r9k)
    {
        text += "unique, ";
    }
    if (modes.slowMode > 0)
    {
        text += QString("slow(%1), ").arg(localizeNumbers(modes.slowMode));
    }
    if (modes.emoteOnly)
    {
        text += "emote, ";
    }
    if (modes.submode)
    {
        text += "sub, ";
    }
    if (modes.followerOnly != -1)
    {
        if (modes.followerOnly != 0)
        {
            text += QString("follow(%1), ")
                        .arg(formatDurationExact(
                            std::chrono::minutes{modes.followerOnly}));
        }
        else
        {
            text += QString("follow, ");
        }
    }

    return text;
}

QString formatRoomModeUnclean(const KickChannel::RoomModes &modes)
{
    TwitchChannel::RoomModes twitch{
        .submode = modes.subscribersMode,
        .r9k = false,
        .emoteOnly = modes.emotesMode,
        .followerOnly = -1,
        .slowMode = 0,
    };
    if (modes.followersModeDuration)
    {
        twitch.followerOnly =
            static_cast<int>(modes.followersModeDuration->count());
    }
    if (modes.slowModeDuration)
    {
        twitch.slowMode = static_cast<int>(modes.slowModeDuration->count());
    }
    return formatRoomModeUnclean(twitch);
}

void cleanRoomModeText(QString &text, bool hasModRights)
{
    if (text.length() > 2)
    {
        text = text.mid(0, text.size() - 2);
    }

    if (!text.isEmpty())
    {
        static QRegularExpression commaReplacement("^(.+?, .+?,) (.+)$");

        auto match = commaReplacement.match(text);
        if (match.hasMatch())
        {
            text = match.captured(1) + '\n' + match.captured(2);
        }
    }

    if (text.isEmpty() && hasModRights)
    {
        text = "none";
    }
}

auto formatTooltip(const TwitchChannel::StreamStatus &s, QString thumbnail,
                   bool limitSize = false)
{
    auto title = [&s]() -> QString {
        if (s.title.isEmpty())
        {
            return QStringLiteral("");
        }

        return s.title.toHtmlEscaped() + "<br><br>";
    }();

    auto tooltip = [&]() -> QString {
        if (getSettings()->thumbnailSizeStream.getValue() == 0)
        {
            return QStringLiteral("");
        }

        if (thumbnail.isEmpty())
        {
            return QStringLiteral("Couldn't fetch thumbnail<br>");
        }

        QString sizeStr;
        if (limitSize)
        {
            auto height =
                std::min(getSettings()->thumbnailSizeStream.getValue(), 4) * 80;
            sizeStr =
                QStringLiteral(" height=\"") % QString::number(height) % '"';
        }

        return u"<img " % sizeStr % u" src=\"data:image/jpg;base64, " %
               thumbnail % u"\"><br>";
    }();

    auto game = [&s]() -> QString {
        if (s.game.isEmpty())
        {
            return QStringLiteral("");
        }

        return s.game.toHtmlEscaped() + "<br>";
    }();

    auto extraStreamData = [&s]() -> QString {
        if (getApp()->getStreamerMode()->isEnabled() &&
            getSettings()->streamerModeHideViewerCountAndDuration)
        {
            return QStringLiteral(
                "<span style=\"color: #808892;\">&lt;Streamer "
                "Mode&gt;</span>");
        }

        return QString("%1 for %2 with %3 viewers")
            .arg(s.rerun ? "Vod-casting" : "Live")
            .arg(s.uptime)
            .arg(localizeNumbers(s.viewerCount));
    }();

    return QString("<p style=\"text-align: center;\">" +  //
                   title +                                //
                   tooltip +                              //
                   game +                                 //
                   extraStreamData +                      //
                   "</p>"                                 //
    );
}

auto formatOfflineTooltip(const TwitchChannel::StreamStatus &s)
{
    return QString("<p style=\"text-align: center;\">Offline<br>%1</p>")
        .arg(s.title.toHtmlEscaped());
}

auto formatTitle(const TwitchChannel::StreamStatus &s, Settings &settings,
                 const std::vector<HelixMinimalUser> &sharedChatParticipants)
{
    auto title = QString();

    // live
    if (s.rerun)
    {
        title += " (rerun)";
    }
    else if (s.streamType.isEmpty())
    {
        title += " (" + s.streamType + ")";
    }
    else
    {
        if (sharedChatParticipants.empty())
        {
            title += " (live)";
        }
        else
        {
            const auto mode = getSettings()->usernameDisplayMode.getEnum();
            QStringList names;
            for (const auto &p : sharedChatParticipants)
            {
                auto name = p.formatted(mode);
                names.push_back(std::move(name));
            }

            title += " (live with " + names.join(", ") + ")";
        }
    }

    // description
    if (settings.headerUptime)
    {
        title += " - " + s.uptime;
    }
    if (settings.headerViewerCount)
    {
        title += " - " + localizeNumbers(s.viewerCount);
    }
    if (settings.headerGame && !s.game.isEmpty())
    {
        title += " - " + s.game;
    }
    if (settings.headerStreamTitle && !s.title.isEmpty())
    {
        title += " - " + s.title.simplified();
    }

    return title;
}

TwitchChannel::StreamStatus toTwitchStreamStatus(
    const KickChannel::StreamData &data)
{
    return {
        .live = data.isLive,
        .viewerCount = static_cast<unsigned>(data.viewerCount),
        .title = data.title,
        .game = data.category,
        .uptime = data.uptime,
        .streamType = QStringLiteral("live"),
    };
}

auto distance(QPoint a, QPoint b)
{
    auto x = std::abs(a.x() - b.x());
    auto y = std::abs(a.y() - b.y());

    return std::sqrt(x * x + y * y);
}

}  // namespace

namespace chatterino {

SplitHeader::SplitHeader(Split *split)
    : BaseWidget(split)
    , split_(split)
    , tooltipWidget_(new TooltipWidget(this))
{
    this->initializeLayout();

    this->setMouseTracking(true);
    this->updateChannelText();
    this->handleChannelChanged();
    this->updateIcons();

    // The lifetime of these signals are tied to the lifetime of the Split.
    // Since the SplitHeader is owned by the Split, they will always be destroyed
    // at the same time.
    std::ignore = this->split_->focused.connect([this]() {
        this->themeChangedEvent();
    });
    std::ignore = this->split_->focusLost.connect([this]() {
        this->themeChangedEvent();
    });
    std::ignore = this->split_->channelChanged.connect([this]() {
        this->handleChannelChanged();
    });

    this->managedConnections_.managedConnect(
        getApp()->getAccounts()->twitch.currentUserChanged, [this] {
            this->updateIcons();
        });

    auto _ = [this](const auto &, const auto &) {
        this->updateChannelText();
    };
    getSettings()->headerViewerCount.connect(_, this->managedConnections_);
    getSettings()->headerStreamTitle.connect(_, this->managedConnections_);
    getSettings()->headerGame.connect(_, this->managedConnections_);
    getSettings()->headerUptime.connect(_, this->managedConnections_);

    auto *window = dynamic_cast<BaseWindow *>(this->window());
    if (window)
    {
        // Hack: In some cases Qt doesn't send the leaveEvent the "actual" last mouse receiver.
        // This can happen when quickly moving the mouse out of the window and right clicking.
        // To prevent the tooltip from getting stuck, we use the window's leaveEvent.
        this->managedConnections_.managedConnect(window->leaving, [this] {
            if (this->tooltipWidget_->isVisible())
            {
                this->tooltipWidget_->hide();
            }
        });
    }

    this->scaleChangedEvent(this->scale());
}

void SplitHeader::initializeLayout()
{
    assert(this->layout() == nullptr);

    this->moderationButton_ = new SvgButton(
        {
            .dark = ":/buttons/moderationDisabled-darkMode.svg",
            .light = ":/buttons/moderationDisabled-lightMode.svg",
        },
        this, {5, 5});

    this->chattersButton_ = new SvgButton(
        {
            .dark = ":/buttons/chatters-darkMode.svg",
            .light = ":/buttons/chatters-lightMode.svg",
        },
        this, {4, 4});

    this->pinButton_ = new SvgButton(
        {
            .dark = ":/buttons/pinnedMessage-chat.svg",
            .light = ":/buttons/pinnedMessage-chat.svg",
        },
        this, {4, 4});
    this->pinButton_->setToolTip(QStringLiteral("Toggle pinned message"));
    this->pinButton_->setColor(this->theme->isLightTheme()
                                   ? QColor(0x42, 0x42, 0x42)
                                   : QColor(0xc0, 0xc0, 0xc0));
    this->pinButton_->hide();

    this->addButton_ = new DrawnButton(DrawnButton::Symbol::Plus,
                                       {
                                           .padding = 3,
                                           .thickness = 1,
                                       },
                                       this);

    this->dropdownButton_ =
        new DrawnButton(DrawnButton::Symbol::Kebab, {}, this);

    /// XXX: this never gets disconnected
    QObject::connect(this->dropdownButton_, &Button::leftMousePress, this,
                     [this] {
                         this->dropdownButton_->setMenu(this->createMainMenu());
                     });

    auto *layout = makeLayout<QHBoxLayout>({
        // space
        makeWidget<BaseWidget>([](auto w) {
            w->setScaleIndependentSize(8, 4);
        }),
        // title
        this->titleLabel_ = makeWidget<Label>([](auto w) {
            w->setSizePolicy(QSizePolicy::MinimumExpanding,
                             QSizePolicy::Preferred);
            w->setCentered(true);
            w->setPadding(QMargins{});
        }),
        // space
        makeWidget<BaseWidget>([](auto w) {
            w->setScaleIndependentSize(8, 4);
        }),
        // Teams: title, avatar and "Chat" tab are painted, this keeps space
        this->teamsSpacer_ = makeWidget<QWidget>([](auto w) {
            w->setSizePolicy(QSizePolicy::MinimumExpanding,
                             QSizePolicy::Preferred);
            w->setAttribute(Qt::WA_TransparentForMouseEvents);
            w->hide();
        }),
        // mode
        this->modeButton_ = makeWidget<LabelButton>([&](auto w) {
            w->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Minimum);
            w->hide();
            w->setMenu(this->createChatModeMenu());
        }),
        // pin indicator
        this->pinButton_,
        // moderator
        this->moderationButton_,
        // chatter list
        this->chattersButton_,
        // dropdown
        this->dropdownButton_,
        // add split
        this->addButton_,
    });

    QObject::connect(
        this->moderationButton_, &Button::clicked, this,
        [this](Qt::MouseButton button) mutable {
            switch (button)
            {
                case Qt::LeftButton:
                    if (getSettings()->moderationActions.empty())
                    {
                        getApp()->getWindows()->showSettingsDialog(
                            this, SettingsDialogPreference::ModerationActions);
                        this->split_->setModerationMode(true);
                    }
                    else
                    {
                        auto moderationMode = this->split_->getModerationMode();

                        this->split_->setModerationMode(!moderationMode);
                        // w->setDim(moderationMode ? DimButton::Dim::Some
                        //                          : DimButton::Dim::None);
                    }
                    break;

                case Qt::RightButton:
                case Qt::MiddleButton:
                    getApp()->getWindows()->showSettingsDialog(
                        this, SettingsDialogPreference::ModerationActions);
                    break;

                default:
                    break;
            }
        });

    QObject::connect(this->chattersButton_, &Button::leftClicked, this,
                     [this]() {
                         this->split_->openChatterList();
                     });

    QObject::connect(this->pinButton_, &Button::leftClicked, this, [this]() {
        this->split_->togglePinnedBanner();
    });

    QObject::connect(this->addButton_, &Button::leftClicked, this, [this]() {
        this->split_->addSibling();
    });

    getSettings()->customURIScheme.connect(
        [this] {
            if (auto *const drop = this->dropdownButton_)
            {
                drop->setMenu(this->createMainMenu());
            }
        },
        this->managedConnections_);

    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    this->setLayout(layout);

    this->setAddButtonVisible(false);
    this->updateTeamsMode();
}

QString SplitHeader::teamsTitle() const
{
    if (auto *container =
            dynamic_cast<SplitContainer *>(this->split_->parentWidget()))
    {
        if (auto *tab = container->getTab(); tab != nullptr &&
                                             tab->hasCustomTitle() &&
                                             container->getSplits().size() == 1)
        {
            return tab->getCustomTitle();
        }
    }
    auto title = this->titleLabel_->getText();
    return title;
}

void SplitHeader::renameChat()
{
    auto *container =
        dynamic_cast<SplitContainer *>(this->split_->parentWidget());
    if (container == nullptr)
    {
        return;
    }
    TeamsSidebar::renameTab(this, container->getTab());
    this->update();
}

SplitHeader::TeamsHit SplitHeader::teamsHitAt(QPointF pos) const
{
    for (const auto &[rect, hit] : this->teamsHits_)
    {
        if (rect.contains(pos))
        {
            return hit;
        }
    }
    return TeamsHit::None;
}

void SplitHeader::teamsActivate(TeamsHit hit, QPoint pos)
{
    auto popupAt = [this](std::unique_ptr<QMenu> menu, QPointF at) {
        auto *m = menu.release();
        m->setAttribute(Qt::WA_DeleteOnClose);
        m->popup(this->mapToGlobal(at.toPoint()));
    };
    auto bottomLeftOf = [this](TeamsHit h) -> QPointF {
        for (const auto &[rect, hit] : this->teamsHits_)
        {
            if (hit == h)
            {
                return rect.bottomLeft() + QPointF(0, 2);
            }
        }
        return {};
    };
    (void)pos;

    switch (hit)
    {
        case TeamsHit::Rename:
            this->renameChat();
            break;
        case TeamsHit::Chip:
            if (this->modeButton_->isEnabled())
            {
                popupAt(this->createChatModeMenu(),
                        bottomLeftOf(TeamsHit::Chip));
            }
            break;
        case TeamsHit::AddTab:
            this->split_->addSibling();
            break;
        case TeamsHit::MeetNow:
            this->split_->openBrowserPlayer();
            break;
        case TeamsHit::MeetMenu:
        case TeamsHit::More:
            popupAt(this->createMainMenu(), bottomLeftOf(hit));
            break;
        case TeamsHit::People:
            this->split_->openChatterList();
            break;
        case TeamsHit::Search:
            this->split_->showSearch(true);
            break;
        case TeamsHit::SplitView:
            this->split_->popup();
            break;
        case TeamsHit::ChatTab:
        case TeamsHit::Copilot:
        case TeamsHit::Title:
        case TeamsHit::None:
            break;
    }
}

void SplitHeader::paintTeams(QPainter &painter)
{
    using namespace teams;
    const auto &t = this->theme->teams;
    const auto s = this->scale();
    const qreal h = this->height();
    const qreal mid = h / 2.0;
    const QColor iconColor = t.sidebarText;

    painter.setRenderHint(QPainter::Antialiasing);
    painter.setRenderHint(QPainter::TextAntialiasing);
    painter.fillRect(this->rect(), t.headerBackground);
    painter.fillRect(QRectF(0, h - 1, this->width(), 1), t.divider);
    if (this->mapTo(this->window(), QPoint(0, 0)).y() < 80 * s)
    {
        // directly below the titlebar
        painter.fillRect(QRectF(0, 0, this->width(), 1), t.titlebarBorder);
    }

    this->teamsHits_.clear();
    auto hoverBg = [&](const QRectF &r, TeamsHit hit) {
        this->teamsHits_.emplace_back(r, hit);
        if (this->teamsHover_ == hit)
        {
            painter.setPen(Qt::NoPen);
            painter.setBrush(t.sidebarBackground);
            painter.drawRoundedRect(r, 4 * s, 4 * s);
        }
    };
    auto iconButton = [&](qreal cx, char16_t glyph, TeamsHit hit,
                          qreal glyphSize = 20) {
        QRectF r(cx - 16 * s, mid - 16 * s, 32 * s, 32 * s);
        hoverBg(r, hit);
        paintIcon(painter, r, glyph,
                  this->teamsHover_ == hit ? t.composerAccent : iconColor,
                  glyphSize * s);
        return r;
    };

    // ---------- measurements ----------
    const QString title = this->teamsTitle();

    const qreal avatarSize = 30 * s;
    QRectF avatarRect(20 * s, mid - avatarSize / 2, avatarSize, avatarSize);

    auto titleFont = uiFont(18 * s, 700);
    QFontMetricsF titleMetrics(titleFont);
    const qreal titleX = avatarRect.right() + 12 * s;

    // chip text: live state, room modes go into its tooltip/menu
    bool live = false;
    QString count;
    if (auto *tc =
            dynamic_cast<TwitchChannel *>(this->split_->getChannel().get()))
    {
        live = tc->isLive();
        int n = tc->chatterCount();
        if (n <= 0 && live)
        {
            n = int(tc->accessStreamStatus()->viewerCount);
        }
        if (n <= 0)
        {
            n = int(tc->accessChatters()->size());
        }
        if (n > 0)
        {
            count = n >= 10000 ? QString::number(n / 1000) + "k"
                               : QString::number(n);
        }
    }
    const QString chipText =
        live ? QStringLiteral("Live") : QStringLiteral("Twitch");
    auto chipFont = uiFont(13 * s);
    QFontMetricsF chipMetrics(chipFont);
    const qreal chipW = 28 * s + chipMetrics.horizontalAdvance(chipText);

    auto tabFont = uiFont(14 * s, 600);
    QFontMetricsF tabMetrics(tabFont);
    const QString chat = QStringLiteral("Chat");
    const qreal tabW = tabMetrics.horizontalAdvance(chat);

    auto countFont = uiFont(13 * s, 600);
    const qreal countW =
        count.isEmpty() ? 0 : QFontMetricsF(countFont).horizontalAdvance(count);
    auto meetFont = uiFont(14 * s, 600);
    const QString meet = QStringLiteral("Meet now");
    const qreal meetTextW = QFontMetricsF(meetFont).horizontalAdvance(meet);

    const qreal right = this->teamsSpacer_->geometry().right();

    // Narrow splits drop items in stages so nothing overlaps:
    // 1: "Meet now" text, 2: Copilot + pop out, 3: chip, 4: meet + people,
    // 5: add-split button, 6: "Chat" tab, 7: rename pencil, 8: search
    // (both stay reachable through the split menu and Ctrl+F)
    auto rightWidth = [&](int stage) {
        qreal w = 40 * s + (stage >= 8 ? 0 : stage >= 2 ? 36 : 108) * s;
        if (stage < 4)
        {
            w += 26 * s + 10 * s + 36 * s + (stage >= 3 ? 0 : countW);
            w += 34 * s + (stage >= 1 ? 32 * s : meetTextW + 40 * s);
        }
        return w + 4 * s;
    };
    // the decorative items go before the name is shortened; the viewer
    // count goes with the chip (stage 3)
    const qreal fullTitleW =
        std::min<qreal>(titleMetrics.horizontalAdvance(title) + 2, 260 * s);
    auto titleNeed = [&](int stage) {
        return stage >= 5 ? std::min<qreal>(60 * s, fullTitleW) : fullTitleW;
    };
    auto leftNeed = [&](int stage) {
        // gap after the title, then the chip (if shown) and the pencil
        qreal w = titleX + titleNeed(stage) + 16 * s +
                  (stage >= 3 ? 0 : chipW + 4 * s) + (stage >= 7 ? 0 : 42 * s);
        if (stage < 6)
        {
            w += tabW + 16 * s;
        }
        if (stage < 5)
        {
            w += 28 * s;
        }
        return w;
    };
    int stage = 0;
    while (stage < 8 && right - rightWidth(stage) < leftNeed(stage))
    {
        stage++;
    }
    const bool showMeetText = stage < 1;
    const bool showExtraIcons = stage < 2;
    const bool showChip = stage < 3;
    const bool showMeet = stage < 4;
    const bool showAddTab = stage < 5;
    const bool showChatTab = stage < 6;
    const bool showRename = stage < 7;
    const bool showSearch = stage < 8;

    // ---------- right side (laid out right to left) ----------
    qreal x = right - 8 * s;

    x -= 16 * s;
    iconButton(x, icon::More, TeamsHit::More);
    if (showExtraIcons)
    {
        x -= 36 * s;
        iconButton(x, icon::PanelRight, TeamsHit::SplitView, 18);
    }
    if (showSearch)
    {
        x -= 36 * s;
        iconButton(x, icon::Search, TeamsHit::Search, 18);
    }
    if (showExtraIcons)
    {
        x -= 36 * s;
        iconButton(x, icon::Chat, TeamsHit::Copilot, 18);
    }
    x -= 16 * s;

    if (showMeet)
    {
        x -= 10 * s;
        painter.fillRect(QRectF(x, mid - 10 * s, 1, 20 * s), t.divider);

        // participants
        {
            const qreal shownCountW = showChip ? countW : 0;
            const qreal w = 28 * s + shownCountW + 8 * s;
            QRectF r(x - 10 * s - w, mid - 16 * s, w, 32 * s);
            hoverBg(r, TeamsHit::People);
            paintIcon(painter,
                      QRectF(r.left() + 4 * s, r.top(), 22 * s, r.height()),
                      icon::People, iconColor, 18 * s);
            painter.setFont(countFont);
            painter.setPen(iconColor);
            if (showChip)
            {
                painter.drawText(
                    QRectF(r.left() + 27 * s, r.top(), countW + 2, r.height()),
                    Qt::AlignVCenter | Qt::AlignLeft, count);
            }
            x = r.left();
        }

        // Meet now + chevron
        {
            QRectF chevron(x - 8 * s - 24 * s, mid - 16 * s, 24 * s, 32 * s);
            hoverBg(chevron, TeamsHit::MeetMenu);
            paintIcon(painter, chevron, icon::ChevronDown, iconColor, 12 * s);

            const qreal w = showMeetText ? meetTextW + 40 * s : 32 * s;
            QRectF r(chevron.left() - 2 * s - w, mid - 16 * s, w, 32 * s);
            hoverBg(r, TeamsHit::MeetNow);
            paintIcon(painter,
                      QRectF(r.left() + 4 * s, r.top(), 24 * s, r.height()),
                      icon::Video, iconColor, 18 * s);
            if (showMeetText)
            {
                painter.setFont(meetFont);
                painter.setPen(iconColor);
                painter.drawText(QRectF(r.left() + 32 * s, r.top(),
                                        meetTextW + 2, r.height()),
                                 Qt::AlignVCenter | Qt::AlignLeft, meet);
            }
            x = r.left();
        }
    }
    const qreal rightLimit = x - 4 * s;

    // ---------- left side ----------
    paintAvatar(painter, avatarRect, title);

    // space the fixed items need after the title
    const qreal after = leftNeed(stage) - titleX - titleNeed(stage);
    const QString elided = titleMetrics.elidedText(
        title, Qt::ElideRight,
        std::max<qreal>(40 * s, rightLimit - titleX - after));
    const qreal titleW = titleMetrics.horizontalAdvance(elided);
    painter.setFont(titleFont);
    painter.setPen(this->theme->splits.header.text);
    QRectF titleRect(titleX, 0, titleW + 2, h);
    painter.drawText(titleRect, Qt::AlignVCenter | Qt::AlignLeft, elided);
    this->teamsHits_.emplace_back(titleRect, TeamsHit::Title);

    qreal cx = titleRect.right() + 16 * s;

    // chip
    if (showChip)
    {
        QRectF chip(cx, mid - 12 * s, chipW, 24 * s);
        this->teamsHits_.emplace_back(chip, TeamsHit::Chip);
        painter.setPen(Qt::NoPen);
        painter.setBrush(this->teamsHover_ == TeamsHit::Chip
                             ? t.divider
                             : QColor(0xeb, 0xeb, 0xeb));
        painter.drawRoundedRect(chip, 4 * s, 4 * s);
        if (live)
        {
            painter.setBrush(QColor(0xc4, 0x31, 0x4b));
            painter.drawEllipse(
                QPointF(chip.left() + 12 * s, chip.center().y()), 4 * s, 4 * s);
        }
        else
        {
            paintIcon(
                painter,
                QRectF(chip.left() + 3 * s, chip.top(), 20 * s, chip.height()),
                icon::People, iconColor, 13 * s);
        }
        painter.setFont(chipFont);
        painter.setPen(iconColor);
        painter.drawText(chip.adjusted(23 * s, 0, 0, 0),
                         Qt::AlignVCenter | Qt::AlignLeft, chipText);
        cx = chip.right() + 4 * s;
    }

    // rename pencil
    if (showRename)
    {
        QRectF r(cx, mid - 14 * s, 28 * s, 28 * s);
        hoverBg(r, TeamsHit::Rename);
        paintIcon(painter, r, icon::Edit,
                  this->teamsHover_ == TeamsHit::Rename ? t.composerAccent
                                                        : iconColor,
                  16 * s);
        cx = r.right() + 14 * s;
    }

    // "Chat" tab
    if (showChatTab)
    {
        painter.setFont(tabFont);
        painter.setPen(t.sidebarText);
        QRectF r(cx, 0, tabW + 2, h);
        painter.drawText(r, Qt::AlignVCenter | Qt::AlignLeft, chat);
        this->teamsHits_.emplace_back(r, TeamsHit::ChatTab);
        painter.setPen(Qt::NoPen);
        painter.setBrush(t.composerAccent);
        const qreal lh = 3 * s;
        painter.drawRoundedRect(QRectF(cx, h - lh - 1, tabW, lh), lh / 2,
                                lh / 2);
        cx = r.right() + 16 * s;
    }

    // add tab (plus in a rounded square)
    if (showAddTab)
    {
        QRectF r(cx, mid - 14 * s, 28 * s, 28 * s);
        hoverBg(r, TeamsHit::AddTab);
        QRectF box(r.center().x() - 8 * s, r.center().y() - 8 * s, 16 * s,
                   16 * s);
        painter.setPen(QPen(iconColor, 1.1 * s));
        painter.setBrush(Qt::NoBrush);
        painter.drawRoundedRect(box, 3 * s, 3 * s);
        paintIcon(painter, box, icon::Add, iconColor, 10 * s);
    }

    // tooltips for the painted controls
    // a hovered control may have collapsed away
    if (this->teamsHover_ != TeamsHit::None &&
        std::none_of(this->teamsHits_.begin(), this->teamsHits_.end(),
                     [this](const auto &h) {
                         return h.second == this->teamsHover_;
                     }))
    {
        this->teamsHover_ = TeamsHit::None;
        this->setCursor(Qt::ArrowCursor);
    }
    QString tip;
    switch (this->teamsHover_)
    {
        case TeamsHit::Rename:
            tip = QStringLiteral("Rename chat");
            break;
        case TeamsHit::Chip:
            tip = this->teamsRoomModes_.isEmpty()
                      ? QStringLiteral("Room modes")
                      : QStringLiteral("Room modes: ") + this->teamsRoomModes_;
            break;
        case TeamsHit::AddTab:
            tip = QStringLiteral("Add split");
            break;
        case TeamsHit::MeetNow:
            tip = QStringLiteral("Open stream in browser player");
            break;
        case TeamsHit::People:
            tip = QStringLiteral("Chatters");
            break;
        case TeamsHit::Search:
            tip = QStringLiteral("Search messages");
            break;
        case TeamsHit::SplitView:
            tip = QStringLiteral("Pop out");
            break;
        case TeamsHit::More:
        case TeamsHit::MeetMenu:
            tip = QStringLiteral("More options");
            break;
        default:
            break;
    }
    if (this->toolTip() != tip)
    {
        this->setToolTip(tip);
    }
}

void SplitHeader::updateTeamsMode()
{
    const bool teams = this->theme->teams.enabled;
    this->titleLabel_->setVisible(!teams);
    this->teamsSpacer_->setVisible(teams);
    this->setMouseTracking(teams);
    if (teams)
    {
        this->modeButton_->hide();
        this->chattersButton_->hide();
        this->dropdownButton_->hide();
        this->addButton_->hide();
    }
    else
    {
        this->dropdownButton_->show();
        if (this->teamsModeActive_)
        {
            // back from Teams: let the classic logic decide again
            this->addButton_->setVisible(this->addButtonWanted_);
            this->updateRoomModes();
            this->updateIcons();
        }
    }
    this->teamsModeActive_ = teams;

    const auto scale = this->scale();
    this->setFixedHeight(int((teams ? 60 : BUTTON_WIDTH) * scale));
}

std::unique_ptr<QMenu> SplitHeader::createMainMenu()
{
    // top level menu
    const auto &h = getApp()->getHotkeys();
    auto menu = std::make_unique<QMenu>();
    menu->addAction(
        "Change channel",
        h->getDisplaySequence(HotkeyCategory::Split, "changeChannel"),
        this->split_, &Split::changeChannel);
    menu->addAction("Close",
                    h->getDisplaySequence(HotkeyCategory::Split, "delete"),
                    this->split_, &Split::deleteFromContainer);
    menu->addSeparator();
    menu->addAction(
        "Popup",
        h->getDisplaySequence(HotkeyCategory::Window, "popup", {{"split"}}),
        this->split_, &Split::popup);
    menu->addAction(
        "Popup overlay",
        h->getDisplaySequence(HotkeyCategory::Split, "popupOverlay"),
        this->split_, &Split::showOverlayWindow);
    menu->addAction(u"Search…"_s,
                    h->getDisplaySequence(HotkeyCategory::Split, "showSearch"),
                    this->split_, [this] {
                        this->split_->showSearch(true);
                    });
    menu->addAction(u"Set filters…"_s,
                    h->getDisplaySequence(HotkeyCategory::Split, "pickFilters"),
                    this->split_, &Split::setFiltersDialog);
    menu->addSeparator();

    auto selected = this->split_->getSelectedChannel();
    auto *twitchChannel = dynamic_cast<TwitchChannel *>(selected.get());
    auto *kickChannel = dynamic_cast<KickChannel *>(selected.get());

    if (twitchChannel || kickChannel)
    {
        menu->addAction(
            OPEN_IN_BROWSER,
            h->getDisplaySequence(HotkeyCategory::Split, "openInBrowser"),
            this->split_, &Split::openInBrowser);
        if (twitchChannel)
        {
            menu->addAction(OPEN_PLAYER_IN_BROWSER,
                            h->getDisplaySequence(HotkeyCategory::Split,
                                                  "openPlayerInBrowser"),
                            this->split_, &Split::openBrowserPlayer);
        }
        menu->addAction(
            OPEN_IN_STREAMLINK,
            h->getDisplaySequence(HotkeyCategory::Split, "openInStreamlink"),
            this->split_, &Split::openInStreamlink);

        if (!getSettings()->customURIScheme.getValue().isEmpty())
        {
            menu->addAction("Open in custom player",
                            h->getDisplaySequence(HotkeyCategory::Split,
                                                  "openInCustomPlayer"),
                            this->split_, &Split::openWithCustomScheme);
        }

        if (this->split_->getChannel()->hasModRights())
        {
            menu->addAction(
                OPEN_MOD_VIEW_IN_BROWSER,
                h->getDisplaySequence(HotkeyCategory::Split, "openModView"),
                this->split_, &Split::openModViewInBrowser);
        }

        if (twitchChannel)
        {
            menu->addAction(
                    "Create a clip",
                    h->getDisplaySequence(HotkeyCategory::Split, "createClip"),
                    this->split_,
                    [twitchChannel] {
                        twitchChannel->createClip({}, {});
                    })
                ->setVisible(twitchChannel->isLive());
        }

        if (this->split_->getIndirectChannel().getType() ==
            Channel::Type::TwitchWatching)
        {
            menu->addAction("Reset /watching", this->split_, [] {
                if (!getApp()
                         ->getTwitch()
                         ->getWatchingChannel()
                         .get()
                         ->isEmpty())
                {
                    getApp()->getTwitch()->setWatchingChannel(
                        Channel::getEmpty());
                }
            });
        }

        menu->addSeparator();
    }

    if (this->split_->getSelectedChannel()->getType() ==
        Channel::Type::TwitchWhispers)
    {
        menu->addAction(
            OPEN_WHISPERS_IN_BROWSER,
            h->getDisplaySequence(HotkeyCategory::Split, "openInBrowser"),
            this->split_, &Split::openWhispersInBrowser);
        menu->addSeparator();
    }

    // reload / reconnect
    if (this->split_->getChannel()->canReconnect())
    {
        menu->addAction(
            "Reconnect",
            h->getDisplaySequence(HotkeyCategory::Split, "reconnect"), this,
            &SplitHeader::reconnect);
    }

    if (twitchChannel || kickChannel)
    {
        auto bothSeq = h->getDisplaySequence(
            HotkeyCategory::Split, "reloadEmotes", {std::vector<QString>()});
        auto channelSeq = h->getDisplaySequence(HotkeyCategory::Split,
                                                "reloadEmotes", {{"channel"}});
        auto subSeq = h->getDisplaySequence(HotkeyCategory::Split,
                                            "reloadEmotes", {{"subscriber"}});
        menu->addAction("Reload channel emotes",
                        channelSeq.isEmpty() ? bothSeq : channelSeq, this,
                        &SplitHeader::reloadChannelEmotes);
        if (twitchChannel)
        {
            menu->addAction("Reload subscriber emotes",
                            subSeq.isEmpty() ? bothSeq : subSeq, this,
                            &SplitHeader::reloadSubscriberEmotes);
        }
    }

    menu->addSeparator();

    {
        // "How to..." sub menu
        auto *subMenu = new QMenu("How to...", this);
        subMenu->addAction("move split", this->split_, &Split::explainMoving);
        subMenu->addAction("add/split", this->split_, &Split::explainSplitting);
        menu->addMenu(subMenu);
    }

    menu->addSeparator();

    // sub menu
    auto *moreMenu = new QMenu("More", this);

    auto modModeSeq = h->getDisplaySequence(HotkeyCategory::Split,
                                            "setModerationMode", {{"toggle"}});
    if (modModeSeq.isEmpty())
    {
        modModeSeq =
            h->getDisplaySequence(HotkeyCategory::Split, "setModerationMode",
                                  {std::vector<QString>()});
        // this makes a full std::optional<> with an empty vector inside
    }
    moreMenu->addAction(
        "Toggle moderation mode", modModeSeq, this->split_, [this]() {
            this->split_->setModerationMode(!this->split_->getModerationMode());
        });

    if (this->split_->getChannel()->getType() == Channel::Type::TwitchMentions)
    {
        auto *action = new QAction(this);
        action->setText("Enable /mention tab highlights");
        action->setCheckable(true);

        QObject::connect(moreMenu, &QMenu::aboutToShow, this, [action]() {
            action->setChecked(getSettings()->highlightMentions);
        });
        QObject::connect(action, &QAction::triggered, this, []() {
            getSettings()->highlightMentions =
                !getSettings()->highlightMentions;
        });

        moreMenu->addAction(action);
    }

    if (twitchChannel)
    {
        if (twitchChannel->hasModRights())
        {
            moreMenu->addAction(
                "Show chatter list",
                h->getDisplaySequence(HotkeyCategory::Split, "openViewerList"),
                this->split_, &Split::openChatterList);
        }

        moreMenu->addAction("Subscribe",
                            h->getDisplaySequence(HotkeyCategory::Split,
                                                  "openSubscriptionPage"),
                            this->split_, &Split::openSubPage);

        {
            auto *action = new QAction(this);
            action->setText("Notify when live");
            action->setCheckable(true);

            auto notifySeq = h->getDisplaySequence(
                HotkeyCategory::Split, "setChannelNotification", {{"toggle"}});
            if (notifySeq.isEmpty())
            {
                notifySeq = h->getDisplaySequence(HotkeyCategory::Split,
                                                  "setChannelNotification",
                                                  {std::vector<QString>()});
                // this makes a full std::optional<> with an empty vector inside
            }
            action->setShortcut(notifySeq);

            QObject::connect(
                moreMenu, &QMenu::aboutToShow, this, [action, this]() {
                    action->setChecked(
                        getApp()->getNotifications()->isChannelNotified(
                            this->split_->getSelectedChannel()->getName(),
                            Platform::Twitch));
                });
            QObject::connect(action, &QAction::triggered, this, [this]() {
                getApp()->getNotifications()->updateChannelNotification(
                    this->split_->getSelectedChannel()->getName(),
                    Platform::Twitch);
            });

            moreMenu->addAction(action);
        }

        {
            auto *action = new QAction(this);
            action->setText("Mute highlight sounds");
            action->setCheckable(true);

            auto notifySeq = h->getDisplaySequence(
                HotkeyCategory::Split, "setHighlightSounds", {{"toggle"}});
            if (notifySeq.isEmpty())
            {
                notifySeq = h->getDisplaySequence(HotkeyCategory::Split,
                                                  "setHighlightSounds",
                                                  {std::vector<QString>()});
            }
            action->setShortcut(notifySeq);

            QObject::connect(
                moreMenu, &QMenu::aboutToShow, this, [action, this]() {
                    action->setChecked(getSettings()->isMutedChannel(
                        this->split_->getSelectedChannel()->getName()));
                });
            QObject::connect(action, &QAction::triggered, this, [this]() {
                getSettings()->toggleMutedChannel(
                    this->split_->getSelectedChannel()->getName());
            });

            moreMenu->addAction(action);
        }
    }

    moreMenu->addSeparator();
    moreMenu->addAction(
        "Clear messages",
        h->getDisplaySequence(HotkeyCategory::Split, "clearMessages"),
        this->split_, &Split::clear);
    //    moreMenu->addSeparator();
    //    moreMenu->addAction("Show changelog", this,
    //    SLOT(moreMenuShowChangelog()));
    menu->addMenu(moreMenu);

    return menu;
}

std::unique_ptr<QMenu> SplitHeader::createChatModeMenu()
{
    auto menu = std::make_unique<QMenu>();

    this->modeActionSetSub = new QAction("Subscriber only", this);
    this->modeActionSetEmote = new QAction("Emote only", this);
    this->modeActionSetSlow = new QAction("Slow", this);
    this->modeActionSetR9k = new QAction("Unique chat (R9K)", this);
    this->modeActionSetFollowers = new QAction("Followers only", this);

    this->modeActionSetFollowers->setCheckable(true);
    this->modeActionSetSub->setCheckable(true);
    this->modeActionSetEmote->setCheckable(true);
    this->modeActionSetSlow->setCheckable(true);
    this->modeActionSetR9k->setCheckable(true);

    menu->addAction(this->modeActionSetEmote);
    menu->addAction(this->modeActionSetSub);
    menu->addAction(this->modeActionSetSlow);
    menu->addAction(this->modeActionSetR9k);
    menu->addAction(this->modeActionSetFollowers);

    auto execCommand = [this](const QString &command) {
        auto text = getApp()->getCommands()->execCommand(
            command, this->split_->getSelectedChannel(), false);
        this->split_->getSelectedChannel()->sendMessage(text);
    };
    auto toggle = [execCommand](const QString &command,
                                QAction *action) mutable {
        execCommand(command + (action->isChecked() ? "" : "off"));
        action->setChecked(!action->isChecked());
    };

    QObject::connect(this->modeActionSetSub, &QAction::triggered, this,
                     [this, toggle]() mutable {
                         toggle("/subscribers", this->modeActionSetSub);
                     });

    QObject::connect(this->modeActionSetEmote, &QAction::triggered, this,
                     [this, toggle]() mutable {
                         toggle("/emoteonly", this->modeActionSetEmote);
                     });

    QObject::connect(this->modeActionSetSlow, &QAction::triggered, this,
                     [this, execCommand]() {
                         if (!this->modeActionSetSlow->isChecked())
                         {
                             execCommand("/slowoff");
                             this->modeActionSetSlow->setChecked(false);
                             return;
                         };
                         auto ok = bool();
                         auto seconds = QInputDialog::getInt(
                             this, "", "Seconds:", 10, 0, 500, 1, &ok,
                             Qt::FramelessWindowHint);
                         if (ok)
                         {
                             execCommand(QString("/slow %1").arg(seconds));
                         }
                         else
                         {
                             this->modeActionSetSlow->setChecked(false);
                         }
                     });

    QObject::connect(this->modeActionSetFollowers, &QAction::triggered, this,
                     [this, execCommand]() {
                         if (!this->modeActionSetFollowers->isChecked())
                         {
                             execCommand("/followersoff");
                             this->modeActionSetFollowers->setChecked(false);
                             return;
                         };
                         auto ok = bool();
                         auto time = QInputDialog::getText(
                             this, "", "Time:", QLineEdit::Normal, "15m", &ok,
                             Qt::FramelessWindowHint,
                             Qt::ImhLowercaseOnly | Qt::ImhPreferNumbers);
                         if (ok)
                         {
                             execCommand(QString("/followers %1").arg(time));
                         }
                         else
                         {
                             this->modeActionSetFollowers->setChecked(false);
                         }
                     });

    QObject::connect(this->modeActionSetR9k, &QAction::triggered, this,
                     [this, toggle]() mutable {
                         toggle("/r9kbeta", this->modeActionSetR9k);
                     });

    return menu;
}

void SplitHeader::updateRoomModes()
{
    assert(this->modeButton_ != nullptr);
    auto chan = this->split_->getSelectedChannel();

    // Update the mode button
    if (auto *twitchChannel = dynamic_cast<TwitchChannel *>(chan.get()))
    {
        this->modeButton_->setEnabled(twitchChannel->hasModRights());

        QString text;
        {
            auto roomModes = twitchChannel->accessRoomModes();
            text = formatRoomModeUnclean(*roomModes);

            // Set menu action
            this->modeActionSetR9k->setChecked(roomModes->r9k);
            this->modeActionSetSlow->setChecked(roomModes->slowMode > 0);
            this->modeActionSetEmote->setChecked(roomModes->emoteOnly);
            this->modeActionSetSub->setChecked(roomModes->submode);
            this->modeActionSetFollowers->setChecked(roomModes->followerOnly !=
                                                     -1);
        }
        cleanRoomModeText(text, twitchChannel->hasModRights());
        if (this->theme->teams.enabled)
        {
            text.replace(QChar('\n'), QChar(' '));
        }

        // set the label text

        this->teamsRoomModes_ = text;
        if (!text.isEmpty())
        {
            this->modeButton_->setText(text);
            this->modeButton_->setVisible(!this->theme->teams.enabled);
        }
        else
        {
            this->modeButton_->hide();
        }

        // Update the mode button menu actions
    }
    else if (auto *kc = dynamic_cast<KickChannel *>(chan.get()))
    {
        this->modeButton_->setEnabled(false);

        QString text = formatRoomModeUnclean(kc->roomModes());
        cleanRoomModeText(text, false);

        this->teamsRoomModes_ = text;
        if (!text.isEmpty())
        {
            this->modeButton_->setText(text);
            this->modeButton_->setVisible(!this->theme->teams.enabled);
        }
        else
        {
            this->modeButton_->hide();
        }
    }
    else
    {
        this->teamsRoomModes_.clear();
        this->modeButton_->hide();
    }
}

void SplitHeader::resetThumbnail()
{
    this->lastThumbnail_.invalidate();
    this->thumbnail_.clear();
}

void SplitHeader::handleChannelChanged()
{
    this->resetThumbnail();

    this->updateChannelText();

    this->channelConnections_.clear();
    auto channel = this->split_->getChannel();
    if (auto *multiChannel = dynamic_cast<MultiChannel *>(channel.get()))
    {
        this->channelConnections_.managedConnect(
            multiChannel->activeChannelChanged, [this] {
                this->handleChannelChanged();
                this->updateRoomModes();
            });
        if (const auto *active = multiChannel->activeChannel())
        {
            channel = active->channel;
        }
    }
    else if (auto *kickChannel = dynamic_cast<KickChannel *>(channel.get()))
    {
        this->channelConnections_.managedConnect(kickChannel->streamDataChanged,
                                                 [this]() {
                                                     this->updateChannelText();
                                                 });
    }

    if (auto *twitchChannel = dynamic_cast<TwitchChannel *>(channel.get()))
    {
        this->channelConnections_.managedConnect(
            twitchChannel->streamStatusChanged, [this]() {
                this->updateChannelText();
            });

        this->channelConnections_.managedConnect(
            twitchChannel->pinnedMessageChanged, [this]() {
                this->updatePinButton();
            });

        this->channelConnections_.managedConnect(
            this->split_->getPinnedBanner()->visibilityChanged, [this]() {
                this->updatePinButton();
            });

        this->updatePinButton();
    }
    else
    {
        this->updatePinButton();
    }
}

void SplitHeader::scaleChangedEvent(float scale)
{
    int w = int(BUTTON_WIDTH * scale);
    int addSplitWidth = int(ADD_SPLIT_BUTTON_WIDTH * scale);

    this->setFixedHeight(w);
    this->updateTeamsMode();
    this->dropdownButton_->setFixedWidth(w);
    this->moderationButton_->setFixedWidth(w);
    this->chattersButton_->setFixedWidth(w);
    this->pinButton_->setFixedWidth(w);

    this->addButton_->setFixedWidth(addSplitWidth);
}

void SplitHeader::setAddButtonVisible(bool value)
{
    this->addButtonWanted_ = value;
    this->addButton_->setVisible(value && !this->theme->teams.enabled);
}

void SplitHeader::updatePinButton()
{
    auto channel = this->split_->getSelectedChannel();
    auto *twitchChannel = dynamic_cast<TwitchChannel *>(channel.get());
    const bool hasPinnedMessage = twitchChannel != nullptr &&
                                  twitchChannel->getPinnedMessage() != nullptr;

    this->pinButton_->setVisible(hasPinnedMessage);
    if (hasPinnedMessage && this->split_->getPinnedBanner()->isVisible())
    {
        this->pinButton_->setColor(this->theme->accent);
    }
    else
    {
        this->pinButton_->setColor(this->theme->isLightTheme()
                                       ? QColor(0x42, 0x42, 0x42)
                                       : QColor(0xc0, 0xc0, 0xc0));
    }
}

void SplitHeader::updateChannelText()
{
    auto indirectChannel = this->split_->getIndirectChannel();
    this->isLive_ = false;
    this->tooltipText_ = QString();

    auto selectedChannel = this->split_->getSelectedChannel();

    auto title = selectedChannel->getLocalizedName();

    if (indirectChannel.getType() == Channel::Type::TwitchWatching)
    {
        title = "watching: " + (title.isEmpty() ? "none" : title);
    }

    if (auto *twitchChannel =
            dynamic_cast<TwitchChannel *>(selectedChannel.get()))
    {
        const auto streamStatus = twitchChannel->accessStreamStatus();

        if (streamStatus->live)
        {
            this->isLive_ = true;
            // XXX: This URL format can be figured out from the Helix Get Streams API which we parse in TwitchChannel::parseLiveStatus
            QString url = "https://static-cdn.jtvnw.net/"
                          "previews-ttv/live_user_" +
                          selectedChannel->getName().toLower();
            switch (getSettings()->thumbnailSizeStream.getValue())
            {
                case 1:
                    url.append("-80x45.jpg");
                    break;
                case 2:
                    url.append("-160x90.jpg");
                    break;
                case 3:
                    url.append("-360x203.jpg");
                    break;
                default:
                    url = "";
            }
            if (!url.isEmpty() &&
                (!this->lastThumbnail_.isValid() ||
                 this->lastThumbnail_.elapsed() > THUMBNAIL_MAX_AGE_MS))
            {
                NetworkRequest(url, NetworkRequestType::Get)
                    .caller(this)
                    .onSuccess([this](auto result) {
                        assert(!isAppAboutToQuit());

                        // NOTE: We do not follow the redirects, so we need to make sure we only treat code 200 as a valid image
                        if (result.status() == 200)
                        {
                            this->thumbnail_ = QString::fromLatin1(
                                result.getData().toBase64());
                        }
                        else
                        {
                            this->thumbnail_.clear();
                        }
                        this->updateChannelText();
                    })
                    .execute();
                this->lastThumbnail_.restart();
            }
            this->tooltipText_ = formatTooltip(*streamStatus, this->thumbnail_);

            title +=
                formatTitle(*streamStatus, *getSettings(),
                            twitchChannel->getSharedChatSessionParticipants());
        }
        else
        {
            this->tooltipText_ = formatOfflineTooltip(*streamStatus);
        }
    }
    else if (auto *kickChannel =
                 dynamic_cast<KickChannel *>(selectedChannel.get()))
    {
        const auto &stream = kickChannel->streamData();
        auto twitch = toTwitchStreamStatus(stream);
        if (stream.isLive)
        {
            this->isLive_ = true;
            if (!stream.thumbnailUrl.isEmpty() &&
                (!this->lastThumbnail_.isValid() ||
                 this->lastThumbnail_.elapsed() > THUMBNAIL_MAX_AGE_MS))
            {
                NetworkRequest(stream.thumbnailUrl, NetworkRequestType::Get)
                    .caller(this)
                    .followRedirects(true)
                    .onSuccess([this](const auto &result) {
                        assert(!isAppAboutToQuit());

                        this->thumbnail_ =
                            QString::fromLatin1(result.getData().toBase64());
                        this->updateChannelText();
                    })
                    .execute();
                this->lastThumbnail_.restart();
            }
            this->tooltipText_ = formatTooltip(twitch, this->thumbnail_, true);
            title += formatTitle(twitch, *getSettings(), {});
        }
        else
        {
            this->tooltipText_ = formatOfflineTooltip(twitch);
        }
    }

    if (!title.isEmpty() && !this->split_->getFilters().empty())
    {
        title += " - filtered";
    }

    this->titleLabel_->setText(title.isEmpty() ? "<empty>" : title);
    this->update();
}

void SplitHeader::updateIcons()
{
    auto channel = this->split_->getSelectedChannel();

    if (channel->isTwitchOrKickChannel())
    {
        auto moderationMode = this->split_->getModerationMode() &&
                              !getSettings()->moderationActions.empty();

        if (moderationMode)
        {
            this->moderationButton_->setSource({
                .dark = ":/buttons/moderationEnabled-darkMode.svg",
                .light = ":/buttons/moderationEnabled-lightMode.svg",
            });
        }
        else
        {
            this->moderationButton_->setSource({
                .dark = ":/buttons/moderationDisabled-darkMode.svg",
                .light = ":/buttons/moderationDisabled-lightMode.svg",
            });
        }

        if (channel->hasModRights() || moderationMode)
        {
            this->moderationButton_->show();
        }
        else
        {
            this->moderationButton_->hide();
        }

        if (channel->hasModRights() && channel->isTwitchChannel() &&
            !this->theme->teams.enabled)
        {
            this->chattersButton_->show();
        }
        else
        {
            this->chattersButton_->hide();
        }
    }
    else
    {
        this->moderationButton_->hide();
        this->chattersButton_->hide();
    }
}

void SplitHeader::paintEvent(QPaintEvent * /*event*/)
{
    QPainter painter(this);

    QColor background = this->theme->splits.header.background;
    QColor border = this->theme->splits.header.border;

    if (this->split_->hasFocus())
    {
        background = this->theme->splits.header.focusedBackground;
        border = this->theme->splits.header.focusedBorder;
    }

    if (this->theme->teams.enabled)
    {
        this->paintTeams(painter);
        return;
    }

    painter.fillRect(this->rect(), background);
    painter.setPen(border);
    painter.drawRect(0, 0, this->width() - 1, this->height() - 2);
    painter.fillRect(0, this->height() - 1, this->width(), 1, background);
}

void SplitHeader::mousePressEvent(QMouseEvent *event)
{
    if (this->theme->teams.enabled && event->button() == Qt::LeftButton)
    {
        auto hit = this->teamsHitAt(event->position());
        if (hit != TeamsHit::None && hit != TeamsHit::Title)
        {
            this->split_->setFocus(Qt::MouseFocusReason);
            this->teamsActivate(hit, event->pos());
            return;
        }
    }

    switch (event->button())
    {
        case Qt::LeftButton: {
            this->split_->setFocus(Qt::MouseFocusReason);

            this->dragging_ = true;

            this->dragStart_ = event->pos();
        }
        break;

        case Qt::RightButton: {
            auto *menu = this->createMainMenu().release();
            menu->setAttribute(Qt::WA_DeleteOnClose);
            menu->popup(this->mapToGlobal(event->pos() + QPoint(0, 4)));
        }
        break;

        case Qt::MiddleButton: {
            this->split_->openInBrowser();
        }
        break;

        default: {
        }
        break;
    }

    this->doubleClicked_ = false;
}

void SplitHeader::mouseReleaseEvent(QMouseEvent * /*event*/)
{
    this->dragging_ = false;
}

void SplitHeader::mouseMoveEvent(QMouseEvent *event)
{
    if (this->theme->teams.enabled)
    {
        auto hit = this->teamsHitAt(event->position());
        if (hit != this->teamsHover_)
        {
            this->teamsHover_ = hit;
            this->setCursor(hit != TeamsHit::None && hit != TeamsHit::Title
                                ? Qt::PointingHandCursor
                                : Qt::ArrowCursor);
            this->update();
        }
    }
    if (this->dragging_)
    {
        if (distance(this->dragStart_, event->pos()) > 15 * this->scale())
        {
            this->split_->drag();
            this->dragging_ = false;
        }
    }
}

void SplitHeader::mouseDoubleClickEvent(QMouseEvent *event)
{
    if (this->theme->teams.enabled && event->button() == Qt::LeftButton)
    {
        const auto hit = this->teamsHitAt(event->position());
        if (hit == TeamsHit::Title)
        {
            this->renameChat();
            this->doubleClicked_ = true;
            return;
        }
        if (hit != TeamsHit::None)
        {
            // a painted button: its press already ran the action
            this->doubleClicked_ = true;
            return;
        }
    }
    if (event->button() == Qt::LeftButton)
    {
        this->split_->changeChannel();
    }
    this->doubleClicked_ = true;
}

void SplitHeader::enterEvent(QEnterEvent *event)
{
    if (!this->tooltipText_.isEmpty())
    {
        this->tooltipWidget_->setOne({nullptr, this->tooltipText_});
        this->tooltipWidget_->setWordWrap(true);
        this->tooltipWidget_->adjustSize();

        // On Windows, a lot of the resizing/activating happens when calling
        // show() and calling it doesn't synchronously create a visible window,
        // so moving the window won't cause the visible window to jump.
        //
        // On other platforms, this isn't the case, hence we call show() after
        // moving.
#ifdef Q_OS_WIN
        this->tooltipWidget_->show();
#endif

        auto pos =
            this->mapToGlobal(this->rect().bottomLeft()) +
            QPoint((this->width() - this->tooltipWidget_->width()) / 2, 1);

        this->tooltipWidget_->moveTo(pos,
                                     widgets::BoundsChecking::CursorPosition);

#ifndef Q_OS_WIN
        this->tooltipWidget_->show();
#endif
    }

    BaseWidget::enterEvent(event);
}

void SplitHeader::leaveEvent(QEvent *event)
{
    this->tooltipWidget_->hide();
    if (this->teamsHover_ != TeamsHit::None)
    {
        this->teamsHover_ = TeamsHit::None;
        this->update();
    }

    BaseWidget::leaveEvent(event);
}

void SplitHeader::themeChangedEvent()
{
    auto palette = QPalette();

    if (this->split_->hasFocus())
    {
        palette.setColor(QPalette::WindowText,
                         this->theme->splits.header.focusedText);
    }
    else
    {
        palette.setColor(QPalette::WindowText, this->theme->splits.header.text);
    }
    this->titleLabel_->setPalette(palette);
    this->updateTeamsMode();

    // Re-apply pin button color to respect updated theme
    this->updatePinButton();

    auto bg = this->theme->splits.header.background;
    this->addButton_->setOptions({
        .background = bg,
        .backgroundHover = bg,
    });

    this->update();
}

void SplitHeader::reloadChannelEmotes()
{
    using namespace std::chrono_literals;

    auto now = std::chrono::steady_clock::now();
    if (this->lastReloadedChannelEmotes_ + 30s > now)
    {
        return;
    }
    this->lastReloadedChannelEmotes_ = now;

    auto channel = this->split_->getSelectedChannel();

    if (auto *twitchChannel = dynamic_cast<TwitchChannel *>(channel.get()))
    {
        twitchChannel->refreshFFZChannelEmotes(true);
        twitchChannel->refreshBTTVChannelEmotes(true);
        twitchChannel->refreshSevenTVChannelEmotes(true);
    }
    else if (auto *kc = dynamic_cast<KickChannel *>(channel.get()))
    {
        kc->reloadSeventvEmotes(true);
    }
}

void SplitHeader::reloadSubscriberEmotes()
{
    using namespace std::chrono_literals;

    auto now = std::chrono::steady_clock::now();
    if (this->lastReloadedSubEmotes_ + 30s > now)
    {
        return;
    }
    this->lastReloadedSubEmotes_ = now;

    auto channel = this->split_->getSelectedChannel();
    if (auto *twitchChannel = dynamic_cast<TwitchChannel *>(channel.get()))
    {
        twitchChannel->refreshTwitchChannelEmotes(true);
    }
}

void SplitHeader::reconnect()
{
    this->split_->getChannel()->reconnect();
}

}  // namespace chatterino
