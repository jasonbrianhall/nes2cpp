"""The 65C816 instruction set as snes2cpp.py decodes it: mnemonic and
addressing mode for each opcode, and the instruction's length, which for
immediate operands depends on the M or X flag."""

# Addressing modes
IMP, ACC, IMM_M, IMM_X, IMM8, DP, DPX, DPY, IND, INDX, INDY, INDL, INDLY, \
    ABS, ABSX, ABSY, LONG, LONGX, SR, SRIY, REL, RELL, ABSIND, ABSINDX, ABSINDL, \
    BLK, PEA, PEI, PER, WDM = range(30)

OPERAND_BYTES = {
    IMP: 0, ACC: 0, IMM8: 1, DP: 1, DPX: 1, DPY: 1, IND: 1, INDX: 1, INDY: 1, INDL: 1,
    INDLY: 1, ABS: 2, ABSX: 2, ABSY: 2, LONG: 3, LONGX: 3, SR: 1, SRIY: 1, REL: 1,
    RELL: 2, ABSIND: 2, ABSINDX: 2, ABSINDL: 2, BLK: 2, PEA: 2, PEI: 1, PER: 2, WDM: 1,
}

OPS = {}


def _op(code, mnem, mode):
    OPS[code] = (mnem, mode)


# ORA AND EOR ADC STA LDA CMP SBC
for base, m in ((0x00, 'ora'), (0x20, 'and'), (0x40, 'eor'), (0x60, 'adc'),
                (0x80, 'sta'), (0xA0, 'lda'), (0xC0, 'cmp'), (0xE0, 'sbc')):
    _op(base + 0x01, m, INDX)
    _op(base + 0x03, m, SR)
    _op(base + 0x05, m, DP)
    _op(base + 0x07, m, INDL)
    if m != 'sta':
        _op(base + 0x09, m, IMM_M)
    _op(base + 0x0D, m, ABS)
    _op(base + 0x0F, m, LONG)
    _op(base + 0x11, m, INDY)
    _op(base + 0x12, m, IND)
    _op(base + 0x13, m, SRIY)
    _op(base + 0x15, m, DPX)
    _op(base + 0x17, m, INDLY)
    _op(base + 0x19, m, ABSY)
    _op(base + 0x1D, m, ABSX)
    _op(base + 0x1F, m, LONGX)
_op(0x89, 'bit', IMM_M)

for acc, dp, ab, dpx, abx, m in ((0x0A, 0x06, 0x0E, 0x16, 0x1E, 'asl'), (0x2A, 0x26, 0x2E, 0x36, 0x3E, 'rol'),
                                 (0x4A, 0x46, 0x4E, 0x56, 0x5E, 'lsr'), (0x6A, 0x66, 0x6E, 0x76, 0x7E, 'ror'),
                                 (0x1A, 0xE6, 0xEE, 0xF6, 0xFE, 'inc'), (0x3A, 0xC6, 0xCE, 0xD6, 0xDE, 'dec')):
    _op(acc, m, ACC)
    _op(dp, m, DP)
    _op(ab, m, ABS)
    _op(dpx, m, DPX)
    _op(abx, m, ABSX)
_op(0x04, 'tsb', DP); _op(0x0C, 'tsb', ABS); _op(0x14, 'trb', DP); _op(0x1C, 'trb', ABS)
_op(0x24, 'bit', DP); _op(0x2C, 'bit', ABS); _op(0x34, 'bit', DPX); _op(0x3C, 'bit', ABSX)

_op(0xA2, 'ldx', IMM_X); _op(0xA6, 'ldx', DP); _op(0xAE, 'ldx', ABS); _op(0xB6, 'ldx', DPY); _op(0xBE, 'ldx', ABSY)
_op(0xA0, 'ldy', IMM_X); _op(0xA4, 'ldy', DP); _op(0xAC, 'ldy', ABS); _op(0xB4, 'ldy', DPX); _op(0xBC, 'ldy', ABSX)
_op(0x86, 'stx', DP); _op(0x8E, 'stx', ABS); _op(0x96, 'stx', DPY)
_op(0x84, 'sty', DP); _op(0x8C, 'sty', ABS); _op(0x94, 'sty', DPX)
_op(0x64, 'stz', DP); _op(0x74, 'stz', DPX); _op(0x9C, 'stz', ABS); _op(0x9E, 'stz', ABSX)
_op(0xE0, 'cpx', IMM_X); _op(0xE4, 'cpx', DP); _op(0xEC, 'cpx', ABS)
_op(0xC0, 'cpy', IMM_X); _op(0xC4, 'cpy', DP); _op(0xCC, 'cpy', ABS)

for code, m in ((0xE8, 'inx'), (0xC8, 'iny'), (0xCA, 'dex'), (0x88, 'dey'), (0xAA, 'tax'), (0xA8, 'tay'),
                (0x8A, 'txa'), (0x98, 'tya'), (0x9B, 'txy'), (0xBB, 'tyx'), (0xBA, 'tsx'), (0x9A, 'txs'),
                (0x1B, 'tcs'), (0x3B, 'tsc'), (0x5B, 'tcd'), (0x7B, 'tdc'), (0xEB, 'xba'),
                (0x18, 'clc'), (0x38, 'sec'), (0x58, 'cli'), (0x78, 'sei'), (0xB8, 'clv'), (0xD8, 'cld'),
                (0xF8, 'sed'), (0xFB, 'xce'), (0x48, 'pha'), (0xDA, 'phx'), (0x5A, 'phy'), (0x68, 'pla'),
                (0xFA, 'plx'), (0x7A, 'ply'), (0x08, 'php'), (0x28, 'plp'), (0x8B, 'phb'), (0x4B, 'phk'),
                (0xAB, 'plb'), (0x0B, 'phd'), (0x2B, 'pld'), (0x60, 'rts'), (0x6B, 'rtl'), (0x40, 'rti'),
                (0xEA, 'nop'), (0xCB, 'wai'), (0xDB, 'stp')):
    _op(code, m, IMP)
_op(0xC2, 'rep', IMM8); _op(0xE2, 'sep', IMM8)
_op(0xF4, 'pea', PEA); _op(0xD4, 'pei', PEI); _op(0x62, 'per', PER)
_op(0x4C, 'jmp', ABS); _op(0x5C, 'jml', LONG); _op(0x6C, 'jmp', ABSIND); _op(0xDC, 'jml', ABSINDL)
_op(0x7C, 'jmp', ABSINDX); _op(0x20, 'jsr', ABS); _op(0xFC, 'jsr', ABSINDX); _op(0x22, 'jsl', LONG)
for code, m in ((0x80, 'bra'), (0x10, 'bpl'), (0x30, 'bmi'), (0x50, 'bvc'), (0x70, 'bvs'), (0x90, 'bcc'),
                (0xB0, 'bcs'), (0xD0, 'bne'), (0xF0, 'beq')):
    _op(code, m, REL)
_op(0x82, 'brl', RELL)
_op(0x54, 'mvn', BLK); _op(0x44, 'mvp', BLK)
_op(0x00, 'brk', IMM8); _op(0x02, 'cop', IMM8)
_op(0x42, 'wdm', WDM)

assert len(OPS) == 256, len(OPS)

# Flag states: 0-3 native mode with M = bit 1, X = bit 0 (set = 8-bit);
# 4 emulation mode (always 8-bit)
E_STATE = 4
STATE_NAMES = ['mx', 'mX', 'Mx', 'MX', 'E']


def m8(state):
    return state == E_STATE or bool(state & 2)


def x8(state):
    return state == E_STATE or bool(state & 1)


def length(op, state):
    mnem, mode = OPS[op]
    if mode == IMM_M:
        return 2 if m8(state) else 3
    if mode == IMM_X:
        return 2 if x8(state) else 3
    if mode == WDM:
        return 2
    return 1 + OPERAND_BYTES[mode]


def state_name(state):
    return STATE_NAMES[state]


def parse_state(name):
    return STATE_NAMES.index(name)
