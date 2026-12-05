/**
 * @file mediapackui.cpp
 * @brief The media pack's band at the login screen and chip at the bottom right (research/415 3.1, 3.2), and the idle
 *        callback that decides when they are there. The words over a browser view are mediapackguide.cpp's, the settings
 *        window mediapacksettings.cpp's.
 *
 * $LicenseInfo:firstyear=2026&license=viewerlgpl$
 * Second Life Viewer Source Code
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation;
 * version 2.1 of the License only.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301  USA
 * $/LicenseInfo$
 */

// What is shown when (the table of research/149 R; the packs' own states are in packstate.h, the UI adds none).
// The band and the chip are made and taken away by tick() only, from the idle list; a button of theirs notes a verb and
// the verb is done in the next draw() of the strip (outside RmlUi's work), after which tick() sees the change.
//
// Band (login_panel_holder, like the update band):
//   startup state            Ask?  closed this run?   -> band
//   LOGIN_WAIT               yes   no                    shown (taken away when anything below changes)
//   LOGIN_WAIT               yes   yes ([get], [not now], [do not ask], x)   gone
//   not LOGIN_WAIT (login started, or the world)         gone
//   [get it]      -> install what is ticked (consent Auto when "get without asking" is ticked), closed
//   [not now]/x   -> decline(false) (counted; offerNow() is None for the rest of the run), closed
//   [do not ask]  -> decline(true) (consent Never), closed
//   Auto consent (offerNow() == Auto) at LOGIN_WAIT or in the world: install what is missing, once per run, no band; only when
//       the consent was Auto when the viewer started (a user who chose Auto in this run gets it from the next start: the band's
//       [get] takes what is ticked now, the setting's label says "when the viewer starts without the parts").
//   Safe mode, or RmlUi that could not start: no band and no chip (the strips would take clicks and show nothing).
// The decisions are mediapackplan.h's (tested in mediapack_test.cpp, a case per row).
//
// Chip (root view; the first of these that applies; one at a time):
//   a pack downloading / verifying / unpacking / removing (first), queued / waiting -> its line, [cancel] (not for Removing)
//   a pack Failed or Corrupt, not hidden with x                                 -> the line, [try again] / [get again]
//   the world is up, consent asks, the band was not answered, not shown before  -> "get the parts?" [get] x (30 s)
//   the world is up, consent is not Never, the stream pack was needed and is not there, not shown before
//                                                                               -> "music and video play once ..." [get] x (20 s)
//   otherwise no chip. It is hidden in the photo screen, in a playback with the UI hidden, and with the UI hidden.

#include "llviewerprecompiledheaders.h"

#include "mediapackui.h"

#include "mediapack.h"
#include "mediapackplan.h"
#include "mediapackverbs.h"
#include "mediapackparts.h"
#include "mediapackstrip.h"
#include "mediapacksettings.h"
#include "mediapacktext.h"

#include "plus/plus.h"
#include "plus/photoscreen/photoscreen.h"
#include "plus/photoscreen/psui/psstyle.h"
#include "plus/rmlui/rmlhost.h"
#include "plus/safemode/safemode.h"
#include "plus/safemode/safemode_badge.h"
#include "plus/uiscope/uiscope.h"

#include "llapp.h"
#include "llcallbacklist.h"
#include "llrootview.h"
#include "llstartup.h"
#include "lltimer.h"
#include "llviewerwindow.h"

namespace plus
{
    namespace mediapack
    {
        namespace ui
        {
            namespace
            {
                constexpr char BAND_FILE[] = "panel_plus_mediapack_band.xml";
                constexpr char CHIP_FILE[] = "panel_plus_mediapack_chip.xml";

                constexpr S32 BAND_SIDE = 24;           // the band's left and right to the window's
                constexpr S32 BAND_BOTTOM = 12;         // the band's bottom (or top) to the window's
                constexpr S32 BAND_HEIGHT = 46;         // with the details closed
                constexpr S32 BAND_DETAILS_MARGIN = 6;      // the details: above the first row
                constexpr S32 BAND_DETAILS_ROW = 22;        // a check row
                constexpr S32 BAND_DETAILS_WHERE = 20;      // the note (one line, cut with an ellipsis)
                constexpr S32 CHIP_MARGIN = 12;         // the chip to the world view's right and bottom
                constexpr S32 CHIP_ABOVE_GAP = 6;       // above the update chip, when that is up
                constexpr F64 OFFER_CHIP_SECONDS = 30.0;
                constexpr F64 NEED_CHIP_SECONDS = 20.0;
                constexpr int DECLINES_BEFORE_HINT = 5; // [not now] this many times in a row: the band offers "do not ask"


                // ---- what the idle callback remembers (main thread only) ----
                bool sBandClosed = false;           // answered, or closed with x, in this run
                bool sAutoDone = false;             // the "get without asking" install was started in this run
                bool sReminderDone = false;         // the chip's "get the parts?" was answered or timed out
                bool sNeedDone = false;             // the stream chip was answered or timed out
                bool sDismissed[KIND_COUNT] = {};   // the chip's failure line hidden with x
                F64 sOfferShownAt = 0.0;            // when the "get the parts?" chip first showed (0: not yet)
                F64 sNeedShownAt = 0.0;
                int sStartConsent = -1;             // PlusMediaPackConsent at the first look in this run (-1: not looked yet)
                bool sDirty = true;                 // a verb of ours changed what is shown: plan again
                bool sBandFailed = false;           // the band's XML could not be built: not tried again in this run
                bool sChipFailed = false;
                LLHandle<LLView> sBand;
                LLHandle<LLView> sChip;
                psui::OverlayOrder sChipOrder = psui::OverlayOrder::Front;
                text::Sig sLastSig;
                bool sHaveSig = false;
                EStartupState sLastStartup = STATE_FIRST;

                bool kindWanted(int i)
                {
                    return text::wanted(Kind(i));
                }

                // A pack the user may be asked to get now: published, not shipped, and not there (or one that failed or broke).
                bool kindMissing(const text::Sig& sig, int i)
                {
                    plan::PackFacts pack;
                    pack.state = State(sig.state[i]);
                    pack.wanted = kindWanted(i);
                    return plan::missing(pack);
                }

                // ================================================================ the band
                struct BandView
                {
                    std::string text;
                    std::string label[KIND_COUNT];
                    bool show_row[KIND_COUNT] = {};
                    bool can_get = false;
                    bool details = false;
                    bool operator==(const BandView&) const = default;
                };

                class Band : public Strip
                {
                public:
                    static Band* create(LLView& holder)
                    {
                        Band* band = new Band();
                        if (!band->buildFromFile(BAND_FILE) || !band->usable())
                        {
                            delete band;
                            return nullptr;
                        }
                        holder.addChild(band);
                        band->place(holder);
                        return band;
                    }

                    ~Band() override
                    {
                        closeDocument();
                    }

                    // At the bottom of holder; at its top when there it would come up to the version line of the login column (a
                    // low window). The update band is under the same rule, so it is stacked with only when it is on the same side:
                    // above it at the bottom, below it at the top. Only when that changed: called every frame.
                    void place(LLView& holder)
                    {
                        if (!mVersionLooked)
                        {
                            mVersionLooked = true;
                            if (LLView* version = holder.findChildView("version_text"))
                            {
                                mVersionText = version->getHandle();
                            }
                        }
                        const LLRect area = holder.getLocalRect();
                        const S32 height = BAND_HEIGHT + detailsHeight();
                        const S32 left = area.mLeft + BAND_SIDE;
                        const S32 right = llmax(left + 1, area.mRight - BAND_SIDE);
                        const LLView* update = holder.findChildView("plus_update_banner", false);
                        const bool update_up = update && update->getVisible();
                        const bool update_at_top = update_up && update->getRect().getCenterY() > area.getCenterY();

                        S32 bottom = area.mBottom + BAND_BOTTOM;
                        if (update_up && !update_at_top)
                        {
                            bottom = llmax(bottom, update->getRect().mTop + CHIP_ABOVE_GAP);
                        }
                        LLRect wanted(left, bottom + height, right, bottom);
                        bool at_top = false;
                        if (const LLView* version = mVersionText.get(); version && version->getVisible())
                        {
                            LLRect line;
                            version->localRectToOtherView(version->getLocalRect(), &line, &holder);
                            at_top = wanted.mTop + psui::style::PANEL_GAP > line.mBottom;
                        }
                        if (at_top)
                        {
                            S32 top = area.mTop - BAND_BOTTOM;
                            if (update_up && update_at_top)
                            {
                                top = llmin(top, update->getRect().mBottom - CHIP_ABOVE_GAP);
                            }
                            wanted.set(left, top, right, top - height);
                        }
                        if (wanted != getRect())
                        {
                            setFollows(FOLLOWS_LEFT | FOLLOWS_RIGHT | (at_top ? FOLLOWS_TOP : FOLLOWS_BOTTOM));
                            setShape(wanted);
                        }
                    }

                    // Where the band is on the screen's height (for the chip to keep clear of it): the band's rectangle in other's
                    // coordinates, or false (out untouched) when it is hidden.
                    bool rectIn(const LLView& other, LLRect& out) const
                    {
                        if (!getVisible())
                        {
                            return false;
                        }
                        localRectToOtherView(getLocalRect(), &out, &other);
                        return true;
                    }

                    void draw() override
                    {
                        pollTicks();
                        runVerb();
                        refresh();
                        LLPanel::draw();
                    }

                protected:
                    void afterLoad(Rml::ElementDocument& document) override
                    {
                        LLRmlView* view = host();
                        if (!view)
                        {
                            return;
                        }
                        for (const char* id : { "btn_get", "btn_later", "btn_more", "btn_never", "btn_close", "chk_browser",
                                                "chk_stream", "chk_auto" })
                        {
                            view->listen(document.GetElementById(id), "click");
                        }
                        mApply = true;
                    }

                    void beforeUpdate() override
                    {
                        LLRmlView* view = host();
                        Rml::ElementDocument* document = view ? view->getDocument() : nullptr;
                        if (!document || !mApply)
                        {
                            return;
                        }
                        mApply = false;
                        parts::setText(parts::byId(document, "text"), mView.text);
                        parts::setTip(parts::byId(document, "text"), mView.text);   // cut with an ellipsis in a narrow window
                        parts::setText(parts::byId(document, "lbl_browser"), mView.label[0]);
                        parts::setText(parts::byId(document, "lbl_stream"), mView.label[1]);
                        parts::showIf(parts::byId(document, "row_browser"), mView.show_row[0]);
                        parts::showIf(parts::byId(document, "row_stream"), mView.show_row[1]);
                        parts::showIf(parts::byId(document, "details"), mView.details);
                        parts::setButton(parts::byId(document, "btn_get"), true, mView.can_get, std::string());
                    }

                    // In RmlUi's event: only the verb (or "a box was clicked") is noted.
                    void onEvent(Rml::Event& event) override
                    {
                        const Rml::Element* element = event.GetCurrentElement();
                        if (!element || event.GetId() != Rml::EventId::Click || plus::rmlui::isElementDisabled(element))
                        {
                            return;
                        }
                        const std::string id = element->GetId();
                        if (id == "chk_browser" || id == "chk_stream" || id == "chk_auto")
                        {
                            mPollBoxes = true;      // the box turns after this event: read in the next draw
                            return;
                        }
                        mVerb = id == "btn_get" ? Verb::Get : id == "btn_later" || id == "btn_close" ? Verb::Later
                              : id == "btn_never" ? Verb::Never : id == "btn_more" ? Verb::More : Verb::None;
                    }

                private:
                    enum class Verb { None, Get, Later, Never, More };

                    Band() = default;

                    // The details' height: the rows that are shown (a kind that is not missing has none), the "from now on" row, the
                    // note. Fixed rows and a note of one line: no wrapping to measure.
                    S32 detailsHeight() const
                    {
                        if (!mDetails)
                        {
                            return 0;
                        }
                        const S32 rows = (mView.show_row[0] ? 1 : 0) + (mView.show_row[1] ? 1 : 0) + 1;
                        return BAND_DETAILS_MARGIN + BAND_DETAILS_ROW * rows + BAND_DETAILS_WHERE;
                    }

                    // The boxes the user turned: read from the document (the attribute RmlUi's checkbox keeps).
                    void pollTicks()
                    {
                        if (!mPollBoxes)
                        {
                            return;
                        }
                        mPollBoxes = false;
                        LLRmlView* view = host();
                        Rml::ElementDocument* document = view ? view->getDocument() : nullptr;
                        if (!document)
                        {
                            return;
                        }
                        const Rml::Element* boxes[3] = { document->GetElementById("chk_browser"), document->GetElementById("chk_stream"),
                                                         document->GetElementById("chk_auto") };
                        mTick[0] = boxes[0] && boxes[0]->HasAttribute("checked");
                        mTick[1] = boxes[1] && boxes[1]->HasAttribute("checked");
                        mAuto = boxes[2] && boxes[2]->HasAttribute("checked");
                        mHaveSig = false;       // the words follow the boxes
                    }

                    void runVerb()
                    {
                        const Verb verb = mVerb;
                        mVerb = Verb::None;
                        switch (verb)
                        {
                        case Verb::Get:
                            for (int i = 0; i < KIND_COUNT; ++i)
                            {
                                if (mTick[i] && kindMissing(mSig, i))
                                {
                                    startInstall(Kind(i));
                                }
                            }
                            if (mAuto)
                            {
                                setConsent(Consent::Auto);
                            }
                            close();
                            break;
                        case Verb::Later:
                            decline(false);
                            close();
                            break;
                        case Verb::Never:
                            decline(true);
                            close();
                            break;
                        case Verb::More:
                            mDetails = !mDetails;
                            mHaveSig = false;
                            if (LLView* holder = getParent())
                            {
                                place(*holder);
                            }
                            break;
                        case Verb::None:
                            break;
                        }
                    }

                    // The tick takes the band away (a view does not delete itself in its own draw).
                    void close()
                    {
                        sBandClosed = true;
                        sDirty = true;
                        setVisible(false);
                    }

                    void refresh()
                    {
                        const text::Sig sig = text::signature();
                        if (mHaveSig && sig == mSig)
                        {
                            return;
                        }
                        mSig = sig;
                        mHaveSig = true;
                        BandView view;
                        bool any_missing = false;
                        bool any_older = false;
                        bool any_problem = false;
                        bool use[KIND_COUNT] = {};
                        for (int i = 0; i < KIND_COUNT; ++i)
                        {
                            const bool missing = kindMissing(sig, i);
                            view.show_row[i] = missing;
                            use[i] = missing && mTick[i];
                            any_missing = any_missing || missing;
                            any_older = any_older || (missing && sig.older[i]);
                            any_problem = any_problem || (missing && State(sig.state[i]) != State::NotInstalled);
                            LLStringUtil::format_map_t size;
                            size["[SIZE]"] = text::sizeMB(i == 0, i == 1);
                            size["[NAME]"] = text::kindWords(Kind(i));
                            view.label[i] = text::get("band_row", size);
                        }
                        const bool any_use = use[0] || use[1];
                        LLStringUtil::format_map_t args;
                        args["[WHAT]"] = text::whatWords(any_use ? use[0] : kindMissing(sig, 0), any_use ? use[1] : kindMissing(sig, 1));
                        args["[SIZE]"] = text::sizeMB(any_use ? use[0] : kindMissing(sig, 0), any_use ? use[1] : kindMissing(sig, 1));
                        view.text = text::get(any_older ? "band_update" : any_problem ? "band_retry" : "band_ask", args);
                        view.can_get = any_missing && any_use;
                        if (declineCount() >= DECLINES_BEFORE_HINT)
                        {
                            view.text += " " + text::get("band_hint");     // [not now] was pressed again and again: "do not ask" is offered
                        }
                        view.details = mDetails;
                        if (!(view == mView))
                        {
                            mView = std::move(view);
                            mApply = true;
                            changed();
                            if (LLView* holder = getParent())
                            {
                                place(*holder);     // the rows of the details changed its height
                            }
                        }
                    }

                    text::Sig mSig;
                    bool mHaveSig = false;
                    BandView mView;
                    bool mApply = false;
                    bool mDetails = false;
                    bool mTick[KIND_COUNT] = { true, true };    // the boxes of the kinds (both ticked at first)
                    bool mAuto = false;                         // "get without asking from now on"
                    bool mPollBoxes = false;
                    Verb mVerb = Verb::None;
                    LLHandle<LLView> mVersionText;      // panel_login's version_text, when there is one
                    bool mVersionLooked = false;
                };

                // ================================================================ the chip
                using ChipMode = plan::Mode;
                enum class ChipAct { None, Cancel, Retry, GetMissing, GetStream };

                struct ChipPlan
                {
                    ChipMode mode = ChipMode::Hidden;
                    ChipAct act = ChipAct::None;
                    Kind kind = Kind::Browser;      // the pack Cancel, Retry and the close of a Problem are about
                    std::string text;
                    std::string tip;
                    std::string act_label;
                    bool show_act = false;
                    bool show_close = false;
                    bool show_bar = false;
                    int percent = 0;
                    bool operator==(const ChipPlan&) const = default;
                };

                ChipPlan progressPlan(const text::Sig& sig, int i)
                {
                    ChipPlan plan;
                    const Kind kind = Kind(i);
                    const State s = State(sig.state[i]);
                    plan.mode = ChipMode::Progress;
                    plan.kind = kind;
                    plan.text = text::kindWords(kind) + ": " + text::stateLine(kind);
                    plan.tip = text::get("chip_tip_progress");
                    plan.show_act = s != State::Removing;
                    plan.act = ChipAct::Cancel;
                    plan.act_label = text::get("chip_cancel");
                    plan.show_bar = s == State::Downloading || s == State::Extracting;
                    plan.percent = sig.percent[i];
                    return plan;
                }

                ChipPlan problemPlan(const text::Sig& sig, int i)
                {
                    ChipPlan plan;
                    const Kind kind = Kind(i);
                    plan.mode = ChipMode::Problem;
                    plan.kind = kind;
                    plan.text = text::kindWords(kind) + ": " + text::stateLine(kind);
                    plan.tip = text::get("chip_tip_problem");
                    plan.show_act = true;
                    plan.act = ChipAct::Retry;
                    plan.act_label = text::get(State(sig.state[i]) == State::Failed ? "chip_retry" : "chip_reget");
                    plan.show_close = true;
                    return plan;
                }

                // What the UI knows, as the plan's facts.
                plan::Facts factsOf(const text::Sig& sig, EStartupState startup)
                {
                    plan::Facts facts;
                    for (int i = 0; i < KIND_COUNT; ++i)
                    {
                        facts.pack[i].state = State(sig.state[i]);
                        facts.pack[i].wanted = kindWanted(i);
                        facts.pack[i].dismissed = sDismissed[i];
                        facts.pack[i].needed = sig.needed[i];
                    }
                    facts.worldUp = startup >= STATE_STARTED;
                    facts.reminderDone = sReminderDone;
                    facts.needDone = sNeedDone;
                    facts.offerAsk = sig.offer == int(Offer::Ask);
                    facts.consentNever = sig.consent == int(Consent::Never);
                    return facts;
                }

                // What the chip shows for sig, in the world or at the login screen (the table at the top; the choice is
                // plan::chooseChip's, this gives it its words).
                ChipPlan planChip(const text::Sig& sig, EStartupState startup)
                {
                    const plan::Choice choice = plan::chooseChip(factsOf(sig, startup));
                    ChipPlan plan;
                    switch (choice.mode)
                    {
                    case ChipMode::Progress:
                        return progressPlan(sig, choice.kind);
                    case ChipMode::Problem:
                        return problemPlan(sig, choice.kind);
                    case ChipMode::Offer:
                    {
                        const bool browser = kindMissing(sig, 0);
                        const bool stream = kindMissing(sig, 1);
                        LLStringUtil::format_map_t args;
                        args["[WHAT]"] = text::whatWords(browser, stream);
                        args["[SIZE]"] = text::sizeMB(browser, stream);
                        plan.mode = ChipMode::Offer;
                        plan.text = text::get("chip_offer", args);
                        plan.tip = text::get("chip_tip_offer");
                        plan.show_act = true;
                        plan.act = ChipAct::GetMissing;
                        plan.act_label = text::get("chip_get");
                        plan.show_close = true;
                        break;
                    }
                    case ChipMode::Need:
                    {
                        LLStringUtil::format_map_t args;
                        args["[SIZE]"] = text::sizeMB(false, true);
                        plan.mode = ChipMode::Need;
                        plan.text = text::get("chip_need_stream", args);
                        plan.tip = text::get("chip_tip_need");
                        plan.show_act = true;
                        plan.act = ChipAct::GetStream;
                        plan.act_label = text::get("chip_get");
                        plan.show_close = true;
                        break;
                    }
                    case ChipMode::Hidden:
                        break;
                    }
                    return plan;
                }

                class Chip : public Strip
                {
                public:
                    static Chip* create()
                    {
                        Chip* chip = new Chip();
                        if (!chip->buildFromFile(CHIP_FILE) || !chip->usable())
                        {
                            delete chip;
                            return nullptr;
                        }
                        return chip;
                    }

                    ~Chip() override
                    {
                        closeDocument();
                    }

                    void show(const ChipPlan& plan)
                    {
                        if (!(plan == mPlan))
                        {
                            mPlan = plan;
                            mApply = true;
                            changed();
                        }
                    }

                    void findSnapRegion(LLView* root)
                    {
                        LLView* region = psui::findSnapRegion(root);
                        mSnapRegion = region ? region->getHandle() : LLHandle<LLView>();
                    }

                    // 12 from the right and the bottom of the area between the toolbars (in the root view's coordinates), above
                    // the safe mode badge and the update chip, which take the same corner; only when that moved.
                    void place()
                    {
                        const LLView* parent = getParent();
                        if (!parent)
                        {
                            return;
                        }
                        const LLRect area = psui::worldChipArea(*parent, mSnapRegion.get());
                        const S32 left = llmax(area.mLeft, area.mRight - CHIP_MARGIN - getRect().getWidth());
                        S32 bottom = area.mBottom + CHIP_MARGIN + plus::safemode::badge::cornerHeight();
                        if (const LLView* update = parent->findChildView("plus_update_chip", false); update && update->getVisible())
                        {
                            bottom = llmax(bottom, update->getRect().mTop + CHIP_ABOVE_GAP);
                        }
                        // At the login screen the update banner (a child of login_panel_holder) may take the bottom too: above it
                        // (only before the world: a non-recursive look in the login panel holder, as Band::place does)
                        const LLView* login_holder = LLStartUp::getStartupState() < STATE_STARTED && gViewerWindow
                                                         ? gViewerWindow->getLoginPanelHolder() : nullptr;
                        if (const LLView* banner = login_holder ? login_holder->findChildView("plus_update_banner", false) : nullptr;
                            banner && banner->getVisible())
                        {
                            LLRect banner_rect;
                            banner->localRectToOtherView(banner->getLocalRect(), &banner_rect, parent);
                            if (banner_rect.mBottom < parent->getLocalRect().getCenterY())
                            {
                                bottom = llmax(bottom, banner_rect.mTop + CHIP_ABOVE_GAP);
                            }
                        }
                        // At the login screen the band takes the bottom: above it (it is in another view: its rectangle in ours)
                        LLRect band_rect;
                        if (const Band* band = dynamic_cast<const Band*>(sBand.get());
                            band && band->rectIn(*parent, band_rect) && band_rect.mBottom < parent->getLocalRect().getCenterY())
                        {
                            bottom = llmax(bottom, band_rect.mTop + CHIP_ABOVE_GAP);
                        }
                        if (getRect().mLeft != left || getRect().mBottom != bottom)
                        {
                            setOrigin(left, bottom);
                        }
                    }

                    void draw() override
                    {
                        runVerb();
                        LLPanel::draw();
                    }

                protected:
                    void afterLoad(Rml::ElementDocument& document) override
                    {
                        LLRmlView* view = host();
                        if (!view)
                        {
                            return;
                        }
                        view->listen(document.GetElementById("btn_act"), "click");
                        view->listen(document.GetElementById("btn_x"), "click");
                        mApply = true;
                    }

                    void beforeUpdate() override
                    {
                        LLRmlView* view = host();
                        Rml::ElementDocument* document = view ? view->getDocument() : nullptr;
                        if (!document || !mApply)
                        {
                            return;
                        }
                        mApply = false;
                        parts::setText(parts::byId(document, "text"), mPlan.text);
                        parts::setTip(parts::byId(document, "text"), mPlan.text + "  " + mPlan.tip);   // the whole words, cut when narrow
                        parts::setButton(parts::byId(document, "btn_act"), mPlan.show_act, true, mPlan.act_label);
                        parts::showIf(parts::byId(document, "btn_x"), mPlan.show_close);
                        parts::setBar(parts::byId(document, "bar"), parts::byId(document, "fill"), mPlan.show_bar, mPlan.percent);
                    }

                    void onEvent(Rml::Event& event) override
                    {
                        const Rml::Element* element = event.GetCurrentElement();
                        if (!element || event.GetId() != Rml::EventId::Click)
                        {
                            return;
                        }
                        const std::string id = element->GetId();
                        mVerb = id == "btn_act" ? Verb::Act : id == "btn_x" ? Verb::Close : Verb::None;
                    }

                private:
                    enum class Verb { None, Act, Close };

                    Chip() = default;

                    void runVerb()
                    {
                        const Verb verb = mVerb;
                        mVerb = Verb::None;
                        if (verb == Verb::None)
                        {
                            return;
                        }
                        sDirty = true;
                        if (verb == Verb::Close)
                        {
                            switch (mPlan.mode)
                            {
                            case ChipMode::Offer:   sReminderDone = true; break;
                            case ChipMode::Need:    sNeedDone = true; break;
                            case ChipMode::Problem: sDismissed[int(mPlan.kind)] = true; break;
                            case ChipMode::Progress:
                            case ChipMode::Hidden:  break;
                            }
                            return;
                        }
                        switch (mPlan.act)
                        {
                        case ChipAct::Cancel:
                            cancel(mPlan.kind);
                            break;
                        case ChipAct::Retry:
                            if (!startInstall(mPlan.kind))
                            {
                                sDismissed[int(mPlan.kind)] = true;     // the pack cannot be started (a limit): the line goes
                            }
                            break;
                        case ChipAct::GetMissing:
                            for (int i = 0; i < KIND_COUNT; ++i)
                            {
                                if (kindMissing(sLastSig, i))
                                {
                                    startInstall(Kind(i));
                                }
                            }
                            sReminderDone = true;
                            break;
                        case ChipAct::GetStream:
                            startInstall(Kind::Stream);
                            sNeedDone = true;
                            break;
                        case ChipAct::None:
                            break;
                        }
                    }

                    ChipPlan mPlan;
                    bool mApply = false;
                    Verb mVerb = Verb::None;
                    LLHandle<LLView> mSnapRegion;
                };

                // ================================================================ the idle callback
                void removeStrip(LLHandle<LLView>& handle)
                {
                    if (LLView* view = handle.get())
                    {
                        if (LLView* parent = view->getParent())
                        {
                            parent->removeChild(view);
                        }
                        delete view;
                    }
                    handle = LLHandle<LLView>();
                }

                void updateBand(EStartupState startup, const text::Sig& sig)
                {
                    const bool wanted = plan::bandWanted(startup == STATE_LOGIN_WAIT, sBandClosed, sig.offer == int(Offer::Ask));
                    LLView* holder = wanted && gViewerWindow ? gViewerWindow->getLoginPanelHolder() : nullptr;
                    if (!holder)
                    {
                        removeStrip(sBand);
                        return;
                    }
                    Band* band = dynamic_cast<Band*>(sBand.get());
                    if (!band)
                    {
                        if (sBandFailed)
                        {
                            return;
                        }
                        band = Band::create(*holder);
                        if (!band)
                        {
                            LL_WARNS("MediaPack") << BAND_FILE << " could not be built; no band in this run" << LL_ENDL;
                            sBandFailed = true;
                            return;
                        }
                        sBand = band->getHandle();
                    }
                    band->place(*holder);
                }

                void updateChip(EStartupState startup, const text::Sig& sig)
                {
                    const ChipPlan plan = planChip(sig, startup);
                    LLView* root = gViewerWindow ? gViewerWindow->getRootView() : nullptr;
                    if (plan.mode == ChipMode::Hidden || !root)
                    {
                        removeStrip(sChip);
                        sOfferShownAt = 0.0;    // the next time one of these chips shows, its time starts again
                        sNeedShownAt = 0.0;
                        return;
                    }
                    const F64 now = LLTimer::getTotalSeconds();
                    if (plan.mode == ChipMode::Offer && sOfferShownAt == 0.0)
                    {
                        sOfferShownAt = now;
                    }
                    if (plan.mode == ChipMode::Need && sNeedShownAt == 0.0)
                    {
                        sNeedShownAt = now;
                    }
                    const psui::OverlayOrder order = startup >= STATE_STARTED ? psui::OverlayOrder::Back : psui::OverlayOrder::Front;
                    Chip* chip = dynamic_cast<Chip*>(sChip.get());
                    if (!chip)
                    {
                        if (sChipFailed)
                        {
                            return;
                        }
                        chip = Chip::create();
                        if (!chip)
                        {
                            LL_WARNS("MediaPack") << CHIP_FILE << " could not be built; no chip in this run" << LL_ENDL;
                            sChipFailed = true;
                            return;
                        }
                        chip->findSnapRegion(root);
                        psui::addOverlay(*root, *chip, order, sChip);
                        sChipOrder = order;
                    }
                    else if (order != sChipOrder)
                    {
                        // The world is up: the chip goes under the floaters and menus
                        if (order == psui::OverlayOrder::Back)
                        {
                            root->sendChildToBack(chip);
                        }
                        else
                        {
                            root->sendChildToFront(chip);
                        }
                        sChipOrder = order;
                    }
                    chip->show(plan);
                }

                // Hidden in the photo screen, in a playback with the UI hidden, and with the UI hidden; placed every frame
                // while it is up (the window and the toolbars can change any frame).
                void keepChip()
                {
                    Chip* chip = dynamic_cast<Chip*>(sChip.get());
                    if (!chip)
                    {
                        return;
                    }
                    const bool shown = !plus::photoscreen::isActive() && !plus::uiscope::hidingForPlayback() && gViewerWindow
                                       && gViewerWindow->getUIVisibility();
                    if (chip->getVisible() != shown)
                    {
                        chip->setVisible(shown);
                    }
                    if (shown)
                    {
                        chip->place();
                    }
                }

                // The "get without asking" consent: once per run, what is missing (a pack that failed is asked, not retried).
                void autoInstall(const text::Sig& sig)
                {
                    sAutoDone = true;
                    for (int i = 0; i < KIND_COUNT; ++i)
                    {
                        if (kindMissing(sig, i) && State(sig.state[i]) == State::NotInstalled)
                        {
                            startInstall(Kind(i));
                        }
                    }
                }

                void tick(void*)
                {
                    const EStartupState startup = LLStartUp::getStartupState();
                    if (LLApp::isExiting() || startup < STATE_LOGIN_SHOW || plus::safemode::active())
                    {
                        return;     // before the login screen: nothing is asked and pack.ok is not read (research/415 6.2);
                                    // a safe start has no RmlUi (the strips would take clicks and show nothing)
                    }
                    // The chips that time out
                    const F64 now = LLTimer::getTotalSeconds();
                    if (!sReminderDone && sOfferShownAt > 0.0 && now - sOfferShownAt > OFFER_CHIP_SECONDS)
                    {
                        sReminderDone = true;
                        sDirty = true;
                    }
                    if (!sNeedDone && sNeedShownAt > 0.0 && now - sNeedShownAt > NEED_CHIP_SECONDS)
                    {
                        sNeedDone = true;
                        sDirty = true;
                    }
                    keepChip();
                    const text::Sig sig = text::signature();
                    for (int i = 0; i < KIND_COUNT; ++i)
                    {
                        const State s = State(sig.state[i]);
                        if (s != State::Failed && s != State::Corrupt)
                        {
                            sDismissed[i] = false;      // x hid that failure; a later one is told again
                        }
                    }
                    if (sHaveSig && !sDirty && startup == sLastStartup && sig == sLastSig)
                    {
                        if (Band* band = dynamic_cast<Band*>(sBand.get()))
                        {
                            if (LLView* holder = band->getParent())
                            {
                                band->place(*holder);   // the window may have changed
                            }
                        }
                        return;
                    }
                    sDirty = false;
                    sHaveSig = true;
                    sLastSig = sig;
                    sLastStartup = startup;
                    if (sStartConsent < 0)
                    {
                        sStartConsent = sig.consent;    // what the setting was when this run began
                    }
                    if (plan::autoWanted(sig.offer == int(Offer::Auto), sStartConsent == int(Consent::Auto), sAutoDone,
                                         startup == STATE_LOGIN_WAIT || startup >= STATE_STARTED))
                    {
                        autoInstall(sig);
                    }
                    updateBand(startup, sig);
                    updateChip(startup, sig);
                    keepChip();
                }

                void init()
                {
                    gIdleCallbacks.addFunction(&tick);
                    registerSettings();
                }

                plus::FeatureRegistration sRegistration({ "mediapackui", &init });
            }
        }
    }
}
