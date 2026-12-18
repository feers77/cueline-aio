#!/usr/bin/env python3
"""engine-probe.py -- read the live engine's object graph out of rbp-pi, without touching it.

Why this instead of extending the shim's query_state():

query_state() can only report what someone compiled into it, so every new question costs a shim
rebuild and a firmware restart -- which stops the audio and, on a deck with a stick mounted, puts
the real library back through a load cycle for the sake of a number. rbp-pi is ET_EXEC and not
PIE, so every static address in the symbol table is the address in the running process, and
/proc/<pid>/mem answers the same questions with an open() and a pread().

This reads. It never writes, never calls into the process, and never stops it. That is the whole
point: the plan it serves says "nada de sondas que escriban", and the engine it inspects is moving
real audio.

What it is for: the Fase A question of how the player vector is actually laid out at runtime, which
decides whether new decks can be appended safely and at which EnPlayerChannel they land.
"""

import os
import re
import struct
import subprocess
import sys

# From the symbol table of the firmware binary (nm -C rbp-pi-bin). Absolute because it is non-PIE.
SYM = {
    'PlayEngine::_singletonInstance':  0x011497d0,
    'MixerEngine::_singletonInstance': 0x011493c0,
    'DjEngineIF (shim uses this one)': 0x011492d8,
}

# std::vector<T*> is three words: begin, end, end_of_storage. Offsets within PlayEngine, read off
# isLoaded() @ 0x5d3b0, which bounds-checks index against (end-begin)>>2 for the main vector and
# branches to a different pair entirely when the channel is 2.
VECTORS = {
    'players (main)': 0x0c,
    'preview':        0x18,
}

ENPLAYERCHANNEL = ['DECODER_0', 'DECODER_1', 'PREVIEW', 'MIC_0', 'EXT_0', 'EXT_1', 'AUX',
                   'USB_0', 'USB_1']

# djengine::c_str(EnMixerInput const&) @ 0x50b2c. The mixer's own channel numbering, which is NOT
# the player numbering: CH_0/CH_1 are the two decks, and the values past PREVIEW differ from
# EnPlayerChannel's. Mixing the two enums up is the easiest way to misread everything below.
ENMIXERINPUT = ['CH_0', 'CH_1', 'PREVIEW', 'MIC_0', 'AUX', 'PC_MASTER', 'PC_HEADPHONE']

# Each mixer channel object carries its EnMixerInput here. From getMixerChObject @ 0x57bc8, whose
# linear search is `ldr r2, [r0, #20]; cmp r2, r1` -- so this offset is the firmware's own notion of
# "which input is this", not a guess.
MIXERCH_INPUT_OFF = 0x14

# The object's first word is the vptr, which is the vtable symbol address + 8 (offset 8 is where the
# first virtual function sits -- same convention control-shim.c uses for VT_PANELCOM). These are from
# `nm -C rbp-pi-bin | grep "vtable for"`. Naming the class is what makes the buffer dump readable: the
# four buffer slots below mean different things per class, and the class is the only way to know which
# code writes them.
VTABLES = {
    0x0418188: 'mixerengine::HeadphoneChannel',
    0x04181d8: 'mixerengine::MasterOutChannel',
    0x0418290: 'mixerengine::OutputChannel',
    0x0418330: 'mixerengine::BoothMonitor',
    0x04193b0: 'mixerengine::HeadPhone',
    0x041a080: 'mixerengine::MasterOut',
    0x041b8b0: 'playengine::Player',
    0x041c1b8: 'playengine::PlayerPreview',
    0x0423880: 'mixerengine::AuxChannel',
    0x0423930: 'mixerengine::InputChannel',
    0x0423998: 'mixerengine::MicChannel',
    0x0423a28: 'mixerengine::MixerChannel',
    0x0423af0: 'mixerengine::PreviewChannel',
    0x0423b58: 'mixerengine::UsbChannel',
    0x0423c00: 'playengine::PlayerChannel',
    0x0423c48: 'playengine::AuxInput',
    0x0423c88: 'playengine::ExtIn',
    0x0423ce8: 'playengine::Microphone',
    0x0423d28: 'playengine::UsbAudio',
}


def cls(vptr):
    if not vptr:
        return 'NULL'
    return VTABLES.get(vptr - 8, 'vptr 0x%08x' % vptr)


# The InputChannel family, whose +0x14 is an EnMixerInput and whose +0x18/+0x1c/+0x20/+0x24 are the
# four preallocated Float2 buffers. The output-side channels (MasterOutChannel, HeadphoneChannel)
# share the vtable map but not that layout, so the dump has to tell them apart.
CHANNEL_CLASSES = frozenset([
    'mixerengine::InputChannel', 'mixerengine::MixerChannel', 'mixerengine::UsbChannel',
    'mixerengine::MicChannel', 'mixerengine::AuxChannel', 'mixerengine::PreviewChannel',
])

# buffer pointer -> "owner + offset", filled by dump_bufs and read back by dump_source_arrays so a
# master/headphone source entry says which channel's which slot it points at instead of a bare word.
PTRMAP = {}


# djengine::MixerRouteMngr -- what every channel's update() calls through to find the audio it is
# supposed to mix. Disassembly of the three accessors:
#   initialize()              @ 0x856dc  lays the array out: 9 entries of {player, Float2*} at stride 8
#   setPlayEngineDataPointer  @ 0x85770  entry[p] = {p, data}
#   setRoute(player, input)   @ 0x85788  m_stPlayerOutput[0x48 + input*4] = &entry[player]
#   getPlayerDataPointer(in)  @ 0x85898  return *(*(0x1149f08 + in*4 + 0x48) + 4)
# So the route is PURE DATA, indexed by EnMixerInput, and a channel reads whatever player points at
# it. That is the whole reason decks 3/4 can be added without touching the mixer's own routing code.
MIXER_ROUTEMNGR = 0x01149f08
ROUTE_SLOTS = 9          # player entries, stride 8
ROUTE_INPUT_OFF = 0x48   # then 7 pointers, one per EnMixerInput


def dump_bufs(m, me, inputs_off=0x00, words=64):
    """The Fase B measurement: which buffer slot of each input object is actually allocated.

    MasterOutChannel::initSourcePointers (0x59778) reads obj+0x20 for EVERY input, and takes only
    MIC (input 3) aside into its own slot at this+0x50. HeadphoneChannel::initSourcePointers
    (0x591b8) picks the slot BY INPUT VALUE: +0x24 for inputs 0/1/2, +0x1c for input 6, +0x18 for
    everything else (3/4/5). So which field a channel must have filled depends on its input number,
    not on its class -- and a field nothing writes is a silent cue.

    UsbChannel::update (0x9f134) writes +0x20 when its input is 5 and +0x1c otherwise. Neither
    PreviewChannel nor MixerChannel writes +0x18. That is the cue hole the plan worried about, and
    whether it is real is a question about live pointers, not about the binary.
    """
    print('\n=== buffer slots of every mixer object (MixerEngine @ 0x%08x)' % me)
    print('    obj+0x18 = cue source for inputs 3/4/5      obj+0x1c = cue source for input 6')
    print('    obj+0x20 = master source for ALL inputs     obj+0x24 = cue source for inputs 0/1/2')
    for off in range(0, words * 4, 4):
        begin, end, cap = (m.u32(me + off), m.u32(me + off + 4), m.u32(me + off + 8))
        if not begin or not end or not cap or not (begin <= end <= cap):
            continue
        span = end - begin
        if span <= 0 or span % 4 or span > 0x40:
            continue
        named = 0
        rows = []
        for i in range(span // 4):
            obj = m.u32(begin + 4 * i)
            if not obj or not (0x01000000 < obj < 0xf0000000):
                rows = None
                break
            vt = m.u32(obj)
            if vt - 8 not in VTABLES:
                rows = None
                break
            inp = m.u32(obj + MIXERCH_INPUT_OFF)
            # +0x14 is the EnMixerInput only on the InputChannel family. On MasterOutChannel and
            # HeadphoneChannel the same offset holds the begin of their source vector, so reading it
            # as an enum prints nonsense (and labeling their +0x18..+0x24 as buffers would too).
            if cls(vt) not in CHANNEL_CLASSES:
                rows = None
                break
            bufs = [m.u32(obj + o) for o in (0x18, 0x1c, 0x20, 0x24)]
            rows.append((i, obj, cls(vt), inp, bufs))
            named += 1
        if not rows:
            continue
        print('\n  vector at MixerEngine+0x%02x: %d objects' % (off, len(rows)))
        for i, obj, name, inp, bufs in rows:
            iname = ENMIXERINPUT[inp] if inp is not None and inp < len(ENMIXERINPUT) else '?'
            print('    [%d] 0x%08x  %-34s input=%s %-13s' % (i, obj, name, inp, iname))
            for o, v in zip((0x18, 0x1c, 0x20, 0x24), bufs):
                if v:
                    PTRMAP.setdefault(v, 'buffer of %s (input %s %s) at +0x%02x'
                                      % (name, inp, iname, o))
                mark = ''
                if o == 0x20:
                    mark = '  <- master reads this'
                elif o == 0x18 and inp in (3, 4, 5):
                    mark = '  <- cue reads this (input %s)' % inp
                elif o == 0x1c and inp == 6:
                    mark = '  <- cue reads this (input 6)'
                elif o == 0x24 and inp in (0, 1, 2):
                    mark = '  <- cue reads this (deck/preview)'
                print('         +0x%02x = %s%s' % (o, '0x%08x' % v if v else 'NULL', mark))

    print('\n=== MixerRouteMngr @ 0x%08x (the route table, pure data)' % MIXER_ROUTEMNGR)
    for p in range(ROUTE_SLOTS):
        idx = m.u32(MIXER_ROUTEMNGR + p * 8)
        data = m.u32(MIXER_ROUTEMNGR + p * 8 + 4)
        label = ENPLAYERCHANNEL[p] if p < len(ENPLAYERCHANNEL) else 'past enum'
        print('  player[%d] %-10s idx=%s  Float2* = %s' % (p, label, idx, '0x%08x' % data if data else 'NULL'))
    for i in range(len(ENMIXERINPUT)):
        e = m.u32(MIXER_ROUTEMNGR + ROUTE_INPUT_OFF + i * 4)
        if not e:
            print('  input %d %-13s -> NULL (nothing routed here)' % (i, ENMIXERINPUT[i]))
            continue
        print('  input %d %-13s -> player entry 0x%08x (channel %s, Float2* 0x%08x)'
              % (i, ENMIXERINPUT[i], e, m.u32(e), m.u32(e + 4)))


def dump_source_arrays(m, me):
    """Which channel objects feed the master and the headphones, and which buffer of each.

    Both initSourcePointers write their resolved list with a PRE-INDEXED store:
      HeadphoneChannel: add ip,r0,#0x24 / str r2,[ip,#4]!   -> the array starts at +0x28, count at +0x44
      MasterOutChannel: add r4,r0,r1,lsl #2 / str r2,[r4,#0x54] -> the array starts at +0x54, count at +0x70
    Reading the arrays at the wrong base shows a 1 where the first pointer should be, which is
    exactly the trap this function used to fall into. Slots between the count and the array are the
    capacity: 7 each, the number of EnMixerInput values, so there is room for more sources than the
    unit uses today.
    """
    for off in range(0, 64 * 4, 4):
        begin, end, cap = (m.u32(me + off), m.u32(me + off + 4), m.u32(me + off + 8))
        if not begin or not end or not cap or not (begin <= end <= cap):
            continue
        span = end - begin
        if span <= 0 or span % 4 or span > 0x40:
            continue
        for i in range(span // 4):
            obj = m.u32(begin + 4 * i)
            if not obj:
                continue
            vt = m.u32(obj)
            name = VTABLES.get(vt - 8)
            if name not in ('mixerengine::MasterOutChannel', 'mixerengine::HeadphoneChannel'):
                continue
            if name.endswith('MasterOutChannel'):
                arr, cnt_off, mic = 0x54, 0x70, m.u32(obj + 0x50)
            else:
                arr, cnt_off, mic = 0x28, 0x44, None
            cnt = m.u32(obj + cnt_off) or 0
            print('\n  %s @ 0x%08x: count=%d at +0x%x, array at +0x%x, capacity %d%s'
                  % (name, obj, cnt, cnt_off, arr, (cnt_off - arr) // 4,
                     '' if mic is None else ', MIC at +0x50 = 0x%08x' % (mic or 0)))
            # The vector of channel objects this output was told about (OutputChannel::setInputChannels).
            vb, ve = m.u32(obj + 0x14), m.u32(obj + 0x18)
            if vb and ve and ve >= vb and (ve - vb) % 4 == 0 and (ve - vb) <= 0x40:
                print('      setInputChannels vector: %d objects' % ((ve - vb) // 4))
                for k in range((ve - vb) // 4):
                    ch = m.u32(vb + 4 * k)
                    inp = m.u32(ch + MIXERCH_INPUT_OFF) if ch else None
                    print('        [%d] 0x%08x %-34s input=%s'
                          % (k, ch or 0, cls(m.u32(ch)) if ch else 'NULL', inp))
            else:
                print('      setInputChannels vector unreadable (+0x14=0x%08x +0x18=0x%08x)'
                      % (vb or 0, ve or 0))
            for k in range(min(cnt, 8)):
                p = m.u32(obj + arr + 4 * k)
                print('      src[%d] @ +0x%02x = 0x%08x  %s'
                      % (k, arr + 4 * k, p or 0, PTRMAP.get(p, '(not one of the channel buffers)')))


def scan_vectors(m, base, words=24):
    """Find plausible std::vector<T*> triples in an object, instead of hardcoding offsets.

    A vector is three consecutive pointers begin <= end <= cap into the same heap region, with
    (end-begin) a multiple of 4. Scanning for that shape finds the mixer's vectors without a
    disassembly pass per vector, and -- more to the point -- it cannot silently report a wrong
    offset as real data: a bad guess fails the shape test and is simply not listed.

    The shape test alone is far too weak, though. Allowing spans up to 0x1000 matched a stretch of
    mostly-zero memory as a 1024-entry vector and buried the real answer in hundreds of NULL rows.
    So the test also demands what a mixer channel vector actually looks like: few entries, every
    one a readable heap pointer, and every object carrying a small value at MIXERCH_INPUT_OFF.
    That last part is the real discriminator -- garbage passes the pointer-ordering test easily,
    but it does not hold an EnMixerInput in the right place at every element.
    """
    out = []
    for off in range(0, words * 4, 4):
        begin, end, cap = (m.u32(base + off), m.u32(base + off + 4), m.u32(base + off + 8))
        if not begin or not end or not cap:
            continue
        if not (begin <= end <= cap):
            continue
        span = end - begin
        if span == 0 or span % 4 or span > 0x40:      # at most 16 channels, not 1024
            continue
        if not (0x01000000 < begin < 0xf0000000):
            continue
        entries = []
        for i in range(span // 4):
            obj = m.u32(begin + 4 * i)
            if not obj or not (0x01000000 < obj < 0xf0000000):
                entries = None
                break
            inp = m.u32(obj + MIXERCH_INPUT_OFF)
            if inp is None or inp > 15:
                entries = None
                break
            entries.append((obj, inp))
        if entries:
            out.append((off, begin, entries))
    return out


def find_pid():
    try:
        out = subprocess.run(['pgrep', '-x', 'rbp-pi'], capture_output=True, text=True).stdout
    except OSError as e:
        return None, str(e)
    pids = [int(x) for x in out.split()]
    if not pids:
        return None, 'rbp-pi is not running'
    return pids[0], None


class Mem:
    """Reader for another process's memory. Every miss is reported, never guessed around."""

    def __init__(self, pid):
        self.fd = os.open('/proc/%d/mem' % pid, os.O_RDONLY)

    def read(self, addr, n):
        try:
            return os.pread(self.fd, n, addr)
        except OSError:
            return None

    def u32(self, addr):
        b = self.read(addr, 4)
        return None if b is None or len(b) != 4 else struct.unpack('<I', b)[0]


def main():
    pid, err = find_pid()
    if err:
        print('engine-probe: %s' % err, file=sys.stderr)
        return 1
    print('rbp-pi pid %d' % pid)
    try:
        m = Mem(pid)
    except OSError as e:
        print('engine-probe: cannot read its memory (%s) -- run as root' % e, file=sys.stderr)
        return 1

    singles = {}
    for name, addr in SYM.items():
        v = m.u32(addr)
        singles[name] = v
        print('  %-34s @ 0x%08x -> %s' % (name, addr, '0x%08x' % v if v else 'NULL / unreadable'))

    pe = singles['PlayEngine::_singletonInstance']
    if not pe:
        print('\nPlayEngine is not constructed yet; nothing further to read.')
        return 0

    print('\nPlayEngine @ 0x%08x' % pe)
    sizes = {}
    for name, off in VECTORS.items():
        begin, end = m.u32(pe + off), m.u32(pe + off + 4)
        if begin is None or end is None:
            print('  %-16s unreadable at +0x%02x' % (name, off))
            continue
        # A negative or absurd span means the offset guess is wrong, not that the vector is huge.
        span = end - begin
        if span < 0 or span > 0x10000 or span % 4:
            print('  %-16s +0x%02x begin=0x%08x end=0x%08x  -- implausible span %d, not a vector'
                  % (name, off, begin, end, span))
            continue
        n = span // 4
        sizes[name] = n
        print('  %-16s +0x%02x begin=0x%08x end=0x%08x  %d entr%s'
              % (name, off, begin, end, n, 'y' if n == 1 else 'ies'))
        for i in range(n):
            p = m.u32(begin + 4 * i)
            label = ENPLAYERCHANNEL[i] if name.startswith('players') and i < len(ENPLAYERCHANNEL) else ''
            print('      [%d] 0x%08x  %s' % (i, p or 0, label))

    n = sizes.get('players (main)')
    if n is not None:
        print('\nWhat this settles:')
        print('  createPlayer() derives the new channel from this vector\'s size, so the next')
        print('  appended player would be EnPlayerChannel %d (%s).'
              % (n, ENPLAYERCHANNEL[n] if n < len(ENPLAYERCHANNEL) else 'past the named enum'))
        if n < len(ENPLAYERCHANNEL):
            print('  That COLLIDES with an existing meaning. Appending is not safe as-is.')
        else:
            print('  That is past every named value, so appending does not collide.')

    # ---- The mixer side: which EnMixerInput slots actually exist in this running unit ----
    me = singles['MixerEngine::_singletonInstance']
    if not me:
        print('\nMixerEngine is not constructed; the routing question stays open.')
        return 0
    print('\nMixerEngine @ 0x%08x -- vector-shaped triples found:' % me)
    seen = set()
    for off, begin, entries in scan_vectors(m, me):
        print('  +0x%02x  begin=0x%08x  %d entr%s'
              % (off, begin, len(entries), 'y' if len(entries) == 1 else 'ies'))
        for i, (obj, inp) in enumerate(entries):
            seen.add(inp)
            name = ENMIXERINPUT[inp] if inp < len(ENMIXERINPUT) else '(past the named enum)'
            print('      [%d] 0x%08x  input=%d %s' % (i, obj, inp, name))
    if seen:
        free = [i for i in range(len(ENMIXERINPUT)) if i not in seen]
        print('\n  occupied inputs: %s' % ', '.join(
            '%d %s' % (i, ENMIXERINPUT[i]) for i in sorted(seen) if i < len(ENMIXERINPUT)))
        print('  FREE inputs    : %s'
              % (', '.join('%d %s' % (i, ENMIXERINPUT[i]) for i in free) or 'none'))
    print('\nRead the inputs present above against EnMixerInput. A value that appears on NO object')
    print('is a slot no channel occupies in this unit -- a candidate for decks 3/4. A value that')
    print('does appear is taken, and duplicating it would hide the original from getInputChObject,')
    print('whose search @ 0x57b94 returns the first match.')

    if '--bufs' in sys.argv:
        dump_bufs(m, me)
        dump_source_arrays(m, me)
    return 0


if __name__ == '__main__':
    sys.exit(main())
