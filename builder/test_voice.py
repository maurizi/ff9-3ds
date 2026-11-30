"""The voice packs' conversion (builder/ff9builder/voice.py, voice_rules.py), on a made-up archive laid out as the mods
are: which recordings are kept, under which key and suffix, the battle cries' rules, and voice-<pack>.bin read back as
port/3ds/voice.c reads it."""
import os
import struct
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from ff9builder import voice  # noqa: E402

ROOT = 'KupoMail/StreamingAssets/Assets/Resources/Sounds/Voices/US/'


def ogg(tag):
    """the start of an Ogg Vorbis stream (the identification header's packet type and name), then a tag"""
    return b'OggS' + b'\0' * 24 + b'\x01vorbis' + tag


def read_pack(path):
    with open(path, 'rb') as f:
        data = f.read()
    magic, version, count = struct.unpack_from('<8sII', data, 0)
    name = data[16:48].rstrip(b'\0').decode()
    convention, roff, rsize = struct.unpack_from('<III', data, 80)
    out, keys = {}, []
    for i in range(count):
        key, off, size = struct.unpack_from('<III', data, 112 + 32 * i)
        suffix = data[112 + 32 * i + 12:112 + 32 * i + 32].rstrip(b'\0').decode()
        out[(key, suffix)] = data[off:off + size]
        keys.append((key, suffix.encode()))
    return magic, version, name, convention, data[roff:roff + rsize], out, keys


class Convert(unittest.TestCase):
    def test_convert(self):
        import py7zr
        files = {
            ROOT + '2/va_34.akb.bytes': b'AKB2' + b'\0' * 300 + ogg(b'dark'),  # (inside an AKB2 header)
            ROOT + '2/va_35.akb.bytes': b'AKB2' + b'\0' * 300 + ogg(b'akb'),
            ROOT + '2/va_35.ogg': ogg(b'ogg'),  # (the same line twice: the .ogg is kept)
            ROOT + '2/va_36_1.ogg': ogg(b'choice'),  # (an answer's: suffix _1)
            ROOT + '47/va_7_ID12.ogg': ogg(b'speaker'),  # (an object's: suffix _id12)
            ROOT + 'Battle/21/va_3.akb.bytes': ogg(b'battle'),
            ROOT + 'Battle/Zidane/attack1.akb.bytes': ogg(b'cry'),  # (a battle cry)
            'KupoMail/BattleVoiceEffects.txt': (b'>Act Zidane\nVoicePath:Battle/Zidane/attack1,attack2\n'
                                                b'[Condition] AbilityId == BattleAbilityId_Attack [/Condition]\n'),
            ROOT + '50/va_1.ogg': b'not a recording',
            'KupoMail/ModDescription.xml': b'<Mod><Name>KupoMail</Name></Mod>',
        }
        with tempfile.TemporaryDirectory() as tmp:
            arc = os.path.join(tmp, 'k.7z')
            with py7zr.SevenZipFile(arc, 'w') as z:
                for name, data in files.items():
                    z.writestr(data, name)
            self.assertIs(voice.pack_of_archive(arc), voice.BY_KEY['kupomail'])
            out = os.path.join(tmp, 'voice-kupomail.bin')
            work = os.path.join(tmp, 'work')
            n = voice.convert(arc, out, '1 2026-07-22', work, log=lambda m: None)
            magic, version, name, convention, rules, lines, keys = read_pack(out)
            with open(out, 'rb') as f:
                packed = f.read()
        self.assertEqual((magic, version, name, convention, n), (b'FF9VOICE', 2, 'KupoMail', 2, 6))
        self.assertEqual(keys, sorted(keys))  # (as voice.c's binary search needs)
        self.assertEqual(lines, {(2 << 16 | 34, ''): ogg(b'dark'), (2 << 16 | 35, ''): ogg(b'ogg'),
                                 (2 << 16 | 36, '_1'): ogg(b'choice'), (47 << 16 | 7, '_id12'): ogg(b'speaker'),
                                 (10021 << 16 | 3, ''): ogg(b'battle'), (0xFFFF << 16 | 0, ''): ogg(b'cry')})
        # the web builder's copy (prepare_web) converts to the same pack
        with tempfile.TemporaryDirectory() as tmp2:
            web, out2 = os.path.join(tmp2, 'k.zip'), os.path.join(tmp2, 'voice-kupomail.bin')
            arc2 = os.path.join(tmp2, 'k.7z')
            with py7zr.SevenZipFile(arc2, 'w') as z:
                for name, data in files.items():
                    z.writestr(data, name)
            voice.prepare_web(arc2, web, os.path.join(tmp2, 'w1'), log=lambda m: None)
            self.assertIs(voice.pack_of_archive(web), voice.BY_KEY['kupomail'])
            voice.convert(web, out2, '1 2026-07-22', os.path.join(tmp2, 'w2'), log=lambda m: None)
            with open(out2, 'rb') as f:
                self.assertEqual(f.read(), packed)
        # one rule: Act (1), CommandPerform (9), no status, one speaker (Zidane), the cry and one the mod lacks
        self.assertEqual(rules[:8], b'FF9R' + struct.pack('<HH', 1, 1))
        kind, moment, status, nspk, prio, ncries, _, clen = struct.unpack_from('<BBbBiBBH', rules, 8)
        self.assertEqual((kind, moment, status, nspk, prio, ncries), (1, 9, -1, 1, 0, 2))
        self.assertEqual(struct.unpack_from('<BBhh', rules, 20), (0, 0, -1, -1))
        self.assertEqual(struct.unpack_from('<HH', rules, 26), (0, 0xFFFF))
        self.assertEqual(rules[30:30 + clen], b'\x2a\x02\x61\x01' + struct.pack('<q', 176))


if __name__ == '__main__':
    unittest.main()
