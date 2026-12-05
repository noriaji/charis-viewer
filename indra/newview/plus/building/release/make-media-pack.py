#!/usr/bin/env python3
"""Makes the two media plugin packs (research/415) of a checked Charis Viewer release
build: the browser pack (CEF: media_plugin_cef.dll, dullahan_host.exe, libcef.dll, the
locales ...) and the stream pack (VLC: media_plugin_libvlc.dll, libvlc*.dll, plugins/).
The viewer fetches them when the user agrees; make-release-zip.py leaves the same files
out of the release zip, so the three are the whole of the packaging step's llplugin/.
Read-only on the build folder. Nothing is uploaded: the packs go to a release of
noriaji/charis-models by hand (research/415 section 2.1, BUILDING.md "Media packs").

  python -I make-media-pack.py --build-dir DIR --out OUT --abi N --cef-version V [options]
  python -I make-media-pack.py --source-dir DIR --out OUT --abi N --cef-version V   (a test)

  --build-dir DIR     the build folder charis-build.sh made and checked (its
                      charis-release-build.txt says check=OK, the exe unchanged)
  --source-dir DIR    instead: a plain folder that holds llplugin/ and a licenses folder (a
                      test of this script; not a checked build: the output says NOT FOR
                      PUBLISHING)
  --out OUT           where the files go (made if missing; existing files are refused)
  --abi N             the plugin ABI number (research/415 section 5.1): a whole number >= 1;
                      VIEWER_PLUGIN_ABI of plus/mediapack/packspec.h must be the same
  --cef-version V     the CEF version for the file names (letters, digits, . _ -), for
                      example 139.0.40 (the same in both names)
  --commit SHA        the commit the build must be of (the stamp's commit)
  --repo OWNER/NAME   where the packs will be (default noriaji/charis-models)
  --tag TAG           the release tag they will be in (default media-<abi>)

Output, in OUT (N = abi, V = the CEF version):
  charis-media-browser-abiN-V.zip, charis-media-stream-abiN-V.zip
      The names inside are the paths under the viewer's llplugin folder with llplugin/
      kept (llplugin/libcef.dll ...), no top folder: the viewer unpacks a pack into
      media-pack/<kind>-abiN/ and the folder holds llplugin/. Sorted, fixed times, modes
      and creator, deflate level 9, no zip64: the same files give the same bytes with the
      same Python and zlib (another zlib may compress differently: the SHA-256 is of the
      file that is uploaded, so make the packs once and publish exactly those files).
      Each pack also carries its license texts as llplugin/licenses/<name> (CEF_LICENSE.txt in
      the browser pack, vlc.txt in the stream pack), taken from the licenses folder of the
      build.
  charis-media-abiN-packs.json
      per pack: abi, kind, file name, url, size, sha256, and files (path and size of each
      file in the zip)
  charis-media-abiN-kpacktable.txt
      the PackFile arrays and the PackSpec rows of kPackTable (C++, plus/mediapack/
      packtable.cpp: the file list with sizes, url, file name, size, SHA-256, approximate
      MB), in the order browser, stream. The same text is printed. With --source-dir it
      says NOT FOR PUBLISHING (and the json has "notForPublishing").

Stops before writing when the build is not a checked release build of that commit, a
name is one the viewer's validRelPath refuses (not a plain relative path: drive, leading
/, ".", "..", a name Windows changes; non-ASCII, control characters, * ? " < > |, over 240
bytes), a pack has more than 4096 files, a file is a link or resolves outside the output
folder, a name looks like a build intermediate, per-user data or a key, a text file holds a
private key, two names differ only in case, or a pack lacks a file it needs.
Exit status: 0 = made, 1 = stopped (the reason is printed), 2 = wrong arguments.
"""
import argparse
import hashlib
import importlib.util
import json
import os
import re
import sys
import zipfile

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
sys.dont_write_bytecode = True     # no __pycache__ in the source tree
from releasecommon import (DEVELOPER_ONLY, MEDIA_PACK_DIR, MEDIA_PACK_KINDS, OUTPUT_REL, PACK_LICENSES,  # noqa: E402
                           PACK_MAX_FILES, PACK_NEEDED, PACK_NEEDED_PREFIX, FileListError, checked_rel, media_pack_kind, pack_rel_ok,
                           read_file_list)

_spec = importlib.util.spec_from_file_location('make_release_zip', os.path.join(HERE, 'make-release-zip.py'))
zipmaker = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(zipmaker)
Stop = zipmaker.Stop

DEFAULT_REPO = 'noriaji/charis-models'
REPO_RE = re.compile(r'[A-Za-z0-9][A-Za-z0-9._-]*/[A-Za-z0-9][A-Za-z0-9._-]*', re.ASCII)
TAG_RE = re.compile(r'[A-Za-z0-9][A-Za-z0-9._-]*', re.ASCII)
VERSION_RE = re.compile(r'[A-Za-z0-9][A-Za-z0-9._-]*', re.ASCII)
ZIP_TIME = (2026, 1, 1, 0, 0, 0)     # the same bytes for the same files
# What a pack must hold to be of any use: releasecommon.PACK_NEEDED (the viewer's table check wants the same).


def say(text):
    print('make-media-pack: ' + text, flush=True)


def warn(text):
    print('::warning::make-media-pack: ' + text, flush=True)


def source_dir_files(root):
    """[relative name with /] of every file under root/llplugin, for --source-dir (the same exclusions as a
    release: DEVELOPER_ONLY). Links are refused later (check_items)."""
    base = os.path.join(root, MEDIA_PACK_DIR.rstrip('/'))
    if os.path.islink(base) or not os.path.isdir(base):
        raise Stop('no %s folder in %s' % (MEDIA_PACK_DIR, root))
    names = set()
    for top, dirs, files in os.walk(base):
        for n in files:
            rel = os.path.relpath(os.path.join(top, n), root).replace(os.sep, '/')
            names.add(checked_rel(rel, 'under %s' % root))
    return names - set(DEVELOPER_ONLY)


def find_license(root, name):
    """The license text name in root's licenses folder (the packaging step spells it LICENSES/ or licenses/)."""
    for d in sorted(os.listdir(root)):
        path = os.path.join(root, d, name)
        if d.lower() == 'licenses' and os.path.isfile(path):
            return path
    raise Stop('no licenses/%s in %s (it goes into the pack as %slicenses/%s)' % (name, root, MEDIA_PACK_DIR, name))


def pack_items(files, root):
    """{kind: [(source path, name in the zip)]} sorted by name: the plugin files of the list, and the license texts each
    pack carries (llplugin/licenses/<name>: CEF's BSD and third-party notices, libVLC's LGPL)."""
    packs = {k: [] for k in MEDIA_PACK_KINDS}
    for rel in files:
        kind = media_pack_kind(rel)
        if kind:
            packs[kind].append((os.path.join(root, *rel.split('/')), rel))
    for kind in MEDIA_PACK_KINDS:
        packs[kind] += [(find_license(root, n), MEDIA_PACK_DIR + 'licenses/' + n) for n in PACK_LICENSES[kind]]
        packs[kind].sort(key=lambda item: item[1].lower())
    return packs


def check_items(packs, root):
    """The names and files of every pack, before anything is written."""
    everything = [(s, n) for items in packs.values() for s, n in items]
    real = os.path.realpath(root) + os.sep
    bad = [n for s, n in everything if os.path.islink(s) or not os.path.isfile(s)
           or not os.path.realpath(s).startswith(real)]
    if bad:
        raise Stop('not plain files inside %s (missing, links or outside): %s' % (root, ', '.join(bad[:20])))
    names = [n for _, n in everything]
    badpath = [n for n in names if not pack_rel_ok(n)]
    if badpath:
        raise Stop('names the viewer would refuse (validRelPath: ASCII only, no * ? " < > |, 240 bytes at most): %s'
                   % ', '.join(badpath[:20]))
    for kind in MEDIA_PACK_KINDS:
        if len(packs[kind]) > PACK_MAX_FILES:
            raise Stop('the %s pack has %d files (the viewer takes at most %d)' % (kind, len(packs[kind]), PACK_MAX_FILES))
    odd = [n for n in names if zipmaker.BAD_NAME.search(n)]
    if odd:
        raise Stop('names that look like build intermediates, per-user data or keys: %s' % ', '.join(odd[:20]))
    lower = {}
    for n in names:
        lower.setdefault(n.lower(), []).append(n)
    clash = [v for v in lower.values() if len(v) > 1]
    if clash:
        raise Stop('names that differ only in case: %s' % clash[:10])
    for kind in MEDIA_PACK_KINDS:
        have = {n for _, n in packs[kind]}
        missing = [n for n in PACK_NEEDED[kind] if n not in have]
        prefix = PACK_NEEDED_PREFIX.get(kind)
        if prefix and not any(n.startswith(prefix) for n in have):
            missing.append(prefix + '...')
        if missing:
            raise Stop('the %s pack lacks: %s' % (kind, ', '.join(missing)))
    zipmaker.check_private_keys(everything)


def write_pack_zip(path, items):
    """items: [(source path, name)] (sorted). Written to .part, then renamed. Deflate level 9, fixed times, modes and
    creator (Unix), no zip64 (the viewer refuses it: a zip over 4 GiB fails here), no data descriptors (the sizes are
    in the local headers)."""
    part = path + '.part'
    try:
        with zipfile.ZipFile(part, 'w', zipfile.ZIP_DEFLATED, compresslevel=9, allowZip64=False) as z:
            for src, name in items:
                info = zipfile.ZipInfo(name, ZIP_TIME)
                info.compress_type = zipfile.ZIP_DEFLATED
                info.external_attr = 0o644 << 16
                info.create_system = 3
                info.file_size = os.path.getsize(src)
                # ZipFile's compresslevel= is only the default of write(); open() takes the level from the ZipInfo
                # (the private name up to Python 3.12, "compress_level" from 3.13; ZipInfo has __slots__).
                for attr in ('_compresslevel', 'compress_level'):
                    try:
                        setattr(info, attr, 9)
                    except AttributeError:
                        pass
                with open(src, 'rb') as f, z.open(info, 'w') as w:
                    while True:
                        chunk = f.read(1 << 20)
                        if not chunk:
                            break
                        w.write(chunk)
        os.replace(part, path)
    finally:
        if os.path.exists(part):
            os.remove(part)


def sha256_of(path):
    h = hashlib.sha256()
    with open(path, 'rb') as f:
        for chunk in iter(lambda: f.read(1 << 20), b''):
            h.update(chunk)
    return h.hexdigest()


def verify_pack(path, kind, items):
    """Reads the zip back: the same names in the same order, plain paths, sizes of the sources, deflate, no zip64, nothing
    else. Returns [(name, size)]. The zip is removed when it is not right."""
    problems, files = [], []
    with zipfile.ZipFile(path) as z:
        infos = [i for i in z.infolist()]
        for i in infos:
            if not pack_rel_ok(i.filename) or i.is_dir() or not i.filename.startswith(MEDIA_PACK_DIR):
                problems.append('not a plain file path under %s: %r' % (MEDIA_PACK_DIR, i.filename))
            if i.compress_type != zipfile.ZIP_DEFLATED or i.flag_bits & 0x09 or i.extra:
                problems.append('%s: not plain deflate without zip64 or descriptors' % i.filename)
            files.append((i.filename, i.file_size))
        if [n for n, _ in files] != [n for _, n in items]:
            problems.append('the names are not the expected ones (%d in the zip, %d expected)' % (len(files), len(items)))
        for (src, name), (zname, size) in zip(items, files):
            if zname == name and size != os.path.getsize(src):
                problems.append('%s: %d bytes in the zip, %d in the build' % (name, size, os.path.getsize(src)))
        bad = z.testzip()
        if bad:
            problems.append('CRC error in %s' % bad)
    if problems:
        os.remove(path)
        raise Stop('%s (%s pack): %s (removed)' % (path, kind, '; '.join(problems[:10])))
    return files


def cpp_block(kind, url, file_name, size, digest, files):
    """The PackFile array and the PackSpec row of one pack, as plus/mediapack/packtable.cpp holds them."""
    array = 'k%sFiles' % kind.capitalize()
    lines = ['constexpr PackFile %s[] = {' % array]
    lines += ['    { "%s", %du },' % (n, sz) for n, sz in files]
    lines += ['};', '']
    row = ['{ Kind::%s, VIEWER_PLUGIN_ABI,' % kind.capitalize(), '  "%s",' % url, '  "%s",' % file_name,
           '  %du, "%s",' % (size, digest), '  %s, std::size(%s), %d },' % (array, array, round(size / 2**20))]
    return '\n'.join(lines), '\n'.join('    ' + r for r in row)


def make(a):
    out = os.path.abspath(a.out)
    if a.build_dir:
        build = os.path.abspath(a.build_dir)
        output = os.path.join(build, OUTPUT_REL)
        exe, stamp = zipmaker.check_stamp(build, output, a.commit, None)
        try:
            files = read_file_list(output, exe)
        except FileListError as e:
            raise Stop(str(e))
        origin = 'build of commit %s' % stamp['commit'][:10]
        root = output
    else:
        root = os.path.abspath(a.source_dir)
        files = source_dir_files(root)
        origin = 'a plain folder (not a checked release build)'
        warn('--source-dir: not a checked release build; NOT FOR PUBLISHING (a test of this script)')
    packs = pack_items(files, root)
    if not any(packs.values()):
        raise Stop('nothing under %s' % MEDIA_PACK_DIR)
    check_items(packs, root)

    names = {k: 'charis-media-%s-abi%d-%s.zip' % (k, a.abi, a.cef_version) for k in MEDIA_PACK_KINDS}
    json_path = os.path.join(out, 'charis-media-abi%d-packs.json' % a.abi)
    table_path = os.path.join(out, 'charis-media-abi%d-kpacktable.txt' % a.abi)
    targets = [os.path.join(out, n) for n in names.values()] + [json_path, table_path]
    os.makedirs(out, exist_ok=True)
    exists = [t for t in targets if os.path.exists(t) or os.path.exists(t + '.part')]
    if exists:
        raise Stop('exists (a published pack file is never replaced; make a new abi or version): %s' % ', '.join(exists))

    base = 'https://github.com/%s/releases/download/%s' % (a.repo, a.tag)
    manifest, arrays, rows = [], [], []
    try:
        for kind in MEDIA_PACK_KINDS:
            path = os.path.join(out, names[kind])
            write_pack_zip(path, packs[kind])
            files_in = verify_pack(path, kind, packs[kind])
            size, digest, url = os.path.getsize(path), sha256_of(path), '%s/%s' % (base, names[kind])
            unpacked = sum(sz for _, sz in files_in)
            say('%s: %d files, %.0f MiB unpacked, %.0f MiB packed, sha256 %s' % (names[kind], len(files_in),
                unpacked / 2**20, size / 2**20, digest))
            entry = {'abi': a.abi, 'kind': kind, 'file': names[kind], 'url': url, 'size': size, 'sha256': digest,
                     'files': [{'path': n, 'size': sz} for n, sz in files_in]}
            if not a.build_dir:
                entry['notForPublishing'] = True
            manifest.append(entry)
            array, row = cpp_block(kind, url, names[kind], size, digest, files_in)
            arrays.append(array)
            rows.append(row)
        head = '// kPackTable (abi %d: VIEWER_PLUGIN_ABI of packspec.h must be %d), from make-media-pack.py (%s)\n' % (
            a.abi, a.abi, origin)
        if not a.build_dir:
            head = '// NOT FOR PUBLISHING: made from a plain folder, not a checked release build\n' + head
        table = head + '\n'.join(arrays) + '\nconstexpr PackSpec kPackTable[KIND_COUNT] = {\n' + '\n'.join(rows) + '\n};\n'
        with open(json_path, 'w', encoding='utf-8', newline='\n') as f:
            json.dump(manifest, f, indent=1)
            f.write('\n')
        with open(table_path, 'w', encoding='utf-8', newline='\n') as f:
            f.write(table)
    except BaseException:
        for t in targets:      # nothing half made is left to be uploaded
            for leftover in (t, t + '.part'):
                if os.path.exists(leftover):
                    os.remove(leftover)
        raise
    print(table, end='')
    say('wrote %s and %s; upload the two zips to the release %s of %s by hand, then put the table in '
        'plus/mediapack/packtable.cpp and the sizes (MB) in the README and PRIVACY.md'
        % (os.path.basename(json_path), os.path.basename(table_path), a.tag, a.repo))
    if not a.build_dir:
        say('NOT FOR PUBLISHING: made from --source-dir')
    return 0


def main():
    if hasattr(sys.stdout, 'reconfigure'):
        sys.stdout.reconfigure(encoding='utf-8', errors='replace')
    ap = argparse.ArgumentParser(description=__doc__.split('\n\n')[0])
    ap.add_argument('--build-dir')
    ap.add_argument('--source-dir')
    ap.add_argument('--out', required=True)
    ap.add_argument('--abi', required=True, type=int)
    ap.add_argument('--cef-version', required=True)
    ap.add_argument('--commit')
    ap.add_argument('--repo', default=DEFAULT_REPO)
    ap.add_argument('--tag')
    a = ap.parse_args()
    if bool(a.build_dir) == bool(a.source_dir):
        ap.error('give --build-dir or --source-dir, one of them')
    if a.abi < 1 or a.abi > 9999:
        ap.error('--abi is a whole number from 1 to 9999')
    if not VERSION_RE.fullmatch(a.cef_version):
        ap.error('--cef-version: letters, digits, . _ - only')
    if not REPO_RE.fullmatch(a.repo):
        ap.error('--repo is OWNER/NAME')
    a.tag = a.tag or 'media-%d' % a.abi
    if not TAG_RE.fullmatch(a.tag):
        ap.error('--tag: letters, digits, . _ - only')
    try:
        return make(a)
    except (Stop, ValueError, OSError) as e:
        say('STOPPED: %s' % e)
        return 1


if __name__ == '__main__':
    sys.exit(main())
