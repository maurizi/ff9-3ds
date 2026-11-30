"""A voice mod's text converted to the PS1's (builder/ff9builder/voice_scripts.py), on lines whose PS1 bytes are
known (the game's own, as the mods' untouched .mes files give them back): no disc needed."""
import os
import struct
import sys
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from ff9builder import voice_scripts as vs  # noqa: E402

ADV = [5] * 0xB2  # (a font whose glyphs all advance 5: 6 pixels a character)


class Convert(unittest.TestCase):
    def test_numbering(self):
        lines = vs.parse_mes('[STRT=25,1]Test[ENDN][STRT=19,1]Null[ENDN][TXID=7][STRT=9,1]Seven[ENDN]')
        self.assertEqual(sorted(lines), [0, 1, 7])

    def test_codes(self):
        # area 42, message 3: <5C> | <0C><23>Error <24>Env Play()\n<25>Slot=<40 02><END>
        head, text, w, lines = vs.convert_line('[STRT=94,2][TAIL=DEFT][IMME][D06050][HSHD]Error [C8B040][HSHD]Env '
                                               'Play()\n[68C0D8][HSHD]Slot=[NUMB=2][ENDN]', ADV)
        self.assertEqual(head[:2], b'\xf9\x5c')
        self.assertEqual(text[:6], b'\xf9\x0c\xf9\x23\x14\x41')  # (IMME, red, "Er")
        self.assertEqual(text[-4:], b'\xf9\x40\x02\xff')
        self.assertEqual(lines, 2)
        self.assertEqual(w, 6 * len('Env Play()') + 6 * len('Error '))  # (the first line: the widest)
        # a name in the line: its width added at run time (TEXT_LINE_WIDTHS: width, the name's code, FF; FFFF)
        head, text, w, lines = vs.convert_line('[STRT=87,3][QUIN]\n“Is amazing, [ZDNE]!”[ENDN]', ADV)
        self.assertEqual(text[:2], b'\xf9\x15')
        self.assertIn(b'\xf9\x0d', head)
        self.assertTrue(head.endswith(b'\x10\xff\xff\xff'))

    def test_choices(self):
        head, text, w, lines = vs.convert_line('[STRT=0,2][PCHC=2,1][WDTH=1,109,-1,2,57,-1][IMME][CHOO][MOVE=18,0]'
                                               'Light it\n[MOVE=18,0]Cancel[ENDN]', ADV)
        self.assertEqual(head[:4], b'\xf9\x07\x02\x02')
        self.assertEqual(w, 0)  # (the answers count while they show: groups 1 and 2)
        groups = head[head.index(b'\xf9\x0d') + 2:]
        self.assertEqual(struct.unpack_from('<H', groups, 0)[0], 1 << 12 | 18 + 6 * 8)

    def test_table(self):
        ents = [(1 << 28 | 30 << 16, 1 << 16, b'', b'\x23\x34\x42\x43\xff'), vs.SILENT(45)]
        t = vs.area_table(ents)
        back = vs.ps1_entries(t)
        self.assertEqual(len(back), 2)
        self.assertEqual(back[0][3], b'\x23\x34\x42\x43\xff')
        self.assertEqual(back[1][3], b'\xf9\x01\x2d')

    def test_unknown(self):
        with self.assertRaises(vs.MesError):
            vs.convert_line('[STRT=1,1][ZZZZ]x[ENDN]', ADV)


if __name__ == '__main__':
    unittest.main()
