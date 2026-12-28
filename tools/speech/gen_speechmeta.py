"""Generates src/mw_speechmeta.h: MW's speech attributes (class 0xC593DD47) for the native sequences the mod requests,
plus the transcripts of their clips (radio text). Inputs: logs/2026-10-29-p9-native-metadata.json (native_metadata.py
export of MW's attributes) and tools/speech/all_*.tsv (transcripts, 'bNNN_MMM' = IDX bank NNN, sample MMM).

usage: python -I tools/speech/gen_speechmeta.py
"""
import csv
import glob
import json
import os

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
SEQUENCES = [   # EVT name -> attributes collection (lower case)
    'StaticRoadblock_DispRBUpdate', 'StaticRoadblock_DispRBReply', 'StaticRoadblock_RBApproach',
    'StaticRoadblock_RBEngage', 'StaticRoadblock_RBAverted', 'StaticRoadblock_DispSubRB',
    'StaticRoadblock_CallForRB_sub', 'StaticRoadblock_NegativeRBReply', 'StaticRoadblock_PursuitApproaching',
    'StaticRoadblock_RBReminder', 'ExtraCops_RBWarning', 'ExtraCops_RBPosition', 'ExtraCops_ExtraRBEngage',
    'ExtraCops_ExtraRBAverted',
    # Strategy flow (0x707EB0) and the speaker / dispatch requests it and the vehicle join (0x71FA90) make
    'Setup_InitialCallForBU', 'Backup_CallForBU', 'Backup_UnitBUReply', 'Backup_DispBackupReply', 'Backup_CallForSwarming',
    'Backup_DispBUETA', 'Backup_BUReminder', 'Backup_NegativeBUReply', 'Backup_DispBackupUpdate', 'Backup_BUArrives',
    'ExtraCops_SwarmingReply', 'ExtraCops_SwarmingReplyFollow', 'Setup_SelfStrategy', 'RollingStrategy_InitStrategy',
    'RollingStrategy_CallToPosition', 'RollingStrategy_CallToPositionRem', 'RollingStrategy_StrategyExecute',
    'Outcome_AnticipateSuccess', 'Outcome_AnticipateFail', 'Outcome_StrategyReset', 'AnytimeEvents_LostVisual',
    'AnytimeEvents_SuspectOutrun', 'AnytimeEvents_IntentToRam', 'Setup_Bullhorn', 'Acknowledge', 'Setup_PrimaryEngage',
    # Pursuit flow (0x71E370) and the controller's heat jump (0x71D080)
    'Setup_AttmptVehStp', 'Setup_DispGoAhead', 'Setup_SuspectConfirmed', 'AnytimeEvents_DriverHistory', 'Setup_InitPursuit',
    'Setup_SpotterWanted', 'Setup_Spotter', 'AnytimeEvents_Unit911Reply', 'Setup_SpotterReply', 'AnytimeEvents_Spotted',
    'AnytimeEvents_DispPursEscGen', 'Interrupts_Interrupt', 'AnytimeEvents_Bailout', 'AnytimeEvents_FocusChange',
    'AnytimeEvents_HeatJump', 'AnytimeEvents_DispJurisShift',
    # search mode (0x720850, 0x71F6E0) and the re-engage (0x718090)
    'AnytimeEvents_LostSuspect', 'AnytimeEvents_DispBreakAway', 'ExtraCops_QuadrentForming', 'ExtraCops_SuspectPossiblyGone',
    'ExtraCops_QuadrentMoving', 'ExtraCops_OtherLead', 'ExtraCops_PossibleSuspect', 'ExtraCops_WrongSuspect',
    'AnytimeEvents_DispTimeExpired', 'Setup_ReInitPursuit', 'AnytimeEvents_RegainVisual',
    # status lines (0x71C930), the arrest NIS (0x717110), a unit leaving / joining (vt+0x64 0x709FE0)
    'AnytimeEvents_DispPursuitUpdate', 'AnytimeEvents_PursuitUpdateRep', 'Arrest_DispArrestReply', 'AnytimeEvents_UnitDisabled',
    'AnytimeEvents_BailoutDeny',
    # the collision callback 0x71B990 and the Observer flow 0x71E8A0
    'Interrupts_InterruptRam', 'Interrupts_InterruptRamHigh', 'Interrupts_InterruptRam_RE', 'Interrupts_InterruptRam_HO',
    'Interrupts_InterruptRam_SS', 'Interrupts_InterruptRam_TB', 'Arrest_BullhornArrest',
    # P9 Observer events (nfsmw Observer::AssessFlippage / Assess180)
    'AnytimeEvents_CollWorld_Flip', 'AnytimeEvents_CollWorld_Air', 'AnytimeEvents_SuspectUTurn',
    # P9 Observer::AssessBraking (EAXCop::SuspectBrake)
    'AnytimeEvents_SuspectBrake',
    # P9 the Observer's event list (0x7131C0 from the collision callback 0x71B990 -> EAXCop::Collision 0x7004D0) and
    # AssessOutcome (0x71A940)
    'AnytimeEvents_CollisionWorld', 'AnytimeEvents_CollWorld_Civi', 'Outcome_OutcomeFail',
    # P9 car description: EAXCop::VehicleReport (vt+0x84 0x718150), EAXDispatch::VehicleDescription (0x7179B0) /
    # NoVehicleDescription (0x717A10)
    'Setup_VehicleReport', 'Setup_DispVehDescrip', 'Setup_DispNoVehDescrip',
    # B26 the civilian-hit 911 call: EAXDispatch::Report911 (0x717560) and its completion (0x71EB68 -> 0x71DA50)
    'AnytimeEvents_Disp911Report', 'Setup_MoreDetails',
    # B117 a race: the first backup call with AI racers near (vt+0x94 0x7185D0)
    'Setup_InitialCallForBU_MS',
]
# IDX bank indices of those sequences' groups (tools/test/nativespeech_resolve.bat prints them; for the transcript table)
BANKS = [1, 2, 6, 7, 8, 9, 10, 11, 13, 14, 15, 18, 19, 20, 21, 22, 24, 25, 26, 30, 31, 33, 34, 35, 40, 41, 43, 44, 45,
         49, 50, 51, 52, 56, 57, 58, 59, 60, 70, 71, 72, 73, 74, 75, 76, 77, 78, 85, 86, 87, 92, 93, 94, 98, 99, 100,
         101, 102, 103, 104, 113, 114, 115, 116, 117, 118, 119, 120, 133, 134, 135, 136, 137, 146, 147, 148, 149, 150,
         151, 153, 154, 155, 156, 212, 213, 215, 216, 217, 221, 223, 225, 226, 227, 228, 229, 230, 231, 232, 233, 234,
         235, 237, 241, 242, 243, 244, 245, 246, 247, 248, 250, 251, 252, 253, 265, 266, 267, 271, 272, 273, 274, 278, 279, 280, 281,
         282, 283, 284, 286, 287, 288, 292, 294, 295, 296, 297, 298, 299, 300, 302, 303, 304, 305, 306, 307, 308, 309,
         310, 311, 312, 313, 314, 315, 316, 317, 318, 319, 320, 321, 322, 323, 324, 325, 326, 327, 328, 329, 330, 331,
         332, 333, 334, 335, 336, 337, 338, 339, 340, 341, 342, 343, 344, 350, 351, 352, 353, 357, 358, 359, 360, 364,
         365, 366, 367, 368, 369, 370, 371, 372, 373, 374, 375, 376, 377, 378, 392, 393, 394, 417, 418, 419, 420, 421,
         424, 425, 426, 427, 428, 429, 430, 431, 432, 433, 434, 435, 436, 437, 438, 439, 440, 441, 442, 443, 445, 446,
         447, 451, 453, 454, 455, 456, 457, 458, 459, 461, 462, 463, 468, 469, 470, 472, 473, 474, 475, 476, 477, 478,
         480, 481, 482, 483, 484, 485, 487, 488, 489, 491, 492, 493, 494, 495, 496, 497, 498, 499, 500, 502, 503, 504,
         505, 523, 524, 525, 526, 527, 528, 532, 541, 542, 543, 544, 545, 546, 547, 548, 550, 551, 552, 556, 557, 558,
         559, 560, 561, 562, 563, 564, 566, 567, 568, 569, 571, 572, 573]


def fl(x):
    t = '%g' % x
    return (t if ('.' in t or 'e' in t) else t + '.0') + 'f'


def main():
    meta = json.load(open(os.path.join(ROOT, 'logs', '2026-10-29-p9-native-metadata.json')))
    coll = {c['name']: c for c in meta['collections']}
    tune = meta['speechtune']['collections'][0]['values']
    out = ['// Generated by tools/speech/gen_speechmeta.py from MW speech attributes (class 0xC593DD47, logs/2026-10-29-p9-',
           '// native-metadata.json) and the clip transcripts (tools/speech/all_*.tsv) - do not edit.',
           '#pragma once', '', 'namespace mwspeech {', '',
           'struct SequenceMeta {',
           '    const char* name; int id; int priority; float expiry, interval, initDelay, deadAir, enforceDeadAir;',
           '    float minSpeed, maxSpeed; int minHeat, maxHeat, maxPlayback; float cullingRange;',
           '    bool doNotDropout, interrupt, interruptable, reqLOS, onScreenOnly;',
           '};', '', 'const SequenceMeta kSequences[] = {']
    for name in SEQUENCES:
        c = coll[name.lower()]
        v = c['values']
        assert c['id_matches'], name
        out.append('    {"%s", %d, %d, %s, %s, %s, %s, %s, %s, %s, %d, %d, %d, %s, %s, %s, %s, %s, %s},' % (
            name, c['evt_id'], v['priority'], fl(v['expiry']), fl(v['Interval']), fl(v['InitDelay']), fl(v['DeadAir']),
            fl(v['EnforceDeadAir']), fl(v['MinPlayerSpeed']), fl(v['MaxPlayerSpeed']), v['MinHeat'], v['MaxHeat'],
            v['MaxPlayback'], fl(v['CullingRange']), 'true' if v['DoNotDropout'] else 'false',
            'true' if v['interrupt'] else 'false', 'true' if v['Interruptable'] else 'false',
            'true' if v['reqLOS'] else 'false', 'true' if v['OnScreenOnly'] else 'false'))
    out += ['};', '',
            '// speechtune (class 0xBC683501) "default"',
            'constexpr float kRBOutcomeTimer = %s;          // +0x6C' % fl(tune['RBOutcomeTimer']),
            'constexpr float kRBPostOutcomeResetTime = %s;  // +0x80' % fl(tune['RBPostOutcomeResetTime']),
            'constexpr float kBURemindTime = %s;  // +0x40' % fl(tune['BURemindTime']),
            'constexpr float kPursuitDurationHighIntensity = %s;  // +0x94' % fl(tune['PursuitDurationHighIntensity']),
            'constexpr float kSuspectOutrunRange = %s;  // +0xA8' % fl(tune['SuspectOutrunRange']),
            'constexpr float kNoLOSCommentaryTime = %s;  // +0xAC' % fl(tune['NoLOSCommentaryTime']),
            'constexpr int kHighIntensityMark = %d;  // +0xB0 (int8)' % tune['HighIntensityMark'],
            'constexpr float kPursuitInitDelay = %s;  // +0x74' % fl(tune['PursuitInitDelay']),
            'constexpr float kRangeForSpotterBranch = %s;  // +0x68' % fl(tune['RangeForSpotterBranch']),
            'constexpr float kSpeedDiffForBlowby = %s;  // +0x34' % fl(tune['SpeedDiffForBlowby']),
            'constexpr float kBlowbyInterval = %s;  // +0x38' % fl(tune['BlowbyInterval']),
            'constexpr float kAIRacerProximity = %s;  // +0x44' % fl(tune['AIRacerProximity']),
            'constexpr float kMinSpeedConsideredStopped = %s;  // +0x8C' % fl(tune['MinSpeedConsideredStopped']),
            'constexpr float kMinTimeConsideredStopped = %s;  // +0x90' % fl(tune['MinTimeConsideredStopped']),
            'constexpr int kMinHavocForSuspectBehavior = %d;  // +0x88' % tune['MinHavocForSuspectBehavior'],
            'constexpr float kMinPursuitDurationForBailouts = %s;  // +0x58' % fl(tune['MinPursuitDurationForBailouts']),
            'constexpr float kTimeConsideredLostNoLOS = %s;  // +0x7C' % fl(tune['TimeConsideredLostNoLOS']),
            'constexpr float kMinHealthForCommentary = %s;  // +0x9C' % fl(tune['MinHealthForCommentary']),
            'constexpr float kPlayerSmashSpeedRange0 = %s;  // +0x8 (PlayerSmashSpeedRange[0], mph)' % fl(tune['PlayerSmashSpeedRange'][0]),
            'constexpr float kPlayerSmashSpeedRange1 = %s;  // +0xC (PlayerSmashSpeedRange[1], mph)' % fl(tune['PlayerSmashSpeedRange'][1]),
            'constexpr float kPursuitInactivityTimer0 = %s;  // +0x18 (PursuitInactivityTimer[0])' % fl(tune['PursuitInactivityTimer'][0]),
            'constexpr float kPursuitInactivityTimer1 = %s;  // +0x1C (PursuitInactivityTimer[1])' % fl(tune['PursuitInactivityTimer'][1]),
            '// P9 Observer (nfsmw Observer.cpp AssessFlippage / Assess180)',
            'constexpr float kFlipTimeForCommentary = %s;' % fl(tune['FlipTimeForCommentary']),
            'constexpr float kSpeedThreshFlyFlipIntensity = %s;  // mph' % fl(tune['SpeedThreshFlyFlipIntensity']),
            '// P9 Observer::NotifyAirborne (0x70A6E0)',
            'constexpr float kMinHeightAirborne = %s;  // +0x84' % fl(tune['MinHeightAirborne']),
            'constexpr float kHangTimeForCommentary = %s;  // +0x3C' % fl(tune['HangTimeForCommentary']),
            'constexpr int kMinContigFramesFor180 = %d;' % tune['MinContigFramesFor180'],
            'constexpr float kMaxRangeFor180 = %s;' % fl(tune['MaxRangeFor180']),
            'constexpr float kMaxTimeFor180 = %s;' % fl(tune['MaxTimeFor180']),
            'constexpr float kCrashSlowdownPct = %s;  // +0x98 (SoundAI crash test, Observer::AssessBraking)' % fl(tune['CrashSlowdownPct']),
            'constexpr float kOutcomeTrackTime = %s;  // +0x64 (Observer::AssessOutcome 0x71A940)' % fl(tune['OutcomeTrackTime']),
            'constexpr float kOutcomeFailSpeed = %s;  // +0x2C (mph)' % fl(tune['OutcomeFailSpeed']),
            'constexpr float kMinIntensityTrafficSmash = %s;  // +0x54 (0x71B990 semi / 911 traffic hits)' % fl(tune['MinIntensityTrafficSmash']), '',
            '// Transcribed clips (partial: only transcribed samples): IDX bank, sample, text.',
            'struct ClipText { short bank, sample; const char* text; };', 'const ClipText kClipText[] = {']
    rows = {}
    for f in sorted(glob.glob(os.path.join(ROOT, 'tools', 'speech', 'all_*.tsv'))):
        for r in csv.reader(open(f, encoding='utf-8'), delimiter='\t'):
            if len(r) < 3 or not r[0].startswith('b'):
                continue
            b, s = r[0][1:].split('_')
            if int(b) in BANKS and r[2].strip():
                rows[(int(b), int(s))] = r[2].strip().replace('\\', '').replace('"', "'")
    for (b, s), t in sorted(rows.items()):
        out.append('    {%d, %d, "%s"},' % (b, s, t))
    out += ['};', '', '}  // namespace mwspeech', '']
    open(os.path.join(ROOT, 'src', 'mw_speechmeta.h'), 'w', encoding='utf-8', newline='\n').write('\n'.join(out))
    print(len(SEQUENCES), 'sequences,', len(rows), 'transcribed clips')


if __name__ == '__main__':
    main()
