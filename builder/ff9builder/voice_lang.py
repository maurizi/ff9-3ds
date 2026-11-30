"""The voice packs on a release in another language: a recording is named by its line's number in the English
(NTSC-U) text, and a few areas number their lines differently in other languages (a line one hasn't, two in another
order). Memoria's UniversalTextId says how, per text zone and language, against a universal numbering
(memoria_ids.TEXT_ZONES): a recording's line goes US -> universal -> the release's language; a line the language
hasn't is left out.

The PS1's releases number their areas' text as the PC release's languages do: on the seven releases' disc 1, every
area of the table but three has the count the table gives for its language (French and Italian zone 23, Italian
zone 4 don't), and every area outside the table has one count in all of them (but zone 908, French and Japanese
four more), as of 2026-11. So an area of the table is checked against the discs' own count, and left unvoiced
when it isn't the table's (its numbering is something else)."""
from . import memoria_ids

# discs.Release.version -> Memoria's language symbol
LANGUAGES = {'us': 'US', 'en': 'UK', 'es': 'ES', 'it': 'IT', 'de': 'GR', 'fr': 'FR', 'jp': 'JP'}


def table(zone, lang):
    """{universal number: the language's number (-1: none)} for a zone, or None where the numbering is the universal
    one (Memoria's SetupDictionary)"""
    entry = memoria_ids.TEXT_ZONES.get(zone, {}).get(lang)
    if entry is None:
        return None
    count, missing, swap, duplicate = entry
    missing, swap, duplicate = set(missing or ()), swap or {}, duplicate or {}
    out, skip_u, skip_i, at = {}, set(swap) | set(duplicate), set(swap.values()), 0
    out.update(swap)
    while at in skip_i:
        at += 1
    for u in range(count):
        if u in missing:
            out[u] = -1
            continue
        if u in skip_u:
            continue
        out[u] = at
        at += 1
        while at in skip_i:
            at += 1
    out.update(duplicate)
    return out


def expected_count(zone, lang):
    """the number of lines the zone has in that language by the table, or None (not in it)"""
    entry = memoria_ids.TEXT_ZONES.get(zone, {}).get(lang)
    if entry is None:
        if zone in memoria_ids.TEXT_ZONES:  # (the language numbers as the universal lines go)
            return max(e[0] for e in memoria_ids.TEXT_ZONES[zone].values())
        return None
    count, missing, _, duplicate = entry
    return count - len(missing or ()) - len(duplicate or {})


class Renumber:
    """line numbers of the English text -> the release's (lang: Memoria's symbol); counts: {area: its number of
    lines on the discs}, to check the table against"""

    def __init__(self, lang, counts):
        self.lang, self.counts, self.bad, self._t = lang, counts, set(), {}

    def __call__(self, zone, n):
        """the line's number in the release, or None (none there, or the zone's numbering not known)"""
        if self.lang == 'US':
            return n
        if zone not in self._t:
            ok = True
            for lang in ('US', self.lang):
                want = expected_count(zone, lang)
                if lang == self.lang and want is not None and zone in self.counts and self.counts[zone] != want:
                    ok = False
            if not ok:
                self.bad.add(zone)
            self._t[zone] = (table(zone, 'US'), table(zone, self.lang)) if ok else None
        t = self._t[zone]
        if t is None:
            return None
        us, other = t
        u = n
        if us is not None:  # (US -> universal: the universal number whose US number is n)
            u = next((k for k, v in us.items() if v == n), n)
        m = other.get(u, u) if other is not None else u
        return None if m < 0 else m
