"""A voice mod's own scenes: its field event scripts and its field text, for the program to use in place of the
PS1's (port/game/voice_scenes.c), so the lines the mod adds or rewrites show as its recordings say them.

- Scripts: the PC release's field scripts (StreamingAssets/.../eventengine/eventbinary/field/us/<name>.eb.bytes)
  are the PS1's own format, byte for byte where nobody changed them (ECHO-S 9's 817: 794 identical to the PS1's).
  A mod changes a few: longer or added WAITs, added message ops, added functions; every opcode they use is one the
  PS1's scripts use too. Each is named as Memoria's FF9DBAll.EventDB names the field (memoria_fields.py); the ones
  that differ from the PS1's are kept.
- Text: a zone's .mes (FF9_Data/embeddedasset/text/us/field/<zone>.mes) is the field area's text in Memoria's markup.
  Its lines are numbered as Memoria's FF9TextTool.ExtractSentense numbers them: [TXID=n] sets the next number, each
  [STRT= starts a line; that is the PS1 area's message numbering (ECHO-S 9's untouched 42.mes: 152 lines, the PS1
  area 152 messages; KupoMail's 2.mes 385 = 385). A line the mod left as it was keeps the PS1's bytes; one it changed
  or added is converted (TAGS, CHARS: read off the 22470 lines that match the PS1's in both mods), its window's width
  measured with the PS1 font as the game measures it (msg_measureLine: 1 + the glyph's advance per character, names
  and numbers added at run time through TEXT_LINE_WIDTHS).

The section (voice.py's scripts section): "FF9SCENE", u32 1, u32 scripts, u32 areas; then scripts entries {u32 field,
u32 offset, u32 size}, areas entries {u32 area, u32 offset, u32 size} (offsets from the section's start), then the
data: a script as the .eb, an area's text as the PS1's (s32 count, count x {u32 lines << 28 | width << 16 | header,
u32 lines << 16 | text}, offsets from the entries' start, then each message's header codes and its text)."""
import os
import re
import struct

from .memoria_fields import EVENT_FIELDS

_EB = re.compile(r'(?:^|/)StreamingAssets/Assets/Resources/commonasset/eventengine/eventbinary/field/us/([a-z0-9_]+)'
                 r'\.eb\.bytes$', re.I)
_MES = re.compile(r'(?:^|/)FF9_Data/embeddedasset/text/us/field/(\d+)\.mes$', re.I)


def wanted(names):
    """the archive's files build() reads"""
    return [n for n in names if _EB.search(n) or _MES.search(n)]


# ---- the text ----

TEXT_ESC, TEXT_NEWLINE, TEXT_PAGE, TEXT_END = 0xF9, 0xF7, 0xFE, 0xFF
# argument bytes of the escape codes (decomp docs/text-codes.md)
ESC_ARGS = {0x00: 1, 0x01: 1, 0x02: 1, 0x03: 4, 0x06: 2, 0x07: 2, 0x0E: 1, 0x0F: 1, 0x40: 1, 0x41: 1, 0x43: 1,
            0x44: 1, 0x49: 1, 0x4A: 1, 0x4B: 1, 0x4C: 1, 0x4D: 1, 0x4E: 1, 0x4F: 2, 0x5F: 6, 0x70: 1}
ESC_ARGS.update({c: 1 for c in range(0x68, 0x70)})

# Memoria's characters -> the game's codes (the font: decomp tools/ff9text.py CHARMAP)
CHARS = {' ': 0x0F, '!': 0x2B, '#': 0xAD, '%': 0x0E, '&': 0x4F, '(': 0x2A, ')': 0x4A, '*': 0x0D, '+': 0x0A,
         ',': 0x4B, '-': 0x0B, '.': 0x2F, '/': 0x4C, ':': 0x2E, ';': 0xAF, '<': 0x8B, '=': 0x0C, '>': 0x8C,
         '?': 0x2C, '§': 0x8A, '×': 0x88, '‘': 0xAC, '’': 0x7E, "'": 0x7E, '“': 0x2D, '"': 0x2D, '”': 0x7F,
         '※': 0xAE, '←': 0x8D, '↑': 0x8F, '→': 0x86, '∞': 0x92, '∴': 0x83, '─': 0xA4, '□': 0x91, '△': 0x90,
         '★': 0xA6, '♥': 0x93, '♦': 0x89, '♪': 0x85, '【': 0x82, '】': 0x81, '〜': 0x4E, '～': 0x4E, '~': 0x4E,
         '_': 0x80, ']': 0x81, '[': 0x82, '·': 0x4D, '\n': TEXT_NEWLINE}
CHARS.update({str(i): i for i in range(10)})
CHARS.update({chr(ord('A') + i): 0x10 + i for i in range(26)})
CHARS.update({chr(ord('a') + i): 0x30 + i for i in range(26)})
CHARS.update({c: 0x50 + i for i, c in enumerate('ÀÁÂÄÈÉÊËÌÍÎÏÒÓÔÖÙÚÛÜàáâäèéêëìíîïòóôöùúûüÇÑçñŒß')})
SUBST = {'…': '...', '–': '-', '—': '-', ' ': ' ', '\r': ''}

NAMES = {'ZDNE': 0x10, 'VIVI': 0x11, 'DGGR': 0x12, 'STNR': 0x13, 'FRYA': 0x14, 'QUIN': 0x15, 'EIKO': 0x16,
         'AMRT': 0x17, 'PTY1': 0x18, 'PTY2': 0x19, 'PTY3': 0x1A, 'PTY4': 0x1B}
COLOURS = {'C8C8C8': 0x20, '909090': 0x22, 'D06050': 0x23, 'C8B040': 0x24, '68C0D8': 0x25, 'B880E0': 0x26,
           '78C840': 0x27}
TAILS = {'LOR': 0x50, 'LOL': 0x51, 'UPR': 0x52, 'UPL': 0x53, 'LOC': 0x54, 'UPC': 0x55, 'LORF': 0x58,
         'LOLF': 0x59, 'UPRF': 0x5A, 'UPLF': 0x5B, 'DEFT': 0x5C}
BUTTONS = {'CIRCLE': 0, 'CROSS': 1, 'TRIANGLE': 2, 'SQUARE': 3, 'L1': 4, 'R1': 5, 'L2': 6, 'R2': 7, 'START': 8,
           'SELECT': 9}
DPAD = {'PAD': 0x2F, 'UP': 0x3A, 'DOWN': 0x3B, 'LEFT': 0x3C, 'RIGHT': 0x3D}


class MesError(Exception):
    pass


def parse_mes(text):
    """{number: line} as Memoria's FF9TextTool.ExtractSentense reads a .mes"""
    table = {}
    blocks = text.split('[TXID=')
    for i, b in enumerate(blocks):
        if not b:
            continue
        n = 0
        if i > 0 or text.startswith('[TXID='):
            e = b.index(']')
            n = int(b[:e])
            b = b[e + 1:]
        for s in b.split('[STRT=')[1:]:
            table[n] = '[STRT=' + s
            n += 1
    return table


def _esc(op, *args):
    return bytes([TEXT_ESC, op] + [a & 0xFF for a in args])


def _ints(v):
    return [int(x) for x in v.split(',') if x.strip()]


def mes_tokens(line):
    """[(tag, value) or (None, character)]"""
    out, i = [], 0
    while i < len(line):
        if line[i] == '[':
            m = re.match(r'\[(/?[A-Za-z]{1,4}|[0-9A-F]{6})(?:=([^\]]*))?\]', line[i:])
            if m:
                out.append((m.group(1), m.group(2)))
                i += m.end()
                if m.group(1) == 'MOBI' and line[i:i + 1] == ' ' and line[i + 1:i + 2] in ('!', '?', '.', ','):
                    i += 1  # (the PC's space before the punctuation after a phone's button icon)
                continue
        ch = SUBST.get(line[i], line[i])
        out.extend((None, c) for c in ch)
        i += 1
    return out


HEADER_TAGS = {'TAIL', 'OFFT', 'PCHC', 'PCHM', 'MPOS', 'NANI'}


def convert_line(line, advances):
    """a .mes line -> (header codes, text, width, lines) in the PS1's encoding; MesError on what it can't say"""
    head, text = bytearray(), bytearray()
    masked = False
    for tag, v in mes_tokens(line):
        try:
            _put(tag, v, head, text)
        except ValueError:
            raise MesError(f'tag [{tag}={v}]')
        if tag == 'PCHM':
            masked = True
    width, lines, groups = measure(bytes(text), advances, masked)
    if groups:
        head += _esc(0x0D) + b''.join(struct.pack('<H', c << 12 | w) + codes + b'\xff' for c, w, codes in groups)
        head += b'\xff\xff'
    return bytes(head), bytes(text), width, lines


def _put(tag, v, head, text):
    """one token of a .mes line, onto the header codes or the text"""
    if True:
        if tag is None:
            if v not in CHARS:
                raise MesError(f'character {v!r}')
            text.append(CHARS[v])
        elif tag in ('STRT', 'WDTH', 'HSHD', 'NSHD', 'MOBI', 'b', 'i', 'u', 's', 'c', '/b', '/i', '/u', '/s', '/c',
                     'sup', 'sub', '/sup', '/sub'):
            pass  # (measured again below; shadows and the PC's styles have no PS1 code)
        elif tag == 'TAIL':
            if v not in TAILS:
                raise MesError(f'tail {v}')
            head += _esc(TAILS[v])
        elif tag == 'OFFT':
            x, y, z = _ints(v)
            head += _esc(0x5F, x, x >> 8, y, y >> 8, z, z >> 8)
        elif tag == 'PCHC':
            n, c = _ints(v)[:2]
            head += _esc(0x07, n, c + 1)
        elif tag == 'PCHM':
            n, c = _ints(v)[:2]
            head += _esc(0x4F, n, c + 1)
        elif tag == 'MPOS':
            x, y = _ints(v)
            head += _esc(0x03, x, x >> 8, y)
        elif tag == 'NANI':
            head += _esc(0x0B)
        elif tag == 'ENDN':
            text.append(TEXT_END)
        elif tag == 'PAGE':
            text.append(TEXT_PAGE)
        elif tag in NAMES:
            text += _esc(NAMES[tag])
        elif tag in COLOURS:
            text += _esc(COLOURS[tag])
        elif tag == 'IMME':
            text += _esc(0x0C)
        elif tag == 'FLIM':
            text += _esc(0x0A)
        elif tag == 'NFOC':
            text += _esc(0x45)
        elif tag == 'INCS':
            text += _esc(0x46)
        elif tag == 'CHOO':
            text += _esc(0x08)
        elif tag == 'MOVE':
            text += _esc(0x71)
        elif tag == 'SPED':
            n = int(v)
            text += _esc(0x42) if n < 0 else _esc(0x02, n)
        elif tag == 'TIME':
            n = int(v)
            text += _esc(0x09) if n < 0 else _esc(0x01, n)
        elif tag == 'WAIT':
            text += _esc(0x41, int(v))
        elif tag == 'FEED':
            text += _esc(0x43, int(v))
        elif tag == 'XTAB':
            text += _esc(0x44, int(v))
        elif tag == 'YADD':
            text += _esc(0x49, int(v))
        elif tag == 'YSUB':
            text += _esc(0x4A, int(v))
        elif tag == 'ICON':
            text += _esc(0x4B, int(v))
        elif tag == 'PNEW':
            text += _esc(0x70, int(v))
        elif tag == 'SIGL':
            text += _esc(0x0F, int(v))
        elif tag == 'NUMB':
            text += _esc(0x40, int(v))
        elif tag == 'ITEM':
            text += _esc(0x0E, int(v))
        elif tag == 'TEXT':
            a = _ints(v)
            text += _esc(0x06, a[0], a[1])
        elif tag == 'CENT':  # (TEXT_CENTER: the width, then the codes of the values whose widths count, up to FF)
            a = _ints(v)
            text += _esc(0x48, a[0], a[0] >> 8) + bytes(a[1:]) + bytes([TEXT_END])
        elif tag == 'DBTN' and v in BUTTONS:
            text += _esc(0x30 + BUTTONS[v])
        elif tag == 'DBTN' and v in DPAD:
            text += _esc(DPAD[v])
        elif tag == 'CBTN' and v in BUTTONS:
            text += _esc(0x60 + BUTTONS[v])
        else:
            raise MesError(f'tag [{tag}{"=" + v if v is not None else ""}]')


def measure(text, advances, masked=False):
    """(window text width, lines, TEXT_LINE_WIDTHS groups [(choice, width, codes)]) of a message's text, as the PS1's
    tool made them: the width the widest line's characters take (1 + the glyph's advance each), and a group for each
    line holding a name, a number or an item (whose width msg_measureLine adds at run time); with masked choices
    (TEXT_CHOICES_MASKED), each choice line its own group, counted only while its choice shows"""
    widths, codes, lines, page_lines = [0], [b''], 1, 1
    choice_at = None
    centred = {}
    i = 0
    while i < len(text):
        c = text[i]
        if c == TEXT_END:
            break
        if c in (TEXT_NEWLINE, TEXT_PAGE):
            widths.append(0)
            codes.append(b'')
            page_lines = page_lines + 1 if c == TEXT_NEWLINE else 1
            lines = max(lines, page_lines)
            i += 1
            continue
        if c == TEXT_ESC and i + 1 < len(text):
            op = text[i + 1]
            n = ESC_ARGS.get(op, 0)
            if 0x10 <= op <= 0x1B:
                codes[-1] += bytes([op])
            elif op in (0x40, 0x0E):
                codes[-1] += bytes([op, text[i + 2]])
            elif op == 0x06:
                codes[-1] += bytes([op, (text[i + 2] & 3) << 4 | (text[i + 3] & 7)])
            elif op == 0x08:
                choice_at = len(widths) - 1
            elif op == 0x43:  # (TEXT_X_ADD)
                widths[-1] += text[i + 2] - 256 if text[i + 2] >= 128 else text[i + 2]
            elif op == 0x71:  # (TEXT_TAB: x += 18)
                widths[-1] += 18
            elif 0x30 <= op <= 0x3F or 0x60 <= op <= 0x67:  # (a button or the d-pad: a sprite about 16 wide)
                widths[-1] += 16
            elif op == 0x48:  # (TEXT_CENTER: the line takes the width given; u16 width, codes up to FF)
                centred[len(widths) - 1] = text[i + 2] | text[i + 3] << 8
                j = i + 4
                while j < len(text) and text[j] != TEXT_END:
                    j += 1
                i = j + 1
                continue
            i += 2 + n
            continue
        if 0xFA <= c <= 0xFD:
            i += 2
            continue
        widths[-1] += 1 + (advances[c] if c < len(advances) else 0)
        i += 1
    groups, width = [], 0
    for k, (w, cs) in enumerate(zip(widths, codes)):
        w = centred.get(k, w)
        choice = k - choice_at + 1 if choice_at is not None and k >= choice_at else 0
        if choice or cs:
            groups.append((min(choice, 15), w, cs))
        if not choice:
            width = max(width, w)
    return width, lines, groups


def ps1_entries(table):
    """an area's text (bytes: s32 count, 8-byte entries, data) -> [(header codes, text)]"""
    count = struct.unpack_from('<i', table, 0)[0]
    base = 4
    out = []
    for i in range(count):
        hw, tw = struct.unpack_from('<II', table, base + i * 8)
        nxt = struct.unpack_from('<I', table, base + (i + 1) * 8)[0] & 0xFFFF if i + 1 < count else len(table) - base
        out.append((hw, tw, table[base + (hw & 0xFFFF):base + (tw & 0xFFFF)], table[base + (tw & 0xFFFF):base + nxt]))
    return out


def area_table(entries):
    """[(header word bits above the offset, text word bits above it, header codes, text)] -> the PS1's table"""
    base = 8 * len(entries)
    data = bytearray()
    words = bytearray()
    for hi_h, hi_t, head, text in entries:
        h = base + len(data)
        data += head
        t = base + len(data)
        data += text
        if t > 0xFFFF:
            raise MesError('more than 64 KB of text')
        words += struct.pack('<II', hi_h | h, hi_t | t)
    return struct.pack('<i', len(entries)) + bytes(words) + bytes(data)


def zone_entries(mes_text, ps1_table, advances):
    """the mod's text of a zone as table entries (area_table), [lines converted], [(line, why) that couldn't be: the
    PS1's kept]"""
    lines = parse_mes(mes_text) if mes_text is not None else {}
    ps1 = ps1_entries(ps1_table)
    count = max(len(ps1), max(lines) + 1 if lines else 0)
    entries, converted, failed = [], [], []
    for n in range(count):
        line = lines.get(n)
        old = ps1[n] if n < len(ps1) else None
        if line is not None and _NOTICE.search(line):
            entries.append(SILENT(15))  # (a mod's note to PC players: not shown, its script carries on)
            continue
        if line is not None:
            try:
                head, text, width, nlines = convert_line(line, advances)
            except (MesError, ValueError) as e:
                failed.append((n, str(e)))
                head = None
            if head is not None and old is not None and _same(old, head, text):
                entries.append((old[0] & ~0xFFFF, old[1] & ~0xFFFF, old[2], old[3]))
                continue
            if head is not None:
                entries.append(((nlines & 15) << 28 | min(width, 0xFFF) << 16, nlines << 16, head, text))
                converted.append(n)
                continue
        if old is not None:
            entries.append((old[0] & ~0xFFFF, old[1] & ~0xFFFF, old[2], old[3]))
        else:
            entries.append(SILENT(30))
    return entries, converted, failed


# a line a mod adds for PC players, about itself or Memoria (KupoMail's zone 2 line 0 "Message from the Kupomail Team /
# Thank you for downloading KupoMail!", ECHO-S 9's zone 2 lines 367 and 384 on Memoria's audio settings): left empty
_NOTICE = re.compile(r'Memoria|Kupomail Team|for downloading|Audio Sample Frequency', re.I)


def SILENT(frames):
    """an empty line that closes itself after `frames` (TEXT_WAIT_CLOSE): one a mod's script shows past the end of the
    text, for a recording alone (Memoria shows an empty window for a line its text hasn't, while the voice plays)"""
    return 1 << 28, 1 << 16, b'', _esc(0x01, max(1, min(255, frames)))


def _plain(b):
    """a message's characters and codes without its window widths and 1-pixel spaces (what a .mes keeps of it)"""
    out, i = bytearray(), 0
    while i < len(b):
        c = b[i]
        if c == TEXT_ESC and i + 1 < len(b):
            op = b[i + 1]
            if op == 0x0D:  # (TEXT_LINE_WIDTHS: {u16 choice << 12 | width, codes, FF}..., u16 FFFF)
                i += 2
                while i + 1 < len(b) and b[i:i + 2] != b'\xff\xff':
                    i += 2
                    while i < len(b) and b[i] != 0xFF:
                        i += 1
                    i += 1
                i += 2
                continue
            n = 2 + ESC_ARGS.get(op, 0)
            if op == 0x48:
                n = 4
                while i + n < len(b) and b[i + n] != TEXT_END:
                    n += 1
                n += 1
            out += b[i:i + n]
            i += n
            continue
        if c == 0xF8:
            i += 1
            continue
        out.append(c)
        if c == TEXT_END:
            break
        i += 1
    return bytes(out)


def _same(old, head, text):
    """whether a converted line says what the PS1's message says (widths aside)"""
    return _plain(old[2] + old[3]) == _plain(head + text)


# ---- the scripts ----

def build(read, files, log=print, ps1=None, durations=None):
    """bytes for the pack's scripts section (b'': none); read(name): an archive file's bytes. ps1: the discs'
    scripts and text (PS1Data), without which nothing can be compared or measured: no section. durations(area, message): seconds of the pack's recording of the
    line, or None"""
    if ps1 is None:
        log('Scenes: no discs to compare with; the mod\'s scripts are left out.')
        return b''
    scripts, areas = {}, {}
    same = unknown = 0
    for name in files:
        m = _EB.search(name)
        if not m:
            continue
        field = EVENT_FIELDS.get(m.group(1).lower())
        if field is None or ps1.script(field) is None:
            unknown += 1
            continue
        eb = read(name)
        old = ps1.script(field)
        if eb == old or (eb[:len(old)] == old and not eb[len(old):].strip(b'\0')):
            same += 1
            continue
        if eb[:2] != b'EV':
            unknown += 1
            continue
        scripts[field] = eb
    converted = failed = 0
    texts = {}
    for name in files:
        m = _MES.search(name)
        if m and ps1.area(int(m.group(1))) is not None:
            texts[int(m.group(1))] = read(name).decode('utf-8-sig', 'replace')
    entries = {}
    for zone, mes in texts.items():
        ents, conv, bad = zone_entries(mes, ps1.area(zone), ps1.advances)
        converted += len(conv)
        failed += len(bad)
        if conv:
            entries[zone] = ents
    notices = {zone: {n for n, line in parse_mes(mes).items() if _NOTICE.search(line)} for zone, mes in texts.items()}
    for field, eb in list(scripts.items()):
        hide = notices.get(ps1.field_area(field))
        if hide:
            scripts[field] = hide_notices(eb, hide)
    # (a script shows messages its area's text hasn't: lines for its recordings alone; no area known: the PS1's script)
    silent = 0
    for field, eb in list(scripts.items()):
        area = ps1.field_area(field)
        if area is None or ps1.area(area) is None:
            log(f'Scenes: field {field}\'s area unknown: its PS1 script kept.')
            del scripts[field]
            continue
        top = max_message(eb)
        ents = entries.get(area)
        if ents is None:
            ents = zone_entries(None, ps1.area(area), ps1.advances)[0]
        if top >= len(ents):
            for n in range(len(ents), top + 1):
                secs = durations(area, n) if durations else None
                ents.append(SILENT(int(secs * 30) + 15 if secs else 30))
                silent += 1
            entries[area] = ents
    areas = {}
    for zone, ents in entries.items():
        try:
            areas[zone] = area_table(ents)
        except MesError as e:
            log(f'Scenes: zone {zone}\'s text left as the PS1\'s ({e}).')
    for field in list(scripts):
        if max_message(scripts[field]) >= len(ps1_entries(areas.get(ps1.field_area(field)) or ps1.area(ps1.field_area(field)))):
            del scripts[field]
    log(f'Scenes: {len(scripts)} field scripts of the mod\'s ({same} the same as the PS1\'s), its text in '
        f'{len(areas)} areas ({converted} lines converted' + (f', {failed} left as they were' if failed else '') +
        (f', {silent} for a recording alone' if silent else '') + ').')
    if not scripts and not areas:
        return b''
    head = 8 + 12
    items = [(k, v) for k, v in sorted(scripts.items())] + [(k, v) for k, v in sorted(areas.items())]
    at = head + 12 * len(items)
    table, data = bytearray(), bytearray()
    for k, v in items:
        table += struct.pack('<III', k, at + len(data), len(v))
        data += v
        data += b'\0' * (-len(data) % 4)
    return b'FF9SCENE' + struct.pack('<III', 1, len(scripts), len(areas)) + bytes(table) + bytes(data)


_MSG_OPS = (0x1F, 0x20, 0x95, 0x96)  # (MSG_WAIT, MSG, MSG_OBJ_WAIT, MSG_OBJ: the message number their last u16)


def hide_notices(eb, notices):
    """the script with the windows of these messages frameless (MSG_FLAG_FRAMELESS): a notice to PC players, its line
    left empty (zone_entries), then shows nothing at all, where its window's frame would show for a moment"""
    import sys
    from .pipeline import vendor_dir
    tools = os.path.join(vendor_dir(), 'decomp', 'tools')
    for p in (tools, os.path.join(tools, 'evtscript')):
        if p not in sys.path:
            sys.path.insert(0, p)
    from encounter_catalog import script_functions
    from evtdis import dis
    found = set()
    for _, _, code in script_functions(eb, 0):
        try:
            for _, op, flags, args, raw in dis(bytes(code)):
                if op in _MSG_OPS and raw[1] == 0 and len(raw) >= 4 and \
                        struct.unpack_from('<H', raw, len(raw) - 2)[0] in notices:
                    found.add(bytes(raw))
        except Exception:  # noqa: BLE001
            pass
    for raw in found:  # (the flags byte: just before the message number)
        eb = eb.replace(raw, raw[:-3] + bytes([raw[-3] | 0x10]) + raw[-2:])
    return eb


def max_message(eb):
    """the highest message number the script's message ops name with a literal (-1: none)"""
    import sys
    from .pipeline import vendor_dir
    tools = os.path.join(vendor_dir(), 'decomp', 'tools')
    for p in (tools, os.path.join(tools, 'evtscript')):
        if p not in sys.path:
            sys.path.insert(0, p)
    from encounter_catalog import script_functions
    from evtdis import dis
    top = -1
    for _, _, code in script_functions(eb, 0):
        try:
            for _, op, flags, args, raw in dis(bytes(code)):
                if op in _MSG_OPS and raw[1] == 0 and len(raw) >= 4:  # (all arguments literal: the number is last)
                    top = max(top, struct.unpack_from('<H', raw, len(raw) - 2)[0])
        except Exception:  # noqa: BLE001 (a function evtdis can't read: no literal from it)
            pass
    return top


class PS1Data:
    """the discs' field scripts, area texts, field -> area, and the font's glyph advances (encounter_catalog Img
    objects over the discs' FF9.IMG)"""

    def __init__(self, imgs):
        import sys
        from .pipeline import vendor_dir
        tools = os.path.join(vendor_dir(), 'decomp', 'tools')
        if tools not in sys.path:
            sys.path.insert(0, tools)
        from encounter_catalog import scripts, db_items, db_find
        self._scripts, self._areas, self._field_area = {}, {}, {}
        for img in imgs:
            for _, sec, n in img.files(4):
                data = img.read(sec * 2048, n * 2048)
                for key, s in scripts(data):
                    if key >> 16 == 5 and (key & 0xFFFF) not in self._scripts:
                        self._scripts[key & 0xFFFF] = bytes(data[s:s + _script_len(data, s)])
            for _, sec, n in img.files(2):
                data = img.read(sec * 2048, n * 2048)
                items = db_items(data)
                for i, (key, off) in enumerate(items):
                    if key >> 16 == 6 and (key & 0xFFFF) not in self._areas:
                        self._areas[key & 0xFFFF] = _area_bytes(data, off)
        d = imgs[0].file(1, 0x271A)
        f = db_find(d, 0xD0000)
        count = struct.unpack_from('<H', d, f + 8)[0]
        self.advances = [struct.unpack_from('<I', d, f + 12 + 4 * c)[0] >> 28 for c in range(count)]
        from .memoria_fields import FIELD_ZONES
        self._field_area = FIELD_ZONES

    def script(self, field):
        return self._scripts.get(field)

    def area(self, zone):
        return self._areas.get(zone)

    def field_area(self, field):
        return self._field_area.get(field)


def _script_len(data, s):
    tab = s + 0x80
    end = tab
    for e in range(data[s + 3]):
        off, size = struct.unpack_from('<HH', data, tab + e * 8)
        end = max(end, tab + off + size)
    return end - s


def _area_bytes(data, off):
    """an area's text table, as far as its last message's TEXT_END"""
    count = struct.unpack_from('<i', data, off)[0]
    base = off + 4
    last = 0
    for i in range(count):
        last = max(last, struct.unpack_from('<I', data, base + i * 8 + 4)[0] & 0xFFFF)
    end = data.find(b'\xff', base + last)
    end = len(data) if end < 0 else end + 1
    return bytes(data[off:end])
