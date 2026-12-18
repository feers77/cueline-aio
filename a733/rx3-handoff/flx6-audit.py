#!/usr/bin/env python3
"""flx6-audit.py -- find controller messages the bridge receives and silently drops.

Why this exists:

three controls were found mapped to notes the FLX6 does not send -- both BEAT arrows (mapped
0x4A/0x4B, actually 0x06/0x07) and BACK (mapped 0x42, actually 0x65). Every one of them failed the
same way: the hardware sent the real note, `note()` matched nothing, the dispatch chain ran off the
end, and the message was dropped without a word. Nothing in the logs said "unmapped", so the
buttons looked like firmware limitations rather than mapping bugs, and they stayed broken.

That failure mode is invisible by construction, so it needs a tool rather than attention. With
RX3_BRIDGE_LOG=1 the bridge already logs both halves of every translation:

    17:48:42 midi 94 06 7f                                  <- what arrived
    17:48:42 key=4490 op=0 ch=0 val=0 a=0.000 x=0           <- what went out

So a message that produces no `key=` line before the next `midi` line was dropped. This pairs them
up and reports, per (status, data1), how many arrived and how many produced nothing.

What it canNOT tell you, and why you still need the hardware:

- A control that is never touched produces no lines at all, so silence here is not proof of a
  correct map. Coverage is the operator's job: touch everything once, then audit.
- A message mapped to the WRONG key still produces a `key=` line and looks clean. This finds
  dropped messages, not mislabelled ones.
- Some drops are deliberate. Pad modes with no RX3 equivalent, and the channels of decks 3 and 4,
  are dropped on purpose; `--known` lists those so real finds are not buried.

usage: flx6-audit.py [bridge.log] [--all]
       (default log: /var/log/rx3/bridge.log; --all also lists what maps fine)
"""

import collections
import re
import sys

MIDI = re.compile(r'midi ([0-9a-f]{2}) ([0-9a-f]{2}) ([0-9a-f]{2})')
KEY = re.compile(r'key=([0-9a-f]{4})')

# Drops that are intended, so they do not look like findings. Keep this list short and justified:
# anything added here stops being reported, which is exactly how the three real bugs stayed hidden.
#
# Note which HALF of each 14-bit pair is the silent one, because it is the opposite of what you
# would guess: the tempo MSB (0x00) is stored by DECK_CC_14 and returns without sending, and the
# LSB (0x20) is what computes the value and emits the key. For the EQ/trim/fader group it is the
# other way round -- the coarse CC emits immediately and its LSB is the half that drops.
KNOWN = {
    (0xb0, 0x00): 'tempo MSB, stored until the LSB arrives and emits',
    (0xb1, 0x00): 'tempo MSB, stored until the LSB arrives and emits',
    (0xb4, 0x02): 'BEAT FX depth MSB, stored until the LSB (0x22) arrives and emits',
    (0xb5, 0x02): 'BEAT FX depth MSB on the second bank',
    (0xb6, 0x37): 'COLOR ch1 LSB; the coarse CC already emitted',
    (0xb6, 0x38): 'COLOR ch2 LSB; the coarse CC already emitted',
    (0xb6, 0x3f): 'crossfader LSB; the coarse CC already emitted',
}
for _ch in (0xb0, 0xb1):
    for _lsb in (0x24, 0x27, 0x2b, 0x2f, 0x33):
        KNOWN[(_ch, _lsb)] = 'EQ/trim/fader LSB echo; the coarse CC already emitted'

# The per-channel COLOR (FX FILTER) knobs of channels 3 and 4, coarse and LSB. These are real
# messages from a real knob -- measured, 107 and 116 of them from one sweep each -- and they are
# dropped because there is no deck 3 or 4 to send them to, not because the mapping is wrong. Same
# category as the ch2/ch3 traffic below, but they arrive on ch6 with the rest of the mixer, so the
# channel-level rule does not cover them.
for _cc, _which in ((0x19, 3), (0x1a, 4), (0x39, 3), (0x3a, 4)):
    KNOWN[(0xb6, _cc)] = 'COLOR ch%d; no deck %d to route it to yet' % (_which, _which)

# Whole MIDI channels that are dropped by design today. Decks 3 and 4 report on ch2/ch3 and the
# bridge discards them at the end of the dispatch chain -- that is the current two-deck product,
# not a bug, and listing them keeps a four-deck-capable controller from burying the real finds.
KNOWN_CHANNELS = {2: 'deck 3 (not wired to a player yet)',
                  3: 'deck 4 (not wired to a player yet)'}


def audit(path):
    """Return (arrived, dropped) counters keyed by (status, data1, on).

    The pairing rule is positional: a `key=` line belongs to the most recent `midi` line. That
    holds because the bridge writes the key immediately from the same thread that read the message
    (send() is called inside note()/cc()), and it is why this must run on a log written by ONE
    bridge -- two of them interleave at independent file offsets and the pairing becomes fiction.

    Note-on and note-off are tracked apart, because conflating them makes the tool useless. The
    FLX6 dumps the state of every cycling control at handshake as a burst of note-offs, and plenty
    of handlers deliberately act on the press only (`if down:`), so a dropped note-off is usually
    correct. A dropped note-ON is the signal worth chasing. Reporting both together buried sixteen
    harmless state-dump offs on the first real run and would have trained us to ignore the output.
    """
    arrived = collections.Counter()
    dropped = collections.Counter()
    pending = None                  # key still waiting to see if it produced a key= line
    for line in open(path, errors='replace'):
        m = MIDI.search(line)
        if m:
            if pending is not None:
                dropped[pending] += 1
            st, d1, d2 = (int(m.group(i), 16) for i in (1, 2, 3))
            # For notes the third element says on/off; for CCs it is always None, since a CC has no
            # press and release and its value is not part of its identity.
            on = None if 0xB0 <= st < 0xC0 else (d2 > 0)
            k = (st, d1, on)
            arrived[k] += 1
            pending = k
            continue
        if KEY.search(line) and pending is not None:
            pending = None
    if pending is not None:
        dropped[pending] += 1       # last message in the file, nothing after it
    return arrived, dropped


def unused_keys(src_path='controller-bridge.py'):
    """Keys defined in the bridge's K table that it never sends.

    The other direction of the same blindness, and it needs no hardware at all. A key can be
    perfectly correct and simply never reached: VINYL was found this way (K['vinyl'] = 0x4104,
    defined once and used nowhere), and so were searchrev, trackfwd, trackrev, fxtime, cfxfilter,
    cfxknob and usb1. The log audit cannot see these, because nothing ever arrives to be dropped.

    Counting is textual -- a name used as K['x'] or as a table value 'x' both count -- but comments
    are stripped first, and that is not a detail. Writing "K['searchrev'] has no mapping" in a
    comment made searchrev look used and silently dropped it from this report, which is the exact
    failure this tool exists to prevent, reproduced inside the tool. Stripping comments keeps the
    error on the safe side: a name mentioned in prose is still reported, and a real use is not.
    """
    try:
        src = open(src_path).read()
    except OSError as e:
        return None, str(e)
    m = re.search(r"^K = dict\((.*?)\)\n", src, re.S | re.M)
    if not m:
        return None, 'no K = dict(...) table found in %s' % src_path
    table, body = m.group(1), src[m.end():]
    # Drop comments, keeping the line structure. Crude on strings containing '#', which is fine
    # here: the risk is reporting one extra name, never hiding one.
    body = '\n'.join(re.sub(r'#.*$', '', ln) for ln in body.splitlines())
    out = []
    for name in re.findall(r"(\w+)=0x[0-9a-fA-F]+", table):
        if not re.search(r"K\['%s'\]|'%s'" % (name, name), body):
            code = re.search(r"%s=(0x[0-9a-fA-F]+)" % name, table).group(1)
            out.append((name, code))
    return out, None


def main():
    args = [a for a in sys.argv[1:] if not a.startswith('--')]
    show_all = '--all' in sys.argv
    path = args[0] if args else '/var/log/rx3/bridge.log'

    if '--keys' in sys.argv:
        dead, err = unused_keys(args[0] if args else 'controller-bridge.py')
        if err:
            print('flx6-audit: %s' % err, file=sys.stderr)
            return 2
        if dead:
            print('Defined in K and never sent (%d):' % len(dead))
            for name, code in dead:
                print('  %-12s %s' % (name, code))
            print('\nEach is either a control not yet mapped to its note, or a key this model has')
            print('no handler for. VINYL was the second kind: rbp-pi has no UiKey_Vinyl at all.')
        else:
            print('Every key in K is sent somewhere.')
        return 0
    try:
        arrived, dropped = audit(path)
    except OSError as e:
        print('flx6-audit: %s' % e, file=sys.stderr)
        return 2
    if not arrived:
        print('flx6-audit: no raw MIDI in %s -- is RX3_BRIDGE_LOG=1 set?' % path)
        return 1

    findings, releases, intended, fine = [], [], [], []
    for k in sorted(arrived, key=lambda k: (-dropped[k], k[:2])):
        st, d1, on = k
        row = (st, d1, on, arrived[k], dropped[k])
        if dropped[k] == 0:
            fine.append(row)
        elif (st, d1) in KNOWN or (st & 0x0F) in KNOWN_CHANNELS:
            intended.append(row)
        elif on is False:
            # A release that goes nowhere while its press is handled: normal for the many `if down:`
            # handlers. Kept separate rather than hidden, since a release dropped whose press is
            # ALSO dropped is a genuinely unmapped control and shows up in findings anyway.
            releases.append(row)
        else:
            findings.append(row)

    def dump(rows, note=None):
        for st, d1, on, n, d in rows:
            kind = 'note' if 0x90 <= st < 0xB0 else ('cc' if 0xB0 <= st < 0xC0 else '??')
            half = '' if on is None else ('  on ' if on else '  off')
            why = KNOWN.get((st, d1)) or KNOWN_CHANNELS.get(st & 0x0F)
            tag = '   <- %s' % why if note and why else ''
            print('  %-4s ch%-2d 0x%02x%s   arrived %4d  dropped %4d%s'
                  % (kind, st & 0x0F, d1, half, n, d, tag))

    print('%s: %d distinct messages, %d arrived in total'
          % (path, len(arrived), sum(arrived.values())))
    if findings:
        print('\nDROPPED, not accounted for -- these are the candidates for a wrong mapping:')
        dump(findings)
    else:
        print('\nNothing dropped that is not accounted for.')
    if intended:
        print('\nDropped on purpose:')
        dump(intended, note=True)
    if releases and show_all:
        print('\nReleases with no key, press handled (normal for press-only handlers):')
        dump(releases)
    elif releases:
        print('\n%d note-off-only drops not shown (press-only handlers); --all to see them.'
              % len(releases))
    if show_all and fine:
        print('\nTranslated fine:')
        dump(fine)
    print('\nReminder: a control nobody touched produces no lines, so this proves nothing about')
    print('buttons that were not pressed. Touch every control once, then re-run.')
    return 0


if __name__ == '__main__':
    sys.exit(main())
