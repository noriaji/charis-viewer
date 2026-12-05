/**
 * @file packzip.h
 * @brief Media pack (plus/mediapack, research/415 2.2 and 4.3): reading the pack's zip and unpacking it, with every check.
 *        Standard C++ only (the inflate is handed in: zlib in the viewer, a stand-in in mediapack_test.cpp).
 *
 * Nothing in the zip is believed. The zip as a whole is already pinned by its SHA-256, and still: the list of entries
 * must be exactly the list of files the viewer was built with (same names, same sizes, none more, none less, no name
 * twice in any case), every name must be a plain relative path, the data of an entry must lie inside the file and not
 * overlap another, a file is written only to a name from the list and only into a folder this run made, its length must be
 * what the list says and its CRC-32 what the zip says. Zip64, encryption and any method but stored and deflate are refused
 * (the packs are made by make-media-pack.py with the plain zip of Python).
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

#ifndef PLUS_MEDIAPACK_PACKZIP_H
#define PLUS_MEDIAPACK_PACKZIP_H

#include "packspec.h"
#include "../subtitle/translatearchive.h"   // pathOf(), openFile(): a path from UTF-8, fopen on the wide path

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <map>
#include <string>
#include <system_error>
#include <vector>

#ifdef _WIN32
#include <io.h>
#endif

namespace plus
{
    namespace mediapack
    {
        struct ZipEntry
        {
            std::string name;
            uint16_t method = 0;     // 0 stored, 8 deflate
            uint32_t crc = 0;
            uint64_t compSize = 0;
            uint64_t rawSize = 0;
            uint64_t localOffset = 0;
            bool isDir = false;
        };

        // Gives the compressed bytes of one entry (up to its compSize, then 0) to an inflater.
        using ZipRead = std::function<size_t(uint8_t*, size_t)>;
        // Takes the unpacked bytes; false stops (a full disk, a cancel).
        using ZipSink = std::function<bool(const uint8_t*, size_t)>;
        // Inflates a raw deflate stream of compSize bytes to exactly rawSize bytes (false and a reason otherwise).
        using ZipInflate = std::function<bool(const ZipRead&, uint64_t compSize, uint64_t rawSize, const ZipSink&, std::string&)>;

        namespace zipdetail
        {
            inline bool seek(std::FILE* f, uint64_t pos)
            {
#ifdef _WIN32
                return _fseeki64(f, int64_t(pos), SEEK_SET) == 0;
#else
                return fseeko(f, off_t(pos), SEEK_SET) == 0;
#endif
            }

            inline uint16_t u16(const uint8_t* p) { return uint16_t(p[0] | (p[1] << 8)); }
            inline uint32_t u32(const uint8_t* p) { return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24); }

            inline uint32_t crcUpdate(uint32_t crc, const uint8_t* data, size_t n)
            {
                static const std::vector<uint32_t> table = [] {
                    std::vector<uint32_t> t(256);
                    for (uint32_t i = 0; i < 256; ++i)
                    {
                        uint32_t c = i;
                        for (int k = 0; k < 8; ++k)
                        {
                            c = (c & 1) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
                        }
                        t[i] = c;
                    }
                    return t;
                }();
                crc = ~crc;
                for (size_t i = 0; i < n; ++i)
                {
                    crc = table[(crc ^ data[i]) & 0xff] ^ (crc >> 8);
                }
                return ~crc;
            }
        }

        // Reads the central directory of the zip in f (fileSize bytes long). False and a reason for anything that is not a
        // plain zip of the kind the packs are.
        inline bool readZipDirectory(std::FILE* f, uint64_t fileSize, std::vector<ZipEntry>& out, uint64_t& dirOffset, std::string& err)
        {
            using namespace zipdetail;
            out.clear();
            if (fileSize < 22 || fileSize > (uint64_t(1) << 32) - 2)
            {
                err = "the zip is too small or too large";
                return false;
            }
            // the end record: the last 22 bytes, or up to 64 KiB further back when there is a comment. It must end the file
            // exactly (a comment of the stated length), so that a second record hidden in a comment is not the one read.
            const uint64_t tail = std::min<uint64_t>(fileSize, 22 + 65535);
            std::vector<uint8_t> buf(static_cast<size_t>(tail));
            if (!seek(f, fileSize - tail) || std::fread(buf.data(), 1, buf.size(), f) != buf.size())
            {
                err = "cannot read the end of the zip";
                return false;
            }
            size_t eocd = buf.size();
            for (size_t i = buf.size() - 22 + 1; i-- > 0;)
            {
                if (u32(&buf[i]) == 0x06054b50u && i + 22 + u16(&buf[i + 20]) == buf.size())
                {
                    eocd = i;
                    break;
                }
            }
            if (eocd == buf.size())
            {
                err = "no end record in the zip";
                return false;
            }
            const uint8_t* e = &buf[eocd];
            const uint16_t disk = u16(e + 4), cdDisk = u16(e + 6), here = u16(e + 8), total = u16(e + 10);
            const uint32_t cdSize = u32(e + 12), cdOffset = u32(e + 16);
            if (disk != 0 || cdDisk != 0 || here != total || total == 0xFFFF || cdSize == 0xFFFFFFFFu || cdOffset == 0xFFFFFFFFu)
            {
                err = "a zip in parts or a zip64 is not accepted";
                return false;
            }
            if (uint64_t(cdOffset) + cdSize != fileSize - tail + eocd)
            {
                err = "the central directory does not end where the end record starts";
                return false;
            }
            std::vector<uint8_t> cd(cdSize);
            if (!seek(f, cdOffset) || (cdSize && std::fread(cd.data(), 1, cd.size(), f) != cd.size()))
            {
                err = "cannot read the central directory";
                return false;
            }
            size_t pos = 0;
            for (uint16_t i = 0; i < total; ++i)
            {
                if (pos + 46 > cd.size() || u32(&cd[pos]) != 0x02014b50u)
                {
                    err = "a bad entry in the central directory";
                    return false;
                }
                const uint8_t* p = &cd[pos];
                ZipEntry z;
                const uint16_t flags = u16(p + 8);
                z.method = u16(p + 10);
                z.crc = u32(p + 16);
                const uint32_t comp = u32(p + 20), raw = u32(p + 24);
                const uint16_t nameLen = u16(p + 28), extraLen = u16(p + 30), commentLen = u16(p + 32), diskStart = u16(p + 34);
                const uint32_t local = u32(p + 42);
                if (pos + 46 + nameLen + extraLen + commentLen > cd.size())
                {
                    err = "an entry runs over the central directory";
                    return false;
                }
                if ((flags & 0x0001) || (flags & 0x0040) || diskStart != 0 || comp == 0xFFFFFFFFu || raw == 0xFFFFFFFFu || local == 0xFFFFFFFFu
                    || (z.method != 0 && z.method != 8) || (z.method == 0 && comp != raw))
                {
                    err = "an entry that is encrypted, in zip64 or of an unsupported method";
                    return false;
                }
                z.name.assign(reinterpret_cast<const char*>(p + 46), nameLen);
                z.compSize = comp;
                z.rawSize = raw;
                z.localOffset = local;
                if (!z.name.empty() && z.name.back() == '/')
                {
                    z.isDir = true;
                    z.name.pop_back();
                    if (raw != 0 || comp != 0)
                    {
                        err = "a folder entry with data";
                        return false;
                    }
                }
                if (!validRelPath(z.name))
                {
                    err = "a name in the zip is not a plain relative path";
                    return false;
                }
                out.push_back(std::move(z));
                pos += 46 + nameLen + extraLen + commentLen;
            }
            if (pos != cd.size())
            {
                err = "bytes after the entries of the central directory";
                return false;
            }
            dirOffset = cdOffset;
            return true;
        }

        // The entries are exactly the files the viewer was built with: the same names (compared as written and, so that
        // Windows cannot fold two into one, in lower case), the same sizes, none more, none less. Folder entries are ignored.
        inline bool checkEntriesAgainstFiles(const std::vector<ZipEntry>& entries, const PackFile* files, size_t fileCount, std::string& err)
        {
            std::map<std::string, uint64_t> want;
            std::map<std::string, std::string> lowerSeen;   // lower-cased name -> the name as listed
            for (size_t i = 0; i < fileCount; ++i)
            {
                if (!validRelPath(files[i].path) || !want.emplace(files[i].path, files[i].size).second
                    || !lowerSeen.emplace(lowerAscii(files[i].path), files[i].path).second)
                {
                    err = std::string("the file list of the viewer is not usable: ") + files[i].path;
                    return false;
                }
            }
            std::map<std::string, bool> got;
            for (const ZipEntry& z : entries)
            {
                if (z.isDir)
                {
                    continue;
                }
                const auto it = want.find(z.name);
                if (it == want.end())
                {
                    err = "a file in the zip that is not on the list: " + z.name;
                    return false;
                }
                if (it->second != z.rawSize)
                {
                    err = "a file in the zip has another size than the list says: " + z.name;
                    return false;
                }
                if (!got.emplace(z.name, true).second)
                {
                    err = "a name twice in the zip: " + z.name;
                    return false;
                }
            }
            if (got.size() != want.size())
            {
                err = "the zip lacks files of the list";
                return false;
            }
            return true;
        }

        // Unpacks the files of f (opened for reading; the caller has hashed it) into destRoot, which must be a folder this run
        // has just made and that is empty. Every file is
        // written as destRoot/<name> (the names were checked by readZipDirectory and checkEntriesAgainstFiles); the folders
        // above it are made as they are needed. progress (when given) counts the bytes written; stop (when given) ends the
        // work between two pieces. False and a reason on any failure; the caller removes destRoot.
        inline bool extractZip(std::FILE* f, uint64_t dirOffset, const std::vector<ZipEntry>& entries, const std::filesystem::path& destRoot,
                               const ZipInflate& inflate, const std::atomic<bool>* stop, std::atomic<uint64_t>* progress, std::string& err)
        {
            using namespace zipdetail;
            namespace fs = std::filesystem;
            std::vector<const ZipEntry*> order;
            for (const ZipEntry& z : entries)
            {
                if (!z.isDir)
                {
                    order.push_back(&z);
                }
            }
            std::sort(order.begin(), order.end(), [](const ZipEntry* a, const ZipEntry* b) { return a->localOffset < b->localOffset; });
            uint64_t prevEnd = 0;
            std::vector<uint8_t> piece(1 << 20);
            for (const ZipEntry* z : order)
            {
                if (stop && stop->load())
                {
                    err = "cancelled";
                    return false;
                }
                uint8_t head[30];
                if (z->localOffset < prevEnd || !seek(f, z->localOffset) || std::fread(head, 1, 30, f) != 30 || u32(head) != 0x04034b50u)
                {
                    err = "a bad local header for " + z->name;
                    return false;
                }
                const uint16_t nameLen = u16(head + 26), extraLen = u16(head + 28);
                if (u16(head + 8) != z->method || nameLen != z->name.size() || (u16(head + 6) & 0x0001))
                {
                    err = "the local header differs from the central directory for " + z->name;
                    return false;
                }
                std::string localName(nameLen, '\0');
                if (std::fread(&localName[0], 1, nameLen, f) != nameLen || localName != z->name + (z->isDir ? "/" : ""))
                {
                    err = "the local name differs from the central directory for " + z->name;
                    return false;
                }
                const uint64_t dataStart = z->localOffset + 30 + nameLen + extraLen;
                const uint64_t dataEnd = dataStart + z->compSize;
                if (dataEnd > dirOffset)
                {
                    err = "the data of " + z->name + " runs into the central directory";
                    return false;
                }
                prevEnd = dataEnd;
                if (!seek(f, dataStart))
                {
                    err = "cannot reach the data of " + z->name;
                    return false;
                }

                const fs::path dest = destRoot / subtitle::pathOf(z->name);   // "/" parts: the path class folds them
                std::error_code ec;
                fs::create_directories(dest.parent_path(), ec);
                if (ec || fs::exists(dest, ec))
                {
                    err = "cannot make the place for " + z->name + " (or it is there already)";
                    return false;
                }
                std::FILE* out = subtitle::openFile(dest, true);
                if (!out)
                {
                    err = "cannot write " + z->name;
                    return false;
                }
                uint64_t left = z->compSize;
                uint64_t written = 0;
                uint32_t crc = 0;
                bool diskError = false;
                const ZipRead read = [&](uint8_t* p, size_t max) -> size_t {
                    const size_t want = size_t(std::min<uint64_t>(left, max));
                    const size_t got = want ? std::fread(p, 1, want, f) : 0;
                    left -= got;
                    return got;
                };
                const ZipSink sink = [&](const uint8_t* p, size_t n) {
                    if (stop && stop->load())
                    {
                        return false;
                    }
                    if (written + n > z->rawSize)
                    {
                        return false;   // more than the list says: stop before it is written
                    }
                    if (std::fwrite(p, 1, n, out) != n)
                    {
                        diskError = true;
                        return false;
                    }
                    written += n;
                    crc = crcUpdate(crc, p, n);
                    if (progress)
                    {
                        progress->fetch_add(n);
                    }
                    return true;
                };
                bool ok = false;
                std::string why;
                if (z->method == 0)
                {
                    ok = true;
                    for (;;)
                    {
                        const size_t got = read(piece.data(), piece.size());
                        if (got == 0)
                        {
                            break;
                        }
                        if (!sink(piece.data(), got))
                        {
                            ok = false;
                            break;
                        }
                    }
                }
                else
                {
                    ok = inflate && inflate(read, z->compSize, z->rawSize, sink, why);
                }
                const bool closed = std::fclose(out) == 0;
                if (stop && stop->load())
                {
                    err = "cancelled";
                    return false;
                }
                if (!ok || !closed || diskError)
                {
                    err = (diskError || !closed ? "cannot write " : "cannot unpack ") + z->name + (why.empty() ? "" : " (" + why + ")");
                    return false;
                }
                std::error_code sizeError;
                if (written != z->rawSize || crc != z->crc || fs::file_size(dest, sizeError) != z->rawSize || sizeError)
                {
                    err = "the unpacked " + z->name + " is not the file the zip describes";
                    return false;
                }
            }
            return true;
        }
    }
}

#endif // PLUS_MEDIAPACK_PACKZIP_H
