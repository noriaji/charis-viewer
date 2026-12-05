/**
 * @file mediapackguide.cpp
 * @brief The words over a browser view that has no browser (research/415 3.1.3, 3.3, 3.4): a child of the view
 *        (LLMediaCtrl) over all of it. See mediapackui.h attachGuide().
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

// The guide is made when a browser view is drawn while the browser pack is published, not shipped and not Ready (a
// pack that is Ready costs nothing: no guide, no RmlUi). Over the view it says why nothing shows and what to do:
//   NotInstalled / Failed / Corrupt: the title, the short explanation, [get it] (the user's yes for this pack),
//       and [open in the standard browser] for a view that has a web address (not on the login screen);
//   in progress: the state's line, a bar for the download and the unpack, [cancel];
//   Removing: the line only.
// It hides its view (so the click goes through to the view under) once the pack is Ready; core makes the media that
// failed start again by itself (mediapack.cpp retryFailedMedia), so the page then shows without a restart.
//
// State of the guide (the table of research/149 R; nothing is kept beyond the frame except the verb asked):
//   no guide  + a browser view drawn, pack wanted and not Ready      -> guide made, shown
//   shown     + pack Ready                                           -> its view hidden (the guide stays, idle)
//   hidden    + pack not Ready again (Corrupt, removed)              -> its view shown again
//   any       + the browser view is destroyed                        -> the guide goes with it (a child)
//   any       + a click                                              -> the verb is noted in the event and done in the
//                                                                       next draw(), outside RmlUi's work

#include "llviewerprecompiledheaders.h"

#include <algorithm>

#include "mediapackui.h"

#include "mediapack.h"
#include "mediapackverbs.h"
#include "mediapackparts.h"
#include "mediapackstrip.h"
#include "mediapacktext.h"

#include "plus/rmlui/rmlhost.h"

#include "llagent.h"
#include "llweb.h"

#include "plus/safemode/safemode.h"

namespace plus
{
    namespace mediapack
    {
        namespace ui
        {
            namespace
            {
                constexpr char GUIDE_FILE[] = "panel_plus_mediapack_guide.xml";
                constexpr char GUIDE_NAME[] = "plus_mediapack_guide";
                constexpr size_t MAX_URL_BYTES = 2048;

                // Where the guide is, which sets its words.
                enum class Where { Window, Login, Terms };

                Where whereOf(const LLPanel& media_ctrl)
                {
                    const std::string& name = media_ctrl.getName();
                    return name == "tos_html" ? Where::Terms : name == "login_html" ? Where::Login : Where::Window;
                }

                // An address the standard browser may be given: http or https, printable ASCII without a space, not long, and
                // without this session's ids (the search window's address carries the session id: it must not go to another program).
                bool openableUrl(const std::string& url)
                {
                    if (url.size() > MAX_URL_BYTES)
                    {
                        return false;
                    }
                    // (the ids as they may be spelled in an address: any case, "%2d" for the hyphens, or without hyphens)
                    std::string plain = url;
                    LLStringUtil::toLower(plain);
                    for (size_t at = plain.find("%2d"); at != std::string::npos; at = plain.find("%2d", at + 1))
                    {
                        plain.replace(at, 3, "-");
                    }
                    for (const LLUUID& id : { gAgent.getSessionID(), gAgent.getSecureSessionID() })
                    {
                        if (id.isNull())
                        {
                            continue;
                        }
                        std::string text = id.asString();
                        LLStringUtil::toLower(text);
                        std::string bare = text;
                        bare.erase(std::remove(bare.begin(), bare.end(), '-'), bare.end());
                        if (plain.find(text) != std::string::npos || plain.find(bare) != std::string::npos)
                        {
                            return false;
                        }
                    }
                    if (plain.find("sid=") != std::string::npos || plain.find("session_id=") != std::string::npos)
                    {
                        return false;
                    }
                    if (url.compare(0, 8, "https://") != 0 && url.compare(0, 7, "http://") != 0)
                    {
                        return false;
                    }
                    for (const char c : url)
                    {
                        if (static_cast<unsigned char>(c) <= 0x20 || static_cast<unsigned char>(c) >= 0x7f)
                        {
                            return false;
                        }
                    }
                    return true;
                }

                // What the guide shows now; the document is changed only when this changed.
                struct View
                {
                    std::string title;
                    std::string body;
                    std::string line;
                    std::string get_label;
                    std::string open_label;
                    std::string cancel_label;
                    bool show_body = false;
                    bool show_get = false;
                    bool show_open = false;
                    bool show_cancel = false;
                    bool show_bar = false;
                    int percent = 0;
                    bool operator==(const View&) const = default;
                };

                class Guide : public Strip
                {
                public:
                    static Guide* create(LLPanel& parent)
                    {
                        Guide* guide = new Guide(whereOf(parent));
                        if (!guide->buildFromFile(GUIDE_FILE) || !guide->usable())
                        {
                            delete guide;
                            return nullptr;
                        }
                        guide->setName(GUIDE_NAME);
                        guide->setFollows(FOLLOWS_ALL);
                        guide->setShape(parent.getLocalRect());
                        parent.addChild(guide);
                        return guide;
                    }

                    ~Guide() override
                    {
                        closeDocument();
                    }

                    // The view's current address (only a web one is kept).
                    void setUrl(std::string url)
                    {
                        LLStringUtil::trim(url);    // (a <string> of an XML file may keep its line breaks)
                        if (url == mUrl || (!mRejected.empty() && url == mRejected))
                        {
                            return;     // (nothing new: no per-frame check of the same address)
                        }
                        if (openableUrl(url))
                        {
                            mUrl = url;
                            mRejected.clear();
                            mHaveSig = false;   // the view is composed again
                        }
                        else
                        {
                            mRejected = url;
                            // The address now shown is not one to hand out; the terms keep the address fixed at postBuild.
                            if (mWhere != Where::Terms && !mUrl.empty())
                            {
                                mUrl.clear();
                                mHaveSig = false;
                            }
                        }
                    }

                    void draw() override
                    {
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
                        for (const char* id : { "btn_get", "btn_open", "btn_cancel" })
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
                        parts::setText(parts::byId(document, "title"), mView.title);
                        parts::setText(parts::byId(document, "body"), mView.body);
                        parts::showIf(parts::byId(document, "body"), mView.show_body);
                        parts::setText(parts::byId(document, "line"), mView.line);
                        parts::showIf(parts::byId(document, "line"), !mView.line.empty());
                        parts::setBar(parts::byId(document, "bar"), parts::byId(document, "fill"), mView.show_bar, mView.percent);
                        parts::setButton(parts::byId(document, "btn_get"), mView.show_get, true, mView.get_label);
                        parts::setButton(parts::byId(document, "btn_open"), mView.show_open, true, mView.open_label);
                        parts::setButton(parts::byId(document, "btn_cancel"), mView.show_cancel, true, mView.cancel_label);
                    }

                    // In RmlUi's event: only the verb is noted.
                    void onEvent(Rml::Event& event) override
                    {
                        const Rml::Element* element = event.GetCurrentElement();
                        if (!element || event.GetId() != Rml::EventId::Click)
                        {
                            return;
                        }
                        const std::string id = element->GetId();
                        mVerb = id == "btn_get" ? Verb::Get : id == "btn_open" ? Verb::Open : id == "btn_cancel" ? Verb::Cancel : Verb::None;
                    }

                private:
                    enum class Verb { None, Get, Open, Cancel };

                    explicit Guide(Where where) : mWhere(where) {}

                    void runVerb()
                    {
                        const Verb verb = mVerb;
                        mVerb = Verb::None;
                        switch (verb)
                        {
                        case Verb::Get:
                            if (!startInstall(Kind::Browser))
                            {
                                mNotice.raise(text::get("refused"));    // (a pack in progress, or too many tries: it says so)
                                mHaveSig = false;
                            }
                            break;
                        case Verb::Open:
                            if (openableUrl(mUrl))
                            {
                                LLWeb::loadURLExternal(mUrl);
                            }
                            break;
                        case Verb::Cancel:
                            cancel(Kind::Browser);
                            break;
                        case Verb::None:
                            break;
                        }
                    }

                    void refresh()
                    {
                        if (mNotice.expired())
                        {
                            mHaveSig = false;
                        }
                        const text::Sig sig = text::signature();
                        if (!mHaveSig || !(sig == mSig))
                        {
                            mSig = sig;
                            mHaveSig = true;
                            compose(State(sig.state[int(Kind::Browser)]));
                        }
                        const bool shown = text::wanted(Kind::Browser) && State(mSig.state[int(Kind::Browser)]) != State::Ready;
                        if (LLRmlView* view = host())
                        {
                            if (view->getVisible() != shown)
                            {
                                view->setVisible(shown);    // hidden: the click goes through to the view under
                            }
                        }
                    }

                    void compose(State state)
                    {
                        View view;
                        const char* suffix = mWhere == Where::Terms ? "tos" : mWhere == Where::Login ? "login" : "window";
                        const std::string title_key = std::string("g_title_") + suffix;
                        const std::string body_key = std::string("g_body_") + suffix;
                        LLStringUtil::format_map_t args;
                        args["[SIZE]"] = text::sizeMB(true, false);
                        view.title = text::get(title_key.c_str());
                        view.body = text::get(body_key.c_str(), args);
                        // "Do not ask" asks for less words, but the terms of service are never cut short.
                        view.show_body = mWhere == Where::Terms || consent() != Consent::Never;
                        const bool in_progress = isInProgress(state);
                        const bool can_get = state == State::NotInstalled || state == State::Failed || state == State::Corrupt;
                        view.show_get = can_get;
                        view.get_label = text::get(state == State::Failed ? "g_retry" : state == State::Corrupt ? "g_reget"
                                                   : mWhere == Where::Terms ? "g_get_tos" : "g_get");
                        view.show_cancel = in_progress;
                        view.cancel_label = text::get("g_cancel");
                        view.show_open = mWhere != Where::Login && openableUrl(mUrl);
                        view.open_label = text::get(mWhere == Where::Terms ? "g_open_tos" : "g_open");
                        view.line = mNotice.active() ? mNotice.text() : state == State::NotInstalled ? std::string() : text::stateLine(Kind::Browser);
                        view.show_bar = state == State::Downloading || state == State::Extracting;
                        view.percent = mSig.percent[int(Kind::Browser)];
                        if (!(view == mView))
                        {
                            mView = std::move(view);
                            mApply = true;
                            changed();
                        }
                    }

                    const Where mWhere;
                    std::string mUrl;
                    std::string mRejected;  // the last address that was not openable
                    text::Sig mSig;
                    bool mHaveSig = false;
                    View mView;
                    bool mApply = false;
                    Verb mVerb = Verb::None;
                    parts::Notice mNotice;
                };
            }

            bool browserMissing()
            {
                return text::wanted(Kind::Browser) && state(Kind::Browser) != State::Ready;
            }

            bool attachGuide(LLPanel& media_ctrl, const std::string& url)
            {
                if (!browserMissing() || plus::safemode::active())
                {
                    return false;   // (a safe start has no RmlUi)
                }
                static bool sBuildFailed = false;   // the XML could not be built: not tried again in this run
                Guide* guide = dynamic_cast<Guide*>(media_ctrl.findChildView(GUIDE_NAME, false));
                if (!guide)
                {
                    if (sBuildFailed)
                    {
                        return false;
                    }
                    guide = Guide::create(media_ctrl);
                    if (!guide)
                    {
                        LL_WARNS("MediaPack") << GUIDE_FILE << " could not be built; no words over the browser views in this run" << LL_ENDL;
                        sBuildFailed = true;
                        return false;
                    }
                }
                guide->setUrl(url);
                return true;
            }
        }
    }
}
