"""Generate src/mw_breakers.h: MW's pursuit breaker event data, read from Most Wanted's TRACKS/L2RA.BUN.

usage: python tools/gen_breakers.py "<MW>/TRACKS/L2RA.BUN" src/mw_breakers.h "<MW>/GLOBAL/attributes.bin" "<MW>/GLOBAL/InGameB.bun"

Each MW breaker is a compound smackable whose EventSequencer script is a CARP group ('PRAC' magic, 'srtS' string
table) in L2RA.BUN container 0x8003B810 (one 0x3B811 chunk per smackable type). A breaker's outcome event list holds
EPlayRaceNIS (0x66666DC8), EBreakerStopCops (0xDDA7829B) and EMomentStrm (0xF07A31AC). An event's static data starts
with its id; EBreakerStopCops' is {id, fEventRadius, fDuration} (EBreakerStopCops.hpp). Event list entries
{id, size 0x10, data offset, pad} are skipped (their second dword is the size 0x10).
EMomentStrm's static data is {id, fAttribStrm, fAttribKey} (EMomentStrm.hpp); fAttribStrm is a reference into the
script's 'srtS' string table (tag 0x6353 'Sc', low word = string index). The event (dtor 0x622860) sends
MGamePlayMoment(position, StringToKey(fAttribStrm)) to SFXObj_MomentStrm::ReceiveMoment, which plays the
aud_moment_strm collection's stream: Csis::SoundFX_Select(stream, param) -> NISAudio.big (introaudio::LoadMoment
takes the bit ordinals of the two masks). "unpause" is resolved by MW against its world markers (kMomentMarkers).
CAnimCandidateData's moment table (CMomentAnim {bStringHash(scene), marker type}, InGameB.bun) gives each moment
scene its marker type (GetSceneMomentMarkerType / GetClosestMarker).
"""
import os
import re
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

CONTAINER = 0x8003B810
SCRIPT = 0x3B811
E_BREAKER_STOP_COPS = 0xDDA7829B
E_MOMENT_STRM = 0xF07A31AC

# SFXObj_MomentStrm g_MomentMappings (PC 0x8F20B0, 15 x {marker type, key}); marker names from
# CAnimCandidateData::GetMomentMarkerName (0x445630, 0x1C-byte name table)
MARKERS = [(1, 'GasStationMoment', 'expl_gas_station'), (2, 'FirehallMoment', 'comm_tower_crash'),
           (15, 'PoliceStationGroundMoment', 'comm_tower_crash'), (4, 'WaterTowerMoment', 'wtr_tower_crash'),
           (5, 'PorchCollapseMoment', 'porch'), (6, 'SignageCollapseMoment', 'gate'),
           (7, 'ScaffoldingCollapseMoment', 'scaffold_crash_big'), (8, 'GazeboCollapseMoment', 'gazebo_crash'),
           (9, 'FishMarketMoment', 'fish_sign_crash'), (10, 'BoatKnockdownMoment', 'boat_fall'),
           (17, 'TrailerParkMoment', 'trailer_park'), (19, 'AmphitheatreMoment', 'amphitheatre'),
           (20, 'StripMallMoment', 'stripmall'), (16, 'DriveInMoment', 'drive_in'), (18, 'TorusRoofMoment', 'torus')]


def script_strings(c):
    """The 'Sc' strings of a script's srtS table: entries {u16 index, u16 tag, u8 type, u8 length, u16, hash, offset};
    the strings follow each other from the first entry's offset, each padded to 16 bytes."""
    i = c.find(b'srtS')
    n = struct.unpack_from('<I', c, i + 8)[0]
    out, pos = {}, None
    for k in range(n):
        idx, tag, _, ln, _, _, off = struct.unpack_from('<HHBBHII', c, i + 0x10 + 16 * k)
        if tag == 0x6353:
            if pos is None:
                pos = i + 0x10 + off
            out[idx] = c[pos:pos + ln].split(b'\0')[0].decode()
            pos += (ln + 15) // 16 * 16
    return out


def moment_strm(c):
    """EMomentStrm's fAttribStrm in this script ('' if it has none)."""
    st = script_strings(c)
    for m in re.finditer(re.escape(struct.pack('<I', E_MOMENT_STRM)), c):
        ref = struct.unpack_from('<I', c, m.start() + 4)[0]
        if ref >> 16 == 0x6353:
            return st.get(ref & 0xFFFF, '')
    return ''


def moment_streams(attributes, names):
    """aud_moment_strm stream / param masks (parent values included) -> bit ordinals (-1 = none), VolSlot."""
    from dump_vault import Vault
    from vlt import hash32
    v = Vault(attributes)
    cls = hash32('aud_moment_strm')

    def mask(x):
        return x if isinstance(x, int) else struct.unpack('<I', bytes.fromhex(x))[0]

    def bit(m):
        return (m & -m).bit_length() - 1 if m else -1

    rows = []
    for name in names:
        c = v.collections.get((cls, hash32(name)))
        if not c:
            rows.append((name, -1, -1, 0))
            continue
        vals = v.values(c)
        vol = mask(vals.get('VolSlot', 0))
        rows.append((name, bit(mask(vals['stream'])), bit(mask(vals['param'])), vol >> 24 if vol > 0xFF else vol))
    return rows


def moment_scene_types(ingame, scenes):
    """CMomentAnim records {bStringHash(scene name), eMomentMarkerTypes} for the given scenes, from InGameB.bun."""
    from nfsgeom import bhash
    d = open(ingame, 'rb').read()
    names = {bhash(n): n for n in scenes}
    at = -1
    for n in scenes:
        for m in re.finditer(re.escape(struct.pack('<I', bhash(n))), d):
            if m.start() % 4 == 0 and struct.unpack_from('<I', d, m.start() + 4)[0] < 21:
                at = m.start(); break
        if at >= 0:
            break
    assert at >= 0, 'moment table not found'
    while at >= 8 and struct.unpack_from('<I', d, at - 8)[0] in names:
        at -= 8
    out = {}
    while struct.unpack_from('<I', d, at)[0] in names:
        h, t = struct.unpack_from('<II', d, at)
        out[names[h]] = t
        at += 8
    return out


def main(bun, out, attributes, ingame):
    d = open(bun, 'rb').read()
    p = 0
    rows = []
    while p < len(d):
        cid, size = struct.unpack_from('<II', d, p)
        if cid == CONTAINER:
            q, end = p + 8, p + 8 + size
            while q < end:
                sid, ssize = struct.unpack_from('<II', d, q)
                c = d[q + 8:q + 8 + ssize]
                if sid == SCRIPT:
                    seq = re.findall(rb"(?:(?<=Sc)|(?<![A-Za-z]))([a-z]+_seq)", c)   # names follow a tag ref ending in 'Sc'
                    nis = list(dict.fromkeys(re.findall(rb'WM[A-Z][A-Za-z]+', c)))
                    strm = moment_strm(c)
                    k = 0
                    for m in re.finditer(re.escape(struct.pack('<I', E_BREAKER_STOP_COPS)), c):
                        if struct.unpack_from('<I', c, m.start() + 4)[0] == 0x10:
                            continue   # event list entry, not static data
                        radius, duration = struct.unpack_from('<ff', c, m.start() + 4)
                        name = seq[-1].decode() if seq else '?'
                        moment = nis[k].decode() if k < len(nis) else ''
                        rows.append((name, k, q, radius, duration, moment, strm))
                        k += 1
                q += 8 + ssize
        p += 8 + size

    def num(x): return ('%.9g' % x if '.' in '%.9g' % x or 'e' in '%.9g' % x else '%.9g.0' % x) + 'f'

    w = ['// Generated by tools/gen_breakers.py from Need for Speed Most Wanted TRACKS/L2RA.BUN and GLOBAL/attributes.bin.',
         '// Do not edit.',
         '#pragma once\n\nnamespace mw {\n',
         '// MW pursuit breakers: one EBreakerStopCops record per breaker outcome in the smackable EventSequencer scripts',
         '// (L2RA.BUN container 0x8003B810). radius / duration = the event\'s static data (cops within radius of where the',
         '// breaker fell are destroyed until duration has passed: AICopManager 0x439E60 / 0x42E930). moment = the',
         '// candidate EPlayRaceNIS scene named in the same script (NIS\\Scene_<moment>_BundleB.bun; the exact pairing',
         '// for scripts with several records is in the event data, not resolved here).',
         '// strm = the script\'s EMomentStrm fAttribStrm (aud_moment_strm key; "" = the script has no EMomentStrm;',
         '// "unpause" = MW takes the key of its own world marker within 25 m: SFXObj_MomentStrm::ReceiveMoment).',
         'struct BreakerRecord { const char* sequencer; int record; unsigned chunk; float radius, duration; const char* moment;',
         '                       const char* strm; };',
         '',
         'inline const BreakerRecord kBreakers[%d] = {' % len(rows)]
    for name, k, q, radius, duration, moment, strm in rows:
        w.append('    {"%s", %d, 0x%X, %s, %s, "%s", "%s"},' % (name, k, q, num(radius), num(duration), moment, strm))
    w.append('};')
    w.append('constexpr int kBreakerCount = %d;\n' % len(rows))

    keys = list(dict.fromkeys([r[6] for r in rows if r[6] and r[6] != 'unpause'] + [m[2] for m in MARKERS]))
    w += ['// aud_moment_strm (attributes.bin, parent values included): streamBit / paramBit = bit ordinals of the masks MW',
          '// hands Csis::SoundFX_Select (introaudio::LoadMoment; -1 = no bit set, nothing selected), volSlot = VolSlot.',
          'struct MomentStream { const char* key; int streamBit, paramBit, volSlot; };',
          'inline const MomentStream kMomentStreams[%d] = {' % len(keys)]
    for key, sb, pb, vol in moment_streams(attributes, keys):
        w.append('    {"%s", %d, %d, %d},' % (key, sb, pb, vol))
    w.append('};')
    w.append('constexpr int kMomentStreamCount = %d;\n' % len(keys))
    scenes = sorted({r[5] for r in rows if r[5]})
    types = moment_scene_types(ingame, scenes)
    w += ['// CAnimCandidateData moment table (InGameB.bun CMomentAnim {bStringHash(scene), marker type}): the marker type of',
          '// each breaker moment scene (GetSceneMomentMarkerType; -1 = not in the table).',
          'struct MomentScene { const char* scene; int markerType; };',
          'inline const MomentScene kMomentScenes[%d] = {' % len(scenes)]
    for n in scenes:
        w.append('    {"%s", %d},' % (n, types.get(n, -1)))
    w.append('};')
    w.append('constexpr int kMomentSceneCount = %d;\n' % len(scenes))
    w += ['// SFXObj_MomentStrm g_MomentMappings (PC 0x8F20B0, {marker type, key}; marker names from 0x445630): the MW world',
          '// markers that give a moment its key ("unpause" lookup within 25 m, 20 m proximity queue in UpdateParams).',
          'struct MomentMarker { int type; const char* marker; const char* key; };',
          'inline const MomentMarker kMomentMarkers[%d] = {' % len(MARKERS)]
    for t, m, k in MARKERS:
        w.append('    {%d, "%s", "%s"},' % (t, m, k))
    w.append('};')
    w.append('constexpr int kMomentMarkerCount = %d;\n\n}  // namespace mw' % len(MARKERS))
    open(out, 'w', newline='\n').write('\n'.join(w) + '\n')
    print('%d breaker records, %d moment streams -> %s' % (len(rows), len(keys), out))


if __name__ == '__main__':
    main(sys.argv[1], sys.argv[2], sys.argv[3], sys.argv[4])
