#!/usr/bin/env python3
"""deck-probe.py -- the Fase B instrument: what has to change for decks 3 and 4 to sound.

engine-probe.py answered the Fase A question (where the player vector is, which mixer inputs are
taken). This answers the next one, which is about the AUDIO PATH rather than the object graph: a
mixer channel finds its audio through MixerRouteMngr by its own EnMixerInput, not through anything
the deck owns -- so what is the smallest set of writes that puts two more players on the master bus
*and* on cue?

Everything here is read-only, for the same reason engine-probe.py is: rbp-pi is ET_EXEC and not PIE,
so /proc/<pid>/mem answers these questions without stopping the audio, and a wrong guess costs a
report instead of a dead deck.

The last section prints the write set as concrete (address, value) pairs. Read it before touching
control-shim.c: the addresses come from the live pointers, not from a comment.
"""

import os
import struct
import subprocess
import sys

SYM = {
    'PlayEngine':  0x011497d0,
    'MixerEngine': 0x011493c0,
    'DjEngineIF':  0x011492d8,
}

# vtable symbol addresses from `nm -C rbp-pi-bin | grep "vtable for"`; an object's first word is
# this + 8. Naming the class is what makes the buffer dump mean anything: the four buffer slots
# below are written by different code per class.
VT = {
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
CHANNEL_CLASSES = frozenset([
    'mixerengine::InputChannel', 'mixerengine::MixerChannel', 'mixerengine::UsbChannel',
    'mixerengine::MicChannel', 'mixerengine::AuxChannel', 'mixerengine::PreviewChannel',
])

ENMIXERINPUT = ['CH_0', 'CH_1', 'PREVIEW', 'MIC_0', 'AUX', 'PC_MASTER', 'PC_HEADPHONE']
ENPLAYERCHANNEL = ['DECODER_0', 'DECODER_1', 'PREVIEW', 'MIC_0', 'EXT_0', 'EXT_1', 'AUX',
                   'USB_0', 'USB_1']

MIXER_ROUTEMNGR = 0x01149f08      # djengine::MixerRouteMngr::m_stPlayerOutput
ROUTE_SLOTS = 9                   # entries of {channel, Float2*} at stride 8
ROUTE_INPUT_OFF = 0x48            # then one pointer per EnMixerInput

# The offsets, all of them read off the disassembly (armdis.py over rbp-pi-bin):
#
#   djengine::MixerRouteMngr
#     initialize()              0x856dc  9 entries of {channel, Float2*}, stride 8
#     setPlayEngineDataPointer  0x85770  entry[c] = {c, data}      <- PlayerChannel::initResources
#     setRoute(player, input)   0x85788  [0x48 + input*4] = &entry[player]
#     getPlayerDataPointer(inp) 0x85898  *(*(0x1149f08 + inp*4 + 0x48) + 4)
#   so a channel mixes whatever player the ROUTE TABLE points at, looked up by that channel's own
#   EnMixerInput. Routing is pure data, which is the whole reason this is possible without patches.
#
#   mixerengine::MixerEngine::update  0x581d4
#     for (obj in vector[+0x00]) obj->vtable[+8](n)   -- every input object, no channel check, so a
#     channel added to that vector is driven for free.
#
#   the four Float2 buffers of an InputChannel (the ctor 0x9d518 zeroes +0x18..+0x24, and
#   InputChannel::changeBufferSize 0x9d5b4 frees and reallocates exactly those four):
#     +0x20  master: what MasterOutChannel::initSourcePointers (0x59778) reads for EVERY input
#     +0x24  cue:   what HeadphoneChannel::initSourcePointers (0x591b8) reads for inputs 0/1/2
#     +0x1c  cue:   ... for input 6
#     +0x18  cue:   ... for inputs 3/4/5
#   and who fills them:
#     MixerChannel::update 0x9e890 + updateFilter 0x9e3fc -> +0x1c raw, +0x20 master, +0x24 cue
#     PreviewChannel::update 0x9eeb8                     -> +0x24
#     UsbChannel::update 0x9f134                         -> +0x20 if input==5 else +0x1c
#   That last line is the cue hole: a UsbChannel at input 5 never writes +0x18, which is the slot
#   the headphones read for input 5. Aliasing obj+0x18 onto obj+0x20 fixes it with one word.
CUE_SLOT = {0: 0x24, 1: 0x24, 2: 0x24, 3: 0x18, 4: 0x18, 5: 0x18, 6: 0x1c}
MASTER_SLOT = 0x20
OUT = {  # per output channel: source array base, count field, capacity
    'mixerengine::MasterOutChannel': (0x54, 0x70),
    'mixerengine::HeadphoneChannel': (0x28, 0x44),
}


def cls(vptr):
    if not vptr:
        return 'NULL'
    return VT.get(vptr - 8, 'vptr 0x%08x' % vptr)


def f32(w):
    return struct.unpack('<f', struct.pack('<I', w & 0xffffffff))[0] if w is not None else None


class Mem:
    def __init__(self, pid):
        self.fd = os.open('/proc/%d/mem' % pid, os.O_RDONLY)

    def u32(self, addr):
        try:
            b = os.pread(self.fd, 4, addr)
        except OSError:
            return None
        return struct.unpack('<I', b)[0] if len(b) == 4 else None

    def vec(self, base):
        """(begin, end, cap) of a std::vector, or None if it does not look like one."""
        b, e, c = self.u32(base), self.u32(base + 4), self.u32(base + 8)
        if not b or not e or not c or not (b <= e <= c) or (e - b) % 4:
            return None
        return b, e, c


def find_vectors(m, base, words=64, classes=None):
    out = []
    for off in range(0, words * 4, 4):
        v = m.vec(base + off)
        if not v or v[1] - v[0] == 0 or v[1] - v[0] > 0x40:
            continue
        objs = [m.u32(v[0] + 4 * i) for i in range((v[1] - v[0]) // 4)]
        if any(not o or not (0x01000000 < o < 0xf0000000) for o in objs):
            continue
        names = [cls(m.u32(o)) for o in objs]
        if classes and any(n not in classes for n in names):
            continue
        out.append((off, v, objs, names))
    return out


def channels(m, me):
    for off, (b, e, c), objs, names in find_vectors(m, me, 16, CHANNEL_CLASSES):
        if off != 0x00:
            continue
        return [{'obj': obj, 'cls': name, 'input': m.u32(obj + 0x14),
                 'bufs': {o: m.u32(obj + o) for o in (0x18, 0x1c, 0x20, 0x24)},
                 'gain': {o: m.u32(obj + o) for o in (0xc8, 0xd0, 0xd8, 0xe8)}}
                for obj, name in zip(objs, names)]
    return []


def players(m, pe):
    out = []
    for off, label in ((0x0c, 'decks'), (0x18, 'preview')):
        v = m.vec(pe + off)
        if not v:
            continue
        for i in range((v[1] - v[0]) // 4):
            p = m.u32(v[0] + 4 * i)
            out.append({'vector': off, 'label': label, 'i': i, 'obj': p,
                        'cls': cls(m.u32(p)), 'channel': m.u32(p + 4),
                        'float2': m.u32(p + 8)})
    return out


def buffer_owner(buf, chans):
    for c in chans:
        for o, v in c['bufs'].items():
            if v and v == buf:
                return '%s (input %s %s) +0x%02x' % (c['cls'], c['input'],
                                                     ENMIXERINPUT[c['input']], o)
    return 'not one of the channel buffers'


def usb_writes(input_id):
    return (0x20,) if input_id == 5 else (0x1c,)


def main():
    try:
        pid = int(subprocess.run(['pgrep', '-x', 'rbp-pi'], capture_output=True,
                                 text=True).stdout.split()[0])
    except (IndexError, ValueError):
        print('deck-probe: rbp-pi is not running', file=sys.stderr)
        return 1
    try:
        m = Mem(pid)
    except OSError as e:
        print('deck-probe: cannot read its memory (%s) -- run as root' % e, file=sys.stderr)
        return 1
    print('rbp-pi pid %d' % pid)

    pe, me = m.u32(SYM['PlayEngine']), m.u32(SYM['MixerEngine'])
    if not pe or not me:
        print('deck-probe: engines not constructed (PlayEngine=%s MixerEngine=%s)' % (pe, me))
        return 1

    chans = channels(m, me)
    players_l = players(m, pe)

    print('\n--- playengine::Player (createPlayer 0x604dc appends to PlayEngine+0x0c)')
    for p in players_l:
        print('  %-8s [%d] 0x%08x %-30s channel=%s Float2*=0x%08x'
              % (p['label'], p['i'], p['obj'], p['cls'], p['channel'], p['float2'] or 0))
    v = m.vec(pe + 0x0c)
    if v:
        print('  deck vector begin=0x%08x end=0x%08x cap=0x%08x: %d used of %d allocated'
              % (v[0], v[1], v[2], (v[1] - v[0]) // 4, (v[2] - v[0]) // 4))
    print('  which vector does PlayEngine::update (0x5d1a0) drive? It walks begin=[pe+0x00],')
    print('  end=[pe+0x04] and calls vtable+0x8 on each -- NOT the +0x0c vector createPlayer')
    print('  appends to. So what lives at pe+0x00:08:0c matters more than anything else here:')
    for off, vv, objs, names in find_vectors(m, pe, 24):
        print('    pe+0x%02x: %d objects -> %s' % (off, len(objs), ', '.join(names)))
        for o, n in zip(objs, names):
            print('        0x%08x %s  [0]=0x%08x [4]=0x%08x [8]=0x%08x [0x14]=0x%08x'
                  % (o, n, m.u32(o) or 0, m.u32(o + 4) or 0, m.u32(o + 8) or 0, m.u32(o + 0x14) or 0))
    if not m.vec(pe + 0x00):
        print('    (pe+0x00 is not shaped as a vector of heap objects)')
    # The period size every Player::changeBufferSize(int) wants. Not stored anywhere obvious, but the
    # Float2 buffer was calloc'd n*8, and glibc keeps the chunk size in the word before it.
    for p in players_l:
        if not p['float2']:
            continue
        hdr = m.u32(p['float2'] - 8)
        print('  pe %s[%d] Float2 0x%08x: malloc header 0x%x -> %d bytes -> %d frames'
              % (p['label'], p['i'], p['float2'], hdr or 0, (hdr or 0) & ~7, ((hdr or 0) & ~7) // 8))

    print('\n--- mixerengine input channels (MixerEngine+0x00, all 7 driven by update 0x581d4)')
    for c in chans:
        inp = c['input']
        # Only the three classes on the deck path were reversed against the disassembly. Mic and Aux
        # say "not reversed" rather than "DEAD": claiming a silent channel we never checked would be
        # the kind of confident wrong number this tool exists to avoid.
        written = None
        if c['cls'] == 'mixerengine::MixerChannel':
            written = (0x1c, 0x20, 0x24)
        elif c['cls'] == 'mixerengine::PreviewChannel':
            written = (0x24,)
        elif c['cls'] == 'mixerengine::UsbChannel':
            written = usb_writes(inp)
        cue = CUE_SLOT.get(inp)
        print('  input %s %-13s %-34s @0x%08x' % (inp, ENMIXERINPUT[inp], c['cls'], c['obj']))
        print('      buffers ' + '  '.join('+0x%02x=%s' % (o, '0x%08x' % c['bufs'][o] if c['bufs'][o]
                                                           else 'NULL') for o in (0x18, 0x1c, 0x20, 0x24)))
        if written is None:
            print('      written: not reversed (%s); master slot +0x20 = %s, cue slot +0x%02x = %s'
                  % (c['cls'], 'set' if c['bufs'][0x20] else 'NULL', cue or 0,
                     'set' if cue and c['bufs'][cue] else 'NULL'))
        else:
            def verdict(slot):
                if not c['bufs'][slot]:
                    return 'NULL buffer'
                return 'OK' if slot in written else 'DEAD: nothing writes this slot'
            print('      written %s | master +0x20: %s | cue +0x%02x: %s'
                  % (','.join('+0x%02x' % o for o in written), verdict(0x20), cue or 0,
                     verdict(cue) if cue else 'n/a'))
        print('      gain +0xc8=%s +0xd0=%s +0xd8=%s (float %s) +0xe8=%s'
              % (c['gain'][0xc8], c['gain'][0xd0], c['gain'][0xd8],
                 '%.4f' % f32(c['gain'][0xd8]) if c['gain'][0xd8] else '0', c['gain'][0xe8]))

    print('\n--- MixerRouteMngr route table (what each input would mix today)')
    for i in range(len(ENMIXERINPUT)):
        e = m.u32(MIXER_ROUTEMNGR + ROUTE_INPUT_OFF + i * 4)
        if not e:
            print('  input %d %-13s NULL' % (i, ENMIXERINPUT[i]))
            continue
        data = m.u32(e + 4)
        owner = next((p for p in players_l if p['float2'] == data), None)
        print('  input %d %-13s entry@0x%08x channel=%s Float2*=0x%08x %s'
              % (i, ENMIXERINPUT[i], e, m.u32(e), data or 0,
                 '== player %s %s' % (owner['i'], owner['cls']) if owner else '== no deck player'))

    print('\n--- the two output channels, and how much room they have')
    outs = {}
    for off, (b, e, c), objs, names in find_vectors(m, me, 64):
        for obj, name in zip(objs, names):
            if name not in OUT:
                continue
            arr, cnt_off = OUT[name]
            cnt = m.u32(obj + cnt_off) or 0
            srcv = m.vec(obj + 0x14)
            cap = (cnt_off - arr) // 4
            outs[name] = {'obj': obj, 'arr': arr, 'cnt': cnt, 'cap': cap, 'srcv': srcv}
            print('  %s @0x%08x: %d of %d source slots used (array +0x%02x, count +0x%02x);'
                  ' object vector %d of %d'
                  % (name, obj, cnt, cap, arr, cnt_off,
                     ((srcv[1] - srcv[0]) // 4) if srcv else -1,
                     ((srcv[2] - srcv[0]) // 4) if srcv else -1))
            for k in range(cnt):
                p = m.u32(obj + arr + 4 * k)
                print('      src[%d] @ +0x%02x = 0x%08x  %s' % (k, arr + 4 * k, p or 0,
                                                                buffer_owner(p, chans)))

    print('\n--- Fase B write set (deck 3 -> input 5, deck 4 -> input 6)')
    for deck, inp in ((3, 5), (4, 6)):
        c = next((x for x in chans if x['input'] == inp), None)
        if not c:
            print('  deck %d: no channel object with input %d' % (deck, inp))
            continue
        written = usb_writes(inp)
        cue = CUE_SLOT[inp]
        src = written[0]                    # the one slot this UsbChannel actually fills
        print('  deck %d -> input %d (%s), object 0x%08x, class %s, update() writes +0x%02x'
              % (deck, inp, ENMIXERINPUT[inp], c['obj'], c['cls'], src))
        print('      1. DjEngineIF::setRoute(%d, %d)  @ 0x50598'
              '   (route entry &0x%08x -> MixerRouteMngr::setRoute 0x85788)'
              % (deck - 1, inp, MIXER_ROUTEMNGR + (deck - 1) * 8))
        # Aliasing, not allocating: the buffers all exist (the ctor zeroes the four, and
        # InputChannel::changeBufferSize 0x9d5b4 reallocates exactly these four), and the outputs
        # read them by a fixed offset chosen from the EnMixerInput. So pointing the unread slot at
        # the slot that IS written is one word, survives nothing else, and needs no new object.
        for field, why in ((cue, 'cue'), (MASTER_SLOT, 'master')):
            if field in written:
                print('      2. %s reads +0x%02x, which update() writes -- nothing to do'
                      % (why, field))
                continue
            print('      2. *(0x%08x) = 0x%08x    %s reads +0x%02x but only +0x%02x is written:'
                  ' alias it onto the same Float2' % (c['obj'] + field, c['bufs'][src] or 0,
                                                      why, field, src))
        for name, o in outs.items():
            arr, cnt, cap = o['arr'], o['cnt'], o['cap']
            field = MASTER_SLOT if name == 'mixerengine::MasterOutChannel' else cue
            want = c['bufs'][field] or (c['bufs'][src] if field == cue else 0)
            have = [m.u32(o['obj'] + arr + 4 * k) for k in range(cnt)]
            if want and want in have:
                print('      3. %s already lists it (src[%d])' % (name, have.index(want)))
                continue
            if cnt >= cap:
                print('      3. %s is FULL (%d/%d) -- its source array has no slot for another input'
                      % (name, cnt, cap))
                continue
            print('      3. *(0x%08x) = 0x%08x ; *(0x%08x) = %d    [%s src[%d] = the +0x%02x buffer]'
                  % (o['obj'] + arr + 4 * cnt, want, o['obj'] + OUT[name][1], cnt + 1,
                     'master' if name == 'mixerengine::MasterOutChannel' else 'cue', cnt, field))
    print('\nOrder matters: createPlayer x2 (0x604dc) first, then PlayEngine::changeBufferSize(0x5d150)')
    print('so each new Player gets its Float2 buffer and registers it through initResources (0xa00b0)')
    print('-- only then does setRoute hand a real buffer to the mixer.')
    return 0


if __name__ == '__main__':
    sys.exit(main())
