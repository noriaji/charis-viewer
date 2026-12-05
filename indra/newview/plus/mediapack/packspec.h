/**
 * @file packspec.h
 * @brief Media pack (plus/mediapack, research/415): what a pack is and what it must be. Standard C++ only
 *        (tested on its own in mediapack_test.cpp).
 *
 * The browser (CEF) and the stream (VLC) halves of llplugin/ are not shipped with the viewer; they come as two packs a
 * user agrees to download. Each pack is one zip whose entries are paths below the pack's folder, all of them under
 * "llplugin/" (browser: llplugin/libcef.dll ...; stream: llplugin/plugins/... ). The viewer holds, burnt in, each pack's
 * URL, size, SHA-256 and the list of its files with their sizes (packtable.cpp): nothing the server says is believed.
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

#ifndef PLUS_MEDIAPACK_PACKSPEC_H
#define PLUS_MEDIAPACK_PACKSPEC_H

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace plus
{
    namespace mediapack
    {
        enum class Kind { Browser = 0, Stream = 1 };
        constexpr int KIND_COUNT = 2;

        // The plugin ABI this viewer asks for (research/415 5.1): the plugin message protocol, the CEF/dullahan versions and
        // the VLC version, as one number. Raised only when one of them changes, never by an ordinary viewer update. The rows
        // of kPackTable carry the same number (packtable.cpp static_asserts it), so a viewer cannot be built that asks for
        // one and names another.
        constexpr int VIEWER_PLUGIN_ABI = 1;

        struct PackFile
        {
            const char* path;   // relative, "/" between parts, below the pack folder
            uint64_t size;
        };

        struct PackSpec
        {
            Kind kind;
            int abi;
            const char* url;        // https, burnt in
            const char* fileName;   // "charis-media-<kind>-abi<N>-<version>.zip"
            uint64_t size;          // bytes of the zip
            const char* sha256;     // lower case hex of the zip
            const PackFile* files;
            size_t fileCount;
            unsigned approxMB;      // for the words the user reads (the size above is the truth)
        };

        inline const char* kindName(Kind kind)
        {
            return kind == Kind::Browser ? "browser" : "stream";
        }

        // "browser-abi1": the kind and abi of a pack (the part of its id that a viewer of that abi asks for).
        inline std::string packId(Kind kind, int abi)
        {
            return std::string(kindName(kind)) + "-abi" + std::to_string(abi);
        }

        // The first 8 digits of the zip's SHA-256: they name the folder, so that a zip made again with the same abi
        // (another hash) is another folder and never a half-replaced one.
        inline std::string hashPrefix(const PackSpec& spec)
        {
            return spec.sha256 ? std::string(spec.sha256).substr(0, 8) : std::string();
        }

        // "browser-abi1-1a2b3c4d": the folder of a pack, the name its lock and its leftovers carry.
        inline std::string packId(const PackSpec& spec)
        {
            const std::string prefix = hashPrefix(spec);
            return packId(spec.kind, spec.abi) + (prefix.size() == 8 ? "-" + prefix : std::string());
        }

        // Reads an id back: "browser-abi12-1a2b3c4d" (the hash part may be missing: the ids of before the hash was added).
        inline bool parsePackId(const std::string& id, Kind& kind, int& abi, std::string& hash8)
        {
            size_t pos = 0;
            if (id.compare(0, 11, "browser-abi") == 0)
            {
                kind = Kind::Browser;
                pos = 11;
            }
            else if (id.compare(0, 10, "stream-abi") == 0)
            {
                kind = Kind::Stream;
                pos = 10;
            }
            else
            {
                return false;
            }
            const size_t digits = id.find_first_not_of("0123456789", pos);
            const size_t end = digits == std::string::npos ? id.size() : digits;
            if (end == pos || end - pos > 6)
            {
                return false;
            }
            abi = std::atoi(id.substr(pos, end - pos).c_str());
            hash8.clear();
            if (end == id.size())
            {
                return true;
            }
            if (id[end] != '-' || id.size() != end + 9)
            {
                return false;
            }
            hash8 = id.substr(end + 1);
            for (const char c : hash8)
            {
                if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f')))
                {
                    return false;
                }
            }
            return true;
        }

        // What a name in the media-pack folder is: the pack folder itself, the unpack in progress (.tmp-<id>~<n>), the
        // folder put aside (.old-<id>~<n>), the zip (<id>.zip) or its partial (<id>.zip.part). id is empty when the name is
        // none of them (the lock files and strangers: never touched).
        enum class EntryForm { None, Pack, Tmp, Old, Zip, Part };
        inline EntryForm entryForm(const std::string& name, std::string& id)
        {
            id.clear();
            Kind k;
            int a;
            std::string h;
            if (name.size() > 6 && (name.compare(0, 5, ".tmp-") == 0 || name.compare(0, 5, ".old-") == 0))
            {
                const size_t tilde = name.find('~', 5);
                if (tilde != std::string::npos && tilde + 1 < name.size() && parsePackId(name.substr(5, tilde - 5), k, a, h))
                {
                    id = name.substr(5, tilde - 5);
                    return name[1] == 't' ? EntryForm::Tmp : EntryForm::Old;
                }
                return EntryForm::None;
            }
            auto stem = [&](const char* suffix) {
                const size_t n = std::string(suffix).size();
                return name.size() > n && name.compare(name.size() - n, n, suffix) == 0 ? name.size() - n : std::string::npos;
            };
            size_t cut = stem(".zip.part");
            if (cut != std::string::npos && parsePackId(name.substr(0, cut), k, a, h))
            {
                id = name.substr(0, cut);
                return EntryForm::Part;
            }
            cut = stem(".zip");
            if (cut != std::string::npos && parsePackId(name.substr(0, cut), k, a, h))
            {
                id = name.substr(0, cut);
                return EntryForm::Zip;
            }
            if (parsePackId(name, k, a, h))
            {
                id = name;
                return EntryForm::Pack;
            }
            return EntryForm::None;
        }

        // How an id found on the disk stands to the pack this viewer asks for (spec: its row). Stale: an older abi (no viewer
        // of this build uses it). OtherHash: the same abi made again (another SHA-256): an update, which is asked about and
        // never removed on its own. Newer: a newer viewer's pack.
        enum class IdRole { Current, Stale, OtherHash, Newer, Other };
        inline IdRole roleOfId(const std::string& id, const PackSpec& spec)
        {
            Kind kind;
            int abi = 0;
            std::string hash8;
            if (!parsePackId(id, kind, abi, hash8) || kind != spec.kind)
            {
                return IdRole::Other;
            }
            if (abi > spec.abi)
            {
                return IdRole::Newer;
            }
            if (abi < spec.abi)
            {
                return IdRole::Stale;
            }
            return hash8 == hashPrefix(spec) ? IdRole::Current : IdRole::OtherHash;
        }

        // 64 lower case hex digits.
        inline bool validSha256(const std::string& s)
        {
            if (s.size() != 64)
            {
                return false;
            }
            for (const char c : s)
            {
                if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f')))
                {
                    return false;
                }
            }
            return true;
        }

        // What the cleaner (run after the login screen is up, and after a pack was installed) does with a name in the
        // media-pack folder. kindReady: the pack of that kind this viewer asks for is Ready (an older pack is deleted only
        // then: until it is, the older pack is what the user could fall back to, and the update is asked about, not forced).
        // hasPackOk: the folder has pack.ok. PutAside: the folder is renamed and deleted (pack.ok first). Delete: removed.
        enum class CleanAction { Keep, PutAside, Delete };
        struct CleanFacts
        {
            bool hasPackOk = false;
            bool kindReady = false;
        };
        inline CleanAction cleanActionFor(EntryForm form, IdRole role, const CleanFacts& facts)
        {
            if (form == EntryForm::None || role == IdRole::Newer || role == IdRole::Other)
            {
                return CleanAction::Keep;   // not ours: a newer viewer's pack, a stranger
            }
            if (form != EntryForm::Pack)
            {
                return CleanAction::Delete;   // an unpack, a folder put aside, a zip or its partial: leftovers
            }
            if (role == IdRole::Current)
            {
                return facts.hasPackOk ? CleanAction::Keep : CleanAction::PutAside;   // a folder without pack.ok is no pack
            }
            return (role == IdRole::Stale && facts.kindReady) ? CleanAction::PutAside : CleanAction::Keep;
        }

        // An address a download may be started with: https, plain address characters only (no quote, space or backslash: the
        // address goes onto curl's command line), at most 2048. (plus/subtitle's validDownloadUrl says the same; this header
        // stands alone for its test.)
        inline bool plainHttpsUrl(const std::string& url)
        {
            if (url.size() < 9 || url.size() > 2048 || url.compare(0, 8, "https://") != 0)
            {
                return false;
            }
            for (const unsigned char c : url)
            {
                const bool plain = (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
                if (!plain && !(c != 0 && c < 0x80 && std::strchr("-._~:/?#[]@!$&'()*+,;=%", c)))
                {
                    return false;
                }
            }
            return true;
        }

        // Lower case for the comparison of names (Windows file names are case-insensitive).
        inline std::string lowerAscii(const std::string& s)
        {
            std::string out = s;
            for (char& c : out)
            {
                if (c >= 'A' && c <= 'Z')
                {
                    c = char(c - 'A' + 'a');
                }
            }
            return out;
        }

        // Name of a Windows device, with or without an extension (CON, con.txt, COM1 ...).
        inline bool windowsDeviceName(const std::string& part)
        {
            std::string base = part.substr(0, part.find('.'));
            while (!base.empty() && base.back() == ' ')
            {
                base.pop_back();
            }
            const std::string lower = lowerAscii(base);
            if (lower == "con" || lower == "prn" || lower == "aux" || lower == "nul" || lower == "conin$" || lower == "conout$")
            {
                return true;
            }
            return (lower.size() == 4 && (lower.compare(0, 3, "com") == 0 || lower.compare(0, 3, "lpt") == 0)
                    && lower[3] >= '0' && lower[3] <= '9');
        }

        // A plain relative path, the same on Windows and elsewhere (the rules of make-release-zip.py's checked_rel): "/" between
        // the parts, no drive or ':' (an alternate data stream), no leading "/", no backslash, no empty, "." or ".." part, no
        // part ending in a dot or a space (Windows drops them), no device name, no control character or non-ASCII byte (a
        // file name of a pack is plain ASCII), at most 240 bytes.
        inline bool validRelPath(const std::string& path)
        {
            if (path.empty() || path.size() > 240 || path[0] == '/')
            {
                return false;
            }
            for (const unsigned char c : path)
            {
                if (c < 0x20 || c >= 0x7f || c == ':' || c == '\\' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' || c == '|')
                {
                    return false;
                }
            }
            size_t start = 0;
            for (;;)
            {
                const size_t slash = path.find('/', start);
                const std::string part = path.substr(start, slash == std::string::npos ? std::string::npos : slash - start);
                if (part.empty() || part == "." || part == ".." || part.back() == '.' || part.back() == ' ' || windowsDeviceName(part))
                {
                    return false;
                }
                if (slash == std::string::npos)
                {
                    return true;
                }
                start = slash + 1;
            }
        }

        // A pack can be installed only when its table row is filled in and sound: an https address of plain characters, a
        // file name, a size, a hash, and a list of at most 4096 files, each a plain relative path below llplugin/, no two
        // that Windows would fold into one, no more bytes than a pack may hold (4 GiB: the zip is read as a 32-bit zip).
        // (A pack that has not been published yet has size 0.)
        inline bool published(const PackSpec& spec)
        {
            if (spec.size == 0 || spec.size >= (uint64_t(1) << 32) || !spec.url || !plainHttpsUrl(spec.url) || !spec.fileName
                || !spec.fileName[0] || !spec.sha256 || !validSha256(spec.sha256) || !spec.files || spec.fileCount == 0
                || spec.fileCount > 4096)
            {
                return false;
            }
            std::set<std::string> seen;
            for (size_t i = 0; i < spec.fileCount; ++i)
            {
                const std::string path = spec.files[i].path ? spec.files[i].path : "";
                if (!validRelPath(path) || path.compare(0, 9, "llplugin/") != 0 || !seen.insert(lowerAscii(path)).second)
                {
                    return false;
                }
            }
            return true;
        }

        // The pack.ok a finished pack folder carries (the last file written into it): what was checked, in text.
        //   CHARIS-MEDIAPACK 1
        //   abi <N>
        //   kind browser|stream
        //   sha256 <64 hex>
        //   files <count>
        //   <size> <path>      (count times)
        struct PackOk
        {
            int abi = 0;
            Kind kind = Kind::Browser;
            std::string sha256;
            std::vector<std::pair<uint64_t, std::string>> files;
        };

        inline std::string writePackOk(const PackSpec& spec)
        {
            std::string out = "CHARIS-MEDIAPACK 1\nabi " + std::to_string(spec.abi) + "\nkind " + kindName(spec.kind) + "\nsha256 " +
                              spec.sha256 + "\nfiles " + std::to_string(spec.fileCount) + "\n";
            for (size_t i = 0; i < spec.fileCount; ++i)
            {
                out += std::to_string(spec.files[i].size) + " " + spec.files[i].path + "\n";
            }
            return out;
        }

        // Reads pack.ok text with every value checked (it lives in a folder the user can write to). False for anything that
        // is not exactly what writePackOk makes: a wrong line, a bad path, a count that is not the lines, more than 4096 files.
        inline bool parsePackOk(const std::string& text, PackOk& out)
        {
            out = PackOk();
            size_t pos = 0;
            auto line = [&](std::string& l) {
                const size_t nl = text.find('\n', pos);
                if (pos >= text.size() || nl == std::string::npos)
                {
                    return false;   // every line, the last too, ends in "\n"
                }
                l = text.substr(pos, nl - pos);
                pos = nl + 1;
                return true;
            };
            auto number = [](const std::string& s, uint64_t& v) {
                if (s.empty() || s.size() > 18)
                {
                    return false;
                }
                v = 0;
                for (const char c : s)
                {
                    if (c < '0' || c > '9')
                    {
                        return false;
                    }
                    v = v * 10 + uint64_t(c - '0');
                }
                return true;
            };
            std::string l;
            uint64_t v = 0;
            if (!line(l) || l != "CHARIS-MEDIAPACK 1")
            {
                return false;
            }
            if (!line(l) || l.compare(0, 4, "abi ") != 0 || !number(l.substr(4), v) || v == 0 || v > 1000000)
            {
                return false;
            }
            out.abi = int(v);
            if (!line(l) || (l != "kind browser" && l != "kind stream"))
            {
                return false;
            }
            out.kind = l == "kind browser" ? Kind::Browser : Kind::Stream;
            if (!line(l) || l.compare(0, 7, "sha256 ") != 0 || !validSha256(l.substr(7)))
            {
                return false;
            }
            out.sha256 = l.substr(7);
            uint64_t count = 0;
            if (!line(l) || l.compare(0, 6, "files ") != 0 || !number(l.substr(6), count) || count == 0 || count > 4096)
            {
                return false;
            }
            for (uint64_t i = 0; i < count; ++i)
            {
                if (!line(l))
                {
                    return false;
                }
                const size_t sp = l.find(' ');
                uint64_t size = 0;
                if (sp == std::string::npos || !number(l.substr(0, sp), size) || !validRelPath(l.substr(sp + 1)))
                {
                    return false;
                }
                out.files.emplace_back(size, l.substr(sp + 1));
            }
            return pos == text.size();   // nothing after the list
        }

        // Does pack.ok describe exactly this table row: the same abi, kind, zip hash and files? (A pack.ok of a hash the
        // table no longer names is a pack that was replaced: not ours to run.)
        inline bool packOkMatches(const PackOk& ok, const PackSpec& spec)
        {
            if (ok.abi != spec.abi || ok.kind != spec.kind || ok.sha256 != spec.sha256 || ok.files.size() != spec.fileCount)
            {
                return false;
            }
            for (size_t i = 0; i < spec.fileCount; ++i)
            {
                if (ok.files[i].first != spec.files[i].size || ok.files[i].second != spec.files[i].path)
                {
                    return false;
                }
            }
            return true;
        }

        // The kind a plugin basename belongs to; false for a plugin that is not in a pack.
        inline bool kindOfPlugin(const std::string& basename, Kind& kind)
        {
            if (basename == "media_plugin_cef")
            {
                kind = Kind::Browser;
                return true;
            }
            if (basename == "media_plugin_libvlc")
            {
                kind = Kind::Stream;
                return true;
            }
            return false;
        }
    }
}

#endif // PLUS_MEDIAPACK_PACKSPEC_H
