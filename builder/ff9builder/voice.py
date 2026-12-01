"""Voice acting from the PC release's voice mods (KupoMail, ECHO-S 9): their latest release fetched from where its
makers publish it, its recordings named after the PS1's lines, packed into one file for the program's RomFS.

The mods are made for Memoria (the PC release's engine mod). A recording is Sounds/Voices/US/<zone>/va_<n>: line n of
the PC release's field text zone <zone>; battle/<battle>/va_<n> is line n of a battle's text. On the PS1 a field's
text is its area's (fld_findAreaItem: the DB_AREA item of GameData.fieldAreaId), the areas are the PC release's
zones (Memoria's EventEngineUtils.eventIDToMESID: field 70, the new game's, is zone 2 as the decomp's NEW_GAME_AREA),
and a line's number is the PS1 message's own: in each of both mods' zones, recordings' lengths follow the word counts
of the PS1 messages of the same numbers (r 0.55-0.91, against 0 for any renumbering tried). So a recording keeps its
numbers. A recording with a suffix (an object's, a page's, an answer's: _ID12, _P0, _2) keeps it, lower case, for
voice_hook.c to look up as Memoria does; the others under Voices/US are the battle cries, which the rules
(BattleVoiceEffects.txt: voice_rules.py) name. The mod's own scenes are voice_scripts.py's. The recordings are Ogg
Vorbis (most inside Square's AKB2 header, which is dropped), converted to IMA ADPCM for the program (voice_codec.py:
decoding Vorbis cost the Old 3DS more than it has in its heaviest scenes) (docs/voice-packs.md).

voice-<pack>.bin: "FF9VOICE", u32 3, u32 count, char name[32], char version[32], u32 convention (Pack), u32 rules
offset, size, u32 scripts offset, size, 3 spare words; then count entries {u32 key (bank << 16 | message), u32
offset, u32 size, char suffix[20] (the variant's: "_id17", "_p0", "_2", lower case)} sorted by key and suffix, then
the recordings (voice_codec.py's records; version 2 had the Ogg Vorbis streams). The bank is the area in a field,
10000 + the battle in a battle (port/game/voice_hook.c)."""
import email.utils
import os
import re
import struct
import urllib.request
import xml.etree.ElementTree as ET

CATALOG = 'https://raw.githubusercontent.com/Albeoris/Memoria/mod-catalog/MemoriaCatalog.xml'


class Pack:
    """convention: how its recordings' variants are named, as the Memoria it was made for names them (voice_hook.c):
    1 Memoria's of 2023 (va_<n>_<object>, _<page>), 2 its current one (_ID<object>, _P<page>)"""

    def __init__(self, key, name, folder, site, convention, catalog=None, url=None):
        self.key, self.name, self.folder, self.site, self.catalog, self.url = key, name, folder, site, catalog, url
        self.convention = convention


# (the order is the program's: port/3ds/voice.c's packs[] and the options' VOICE PACK choices)
PACKS = [
    Pack('kupomail', 'KupoMail', 'KupoMail', 'https://www.nexusmods.com/finalfantasy9/mods/110', 2,
         catalog='KupoMail'),
    Pack('echo-s9', 'ECHO-S 9', 'Echo-S 9', 'https://www.tsunamods.com/echo-s-9/', 1,
         url='https://download.tsunamods.com/?id=6'),
]
BY_KEY = {p.key: p for p in PACKS}


class VoiceError(Exception):
    pass


def _request(url, method='GET'):
    return urllib.request.Request(url, method=method, headers={'User-Agent': 'ff9-3ds-builder'})


class Release:
    """the latest release of a pack: where to get it, its version (the maker's, else the file's date) and size"""

    def __init__(self, pack, url, version, size, filename):
        self.pack, self.url, self.version, self.size, self.filename = pack, url, version, size, filename


def latest(pack, timeout=30):
    """the pack's current release: KupoMail from the Memoria mod catalog (what Memoria's own mod manager installs),
    ECHO-S 9 from Tsunamods' download link (its file's date stands for its version)"""
    url, version = pack.url, None
    if pack.catalog:
        with urllib.request.urlopen(_request(CATALOG), timeout=timeout) as r:
            root = ET.fromstring(r.read())
        for mod in root.iter('Mod'):
            if (mod.findtext('Name') or '').strip() == pack.catalog:
                url = (mod.findtext('DownloadUrl') or '').strip()
                ver, date = (mod.findtext('Version') or '').strip(), (mod.findtext('ReleaseDate') or '').strip()
                version = ', '.join(x for x in ('v' + ver if ver else '', date) if x)  # ("v1, 2026-07-22")
                break
        if not url:
            raise VoiceError(f'{pack.name} is not in the Memoria mod catalog any more ({CATALOG})')
    with urllib.request.urlopen(_request(url, 'HEAD'), timeout=timeout) as r:
        size = int(r.headers.get('Content-Length') or 0)
        final = r.geturl()
        disp = r.headers.get('Content-Disposition') or ''
        modified = r.headers.get('Last-Modified')
    m = re.search(r'filename="?([^";]+)', disp)
    filename = m.group(1) if m else urllib.request.unquote(final.rsplit('/', 1)[-1].split('?')[0]) or pack.key + '.7z'
    if not version:
        version = email.utils.parsedate_to_datetime(modified).strftime('%Y-%m-%d') if modified else 'unknown'
    return Release(pack, url, version, size, filename)


def fetch(release, cache_dir, log=print, progress=None, timeout=60):
    """the release's archive in cache_dir (kept there: a second build doesn't download it again)"""
    os.makedirs(cache_dir, exist_ok=True)
    safe = re.sub(r'[^A-Za-z0-9.-]+', '_', release.version)
    path = os.path.join(cache_dir, f'{release.pack.key}-{safe}.7z')
    if os.path.isfile(path) and (not release.size or os.path.getsize(path) == release.size):
        log(f'{release.pack.name} {release.version}: already downloaded ({os.path.basename(path)}).')
        return path
    log(f'Downloading {release.pack.name} {release.version} ({release.size >> 20} MB)')
    done = 0
    with urllib.request.urlopen(_request(release.url), timeout=timeout) as r, open(path + '.part', 'wb') as f:
        total = int(r.headers.get('Content-Length') or release.size or 0)
        while True:
            chunk = r.read(1 << 20)
            if not chunk:
                break
            f.write(chunk)
            done += len(chunk)
            if progress and total:
                progress(done, total)
    if release.size and done != release.size:
        raise VoiceError(f'{release.pack.name}: the download stopped at {done >> 20} of {release.size >> 20} MB')
    os.replace(path + '.part', path)
    return path


def archive_names(path):
    """the files of a pack's archive: the mod's .7z, or the web builder's .zip of the files used (prepare_web)"""
    import zipfile
    if zipfile.is_zipfile(path):
        with zipfile.ZipFile(path) as z:
            return z.namelist()
    import py7zr
    with py7zr.SevenZipFile(path) as z:
        return z.getnames()


def pack_of_archive(path):
    """which pack an archive is (by its top folder), or None"""
    tops = {n.split('/')[0] for n in archive_names(path)}
    return next((p for p in PACKS if p.folder in tops), None)


# ---- the archive ----

_VOICE = re.compile(r'(?:^|/)Sounds/Voices/US/(battle/)?(\d+)/va_(\d+)((?:_[A-Za-z0-9]+)*)(\.akb\.bytes|\.ogg)$', re.I)
SUFFIX = 20  # (bytes of an entry's suffix, its end included)


def ogg_seconds(ogg):
    """an Ogg Vorbis stream's length: its last page's granule position over the rate in its identification header"""
    last, ident = ogg.rfind(b'OggS'), ogg.find(b'\x01vorbis')
    if last < 0 or ident < 0:
        return None
    rate = struct.unpack_from('<I', ogg, ident + 12)[0]
    return struct.unpack_from('<q', ogg, last + 6)[0] / rate if rate else None


def ogg_of(data):
    """the Ogg Vorbis stream of a recording (inside an AKB2 header or not), or None"""
    at = data.find(b'OggS')
    if at < 0 or data.find(b'\x01vorbis', at, at + 64) < 0:
        return None
    return data[at:]


def record_of(data):
    """a recording as the program plays it (voice_codec.py), from a mod's file or a web copy's converted one; None if it
    is neither Ogg Vorbis nor such a record"""
    from . import voice_codec
    if voice_codec.is_record(data):
        return data
    ogg = ogg_of(data)
    if ogg is None:
        return None
    if not voice_codec.available():
        raise VoiceError('this builder can\'t convert recordings (it has no soundfile): use a copy of the pack whose '
                         'recordings are converted already (the web builder\'s)')
    try:
        return voice_codec.encode(ogg)
    except voice_codec.CodecError:
        return None


_RECORDING = re.compile(r'(?:^|/)Sounds/Voices/US/(.+)(\.akb\.bytes|\.ogg)$', re.I)
CRY_BANK = 0xFFFF  # (the battle cries' bank: message = their number in the sorted list of their names)


def select(names):
    """an archive's files the builder uses: {(battle, bank, n, suffix): line's recording}, {name: battle cry},
    BattleVoiceEffects.txt (or None), [the scenes' files]"""
    from . import voice_scripts
    voices, cries = {}, {}
    for n in names:
        m = _VOICE.search(n)
        if m:
            key = (bool(m.group(1)), int(m.group(2)), int(m.group(3)), m.group(4).lower())
            if len(key[3]) < SUFFIX and (key not in voices or m.group(5).lower() == '.ogg'):  # (the same one twice)
                voices[key] = n
            continue
        m = _RECORDING.search(n)
        if m:  # (a battle cry: Memoria's VoicePath names it, case aside, as here)
            key = m.group(1).lower()
            if key not in cries or m.group(2).lower() == '.ogg':
                cries[key] = n
    rules_file = next((n for n in names if n.lower().endswith('/battlevoiceeffects.txt') and n.count('/') == 1), None)
    return voices, cries, rules_file, voice_scripts.wanted(names)


def open_files(archive, work, wanted):
    """(read(name) -> bytes, close()) for those of an archive's files: a .zip's read where they are, a .7z's
    unpacked into work first (its blocks are solid: one pass)"""
    import zipfile
    if zipfile.is_zipfile(archive):
        z = zipfile.ZipFile(archive)
        return (lambda name: z.read(name)), z.close
    import py7zr
    with py7zr.SevenZipFile(archive) as z:
        z.extract(path=work, targets=sorted(wanted))

    def read(name):
        with open(os.path.join(work, name), 'rb') as f:
            return f.read()
    return read, (lambda: None)


def archive_version(path):
    """the release's version a web copy keeps (prepare_web: the .zip's comment), else the file's name"""
    import zipfile
    if zipfile.is_zipfile(path):
        with zipfile.ZipFile(path) as z:
            if z.comment:
                return z.comment.decode('utf-8', 'replace')
    return os.path.splitext(os.path.basename(path))[0]


def prepare_web(archive, out_path, work, log=print, version=''):
    """the web builder's copy of a pack (builder/web/build_site.py): a .zip, stored (the recordings are compressed
    already), of the files select() takes, under their own names: what convert() reads, as a browser can open it
    (Pyodide has no 7z decoder for these archives' BCJ filter). The recordings are converted here (voice_codec.py
    records, where they were Ogg Vorbis), so a browser decodes none"""
    import zipfile
    voices, cries, rules_file, script_files = select(archive_names(archive))
    recordings = set(voices.values()) | set(cries.values())
    wanted = recordings | set(script_files) | ({rules_file} if rules_file else set())
    read, close = open_files(archive, work, wanted)
    with zipfile.ZipFile(out_path, 'w', zipfile.ZIP_STORED) as z:
        z.comment = version.encode()
        for name in sorted(wanted):
            data = read(name)
            if name in recordings:
                data = record_of(data) or data  # (one that isn't a recording stays as it is: convert() leaves it out)
            z.writestr(name, data)
    close()
    log(f'{os.path.basename(out_path)}: {len(wanted)} files, {os.path.getsize(out_path) >> 20} MB.')


def convert(archive, out_path, release_version, work, log=print, progress=None, ps1=None, lang='US'):
    """the pack's recordings, battle cries' rules (voice_rules.py) and scripts (voice_scripts.py) into out_path (the
    archive unpacked in the folder work, which is left for the caller to remove); returns the recordings' count.
    lang: the release's language (voice_lang.LANGUAGES): another than US renumbers the field lines to its text
    (voice_lang.py: ps1, the discs' areas, checks the table) and leaves the mod's scenes (English) out"""
    from . import voice_lang, voice_rules, voice_scripts
    counts = {}
    if ps1 is not None and lang != 'US':
        for zone in memoria_zones():
            t = ps1.area(zone)
            if t:
                counts[zone] = struct.unpack_from('<i', t, 0)[0]
    renumber = voice_lang.Renumber(lang, counts)
    pack = pack_of_archive(archive)
    if not pack:
        raise VoiceError(f'{os.path.basename(archive)} is not a voice mod this builder knows')
    voices, cries, rules_file, script_files = select(archive_names(archive))
    log(f'Unpacking {os.path.basename(archive)}: {len(voices)} lines, {len(cries)} battle cries.')
    read, close = open_files(archive, work, set(voices.values()) | set(cries.values()) | set(script_files) |
                             ({rules_file} if rules_file else set()))
    cry_names = sorted(cries)
    files = sorted(voices.items()) + [((False, CRY_BANK, i, ''), cries[c]) for i, c in enumerate(cry_names)]
    from . import voice_codec
    # (the records into a file beside the archive's, in the order written: (offset, size) each)
    kept, bad = {}, 0
    os.makedirs(work, exist_ok=True)
    records_path = os.path.join(work, 'records.bin')
    with open(records_path, 'wb') as rf:
        for i, ((battle, bank, n, suffix), name) in enumerate(files):
            if progress:
                progress(i, len(files))
            if not battle and bank != CRY_BANK:
                n = renumber(bank, n)
                if n is None:
                    continue
            bank = 10000 + bank if battle else bank
            rec = record_of(read(name)) if bank <= 0xFFFF and n <= 0xFFFF else None
            if rec is None:
                bad += 1
                continue
            kept[(bank << 16 | n, suffix.encode())] = (rf.tell(), len(rec))
            rf.write(rec)
    rules = b''
    if rules_file:
        rules = voice_rules.compile_rules(read(rules_file).decode('utf-8-sig', 'replace'), {c: i for i, c in enumerate(cry_names)
                                                       if (CRY_BANK << 16 | i, b'') in kept}, log)
    records = open(records_path, 'rb')

    def record(at, size):
        records.seek(at)
        return records.read(size)

    def duration(area, n):  # (seconds of the recording of line n of a field area: voice_scripts' silent lines)
        got = kept.get((area << 16 | n, b''))
        return voice_codec.seconds(record(*got)) if got else None
    if renumber.bad:
        log(f'{pack.name}: areas {", ".join(map(str, sorted(renumber.bad)))} left unvoiced (their lines numbered unlike '
            f'Memoria\'s table for this language).')
    scripts = voice_scripts.build(read, script_files, log, ps1, duration) if lang == 'US' else b''
    entries = sorted(kept.items())
    head = 8 + 4 + 4 + 32 + 32 + 4 * 8
    table = head + (12 + SUFFIX) * len(entries)
    with open(out_path, 'wb') as f:
        f.write(b'FF9VOICE' + struct.pack('<II', 3, len(entries)))
        f.write(pack.name.encode()[:31].ljust(32, b'\0') + release_version.encode()[:31].ljust(32, b'\0'))
        at = table + sum(size for _, (_, size) in entries)
        f.write(struct.pack('<8I', pack.convention, at if rules else 0, len(rules),
                            at + len(rules) if scripts else 0, len(scripts), 0, 0, 0))
        at = table
        for (key, suffix), (_, size) in entries:
            f.write(struct.pack('<III', key, at, size) + suffix.ljust(SUFFIX, b'\0'))
            at += size
        for _, (at, size) in entries:
            f.write(record(at, size))
        f.write(rules)
        f.write(scripts)
    records.close()
    os.remove(records_path)
    close()
    log(f'{pack.name}: {len(entries)} recordings' + (f' ({bad} files not Ogg Vorbis, left out)' if bad else '') + '.')
    return len(entries)


def memoria_zones():
    from . import memoria_ids
    return list(memoria_ids.TEXT_ZONES)


def bin_name(pack):
    return f'voice-{pack.key}.bin'
