/**
 * @file mediapacksettings.cpp
 * @brief The media pack's settings window (see mediapacksettings.h): the state of the two packs, [get] / [cancel] /
 *        [remove] / [install from a file], and how the viewer asks (PlusMediaPackConsent).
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

// The window is a plus::rmlui::RmlFloater with app_settings/plus/rmlui/mediapack.rml. Per pack (ids b_* for the browser,
// s_* for music and video): _name, _line (the state's words), _bar / _fill, and the buttons _get, _cancel, _remove, _file;
// and the select "consent" (the three values of PlusMediaPackConsent). A click only notes the verb; draw() does it
// (outside RmlUi's work). The file picker is a modal dialog, so it is run from the idle list, not from draw().
//
// What a button does by the pack's state (the packs' own table is packstate.h; this window adds no state):
//   NotInstalled            [get] [from a file]         Failed       [try again] [remove] [from a file]
//   Queued .. Extracting    [cancel]                    Corrupt      [get again] [remove] [from a file]
//   Ready                   [remove]                    Removing     (nothing: the line says it)
//   Unavailable, or the viewer's own llplugin/ has it   (a line, no button)

#include "llviewerprecompiledheaders.h"

#include "mediapacksettings.h"

#include "mediapack.h"
#include "mediapackparts.h"
#include "mediapackui.h"
#include "mediapackverbs.h"
#include "mediapacktext.h"

#include "plus/plus.h"
#include "plus/rmlui/rmlfloater.h"
#include "plus/rmlui/rmlhost.h"
#include "plus/safemode/safemode.h"

#include "llfilepicker.h"
#include "llfloaterreg.h"
#include "lluictrl.h"
#include "llviewermenufile.h"

namespace plus
{
    namespace mediapack
    {
        namespace ui
        {
            namespace
            {
                constexpr char FLOATER_NAME[] = "plus_mediapack";

                // The id prefix of a kind in the document.
                const char* prefixOf(int i)
                {
                    return i == 0 ? "b_" : "s_";
                }

                struct PackView
                {
                    std::string name;
                    std::string line;
                    std::string get_label;
                    bool show_get = false;
                    bool show_cancel = false;
                    bool show_remove = false;
                    bool show_file = false;
                    bool show_bar = false;
                    int percent = 0;
                    bool operator==(const PackView&) const = default;
                };

                PackView viewOf(int i, const text::Sig& sig, const parts::Notice& notice)
                {
                    PackView view;
                    const Kind kind = Kind(i);
                    LLStringUtil::format_map_t args;
                    args["[NAME]"] = text::kindWords(kind);
                    args["[SIZE]"] = text::sizeMB(i == 0, i == 1);
                    view.name = text::get("pack_name", args);
                    if (shippedPlugin(kind))
                    {
                        view.line = text::get("st_shipped");
                        return view;
                    }
                    const State s = State(sig.state[i]);
                    view.line = notice.active() ? notice.text() : text::stateLine(kind);
                    view.show_bar = s == State::Downloading || s == State::Extracting;
                    view.percent = sig.percent[i];
                    view.show_cancel = isInProgress(s);
                    view.show_get = s == State::NotInstalled || s == State::Failed || s == State::Corrupt;
                    view.get_label = text::get(s == State::Failed ? "s_retry" : s == State::Corrupt ? "s_reget" : "s_get");
                    view.show_remove = s == State::Ready || s == State::Failed || s == State::Corrupt;
                    view.show_file = s == State::NotInstalled || s == State::Failed || s == State::Corrupt;
                    return view;
                }

                class MediaPackFloater : public plus::rmlui::RmlFloater
                {
                    friend class ::LLFloaterReg;

                public:
                    ~MediaPackFloater() override
                    {
                        closeDocument();
                    }

                    void draw() override
                    {
                        runVerb();
                        refresh();
                        RmlFloater::draw();
                    }

                protected:
                    void afterLoad(Rml::ElementDocument& document) override
                    {
                        LLRmlView* view = host();
                        if (!view)
                        {
                            return;
                        }
                        for (int i = 0; i < KIND_COUNT; ++i)
                        {
                            for (const char* suffix : { "get", "cancel", "remove", "file" })
                            {
                                view->listen(document.GetElementById(std::string(prefixOf(i)) + suffix), "click");
                            }
                        }
                        view->listen(document.GetElementById("consent"), "change");
                        mHaveSig = false;
                        mApply = true;
                        mShownConsent = -1;     // the select is filled in the first beforeUpdate()
                    }

                    void beforeUpdate() override
                    {
                        LLRmlView* view = host();
                        Rml::ElementDocument* document = view ? view->getDocument() : nullptr;
                        if (!document)
                        {
                            return;
                        }
                        if (mApply)
                        {
                            mApply = false;
                            for (int i = 0; i < KIND_COUNT; ++i)
                            {
                                const std::string p = prefixOf(i);
                                const PackView& v = mViews[i];
                                parts::setText(parts::byId(document, (p + "name").c_str()), v.name);
                                parts::setText(parts::byId(document, (p + "line").c_str()), v.line);
                                parts::setBar(parts::byId(document, (p + "bar").c_str()), parts::byId(document, (p + "fill").c_str()),
                                              v.show_bar, v.percent);
                                parts::setButton(parts::byId(document, (p + "get").c_str()), v.show_get, true, v.get_label);
                                parts::setButton(parts::byId(document, (p + "cancel").c_str()), v.show_cancel, true, std::string());
                                parts::setButton(parts::byId(document, (p + "remove").c_str()), v.show_remove, true, std::string());
                                parts::setButton(parts::byId(document, (p + "file").c_str()), v.show_file, true, std::string());
                            }
                        }
                        if (mShownConsent != mConsent)
                        {
                            mShownConsent = mConsent;
                            if (auto* box = rmlui_dynamic_cast<Rml::ElementFormControlSelect*>(parts::byId(document, "consent")))
                            {
                                const std::vector<plus::rmlui::SelectOption> options = {
                                    { "0", getString("consent_ask") },
                                    { "1", getString("consent_auto") },
                                    { "2", getString("consent_never") },
                                };
                                mFillingConsent = true;
                                plus::rmlui::fillSelect(*box, options, std::to_string(mConsent));
                                mFillingConsent = false;
                            }
                        }
                    }

                    // In RmlUi's event: only what was asked is noted.
                    void onEvent(Rml::Event& event) override
                    {
                        const Rml::Element* element = event.GetCurrentElement();
                        if (!element)
                        {
                            return;
                        }
                        const std::string id = element->GetId();
                        if (event.GetId() == Rml::EventId::Change && id == "consent")
                        {
                            if (mFillingConsent)
                            {
                                return;     // the window fills the box: its change events are not the user's
                            }
                            if (auto* box = rmlui_dynamic_cast<const Rml::ElementFormControlSelect*>(element))
                            {
                                const std::string value = box->GetValue();
                                mAskedConsent = value == "1" ? 1 : value == "2" ? 2 : value == "0" ? 0 : -1;
                            }
                            return;
                        }
                        if (event.GetId() != Rml::EventId::Click || plus::rmlui::isElementDisabled(element) || id.size() < 3)
                        {
                            return;
                        }
                        const int i = id[0] == 'b' ? 0 : id[0] == 's' ? 1 : -1;
                        const std::string what = id.substr(2);
                        if (i < 0)
                        {
                            return;
                        }
                        mVerbKind = Kind(i);
                        mVerb = what == "get" ? Verb::Get : what == "cancel" ? Verb::Cancel : what == "remove" ? Verb::Remove
                              : what == "file" ? Verb::File : Verb::None;
                    }

                private:
                    enum class Verb { None, Get, Cancel, Remove, File };

                    explicit MediaPackFloater(const LLSD& key) : RmlFloater(key) {}

                    void runVerb()
                    {
                        if (mAskedConsent >= 0)
                        {
                            const int asked = mAskedConsent;
                            mAskedConsent = -1;
                            setConsent(asked == 1 ? Consent::Auto : asked == 2 ? Consent::Never : Consent::Ask);
                            mHaveSig = false;
                        }
                        const Verb verb = mVerb;
                        const Kind kind = mVerbKind;
                        mVerb = Verb::None;
                        switch (verb)
                        {
                        case Verb::Get:
                            refuse(kind, startInstall(kind));
                            break;
                        case Verb::Cancel:
                            cancel(kind);
                            break;
                        case Verb::Remove:
                            refuse(kind, startRemove(kind));
                            break;
                        case Verb::File:
                            installFromPickedFile(kind);
                            break;
                        case Verb::None:
                            break;
                        }
                    }

                    // The picker runs on its own thread (the main thread is not stopped by the dialog); its answer comes back here
                    // with the kind and the window's handle (the window may be gone by then). The pack checks the file as it checks a
                    // download. The dialog shows all files: the picker has no filter for zips, and the pack's checks (size, SHA-256,
                    // the file list) are the real ones. One dialog at a time (the flag is cleared by an answer and by a cancel).
                    void installFromPickedFile(Kind kind)
                    {
                        static bool sPicking = false;
                        if (sPicking)
                        {
                            return;
                        }
                        sPicking = true;
                        const LLHandle<LLFloater> handle = getHandle();
                        LLFilePickerReplyThread::startPicker(
                            [kind, handle](const std::vector<std::string>& files, LLFilePicker::ELoadFilter, LLFilePicker::ESaveFilter)
                            {
                                sPicking = false;
                                if (files.empty())
                                {
                                    return;
                                }
                                if (!startInstallFromFile(kind, files.front()))
                                {
                                    if (auto* window = dynamic_cast<MediaPackFloater*>(handle.get()))
                                    {
                                        window->refuse(kind, false);
                                    }
                                }
                            },
                            LLFilePicker::FFLOAD_ALL, false,
                            [](const std::vector<std::string>&, LLFilePicker::ELoadFilter, LLFilePicker::ESaveFilter)
                            {
                                sPicking = false;
                            });
                    }

                    // A verb the pack did not take: a few words in the pack's line instead of nothing.
                    void refuse(Kind kind, bool taken)
                    {
                        if (!taken)
                        {
                            mNotice[int(kind)].raise(text::get("refused"));
                            mHaveSig = false;
                        }
                    }

                    void refresh()
                    {
                        for (parts::Notice& notice : mNotice)
                        {
                            if (notice.expired())
                            {
                                mHaveSig = false;
                            }
                        }
                        const text::Sig sig = text::signature();
                        if (mHaveSig && sig == mSig)
                        {
                            return;
                        }
                        mSig = sig;
                        mHaveSig = true;
                        bool differs = false;
                        for (int i = 0; i < KIND_COUNT; ++i)
                        {
                            PackView view = viewOf(i, sig, mNotice[i]);
                            if (!(view == mViews[i]))
                            {
                                mViews[i] = std::move(view);
                                differs = true;
                            }
                        }
                        if (sig.consent != mConsent)
                        {
                            mConsent = sig.consent;
                            differs = true;
                        }
                        if (differs)
                        {
                            mApply = true;
                            if (LLRmlView* view = host())
                            {
                                view->markDirty();
                            }
                        }
                    }

                    text::Sig mSig;
                    bool mHaveSig = false;
                    PackView mViews[KIND_COUNT];
                    parts::Notice mNotice[KIND_COUNT];
                    bool mFillingConsent = false;   // the window is filling the select: its change events are not the user's
                    int mConsent = 0;           // the setting as the select should show it
                    int mShownConsent = -1;     // ... as it shows it (-1: not filled yet)
                    int mAskedConsent = -1;     // the user's choice, to be saved in draw()
                    bool mApply = false;
                    Verb mVerb = Verb::None;
                    Kind mVerbKind = Kind::Browser;
                };

                void openFromPreferences(LLUICtrl*, const LLSD&)
                {
                    openSettings();
                }
            }

            void registerSettings()
            {
                if (!plus::safemode::active())
                {
                    LLFloaterReg::add(FLOATER_NAME, "floater_plus_mediapack.xml",
                                      (LLFloaterBuildFunc)&LLFloaterReg::build<MediaPackFloater>);
                }
                LLUICtrl::CommitCallbackRegistry::defaultRegistrar().add("Plus.MediaPack.Open", &openFromPreferences);
            }

            void openSettings()
            {
                if (LLFloaterReg::isRegistered(FLOATER_NAME))
                {
                    LLFloaterReg::showInstance(FLOATER_NAME);
                }
                else
                {
                    LL_INFOS("MediaPack") << "The media parts window is not available (safe mode)" << LL_ENDL;
                }
            }
        }
    }
}
