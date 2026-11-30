"""The battle cries' rules: a mod's BattleVoiceEffects.txt (Memoria's BattleVoice), compiled for the program
(port/game/battle_voice.c evaluates them).

A rule (Memoria's ParseEffect): ">Kind speaker..." then lines "When<Moment>", "Priority:<n>", "Status:<id>",
"VoicePath:<folder>/<a>,<b>,...", "[Condition] <NCalc expression> [/Condition]"; "//" comments. Kinds: BattleInOut
(BattleStart, GameOver, Defeated, VictoryPose, Victory, Flee, BattleInterrupted, EnemyEscape), Act (CommandPerform by
default, CommandInput, HitEffect, Cover), Hitted (Ability by default, Damaged, Healed, Dodged, Missed), StatusChange
(Added by default, Removed, Used; needs Status:). A speaker is a party member's CharacterId name, or "<battle>:<model>"
(an enemy: either part may be empty; the model by its Memoria GEO name or number).

The section: "FF9R", u16 rules, u16 1; then per rule u8 kind, u8 moment (Memoria's BattleMoment number), s8 status
(BattleStatusId, -1), u8 speakers, s32 priority, u8 cries, u8 0, u16 condition bytes; speakers {u8 character (255:
an enemy), u8 0, s16 battle (-1 any), s16 model (-1 any)}; cries u16 each (their number among the pack's cries,
0xFFFF one the mod lacks: Memoria plays nothing for it either); the condition, a tree in prefix order:
  01 s64 constant | 02 u8 variable | 03 a name Memoria doesn't know (evaluating it fails the condition, as Memoria's
  NCalc throws) | 10 not, 11 negate, 12 bitwise not (one operand) | 20-31 + - * / % & | ^ << >> == != < <= > >= &&
  || (two; && and || stop early as NCalc's) | 40 u8 function u8 arguments (0 MemoriaLog: its argument, 1
  IsCharacterInParty, 2 CheckAnyStatus, 3 GetRandom [a, b), 4 Min, 5 Max)
  A condition that's empty is true. Strings: '' is 0, a unit's Name is 1 if it has one (they're only compared to '')."""
import re
import struct

from . import memoria_ids as ids

KINDS = {'>BattleInOut': 0, '>Act': 1, '>Hitted': 2, '>StatusChange': 3}
MOMENTS = ['Unknown', 'BattleStart', 'GameOver', 'Defeated', 'VictoryPose', 'Victory', 'Flee', 'BattleInterrupted',
           'EnemyEscape', 'CommandPerform', 'CommandInput', 'HitEffect', 'Cover', 'Damaged', 'Healed', 'Ability',
           'Dodged', 'Missed', 'Added', 'Removed', 'Used']
DEFAULT_MOMENT = {0: 'BattleStart', 1: 'CommandPerform', 2: 'Ability', 3: 'Added'}
MOMENT_RANGE = {0: ('BattleStart', 'EnemyEscape'), 1: ('CommandInput', 'Cover'), 2: ('Damaged', 'Missed'),
                3: ('Added', 'Used')}

# variables (port/game/battle_voice.c's numbers): a unit's (the speaker's, or with a prefix the target's or caster's),
# the command's, the ability calculation's, the battle's
UNIT = ['HP', 'MaxHP', 'MP', 'MaxMP', 'InTrance', 'CurrentStatus', 'Row', 'IsPlayer', 'CharacterIndex', 'ModelId',
        'StealableItemCount', 'Name', 'Level', 'UnitId', 'Trance']
PREFIX = {'': 0x00, 'Target': 0x20, 'Caster': 0x40}
COMMAND = ['CommandId', 'AbilityId', 'AbilityRawId', 'ItemUseId', 'SpecialEffectId', 'IsAbilityMultiTarget', 'IsDodged',
           'IsCovered', 'CommandTargetCount']
CALC = ['EffectTargetFlags', 'EffectFlags', 'ItemSteal', 'HPDamage', 'MPDamage', 'EffectCasterFlags']
GLOBAL = ['BattleId', 'FieldId', 'ScenarioCounter', 'IsFriendlyBattle', 'CurrentPartyCount', 'CurrentEnemyCount',
          'VictoryFocusIndex', 'Gil', 'IsRandomBattle', 'IsBattlePreemptive', 'IsBattleBackAttack']
VARS = {}
for p, base in PREFIX.items():
    VARS.update({p + n: base + i for i, n in enumerate(UNIT)})
VARS.update({n: 0x60 + i for i, n in enumerate(COMMAND)})
VARS.update({n: 0x70 + i for i, n in enumerate(CALC)})
VARS.update({n: 0x80 + i for i, n in enumerate(GLOBAL)})
FUNCS = {'MemoriaLog': 0, 'IsCharacterInParty': 1, 'CheckAnyStatus': 2, 'GetRandom': 3, 'Min': 4, 'Max': 5}
ENUMS = {'CharacterId': ids.CharacterId, 'BattleAbilityId': ids.BattleAbilityId, 'BattleCommandId': ids.BattleCommandId,
         'RegularItem': ids.RegularItem, 'CalcFlag': ids.CalcFlag, 'BattleCalcFlags': ids.BattleCalcFlags,
         'BattleStatus': {k: 1 << v for k, v in ids.BattleStatusId.items() if v >= 0},
         'BattleStatusId': ids.BattleStatusId}
BINARY = {'+': 0x20, '-': 0x21, '*': 0x22, '/': 0x23, '%': 0x24, '&': 0x25, '|': 0x26, '^': 0x27, '<<': 0x28,
          '>>': 0x29, '==': 0x2A, '=': 0x2A, '!=': 0x2B, '<>': 0x2B, '<': 0x2C, '<=': 0x2D, '>': 0x2E, '>=': 0x2F,
          '&&': 0x30, 'and': 0x30, '||': 0x31, 'or': 0x31}
LEVELS = [['||', 'or'], ['&&', 'and'], ['|'], ['^'], ['&'], ['==', '=', '!=', '<>'], ['<', '<=', '>', '>='],
          ['<<', '>>'], ['+', '-'], ['*', '/', '%']]  # (NCalc's precedence, loosest first)
TOKEN = re.compile(r"\s*(0x[0-9A-Fa-f]+|\d+|[A-Za-z_]\w*|'[^']*'|&&|\|\||<<|>>|<=|>=|==|!=|<>|[-+*/%&|^~!()<>=,])")


class Unknown(Exception):
    pass


def tokens(text):
    out, at = [], 0
    text = text.strip()
    while at < len(text):
        m = TOKEN.match(text, at)
        if not m:
            raise ValueError(f'unexpected {text[at:at + 10]!r}')
        out.append(m.group(1))
        at = m.end()
    return out


class Compiler:
    def __init__(self, text):
        self.t, self.i, self.unknown = tokens(text), 0, set()

    def peek(self):
        return self.t[self.i] if self.i < len(self.t) else None

    def take(self, want=None):
        tok = self.peek()
        if tok is None or (want and tok != want):
            raise ValueError(f'expected {want or "more"} at {" ".join(self.t[self.i:self.i + 4])!r}')
        self.i += 1
        return tok

    def expr(self, level=0):
        if level == len(LEVELS):
            return self.unary()
        left = self.expr(level + 1)
        while self.peek() in LEVELS[level]:
            op = self.take()
            left = bytes([BINARY[op]]) + left + self.expr(level + 1)
        return left

    def unary(self):
        tok = self.peek()
        if tok in ('!', 'not'):
            self.take()
            return b'\x10' + self.unary()
        if tok == '-':
            self.take()
            return b'\x11' + self.unary()
        if tok == '~':
            self.take()
            return b'\x12' + self.unary()
        return self.primary()

    def primary(self):
        tok = self.take()
        if tok == '(':
            e = self.expr()
            self.take(')')
            return e
        if tok[0].isdigit():
            return b'\x01' + struct.pack('<q', int(tok, 0))
        if tok[0] == "'":
            return b'\x01' + struct.pack('<q', 0) if tok == "''" else b'\x03'
        if self.peek() == '(':  # a function
            self.take()
            args = []
            if self.peek() != ')':
                args.append(self.expr())
                while self.peek() == ',':
                    self.take()
                    args.append(self.expr())
            self.take(')')
            if tok not in FUNCS:
                self.unknown.add(tok + '()')
                return b'\x03'
            return bytes([0x40, FUNCS[tok], len(args)]) + b''.join(args)
        if tok.lower() in ('true', 'false'):
            return b'\x01' + struct.pack('<q', int(tok.lower() == 'true'))
        if tok in VARS:
            return bytes([0x02, VARS[tok]])
        prefix, _, name = tok.partition('_')
        if prefix in ENUMS and name in ENUMS[prefix]:
            return b'\x01' + struct.pack('<q', ENUMS[prefix][name])
        self.unknown.add(tok)
        return b'\x03'


def compile_condition(text):
    """(bytes, names Memoria wouldn't know)"""
    c = Compiler(text)
    e = c.expr()
    if c.peek() is not None:
        raise ValueError(f'unexpected {c.peek()!r}')
    return e, c.unknown


def speaker(arg):
    """(character, battle, model) or None"""
    parts = arg.split(':')
    if len(parts) == 1:
        if parts[0] in ids.CharacterId and parts[0] != 'NONE':
            return ids.CharacterId[parts[0]], -1, -1
        return None
    if len(parts) != 2:
        return None
    battle = int(parts[0]) if parts[0].lstrip('-').isdigit() else -1
    model = -1
    if parts[1]:
        if parts[1].isdigit():
            model = int(parts[1])
        elif parts[1] in ids.GEO:
            model = ids.GEO[parts[1]]
        else:
            return None
    return 255, battle, model


def parse(text):
    """Memoria's ParseEffect: [(kind, moment, status, speakers, priority, paths, condition, line)], warnings"""
    lines = [re.sub(r'//.*', '', ln).strip() for ln in text.split('\n')]
    out, warn, i = [], [], 0
    while i < len(lines):
        while i < len(lines) and not lines[i].startswith('>'):
            i += 1
        if i >= len(lines):
            break
        head, first = lines[i].split(), i
        kind = KINDS.get(head[0]) if head else None
        speakers = [s for s in (speaker(a) for a in head[1:]) if s]
        bad = [a for a in head[1:] if not speaker(a)]
        if bad:
            warn.append(f'line {i + 1}: speaker {" ".join(bad)} not known')
        moment, priority, status, paths, cond = None, 0, None, None, None
        while i + 1 < len(lines) and not lines[i + 1].startswith('>'):
            i += 1
            ln = lines[i]
            if not ln:
                continue
            if ln.startswith('When') and moment is None:
                moment = next((m for m in MOMENTS if m.lower() == ln[4:].strip().lower()), None)
            elif ln.startswith('Priority:'):
                try:
                    priority = int(ln[9:].strip())
                except ValueError:
                    pass
            elif ln.startswith('Status:') and status is None:
                status = ids.BattleStatusId.get(ln[7:].strip())
            elif ln.startswith('VoicePath:') and paths is None:
                v = ln[10:]
                if ',' in v:
                    p = v.rfind('/')
                    folder, files = (v[:p + 1], v[p + 1:]) if p >= 0 else ('', v)
                    paths = [folder + f.strip() for f in files.split(',')]
                elif v.strip():
                    paths = [v.strip()]
            else:
                m = re.search(r'\[Condition\](.*?)\[/Condition\]', ln)
                if m and cond is None:
                    cond = m.group(1).strip()
        if kind is None or not speakers or not paths:
            continue
        if kind == 3 and status is None:
            continue
        lo, hi = MOMENT_RANGE[kind]
        if moment is not None and not MOMENTS.index(lo) <= MOMENTS.index(moment) <= MOMENTS.index(hi):
            warn.append(f'line {first + 1}: When{moment} is not for {head[0]} (Memoria leaves it out too)')
            continue
        if moment is None:
            moment = DEFAULT_MOMENT[kind]
        out.append((kind, MOMENTS.index(moment), -1 if status is None else status, speakers, priority, paths,
                    cond or '', first + 1))
    return out, warn


def compile_rules(text, cries, log=print):
    """bytes for the pack's rules section (b'': none); cries: {name: number} of the cries in the pack (names lower
    case, as Voices/US/<name> without the extension)"""
    rules, warn = parse(text)
    body, kept, unknown, missing = b'', 0, set(), set()
    for kind, moment, status, speakers, priority, paths, cond, line in rules:
        try:
            tree, unk = compile_condition(cond) if cond else (b'', set())
        except ValueError as e:
            warn.append(f'line {line}: {e}')
            continue
        unknown |= unk
        nums = []
        for p in paths:
            n = cries.get(p.replace('\\', '/').lower())
            if n is None:
                missing.add(p)
            nums.append(0xFFFF if n is None else n)
        if all(n == 0xFFFF for n in nums):
            continue
        body += struct.pack('<BBbBiBBH', kind, moment, status, len(speakers), priority, len(nums), 0, len(tree))
        body += b''.join(struct.pack('<BBhh', c, 0, b, m) for c, b, m in speakers)
        body += struct.pack(f'<{len(nums)}H', *nums) + tree
        kept += 1
    log(f'Battle cries: {kept} rules' + (f'; names Memoria wouldn\'t know (their conditions fail, as in Memoria): '
                                         f'{", ".join(sorted(unknown))}' if unknown else '') +
        (f'; {len(missing)} recordings the mod lacks' if missing else '') + '.')
    for w in warn[:5]:
        log('  ' + w)
    return b'FF9R' + struct.pack('<HH', kept, 1) + body if kept else b''
