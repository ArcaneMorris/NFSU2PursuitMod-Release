#include "carpool.h"

#include <windows.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include <algorithm>
#include <vector>

#include "config.h"
#include "copengine.h"
#include "copdamage.h"
#include "game.h"
#include "mw_copcars.h"
#include "mw_tables.h"
#include "worldcars_sites.h"
#include "mw_roadblocks.h"

void Log(const char* fmt, ...);
extern Config g_cfg;

namespace carpool {
namespace {

constexpr int kSlots = game::kMaxCars;     // new slot-list capacity (P7: 64)
constexpr int kSlotSize = 0x940;
constexpr int kWorldCars = 25;             // U2's AI world car array (world+0x1C .. +0x80)
constexpr int kWorldCarsNew = game::kMaxCars;   // P7: the array moved to world +0x1600 (worldcars_sites.h)
constexpr DWORD kRaceParams = 0x89E7A0;    // +0x70 slot list, +0x74 count
constexpr DWORD kOldSlots = 0x890160;
constexpr DWORD kSlotCtor = 0x5F0D00;      // thiscall(slot)
constexpr DWORD kRideInit = 0x610270;      // thiscall(ride, type, skin -1, 0, 0)
constexpr DWORD kRideStock = 0x637040;     // thiscall(ride, 0): stock parts
constexpr DWORD kSlotBuild = 0x6373E0;     // thiscall(slot, id, class, ride*, name, 0xFF, 0)
constexpr DWORD kAddSlot = 0x601600;       // thiscall(raceParams, slot*)
constexpr int kFirstPoliceId = 0x42;       // traffic slots use ids 0x32..0x41 (16)

BYTE* g_slots = nullptr;
DWORD* g_arrays = nullptr;                 // the car manager's six arrays, 32 entries each
DWORD g_origAddTraffic = 0;
int g_policeSlots = 0;
int g_firstPoliceId = 0;
bool g_isectOk = false;                    // intersection records enlarged: police slots go on top of the traffic

bool g_dryRun = false;   // first pass: only check that every site holds what U2 v1.2 has there

// ---- the cops' own car types ----
// U2 has exactly 46 car types (GlobalB chunk 0x34600, CarTypeInfo* at 0x8A1CCC, 0x890 bytes each), all in use, and its
// streaming traffic manager (0x81E810) holds exactly 15 per-model records, one per traffic type. Each MW cop car that
// has been converted (CARS\<NAME>, built by tools/convert_cop.py on 4DR_SEDAN02's layout) gets a type after U2's 46:
// a copy of 4DR_SEDAN02's entry under its own name, in a larger table. The manager moves to a buffer with room for a
// record per type (0x41AAF0 fills one per type with usage 2, no bounds check).
// B122 (GitHub issue 6): NFSU2Unlimiter adds car types too. It loads after this mod, counts the types when GlobalB's
// chunk is loaded (loader table 0x7FA898), and replaces the traffic manager, the car texture lists and the skin release.
// AfterAsis runs when every ASI is loaded and builds on what is there then.
constexpr DWORD kTypeTable = 0x8A1CCC;
constexpr int kTypeStride = 0x890, kTypes = 46, kMaxCopTypes = 18;
constexpr DWORD kManager = 0x81E810;                  // StreamingTrafficCarManager
constexpr int kRecordsAt = 0x910, kRecordSize = 0x920, kRecords = 15, kNewRecords = 255;   // (one per car type at most)
constexpr DWORD kManagerCtor = 0x41AA60, kRecordCtor = 0x412700;
constexpr const char* kCopTemplate = "4DR_SEDAN02";
// every "mov ecx, 0x81E810" but the manager's own static constructor (0x77A991) and destructor (0x7819A1)
const DWORD kManagerRefs[] = {0x417A8E, 0x417B7F, 0x4221D4, 0x42F9AF, 0x4FEA5C, 0x4FEA71, 0x57F992, 0x57F99C,
                              0x57FA0D, 0x580080, 0x5F4604};
// loops over the 46 types: three by byte offset (cmp reg, 46 * 0x890), three by index (cmp reg, 46: name-hash lookups)
const DWORD kTypeBytesLimits[] = {0x41AB83, 0x5165BC, 0x5207B3};
const DWORD kTypeCountLimits[] = {0x610150, 0x61C671, 0x6372B4};

BYTE* g_manager = nullptr;
BYTE* g_types = nullptr;
int g_baseTypes = kTypes;                             // the game's own car types (46; more with NFSU2Unlimiter)
int g_copTypes = 0;                                   // cop car types added, indices g_baseTypes .. + g_copTypes - 1
bool g_typesFailed = false;                           // B122: no cop types possible: the mod is off, nothing is added

DWORD NameHash(const char* s);

// U2's car parts database (CarPartDatabase at 0x8A2B68, a list of part packs; layouts as in NFSU2Unlimiter's
// CarPart.h/CarPartDatabase.h) gives every part (body, wheels, ...) a car through CarTypeNameHashIndex, an index
// into the type-name hash table [0x8A1CB8] (count [0x8A1CBC]). A car type without parts has nothing to draw (the
// cop was invisible and U2 retried every frame, ~7 fps).
#pragma pack(push, 1)
struct CarPart { DWORD nameHash; BYTE id, group, modelSelector, typeIndex; WORD nameOffset, attributesOffset, modelsOffset; };
#pragma pack(pop)
struct CarPartPack {
    CarPartPack* next;
    CarPartPack* prev;
    DWORD version;
    const char* strings;
    DWORD stringsSize;
    void* attributeTables;
    DWORD numAttributeTables;
    void* attributes;
    DWORD numAttributes;
    DWORD* typeNames;
    DWORD numTypeNames;
    void* models;
    DWORD numModels;
    CarPart* parts;
    DWORD numParts;
};
constexpr DWORD kCarPartDatabase = 0x8A2B68;   // +0 list head (next, prev), +8 packs, +0xC parts
constexpr DWORD kTypeNameTable = 0x8A1CB8, kTypeNameCount = 0x8A1CBC;

constexpr DWORD kCurrentPack = 0x8A1CC8;      // the pack whose tables the renderer reads (0x6337E0: +0xC, +0x2C)

// A part's models offset indexes 0x24-byte entries: u8 composite, u8, u16 prefix string, 8 dwords (2 rows x LOD
// A-D). Composite entries build the name from the part's type name (the body: <type>_BODY_A..), so the copies
// follow the cop by themselves; plain entries hold absolute solid-name hashes. The traffic sedan's tire (part 28:
// 4DR_SEDAN02_TIRE_FRONT_A/B) and collision volume (part 68: 4DR_SEDAN02_CV) are plain, so the cop's copies named
// solids its geometry doesn't have (convert_cop.py renames them to <cop>_...): no wheels. Those copies get new
// entries naming the cop's own solids, appended to a larger copy of the model table.
void RenameCopModels(CarPart* parts, DWORD n, CarPartPack* source, const char* name, const char* templ) {
    static const char* kSuffixes[] = {"_CV", "_TIRE_FRONT_A", "_TIRE_FRONT_B", "_TIRE_FRONT_C", "_TIRE_FRONT_D",
                                      "_TIRE_REAR_A", "_TIRE_REAR_B", "_TIRE_REAR_C", "_TIRE_REAR_D"};
    constexpr int kEntry = 0x24;
    BYTE* models = static_cast<BYTE*>(source->models);
    DWORD numModels = source->numModels;
    if (!models || numModels + n >= 0xFFFF) return;
    BYTE* grown = static_cast<BYTE*>(VirtualAlloc(nullptr, (numModels + n) * kEntry, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    if (!grown) return;
    memcpy(grown, models, numModels * kEntry);
    DWORD added = 0;
    for (DWORD i = 0; i < n; ++i) {
        if (parts[i].modelsOffset == 0xFFFF || parts[i].modelsOffset >= numModels) continue;
        const BYTE* entry = models + parts[i].modelsOffset * kEntry;
        if (entry[0]) continue;                                    // composite: built from the type name
        BYTE copy[kEntry];
        memcpy(copy, entry, kEntry);
        DWORD* hashes = reinterpret_cast<DWORD*>(copy + 4);
        int renamed = 0;
        for (int h = 0; h < 8; ++h)
            for (const char* suffix : kSuffixes) {
                char from[64], to[64];
                wsprintfA(from, "%s%s", templ, suffix);
                if (hashes[h] != NameHash(from)) continue;
                wsprintfA(to, "%s%s", name, suffix);
                hashes[h] = NameHash(to);
                ++renamed;
                break;
            }
        if (!renamed) continue;
        memcpy(grown + (numModels + added) * kEntry, copy, kEntry);
        Log("cartypes: %s part %u: %d model names moved to %s", name, parts[i].id, renamed, name);
        parts[i].modelsOffset = WORD(numModels + added++);
    }
    if (!added) { VirtualFree(grown, 0, MEM_RELEASE); return; }
    CarPartPack* head = reinterpret_cast<CarPartPack*>(kCarPartDatabase);
    for (CarPartPack* p = head->next; p && p != head; p = p->next)
        if (p->models == models) { p->models = grown; p->numModels = numModels + added; }
    CarPartPack* current = *reinterpret_cast<CarPartPack**>(kCurrentPack);
    if (current && current->models == models) { current->models = grown; current->numModels = numModels + added; }
}

// The cop type gets its own name in the type-name table and copies of its template's parts, in a pack of its own
// appended to the database; the pack shares the template pack's strings, attributes and model tables.
bool AddCopParts(const char* name, const char* templ) {
    DWORD* names = *reinterpret_cast<DWORD**>(kTypeNameTable);
    DWORD count = *reinterpret_cast<DWORD*>(kTypeNameCount);
    CarPartPack* head = reinterpret_cast<CarPartPack*>(kCarPartDatabase);
    if (!names || count == 0 || count >= 255 || !head->next) return false;
    DWORD own = NameHash(name), from = NameHash(templ);
    int templIndex = -1;
    for (DWORD i = 0; i < count; ++i) {
        if (names[i] == own) { Log("cartypes: %s already has car parts", name); return true; }
        if (names[i] == from) templIndex = int(i);
    }
    if (templIndex < 0) { Log("cartypes: %s isn't in the car parts' type names", templ); return false; }
    // the template's parts and the pack holding them
    CarPartPack* source = nullptr;
    DWORD numParts = 0;
    for (CarPartPack* p = head->next; p && p != head; p = p->next)
        for (DWORD i = 0; i < p->numParts; ++i)
            if (p->parts[i].typeIndex == templIndex) { ++numParts; source = source ? source : p; }
    if (!numParts) { Log("cartypes: %s has no car parts to copy", templ); return false; }
    DWORD* newNames = static_cast<DWORD*>(VirtualAlloc(nullptr, (count + 1) * 4, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    CarPart* parts = static_cast<CarPart*>(VirtualAlloc(nullptr, numParts * sizeof(CarPart), MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    CarPartPack* pack = static_cast<CarPartPack*>(VirtualAlloc(nullptr, sizeof(CarPartPack), MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    if (!newNames || !parts || !pack) return false;
    memcpy(newNames, names, count * 4);
    newNames[count] = own;
    DWORD n = 0;
    for (CarPartPack* p = head->next; p && p != head; p = p->next) {
        if (p->strings != source->strings || p->models != source->models) continue;   // shared tables only
        for (DWORD i = 0; i < p->numParts; ++i)
            if (p->parts[i].typeIndex == templIndex) { parts[n] = p->parts[i]; parts[n++].typeIndex = BYTE(count); }
    }
    RenameCopModels(parts, n, source, name, templ);
    *pack = *source;
    pack->parts = parts;
    pack->numParts = n;
    pack->typeNames = newNames;
    pack->numTypeNames = count + 1;
    for (CarPartPack* p = head->next; p && p != head; p = p->next)
        if (p->typeNames == names) { p->typeNames = newNames; p->numTypeNames = count + 1; }
    *reinterpret_cast<DWORD**>(kTypeNameTable) = newNames;
    *reinterpret_cast<DWORD*>(kTypeNameCount) = count + 1;
    pack->next = head;                     // append: last pack <-> new pack <-> head
    pack->prev = head->prev;
    head->prev->next = pack;
    head->prev = pack;
    reinterpret_cast<DWORD*>(kCarPartDatabase)[2] += 1;
    reinterpret_cast<DWORD*>(kCarPartDatabase)[3] += n;
    Log("cartypes: %s got %lu car parts (copies of %s's, type name %lu)", name, n, templ, count);
    return true;
}

DWORD NameHash(const char* s) {   // U2's string hash (0x505450 without the upper-casing)
    DWORD h = 0xFFFFFFFF;
    while (*s) h = h * 33 + BYTE(*s++);
    return h;
}

bool PatchBytes(DWORD at, const void* expect, const void* with, size_t n);
bool PatchDword(DWORD at, DWORD expect, DWORD with);
bool PatchByte(DWORD at, BYTE expect, BYTE with);

// The manager's records are filled when the world first loads (0x41AAF0), so it moves at startup, empty.
// B122: another mod that already moved it (NFSU2Unlimiter: room for 255 records, 15 of them constructed) keeps its own.
bool AdoptTrafficManager() {
    const DWORD live = *reinterpret_cast<const DWORD*>(kManagerRefs[0]);
    for (DWORD at : kManagerRefs)
        if (*reinterpret_cast<const DWORD*>(at) != live) { Log("cartypes: traffic manager references disagree at 0x%06X", at); return false; }
    BYTE* m = reinterpret_cast<BYTE*>(live);
    // room: writable memory of one module or block (a DLL's untouched data pages are write-copy, so in several regions)
    const DWORD need = kRecordsAt + kNewRecords * kRecordSize;
    constexpr DWORD kWritable = PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
    void* owner = nullptr;
    DWORD end = live;
    MEMORY_BASIC_INFORMATION mem{};
    while (end < live + need && VirtualQuery(reinterpret_cast<void*>(end), &mem, sizeof(mem)) && mem.State == MEM_COMMIT &&
           (mem.Protect & kWritable) && !(mem.Protect & PAGE_GUARD) && (!owner || mem.AllocationBase == owner)) {
        owner = mem.AllocationBase;
        end = DWORD(mem.BaseAddress) + DWORD(mem.RegionSize);
    }
    if (end < live + need) {
        Log("cartypes: another mod's traffic manager at 0x%08X has no room for %d models", live, kNewRecords);
        return false;
    }
    for (int i = kRecords; i < kNewRecords; ++i)   // still empty: U2 lists its models later (0x41AAF0)
        reinterpret_cast<void*(__thiscall*)(void*)>(kRecordCtor)(m + kRecordsAt + i * kRecordSize);
    g_manager = m;
    Log("cartypes: using the traffic model manager another mod moved to 0x%08X", live);
    return true;
}
bool MoveTrafficManager() {
    g_manager = static_cast<BYTE*>(VirtualAlloc(nullptr, kRecordsAt + kNewRecords * kRecordSize, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    if (!g_manager) return false;
    bool ok = true;
    for (int pass = 0; pass < 2 && ok; ++pass) {
        g_dryRun = pass == 0;
        for (DWORD at : kManagerRefs) ok &= PatchDword(at, kManager, DWORD(g_manager));
        if (pass == 0 && ok) {
            reinterpret_cast<void*(__thiscall*)(void*)>(kManagerCtor)(g_manager);
            for (int i = kRecords; i < kNewRecords; ++i)
                reinterpret_cast<void*(__thiscall*)(void*)>(kRecordCtor)(g_manager + kRecordsAt + i * kRecordSize);
        }
    }
    g_dryRun = false;
    if (!ok) { Log("cartypes: traffic manager code differs from U2 v1.2; cop type left off"); g_manager = nullptr; }
    else Log("cartypes: traffic model manager moved (%d model records)", kNewRecords);
    return ok;
}

bool PatchBytes(DWORD at, const void* expect, const void* with, size_t n) {
    if (memcmp(reinterpret_cast<void*>(at), expect, n)) { Log("carpool: unexpected code at 0x%06X", at); return false; }
    if (g_dryRun) return true;
    DWORD prot;
    if (!VirtualProtect(reinterpret_cast<void*>(at), n, PAGE_EXECUTE_READWRITE, &prot)) return false;
    memcpy(reinterpret_cast<void*>(at), with, n);
    VirtualProtect(reinterpret_cast<void*>(at), n, prot, &prot);
    FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(at), n);
    return true;
}
bool PatchDword(DWORD at, DWORD expect, DWORD with) { return PatchBytes(at, &expect, &with, 4); }
void PatchBytesNow(DWORD at, const void* with, size_t n) {
    DWORD prot;
    VirtualProtect(reinterpret_cast<void*>(at), n, PAGE_EXECUTE_READWRITE, &prot);
    memcpy(reinterpret_cast<void*>(at), with, n);
    VirtualProtect(reinterpret_cast<void*>(at), n, prot, &prot);
}
void PatchDwordNow(DWORD at, DWORD with) { PatchBytesNow(at, &with, 4); }
bool PatchByte(DWORD at, BYTE expect, BYTE with) { return PatchBytes(at, &expect, &with, 1); }

// B43 U2 adaptation: native texture-usage builder 0x631E20 requests a fixed set
// of U2 names, not every diffuse in a ported MW solid. Preserve that list and
// append MW's TREAD/TIRE_BACK via native unique/bounded append 0x610530.
// Its callers retain U2's normal stream reference counting and release paths.
// B28/NF1: also MW's WINDOW_DAMAGE0, which no solid names: copdamage.cpp swaps it in for damaged glass (ManageGlassDamage).
// B122: the three calls may go to another mod's builder (NFSU2Unlimiter: same struct, 109 permanent textures instead of
// 69), which AfterAsis leaves in g_usageBuilder; the room is read from the unload's temporary-layer offset (0x63A071:
// +0x31C + 4 x room).
DWORD g_usageBuilder = 0x631E20, g_skinRelease = 0x639F20, g_skinCreate = 0x6335D0;
bool IsCop(int type) { return type >= g_baseTypes && type < g_baseTypes + g_copTypes; }
int TempCountAt() { return *reinterpret_cast<const int*>(0x63A071); }
int TempLayersAt() { return *reinterpret_cast<const int*>(0x63A07B); }
int PermRoom() {
    const int room = (TempCountAt() - 0x31C) / 4;
    return room >= 0x45 && room < 0x8A ? room : 0x45;
}
void AddCopTextures(DWORD* usage, int* ride) {
    const int kRoom = PermRoom();
    if (!ride || !IsCop(*ride)) return;
    const BYTE* types = *reinterpret_cast<BYTE**>(kTypeTable);
    const char* name = reinterpret_cast<const char*>(types + *ride * kTypeStride);
    if (strncmp(name, "COP", 3)) return;
    int count = int(usage[0x8A]);
    if (count < 0 || count > kRoom) return;
    const int before = count;
    // + MW's DRIVER_COP (B93 driver, 2026-11-25): the DRIVER_A solid keeps MW's texture, added to CARS\TEXTURES.BIN
    for (DWORD hash : {0x03C906EFu, 0xE38806E3u, 0x0A155545u, 0xBF19330Cu}) {
        if (count == kRoom) { Log("B43 requests: %s texture list full", name); break; }
        count += reinterpret_cast<int(__cdecl*)(DWORD*, int, int, DWORD)>(0x610530)(usage, count, kRoom, hash);
    }
    // B110 (2026-12-22): copsuvpatrol drives MW's COPSUV model (pvehicle MODEL), whose solids name COPSUV_BADGING (K-9, shield)
    // and COPSUV_TIRE; U2 requests <type>_BADGING / _TIRE, so both were missing unless a COPSUV was loaded too.
    if (!strcmp(name, "COPSUVPATROL")) {
        for (DWORD hash : {0x80CF5B0Au, 0x54666C52u}) {
            if (count == kRoom) { Log("B110: %s texture list full", name); break; }
            count += reinterpret_cast<int(__cdecl*)(DWORD*, int, int, DWORD)>(0x610530)(usage, count, kRoom, hash);
        }
        static bool logged = false;
        if (!logged) { logged = true; Log("B110: %s requests COPSUV_BADGING / COPSUV_TIRE (list %d of %d)", name, count, kRoom); }
    }
    // B101: MW's lamp replacement names (nfsmw World/CarInfo.cpp ~1783: base "<model>_KIT00_HEADLIGHT" / "_KIT00_BRAKELIGHT",
    // ReplaceHeadlightHash = _OFF / _ON / _DAMAGE0, glass _GLASS_OFF / _GLASS_ON / _GLASS_DAMAGE0, same for the brake
    // lights) into U2's slots of the same struct (0x631E20: headlight 0xAC..0xAE, its glass 0xAF..0xB1, brake 0xB2..0xB4,
    // its glass 0xB5..0xB7, centre brake 0xB8..0xBA, its glass 0xBB..0xBD), which U2's light state update 0x60C940 reads.
    // U2 builds base "HEADLIGHT" + one suffix for every state. MW's model name: the pvehicle's MODEL (copsuvpatrol: COPSUV,
    // TECHNICAL_REFERENCE "COPSUVPATROL uses MODEL=COPSUV"); MW's centre brake light uses the brake names (UpdateLightStateTextures). MW requests states 0 and 1.
    {
        const char* model = strcmp(name, "COPSUVPATROL") ? name : "COPSUV";
        auto hash = [](const char* s, DWORD h) { for (; *s; ++s) h = h * 33 + BYTE(*s); return h; };
        char buf[64];
        sprintf_s(buf, "%s_KIT00_HEADLIGHT", model);
        const DWORD head = hash(buf, 0xFFFFFFFF);
        sprintf_s(buf, "%s_KIT00_BRAKELIGHT", model);
        const DWORD brake = hash(buf, 0xFFFFFFFF);
        const char* sfx[6] = {"_OFF", "_ON", "_DAMAGE0", "_GLASS_OFF", "_GLASS_ON", "_GLASS_DAMAGE0"};
        for (int i = 0; i < 6; ++i) {
            usage[0xAC + i] = hash(sfx[i], head);
            usage[0xB2 + i] = usage[0xB8 + i] = hash(sfx[i], brake);
        }
        for (int i : {0, 1, 3, 4}) {
            for (DWORD h : {usage[0xAC + i], usage[0xB2 + i]}) {
                if (count == kRoom) { Log("B101: %s texture list full", name); break; }
                count += reinterpret_cast<int(__cdecl*)(DWORD*, int, int, DWORD)>(0x610530)(usage, count, kRoom, h);
            }
        }
    }
    usage[0x8A] = DWORD(count);
    if (strstr(GetCommandLineA(), "-wheelaudit"))
        Log("B43 requests: %s %d -> %d (MW TREAD/TIRE_BACK, B28 WINDOW_DAMAGE0, B93 DRIVER_COP)", name, before, count);
}
void __cdecl CopTextureUsage(DWORD* usage, int* ride, void* frontend, int flags) {
    reinterpret_cast<void(__cdecl*)(DWORD*, int*, void*, int)>(g_usageBuilder)(usage, ride, frontend, flags);
    AddCopTextures(usage, ride);
}
// B122: NFSU2Unlimiter replaces the whole LoadedSkin constructor (call 0x6378AE) and builds the list (+8) inside it
void* __fastcall SkinCreateHook(BYTE* skin, void*, int* ride, int frontend, int player) {
    void* r = reinterpret_cast<void*(__thiscall*)(void*, int*, int, int)>(g_skinCreate)(skin, ride, frontend, player);
    AddCopTextures(reinterpret_cast<DWORD*>(skin + 8), ride);
    return r;
}

// B55 diagnostic (playtest 12: SkinLayer 221 -> 102 when COPGTO unloaded, no purge release in that window): every
// loaded model of the car loader 0x8A3288 (list +0x58, record +0x95C model, model +0x308 state 2 = loaded) is walked,
// its skin layers (+0x318 / +0x31C) and vinyl layers (+0x430 / +0x434) counted per layer, and each layer's users
// (+0xC) compared with that count. A layer with fewer users than loaded models referencing it has been over-released:
// it is freed while other cars still draw with it.
const char* ModelPackName(const BYTE* model, char* out) {
    out[0] = 0;
    __try {
        const BYTE* pack = *reinterpret_cast<const BYTE* const*>(model + 0x310);
        if (!pack) return "?";
        lstrcpynA(out, reinterpret_cast<const char*>(pack + 13), 16);   // "CARS\<NAME>\..."
        if (char* e = strchr(out, '\\')) *e = 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return "?"; }
    return out;
}
int AuditLayers(const char* when, const unsigned char* skip) {
    struct Ref { const BYTE* layer; int refs; const BYTE* model; };
    static Ref refs[1024];
    int n = 0, models = 0;
    __try {
        const BYTE* head = reinterpret_cast<const BYTE*>(game::kCarStreamPool) + 0x58;
        for (const BYTE* r = *reinterpret_cast<const BYTE* const*>(head); r && r != head && models < 64;
             r = *reinterpret_cast<const BYTE* const*>(r), ++models) {
            const BYTE* model = *reinterpret_cast<const BYTE* const*>(r + 0x95C);
            if (!model || model == skip || model[0x308] != 2) continue;
            for (int part = 0; part < 2; ++part) {
                const int count = *reinterpret_cast<const int*>(model + (part ? TempCountAt() : 0x318));
                const BYTE* const* layers = reinterpret_cast<const BYTE* const*>(model + (part ? TempLayersAt() : 0x31C));
                for (int i = 0; i < count && i < (part ? 0x45 : PermRoom()); ++i) {
                    if (!layers[i]) continue;
                    int k = 0;
                    while (k < n && refs[k].layer != layers[i]) ++k;
                    if (k == n) { if (n == 1024) continue; refs[n++] = {layers[i], 0, model}; }
                    ++refs[k].refs;
                }
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { Log("B55 audit %s: list read failed", when); return -1; }
    int shortLayers = 0, missing = 0, len = 0;
    char line[400];
    line[0] = 0;
    for (int k = 0; k < n; ++k) {
        short users = 0;
        __try { users = *reinterpret_cast<const short*>(refs[k].layer + 0xC); } __except (EXCEPTION_EXECUTE_HANDLER) { continue; }
        if (users >= refs[k].refs) continue;
        ++shortLayers;
        missing += refs[k].refs - users;
        if (len < 330) {
            char nm[20];
            len += wsprintfA(line + len, " %08X:%d/%d(%s)", *reinterpret_cast<const DWORD*>(refs[k].layer + 8), users,
                             refs[k].refs, ModelPackName(refs[k].model, nm));
        }
    }
    if (shortLayers)
        Log("B55 audit %s: %d models, %d layers, %d short of users (%d missing):%s", when, models, n, shortLayers, missing, line);
    return shortLayers;
}

// B55 diagnostic: the model unload's release (0x639FB0 call 0x639FC3), U2's own call, audited before and after.
int __fastcall UnloadReleaseSkins(void* loader, void*, BYTE* model) {
    char nm[20], when[64];
    ModelPackName(model, nm);
    const int count = *reinterpret_cast<int*>(model + 0x318);
    wsprintfA(when, "before unload %s", nm);
    AuditLayers(when, nullptr);
    const int r = reinterpret_cast<int(__thiscall*)(void*, BYTE*)>(g_skinRelease)(loader, model);
    wsprintfA(when, "after unload %s", nm);
    const int after = AuditLayers(when, model);
    Log("B55 unload: %s model %p released %d skin layers (freed textures %d), %d layers short after", nm, model, count, r, after);
    return r;
}

// B55/B11 U2 adaptation (transparent cars at higher heats): a loaded model's skin layers (+0x318 count, +0x31C
// layer pointers; layer +8 texture hash, +0xC users, +0xE state, 2 = texture loaded) are shared between models by
// texture hash (0x633C30). U2's release 0x639F20 drops one user from each layer, frees the layers left with none
// (0x637C10) and unloads their loaded textures (0x490150), but clears +0x318 only when a loaded texture was freed.
// The memory purge 0x63A1B0 calls it on every loaded model (twice over, then again on each purge) and the model
// unload 0x639FB0 calls it once more, so a model whose layers are all shared (the cops: B43's TREAD/TIRE_BACK, the
// MW globals, the template's textures) drops the same users again and again until the shared layers reach 0: they
// are freed and their textures unloaded under every other car (logs: SkinLayer 223 -> 28 as COPGHOST unloads at
// heat 4, every car transparent). MW has the same code (0x759BA0 in purge 0x759F00), so there is no MW fix to port.
// Stand-in, purge call only (0x63A21E): release only when it frees a loaded texture (some loaded layer holds no
// other user); otherwise report failure and leave the users untouched, as the purge expects. The unload path is U2's.
int __fastcall PurgeReleaseSkins(void* loader, void*, BYTE* model) {
    const int count = *reinterpret_cast<int*>(model + 0x318);
    BYTE** layers = reinterpret_cast<BYTE**>(model + 0x31C);
    bool frees = false;
    const int room = PermRoom();
    for (int i = 0; i < count && i < room && !frees; ++i) {
        BYTE* layer = layers[i];
        if (!layer || layer[0xE] != 2) continue;
        int mine = 0;
        for (int j = 0; j < count && j < room; ++j) mine += layers[j] == layer;
        frees = *reinterpret_cast<short*>(layer + 0xC) <= mine;
    }
    static int kept = 0, released = 0;
    if (!frees && count > 0) {
        if (++kept <= 20 || kept % 500 == 0) Log("B55 purge: model %p keeps its %d shared skin layers (%d kept, %d released)", model, count, kept, released);
        return 0;
    }
    if (!frees) return 0;
    ++released;
    char nm[20];
    Log("B55 purge: model %p (%s) releases its %d skin layers", model, ModelPackName(model, nm), count);
    const int r = reinterpret_cast<int(__thiscall*)(void*, BYTE*)>(g_skinRelease)(loader, model);
    AuditLayers("after purge", model);
    return r;
}

// ---- traffic intersections: room for 24 traffic cars ----
// The track's traffic intersection records (chunk 0x34123; loader 0x5DEBF0 sets [0x883DBC] = data, [0x883DC0] =
// size / 0x114, unloader 0x5E485C clears both) are a 0x14 header (+4 two road ids, +8 nearest car id per side,
// +0x10 side in use) and one 0x10 record per traffic car {u8 in use, int side, float, float distance}, indexed by
// slot id - 0x32 (0x410A50, 0x410B50, 0x413800). They hold 16 cars, so police ids 0x42+ wrote into the next record
// (the crash in 0x409110). After loading, the records are copied to 40-car records (stride 0x294; P7: 16 traffic +
// up to 24 police ids, was 24 / 0x194) and every stride and per-car loop is extended (the per-car loops run in
// groups of 8).
constexpr DWORD kIsectData = 0x883DBC, kIsectCount = 0x883DC0;
constexpr int kIsectHead = 0x14, kIsectOld = 0x114, kIsectCars = 40, kIsectNew = kIsectHead + kIsectCars * 0x10;
// (p - base) / stride at 0x408F18 (imul by M, sar edx 7): M = ceil(2^39 / stride), exact for every record index
constexpr DWORD kIsectMagic = 0x31A6031B;   // stride 0x294 (40 cars); U2's 0x76B981DB is stride 0x114
BYTE* g_isect = nullptr;
int g_isectCap = 0;

void __cdecl CopyIntersections() {
    BYTE* src = *reinterpret_cast<BYTE**>(kIsectData);
    int n = *reinterpret_cast<int*>(kIsectCount);
    if (!src || n <= 0) return;
    if (n > g_isectCap) {
        if (g_isect) VirtualFree(g_isect, 0, MEM_RELEASE);   // only on a later, bigger track: U2 holds no pointers yet
        g_isect = static_cast<BYTE*>(VirtualAlloc(nullptr, n * kIsectNew, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
        g_isectCap = g_isect ? n : 0;
        if (!g_isect) { Log("carpool: no memory for %d intersections", n); return; }
    }
    memset(g_isect, 0, n * kIsectNew);
    for (int i = 0; i < n; ++i) memcpy(g_isect + i * kIsectNew, src + i * kIsectOld, kIsectOld);
    *reinterpret_cast<BYTE**>(kIsectData) = g_isect;
    Log("carpool: %d traffic intersections copied to %d-car records", n, kIsectCars);
}

// replaces the loader's "mov eax, 1; ret" at 0x5DEC11
__declspec(naked) void IntersectionsLoaded() {
    __asm {
        pushad
        call CopyIntersections
        popad
        mov eax, 1
        ret
    }
}

bool EnlargeIntersections() {
    bool ok = true;
    for (int pass = 0; pass < 2 && ok; ++pass) {
        g_dryRun = pass == 0;
        ok &= PatchDword(0x408F19, 0x76B981DB, kIsectMagic);  // (p - base) / 0x114 -> / 0x294 (same sar 7)
        ok &= PatchDword(0x408F5E, kIsectOld, kIsectNew);      // index * stride (save-state pointer restore)
        ok &= PatchDword(0x411212, kIsectOld, kIsectNew);      // loops over all records
        ok &= PatchDword(0x41384F, kIsectOld, kIsectNew);
        ok &= PatchDword(0x4179D5, kIsectOld, kIsectNew);
        ok &= PatchDword(0x5D893E, kIsectOld, kIsectNew);      // road segment -> its intersection
        ok &= PatchDword(0x5D896F, kIsectOld, kIsectNew);
        ok &= PatchByte(0x4090F5, 0x10, kIsectCars);           // nearest car per side: 2 x 8 cars -> 5 x 8
        ok &= PatchDword(0x409131, 2, kIsectCars / 8);         // drop stale side: 2 x 8 cars -> 5 x 8
        ok &= PatchDword(0x410796, 0x10, kIsectCars);          // serializer ("TrafficIntersection")
        const BYTE ret[] = {0xB8, 1, 0, 0, 0, 0xC3};
        BYTE jmp[6] = {0xE9, 0, 0, 0, 0, 0x90};
        *reinterpret_cast<DWORD*>(jmp + 1) = DWORD(&IntersectionsLoaded) - (0x5DEC11 + 5);
        ok &= PatchBytes(0x5DEC11, ret, jmp, sizeof(jmp));
    }
    g_dryRun = false;
    if (!ok) Log("carpool: intersection code differs from U2 v1.2; traffic stays at 16 cars");
    return ok;
}

// ---- P7: the AI world's car array, 25 -> 64 ----
// U2's AI world ([0x890080], malloc(0x1600) at 0x60A714, ctor 0x5FF490) lists its cars in an inline array at +0x1C
// (25 dwords; +0x80.. are the racers' positions, +0xE0 six dwords, +0xF8.. other fields), filled by 0x5F0D20 by class
// (1, 2, 3; counts +0x14 = after class 1, +0x18 = after class 2, +0x10 = all), which also gives each car its index
// (car +8) into the car manager's six arrays (0x89CCF8.., moved by PatchLimits). Past 25 cars it wrote over +0x80..,
// so the mod kept to 25 cars (16 traffic + 5 police). MW has no such array: its vehicle lists grow (bTList), so the
// cap is MW's own use (P7: 20 active vehicles + the cop manager's cars on top).
// U2 adaptation: the world's allocation grows by 64 dwords and the array moves there (world +0x1600). 0x5F0D20 is
// replaced by BuildWorldCars (same order and indices); the 83 instructions that address the array
// (tools/gen_worldcars.py: world loads, world methods, pointer walks) jump to stubs that address +0x1600; 13 offset
// registers (mov reg, 0x1C / lea reg, [idx*4 + 0x1C], then [reg + world]: 0x5EF0B7 ...) and 0x609CE0's racer loops
// ([world+0xE0 walk - 0xC4..]) get the new value in place. The first 25 entries are also kept at +0x1C
// (a reader not found by the scan still sees U2's list); -worldguard instead fills +0x1C with a no-access pointer so
// such a reader faults (hidden tests: the fault address names it).
constexpr DWORD kWorldPtr = 0x890080, kWorldAllocPush = 0x60A715, kWorldBuild = 0x5F0D20;
constexpr DWORD kWorldSize = 0x1600, kWorldNewSize = kWorldSize + kWorldCarsNew * 4;
bool g_worldMoved = false;
int g_worldCap = kWorldCars;
int g_worldPeak = 0, g_worldOverflow = 0;
BYTE* g_worldGuard = nullptr;   // -worldguard: a PAGE_NOACCESS page

void __fastcall BuildWorldCars(BYTE* world) {
    int& all = *reinterpret_cast<int*>(world + 0x10);
    DWORD* cars = reinterpret_cast<DWORD*>(world + worldcars::kNewOffset);
    all = 0;
    *reinterpret_cast<int*>(world + 0x14) = 0;
    *reinterpret_cast<int*>(world + 0x18) = 0;
    int dropped = 0;
    for (int cls = 1; cls <= 3; ++cls) {
        for (BYTE* c = *reinterpret_cast<BYTE**>(world); c && c != world; c = *reinterpret_cast<BYTE**>(c)) {
            const BYTE* slot = *reinterpret_cast<BYTE**>(c + 0x14);
            if (*reinterpret_cast<const int*>(slot + 4) != cls) continue;
            if (all >= kWorldCarsNew) { ++dropped; continue; }
            cars[all++] = DWORD(c);
        }
        if (cls == 1) *reinterpret_cast<int*>(world + 0x14) = all;
        if (cls == 2) *reinterpret_cast<int*>(world + 0x18) = all;
    }
    DWORD* old = reinterpret_cast<DWORD*>(world + 0x1C);
    for (int i = 0; i < kWorldCars; ++i) old[i] = g_worldGuard ? DWORD(g_worldGuard) : i < all ? cars[i] : 0;
    // the car manager's arrays (0x5F0DC1..): index into car +8; car, +0x28, +0x34, +0x24, +0x2C, +0x30
    static const int kFields[6] = {-1, 0x28, 0x34, 0x24, 0x2C, 0x30};
    for (int i = 0; i < all; ++i) {
        BYTE* c = reinterpret_cast<BYTE*>(cars[i]);
        *reinterpret_cast<short*>(c + 8) = short(i);
        for (int a = 0; a < 6; ++a)
            g_arrays[a * kSlots + i] = kFields[a] < 0 ? DWORD(c) : *reinterpret_cast<DWORD*>(c + kFields[a]);
    }
    if (all > g_worldPeak) {
        g_worldPeak = all;
        Log("carpool: world cars %d of %d (classes 1-2 %d, traffic class %d)", all, kWorldCarsNew,
            *reinterpret_cast<int*>(world + 0x18), all - *reinterpret_cast<int*>(world + 0x18));
    }
    if (dropped && !g_worldOverflow++) Log("carpool: world car array full, %d cars left out", dropped);
}

// 0x609CE0's racer loops walk a pointer from world +0xE0 and read the car 0xC4 below it (+0x1C + i * 4): disp32 in place
const struct { DWORD at; DWORD disp; } kRacerReads[] = {
    {0x609D57, DWORD(-0xC4)}, {0x609D7D, DWORD(-0xD0)}, {0x609DA0, DWORD(-0xCC)}, {0x609DC3, DWORD(-0xC8)}, {0x609E22, DWORD(-0xC4)}};

bool PatchWorldCars() {
    using namespace worldcars;
    const int n = int(sizeof(kSites) / sizeof(kSites[0]));
    // all or nothing: every site must hold U2 v1.2's bytes (a live call rel32 may point elsewhere: another hook)
    int bad = 0;
    for (const Site& st : kSites) {
        const BYTE* live = reinterpret_cast<const BYTE*>(st.addr);
        for (int i = 0; i < st.len; ++i) {
            bool liveRel = false;
            for (int f = 0; f < st.nfix; ++f)
                if (st.fix[f].live >= 0 && i >= st.fix[f].live && i < st.fix[f].live + 4) liveRel = true;
            if (!liveRel && live[i] != st.orig[i]) { if (bad++ < 5) Log("carpool: world car site 0x%06X differs at +%d", st.addr, i); break; }
        }
    }
    for (const auto& r : kRacerReads) if (*reinterpret_cast<const DWORD*>(r.at) != r.disp) ++bad;
    for (DWORD at : kImms) if (*reinterpret_cast<const DWORD*>(at) != 0x1C) ++bad;
    if (*reinterpret_cast<const DWORD*>(kWorldAllocPush) != kWorldSize) ++bad;
    if (memcmp(reinterpret_cast<const void*>(kWorldBuild), "\x53\x56\x8B\xF1\x33\xDB", 6)) ++bad;
    if (bad) { Log("carpool: %d world car sites differ from U2 v1.2: the world keeps 25 cars", bad); return false; }
    BYTE* mem = static_cast<BYTE*>(VirtualAlloc(nullptr, n * 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    if (!mem) return false;
    if (strstr(GetCommandLineA(), "-worldguard")) {
        g_worldGuard = static_cast<BYTE*>(VirtualAlloc(nullptr, 0x1000, MEM_COMMIT | MEM_RESERVE, PAGE_NOACCESS));
        Log("carpool: -worldguard: U2's old car array points at %p (no access)", g_worldGuard);
    }
    for (int k = 0; k < n; ++k) {
        const Site& st = kSites[k];
        BYTE* stub = mem + k * 64;
        memcpy(stub, st.stub, st.stubLen);
        for (int f = 0; f < st.nfix; ++f) {
            DWORD target = st.fix[f].target;
            if (st.fix[f].live >= 0)   // a call another hook may have redirected: its current target
                target = st.addr + st.fix[f].live + 4 + *reinterpret_cast<const DWORD*>(st.addr + st.fix[f].live);
            *reinterpret_cast<DWORD*>(stub + st.fix[f].at) = target - DWORD(stub + st.fix[f].at + 4);
        }
        stub[st.stubLen] = 0xE9;
        *reinterpret_cast<DWORD*>(stub + st.stubLen + 1) = (st.addr + st.len) - DWORD(stub + st.stubLen + 5);
        DWORD prot;
        VirtualProtect(reinterpret_cast<void*>(st.addr), st.len, PAGE_EXECUTE_READWRITE, &prot);
        BYTE* p = reinterpret_cast<BYTE*>(st.addr);
        p[0] = 0xE9;
        *reinterpret_cast<DWORD*>(p + 1) = DWORD(stub) - (st.addr + 5);
        for (int i = 5; i < st.len; ++i) p[i] = 0x90;
        VirtualProtect(reinterpret_cast<void*>(st.addr), st.len, prot, &prot);
    }
    for (const auto& r : kRacerReads) PatchDwordNow(r.at, r.disp + kNewOffset - 0x1C);
    for (DWORD at : kImms) PatchDwordNow(at, kNewOffset);
    PatchDwordNow(kWorldAllocPush, kWorldNewSize);
    BYTE jmp[5] = {0xE9};
    *reinterpret_cast<DWORD*>(jmp + 1) = DWORD(&BuildWorldCars) - (kWorldBuild + 5);
    PatchBytesNow(kWorldBuild, jmp, 5);
    FlushInstructionCache(GetCurrentProcess(), nullptr, 0);
    g_worldMoved = true;
    g_worldCap = kWorldCarsNew;
    Log("carpool: AI world car array moved to world +0x%X: %d cars (was 25; %d sites, %d offset registers, %d racer reads, "
        "alloc 0x%X)", kNewOffset, kWorldCarsNew, n, int(sizeof(kImms) / sizeof(kImms[0])),
        int(sizeof(kRacerReads) / sizeof(kRacerReads[0])), kWorldNewSize);
    return true;
}

// ---- NIS scene memory (NF2: MW's arrest scenes) ----
// U2's scene loader 0x435BE0 (= MW 0x44CC40) gives a scene over 20,000 B ([MW 0x8EC310] 0x4E20 in both) memory from
// the track streamer (0x5E9650, 0x5E8670 "NISMemory"), as MW does first (MW 0x730BF0 / 0x723A00). MW's streamer has
// room for its 1.3-1.7 MB arrest scenes next to the loaded world; U2's makes the room by dropping the world sections
// around the car (0x5E8560), and the game then waits on its "LOADING" pause with the scene clock stopped.
// U2 adaptation: such a scene gets its own memory (VirtualAlloc, freed when U2 unloads the scenes, 0x437660; the
// file record's memory byte +0x10 = 2 marks it) instead of the streamer's. U2's size limit 1,600,000 B -> MW's
// 3,000,000 B (MW 0x44CC40), so every MW arrest scene loads (ArrestM01 1.64 MB).
BYTE* g_nisBlock = nullptr;

void* __cdecl NisAlloc(int size) {
    if (g_nisBlock) return nullptr;   // one scene block at a time; a second big scene takes U2's own path
    g_nisBlock = static_cast<BYTE*>(VirtualAlloc(nullptr, size, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    Log("nis: scene memory %d B at %p (own block, not the track streamer's)", size, g_nisBlock);
    return g_nisBlock;
}
void __cdecl NisFree(BYTE* p) {
    if (!p || p != g_nisBlock) return;   // later files of the same scene point inside the block
    VirtualFree(g_nisBlock, 0, MEM_RELEASE);
    g_nisBlock = nullptr;
    Log("nis: scene memory freed");
}

// replaces 0x435C7A "mov ecx, 0x88EB00; call 0x5E9650" (esi = scene size)
__declspec(naked) void NisAllocStub() {
    __asm {
        push esi
        call NisAlloc
        add esp, 4
        test eax, eax
        jz streamer
        mov byte ptr ds:[0x7EA109], 2
        push 0x435CB4                 // the loader's common path: eax = memory
        ret
    streamer:
        mov ecx, 0x88EB00
        mov eax, 0x5E9650
        call eax
        push 0x435C84
        ret
    }
}

// replaces 0x437695 "mov al, [esi+0x10]; add esp, 4" in the unload loop (esi = file record)
__declspec(naked) void NisFreeStub() {
    __asm {
        add esp, 4
        mov al, byte ptr [esi + 0x10]
        cmp al, 2
        jne u2
        mov eax, dword ptr [esi + 8]
        push dword ptr [eax + 0xD8]
        call NisFree
        add esp, 4
        push 0x4376C7
        ret
    u2:
        test al, al
        push 0x43769D                 // je 0x4376B5 (main pool) / streamer free
        ret
    }
}

}  // namespace

int AuditSkinLayers(const char* when, const unsigned char* skip) { return AuditLayers(when, skip); }

bool MoveWorldCars() { return g_arrays && g_slots && PatchWorldCars(); }

unsigned long WorldCarsOffset() { return g_worldMoved ? worldcars::kNewOffset : 0x1C; }

// P7 pool line: the world's cars now / its array / peak
void WorldCarStats(int* now, int* cap, int* peak) {
    BYTE* world = *reinterpret_cast<BYTE**>(kWorldPtr);
    *now = world ? *reinterpret_cast<int*>(world + 0x10) : 0;
    *cap = g_worldCap;
    *peak = g_worldPeak;
}

bool PatchLimits() {
    if (!g_cfg.carPool) return false;
    g_slots = static_cast<BYTE*>(VirtualAlloc(nullptr, kSlots * kSlotSize, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    g_arrays = static_cast<DWORD*>(VirtualAlloc(nullptr, 6 * kSlots * 4, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    if (!g_slots || !g_arrays) return false;
    bool ok = true;
    for (int pass = 0; pass < 2 && ok; ++pass) {
    g_dryRun = pass == 0;
    // the slot list: built at startup (0x77EDBA push 22 ... push 0x890160), pointed at by the constructor (0x5ED69F)
    ok &= PatchByte(0x77EDBB, 0x16, kSlots);
    ok &= PatchDword(0x77EDC2, kOldSlots, DWORD(g_slots));
    ok &= PatchDword(0x5ED69F, kOldSlots, DWORD(g_slots));
    ok &= PatchByte(0x601640, 0x16, kSlots);              // add-slot: count < 22
    ok &= PatchByte(0x61C744, 0x16, kSlots);              // CarLoadedRideInfoSlotPool
    // the six 22-entry arrays and every instruction that addresses them
    static const struct { DWORD base; DWORD refs[7]; } kArrays[6] = {
        {0x89CCF8, {0x5F0DD0, 0x5F4548}},
        {0x89CD50, {0x5F0DDE, 0x5F4553, 0x5F470C, 0x5F4912}},
        {0x89CDA8, {0x5F0DEC, 0x5F455E, 0x5F471A, 0x5F4920}},
        {0x89CE00, {0x5EBB8E, 0x5F0DFA, 0x5F4569, 0x5FB8AF, 0x608200, 0x60863C, 0x60897F}},
        {0x89CE58, {0x5EBB9C, 0x5F0E08, 0x5F4574, 0x5FB8BD, 0x60820E, 0x60864A, 0x60898D}},
        {0x89CEB0, {0x5EBBAA, 0x5F0E16, 0x5F457F, 0x5FB8CB, 0x60821C, 0x608658, 0x60899B}},
    };
    for (int a = 0; a < 6; ++a)
        for (DWORD at : kArrays[a].refs)
            if (at) ok &= PatchDword(at, kArrays[a].base, DWORD(g_arrays + a * kSlots));
    }
    g_dryRun = false;
    if (!ok) { Log("carpool: this SPEED2.EXE doesn't match U2 v1.2 at every site; car pool left off"); g_slots = nullptr; return false; }
    if (ok) game::g_carTable = reinterpret_cast<void**>(g_arrays);   // the car table is the first of the six arrays
    Log("carpool: car limit raised to %d slots (car table at 0x%08X)", kSlots, DWORD(g_arrays));
    g_isectOk = EnlargeIntersections();
    if (g_isectOk) Log("carpool: traffic intersections hold %d cars", kIsectCars);
    return ok;
}

namespace {
bool HookCall(DWORD site, void* fn, DWORD* previous) {
    if (*reinterpret_cast<const BYTE*>(site) != 0xE8) { Log("carpool: no call at 0x%06X", site); return false; }
    *previous = site + 5 + *reinterpret_cast<const DWORD*>(site + 1);
    PatchDwordNow(site + 1, DWORD(fn) - (site + 5));
    FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(site), 5);
    return true;
}
constexpr DWORD kCarInfoLoader = 0x7FA898, kU2CarInfoLoader = 0x636BE0;   // loader table entry of GlobalB's car data
DWORD g_nextCarInfoLoader = 0;                                           // set: the types go in through the loader
int __cdecl CarInfoLoaderHook(DWORD* chunk);

void TypesFail(const char* why) {
    if (g_typesFailed) return;
    g_typesFailed = true;
    g_copTypes = 0;
    g_cfg.enabled = false;
    Log("cartypes: NO POLICE CARS POSSIBLE: %s. Pursuits are switched off so the game can run", why);
}
}  // namespace

// B122: everything another ASI may have replaced is hooked here, on top of what is there when all of them are loaded
// (U2's entry point calling its main function), whatever the load order.
void AfterAsis() {
    static bool done = false;
    if (done || !g_slots) return;
    done = true;
    DWORD builders[3] = {};
    const DWORD sites[3] = {0x633608, 0x636855, 0x638472};
    bool ok = true;
    for (int i = 0; i < 3; ++i) ok &= HookCall(sites[i], reinterpret_cast<void*>(&CopTextureUsage), &builders[i]);
    ok = ok && builders[0] == builders[1] && builders[1] == builders[2];
    if (builders[1]) g_usageBuilder = builders[1];
    DWORD purge = 0;
    ok &= HookCall(0x639FC3, reinterpret_cast<void*>(&UnloadReleaseSkins), &g_skinRelease);   // B55 unload audit
    ok &= HookCall(0x63A21E, reinterpret_cast<void*>(&PurgeReleaseSkins), &purge);            // B55 purge release
    DWORD create = 0x6378AE + 5 + *reinterpret_cast<const DWORD*>(0x6378AF);
    if (create != g_skinCreate) ok &= HookCall(0x6378AE, reinterpret_cast<void*>(&SkinCreateHook), &g_skinCreate);
    // B55 / P7: car-model memory (pool 4). Track load 0x57A580 grows it to table 0x7FA9D4[mode] KB (0x610750; boot 0x7FA9D8
    // = 9000 via 0x610720); the purge 0x63A1B0 runs when 0x63A280 finds pool 4 short. MW sizes the same pool at 50000 KB
    // (0x8F7EF0, 0x666EC1 -> 0x75C550). U2 adaptation: only entry 0 (the city, where pursuits run) gets MW's size; the
    // grown part comes from the malloc-backed main pool.
    if (*reinterpret_cast<const int*>(0x7FA9D4) < 50000) PatchDwordNow(0x7FA9D4, 50000);
    const bool foreign = g_usageBuilder != 0x631E20 || g_skinRelease != 0x639F20 || g_skinCreate != 0x6335D0;
    if (foreign) Log("carpool: another mod's car textures kept (list 0x%08X, release 0x%08X, skin 0x%08X, room %d)", g_usageBuilder,
                     g_skinRelease, g_skinCreate, PermRoom());
    if (!ok) { TypesFail("the car texture code is not U2 v1.2's nor one this mod knows"); return; }
    const bool managerMoved = *reinterpret_cast<const DWORD*>(kManagerRefs[0]) != kManager;
    if (!(managerMoved ? AdoptTrafficManager() : MoveTrafficManager())) { TypesFail("the traffic model manager could not be extended"); return; }
    // Another mod counts the car types when GlobalB's chunk loads: the cop types must be in the chunk it sees.
    // (-cartypeloader: hidden test of this way in without such a mod)
    const DWORD loader = *reinterpret_cast<const DWORD*>(kCarInfoLoader);
    if (loader != kU2CarInfoLoader || (strstr(GetCommandLineA(), "-bgtest") && strstr(GetCommandLineA(), "-cartypeloader"))) {
        g_nextCarInfoLoader = loader;
        PatchDwordNow(kCarInfoLoader, DWORD(&CarInfoLoaderHook));
        Log("cartypes: car data loader 0x%08X wrapped (%s): cop cars go in as the car types load", loader,
            GetModuleHandleA("NFSU2Unlimiter.asi") ? "NFSU2Unlimiter" : loader == kU2CarInfoLoader ? "test" : "another mod");
    }
}

void AddCopType();

void LogEngineAudio();

// Test tool ("-texdump", B20/B11): every HUFF-compressed record of the installed CARS\TEXTURES.BIN decoded with U2's
// own decoder (0x5744C0(src, dst), cdecl, returns the decoded size; the tools have no HUFF codec) and its texture info
// (block end - 0x9C: name +0x0C, hash +0x24, data place +0x30, palette place +0x34, size +0x38, palette size +0x3C)
// logged, so the places can be checked against the other records' (tools\texplaces.py).
void DumpHuffTextures() {
    HANDLE f = CreateFileA("CARS\\TEXTURES.BIN", GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) { Log("texdump: can't open CARS\\TEXTURES.BIN"); return; }
    DWORD size = GetFileSize(f, nullptr), got = 0;
    BYTE* d = static_cast<BYTE*>(VirtualAlloc(nullptr, size, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    if (!d || !ReadFile(f, d, size, &got, nullptr) || got != size) { CloseHandle(f); Log("texdump: read failed"); return; }
    CloseHandle(f);
    // chunk walk to the compressed-block table 0x33310003 (24-byte entries: hash, file offset, packed, unpacked, flags)
    DWORD tab = 0, tabSize = 0;
    struct Walk { static void Go(BYTE* d, DWORD o, DWORD end, DWORD* tab, DWORD* tsz) {
        while (o + 8 <= end) {
            DWORD id = *reinterpret_cast<DWORD*>(d + o), sz = *reinterpret_cast<DWORD*>(d + o + 4);
            if (id == 0x33310003) { *tab = o + 8; *tsz = sz; return; }
            if (id & 0x80000000) Go(d, o + 8, o + 8 + sz, tab, tsz);
            if (*tab) return;
            o += 8 + sz;
        } } };
    Walk::Go(d, 0, size, &tab, &tabSize);
    int huff = 0;
    for (DWORD i = 0; tab && i < tabSize / 24; ++i) {
        const DWORD* e = reinterpret_cast<DWORD*>(d + tab + 24 * i);
        if (e[1] + 8 > size || *reinterpret_cast<DWORD*>(d + e[1]) != 0x46465548) continue;   // "HUFF"
        BYTE* out = static_cast<BYTE*>(VirtualAlloc(nullptr, e[3] + 0x1000, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
        int n = 0;
        __try { n = reinterpret_cast<int(__cdecl*)(void*, void*)>(0x5744C0)(d + e[1], out); }
        __except (EXCEPTION_EXECUTE_HANDLER) { n = -1; }
        if (n >= 0x9C) {
            const BYTE* info = out + n - 0x9C;
            char name[0x19] = {};
            memcpy(name, info + 0x0C, 0x18);
            const DWORD* p = reinterpret_cast<const DWORD*>(info + 0x30);
            Log("texdump: HUFF %08X %-24s place %08X pal %08X size %08X palsize %08X (hash in info %08X)", e[0], name,
                p[0], p[1], p[2], p[3], *reinterpret_cast<const DWORD*>(info + 0x24));
            ++huff;
            // the decoded record for build_cop_textures.py (re-placed and stored as JDLZ there)
            char path[96];
            CreateDirectoryA("..\\NFSU2PursuitMod\\tools\\out\\huff", nullptr);
            wsprintfA(path, "..\\NFSU2PursuitMod\\tools\\out\\huff\\%08X.bin", e[0]);
            HANDLE o = CreateFileA(path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
            DWORD wrote = 0;
            if (o != INVALID_HANDLE_VALUE) { WriteFile(o, out, DWORD(n), &wrote, nullptr); CloseHandle(o); }
            if (wrote != DWORD(n)) Log("texdump: writing %s failed", path);
        } else Log("texdump: HUFF %08X decode failed (%d)", e[0], n);
        VirtualFree(out, 0, MEM_RELEASE);
    }
    VirtualFree(d, 0, MEM_RELEASE);
    Log("texdump: %d HUFF records", huff);
}

bool RideDumpOn();
void UpdateRideDumps();

void OnFrame() {
    AddCopType();
    LogEngineAudio();
    // B43 read-only probe: U2 FindTextureInfo 0x4901D0, with default fallback disabled.
    // Pack membership alone does not establish that a texture has been streamed.
    static DWORD wheelAuditAt = 0;
    static int wheelAudits = 0;
    if (strstr(GetCommandLineA(), "-wheelaudit") && game::Read<int>(game::kGameFlowManager) == 6 &&
        wheelAudits < 6 && GetTickCount() >= wheelAuditAt) {
        wheelAuditAt = GetTickCount() + 15000;
        ++wheelAudits;
        const DWORD hashes[] = {0xE38806E3, 0x03C906EF, 0x7464B6E9, 0xDCE9E2B9, 0xE402189E,
                                0x4B3648C3, 0x6451FB8C, 0xADEF3071, 0x7CA0E612, 0x54666C52, 0xB5AEE3FE};
        for (DWORD hash : hashes) {
            void* info = reinterpret_cast<void*(__cdecl*)(DWORD, int, int)>(0x4901D0)(hash, 0, 0);
            Log("B43 residency %d: diffuse %08X TextureInfo %p", wheelAudits, hash, info);
        }
    }
    if (RideDumpOn()) UpdateRideDumps();
    static bool dumped = false;
    if (!dumped && strstr(GetCommandLineA(), "-texdump")) { dumped = true; DumpHuffTextures(); }
    // If U2 had already built its 22-slot list before the patch, move the (still empty) list to the new buffer.
    static bool done = false;
    if (done || !g_slots) return;
    done = true;
    DWORD* list = reinterpret_cast<DWORD*>(kRaceParams + 0x70);
    if (*list == DWORD(g_slots)) { Log("carpool: slot list built in the new buffer"); return; }
    if (*list != kOldSlots || *reinterpret_cast<int*>(kRaceParams + 0x74) != 0) {
        Log("carpool: slot list at 0x%08X with %d slots, left alone", *list, *reinterpret_cast<int*>(kRaceParams + 0x74));
        return;
    }
    for (int i = 0; i < kSlots; ++i) reinterpret_cast<void(__thiscall*)(void*)>(kSlotCtor)(g_slots + i * kSlotSize);
    *list = DWORD(g_slots);
    Log("carpool: slot list moved to the new buffer");
}

// Fills one cop car type: a copy of the template's entry (4DR_SEDAN02) under the cop's name, the handling racer's
// handling ([Pursuit] CopPhysics) and the MW car's own body, engine and gearbox (attributes.bin, mw_copcars.h).
void FillCopType(BYTE* t, const char* name, int index, const BYTE* templ, const BYTE* old) {
    char path[64];
    wsprintfA(path, "CARS\\%s\\GEOMETRY.BIN", name);
    memcpy(t, templ, kTypeStride);
    memset(t, 0, 0x80);
    lstrcpyA(reinterpret_cast<char*>(t + 0x00), name);   // type name
    lstrcpyA(reinterpret_cast<char*>(t + 0x20), name);   // base model: the geometry's solids are <name>_...
    lstrcpyA(reinterpret_cast<char*>(t + 0x40), path);
    wsprintfA(reinterpret_cast<char*>(t + 0x60), "CARS\\%s\\GEOMETRY.LZC", name);
    *reinterpret_cast<DWORD*>(t + 0xD0) = NameHash(name);
    *reinterpret_cast<int*>(t + 0x840) = index;   // the type's own index (TAXI 31, 4DR_SEDAN02 32, ...)
    // Only the configured CopModel is streamed with the traffic (pursuit.cpp KeepCopModelLoaded); the others get no
    // traffic instances (MaxInstances[5] +0x854, WantToKeepLoaded[5] +0x859), so U2's traffic pick (0x412BE0) never
    // gives civilians a cop car.
    if (_stricmp(name, g_cfg.copModel)) memset(t + 0x854, 0, 10);
    // MW's cops share one fixed physics setup; the cop takes a racer's handling, only the fields that are
    // known: tyres (+0x1E0), mass (+0x220) and inertia (+0x230), suspension (+0x280), drivetrain and engine
    // (+0x2C0: final drive, torque split, gears, rpm, torque curve) and the speed limiter (+0x3A0). The rest
    // stays the traffic car's: copying a racer's whole block made U2 treat the units like racers when drawing
    // them (per-car ground lookups every frame, ~10 fps).
    static const struct { int from, to; } kHandling[] = {
        {0x1E0, 0x224}, {0x230, 0x270}, {0x280, 0x2C0}, {0x2C0, 0x340}, {0x3A0, 0x3A4}};
    const char* physicsFrom = kCopTemplate;
    for (int i = 0; i < g_baseTypes; ++i) {
        const BYTE* r = old + i * kTypeStride;
        if (!g_cfg.copPhysics[0] || _stricmp(reinterpret_cast<const char*>(r), g_cfg.copPhysics)) continue;
        for (auto& h : kHandling) memcpy(t + h.from, r + h.from, h.to - h.from);
        physicsFrom = reinterpret_cast<const char*>(r);
    }
    const mwcars::CopCar* mw = nullptr;
    for (const auto& c : mwcars::kCopCars) if (!_stricmp(c.name, name)) mw = &c;
    if (!mw) { Log("cartypes: %s has no MW physics in mw_copcars.h; handling of %s only", name, physicsFrom); return; }
    // MW's own cop body (attributes.bin pvehicle/<car>): MASS and TENSOR_SCALE. U2 keeps mass in tonnes (+0x220) and
    // the inertia as a diagonal matrix (+0x230: m(W²+H²)/12, m(L²+H²)/12, m(L²+W²)/12 of the body size at +0x224, as
    // for every U2 car); MW scales that box inertia by the tensor.
    // Own model (HANDOVER 3b 1 step B, 2026-10-25): convert_cop.py keeps the MW body's own length (no fit onto the
    // template's axles), so the type takes MW's wheel positions and body size. Wheel table +0x120 (U2: per wheel 0x30 =
    // x, y, z, 0, radius +0x10, width +0x14, 0, outer face y +0x1C, +0x20; FL, FR, RR, RL as MW) from ecar/<car>
    // TireOffsets (x, y, radius; MW's y is the tyre's outer face, flush with the body: copsporthench 0.93 vs body 0.928
    // at the axle). The rendered tyre's outer face
    // (+0x1C: 4DR_SEDAN02 0.855 for y 0.733; moving it with y stuck the tyres out, hidden-test shots 2026-10-25) = MW's
    // y; y = the tyre centre, MW y - TireSkidWidth / 2. U2 adaptations: z (wheel height) stays the template's 0.12
    // (MW's TireOffsets z 0 is its fully modelled position before the suspension sets the rest height; z 0 left the
    // tyres hanging below the bodies in the shots), and the tyre width and +0x20 (its tyre meshes are kept). Size +0x224 = the MW body's box (LOD A parts incl. mirrors and light bar; U2 types:
    // length, width, height), used for the inertia below.
    if (mw->box[3] > mw->box[0]) {
        float radius = 0.0f;
        for (int w = 0; w < 4; ++w) radius = std::max(radius, mw->wheels[w * 3 + 2]);   // (copmidsize FL reads 0)
        for (int w = 0; w < 4; ++w) {
            float* r = reinterpret_cast<float*>(t + 0x120 + w * 0x30);
            const float y = mw->wheels[w * 3 + 1], side = y < 0.0f ? -1.0f : 1.0f;
            r[0] = mw->wheels[w * 3];
            r[1] = y - side * mw->wheels[12] * 0.5f;
            if (radius > 0.0f) r[4] = radius;
            r[7] = y;
        }
        float* sz = reinterpret_cast<float*>(t + 0x224);
        for (int k = 0; k < 3; ++k) sz[k] = mw->box[3 + k] - mw->box[k];
    }
    // [Pursuit] CopMass (user's gameplay option, not MW: U2's cars are lighter than MW's): replaces MW's MASS
    const float mass = (g_cfg.copMass > 0.0f ? g_cfg.copMass : mw->mass) / 1000.0f;
    const float* size = reinterpret_cast<const float*>(t + 0x224);
    float* inertia = reinterpret_cast<float*>(t + 0x230);
    *reinterpret_cast<float*>(t + 0x220) = mass;
    const float l2 = size[0] * size[0], w2 = size[1] * size[1], h2 = size[2] * size[2];
    inertia[0] = mass * (w2 + h2) / 12.0f * mw->tensorScale[0];
    inertia[5] = mass * (l2 + h2) / 12.0f * mw->tensorScale[1];
    inertia[10] = mass * (l2 + w2) / 12.0f * mw->tensorScale[2];
    // MW's engine and gearbox (attributes.bin engine/<car or cops>, transmission/<car or cops>). U2 keeps the same
    // quantities: torque curve +0x310 (9 points, kNm), idle/shift/max rpm +0x300/+0x304/+0x308, final drive
    // +0x2C8/+0x2CC, rear torque share +0x2D0, reverse +0x2E0 (negative), neutral +0x2E4, gears +0x2E8.
    // The engine is MW's as is: aivehicle AccelerationMultiplier is not an engine factor in MW. It only scales the AI's
    // speed planning (AIActionRace::GetPotentialAcceleration 0x422080, AIActionRam / AIActionPursuitOffRoad limiters;
    // nfsmw AI/Actions), which the drivers port (pursuit.cpp, mw_copai.h RaceAccel). Before 2026-11-09 (B69) it was
    // also multiplied into this curve (x1.05 copmidsize .. x1.5 copsport): twice MW's. (TopSpeedMultiplier only widens
    // MW's cornering speed allowance in the wanted speed, 0x4141D0.) [Pursuit] CopTorqueScale (B69, user's gameplay
    // option, not MW; default 1 = MW) multiplies the curve. MW's TORQUE is in lb-ft and its engine (0x678CE0) drives with TORQUE x 1.3558 (0x8A938C) x (1 + the
    // induction boost at that rpm, 0x66BCC0; induction/cops: 1.0 throughout, so x2; U2 adaptation: the curve is static,
    // so the boost is taken fully spooled, where MW's EngineRacer::DoInduction spools it with throttle (full from 50 %)
    // over SPOOL_TIME_UP and drops it during gear changes). Before 2026-10-24 the curve was
    // taken as Nm without the boost (37 % of MW's torque: a unit accelerated ~5.5 m/s^2 at 90 km/h and pumped the brake
    // beside the suspect, its brakes being MW's full ~30 m/s^2).
    // Hidden-test tools (B69 comparison, not a port): -coptorquescale X overrides the ini; -coptorqueold restores the
    // pre-2026-11-09 curve (x AccelerationMultiplier).
    float scale = g_cfg.copTorqueScale;
    const char* cmd = GetCommandLineA();
    if (strstr(cmd, "-bgtest")) {
        if (const char* a = strstr(cmd, "-coptorquescale ")) { const float v = static_cast<float>(atof(a + 16)); if (v > 0.0f) scale = v; }
        if (strstr(cmd, "-coptorqueold")) scale *= mw->accelMult;
    }
    float* torque = reinterpret_cast<float*>(t + 0x310);
    for (int k = 0; k < 9; ++k) torque[k] = mw->torque[k] * 1.3558f * (1.0f + mw->boost[k]) / 1000.0f * scale;
    *reinterpret_cast<float*>(t + 0x300) = mw->idle;
    *reinterpret_cast<float*>(t + 0x304) = mw->redLine;
    *reinterpret_cast<float*>(t + 0x308) = mw->maxRpm;
    *reinterpret_cast<float*>(t + 0x2C8) = mw->finalGear;
    *reinterpret_cast<float*>(t + 0x2CC) = mw->finalGear;
    *reinterpret_cast<float*>(t + 0x2D0) = mw->torqueSplit;
    float* gears = reinterpret_cast<float*>(t + 0x2E0);
    for (int k = 0; k < 8; ++k) gears[k] = mw->gears[k];   // GEAR_RATIO[0] reverse, [1] neutral, [2..7]
    gears[0] = -fabsf(gears[0]);                            // MW stores reverse positive, U2 negative
    // Own chassis (HANDOVER 3b 1, 2026-10-25): the cop's own MW tyres and suspension instead of the handling car's.
    // Tyres (attributes.bin tires/<ref>: cops, copsuv): U2's tyre block per axle (+0x1E0 front / +0x200 rear: 12, 1, 1,
    // static grip +0xC, dynamic grip +0x10, 0, 0, 0; 0x591950 takes the dynamic one while sliding) holds the same grip
    // coefficient as MW (U2 GTO 1.67 / 1.525 vs MW gto 1.8 / 1.6): STATIC_GRIP / DYNAMIC_GRIP x GRIP_SCALE.
    // (hidden PIT diagnosis -bgtest -dbpitu2grip: the handling car's grip stays, pursuit.cpp TestPit)
    if (!(strstr(GetCommandLineA(), "-bgtest") && strstr(GetCommandLineA(), "-dbpitu2grip"))) {
        *reinterpret_cast<float*>(t + 0x1EC) = mw->tireGrip[0];
        *reinterpret_cast<float*>(t + 0x20C) = mw->tireGrip[1];
        *reinterpret_cast<float*>(t + 0x1F0) = mw->tireGrip[2];
        *reinterpret_cast<float*>(t + 0x210) = mw->tireGrip[3];
    }
    // Suspension (chassis/<ref>): U2's block per axle (+0x280 front / +0x2A0 rear) as its spring step 0x5A3700 reads it
    // (from the car's RideInfo copy): force = (x pf0 + 1) pf1 0.9 x + 0.9 pf[2 compressing / 3 extending] v, x clamped
    // to [pf6, pf5]; U2 forces are kN (mass in tonnes). MW SuspensionRacer 0x6AA020: (x PROGRESSION + 1)
    // SPRING_STIFFNESS 175.1268 x + SHOCK_STIFFNESS (compressing) / SHOCK_EXT_STIFFNESS 175.1268 v, x in [0, TRAVEL
    // 0.0254]. So pf1-3 = MW x 175.1268 / 1000 / 0.9 (U2's 0.9 at 0x7A19A0 / 0x7A19A4 divided out: the same force as MW).
    // pf4 = SWAYBAR_STIFFNESS x 175.1268 / 1000 (U2's reader not found; U2 GTO 30 / 27 vs MW gto 175 lb/in = 30.6 kN/m).
    // pf5 / pf6 = +-TRAVEL (U2 keeps its travel symmetric, MW's lower end is the free length). U2 adaptations: pf7 stays
    // the handling car's (no MW counterpart found; 0x5A2B60 caps a wheel value with it); MW's SHOCK_VALVING /
    // SHOCK_DIGRESSION (damping above a valving speed) have no U2 counterpart.
    // Gameplay adaptation (B38, user's choice 2026-10-26): with [Pursuit] CopMass set, MW's spring / damper / swaybar
    // (tuned for MW's MASS) are scaled by CopMass / MASS, so the lighter body keeps MW's ride per kg (unscaled, 1333 kg
    // on MW's 2200 kg springs bounced: hidden runs 81 vs 29 hard bumps, logs\2026-10-26-bg-mass1333 / -mass2200).
    const float suspScale = g_cfg.copMass > 0.0f && mw->mass > 0.0f ? g_cfg.copMass / mw->mass : 1.0f;
    for (int a = 0; a < 2; ++a) {
        float* pf = reinterpret_cast<float*>(t + 0x280 + a * 0x20);
        const float kLbIn = 175.1268f / 1000.0f * suspScale;   // MW 0x8AAE8C (lb/in -> N/m), U2 kN
        pf[0] = mw->susp[0 + a];
        pf[1] = mw->susp[2 + a] * kLbIn / 0.9f;
        pf[2] = mw->susp[4 + a] * kLbIn / 0.9f;
        pf[3] = mw->susp[6 + a] * kLbIn / 0.9f;
        pf[4] = mw->susp[8 + a] * kLbIn;
        pf[5] = mw->susp[10 + a] * 0.0254f;          // MW 0x8A9388 (in -> m)
        pf[6] = -pf[5];
    }
    // MW's cops have no speed limiter (aivehicle MAXIMUM_AI_SPEED 280 km/h is the AI's wanted-speed cap, ported in the
    // drivers); U2's limiter (+0x3A0, mph; GTO 155) off as on U2's traffic cars.
    *reinterpret_cast<float*>(t + 0x3A0) = 0.0f;
    const float* f = reinterpret_cast<const float*>(t + 0x280);
    Log("cartypes: %s MW body %.0f kg, inertia %.2f %.2f %.2f; MW engine %.0f Nm peak (with boost, x%.2f CopTorqueScale), redline %.0f, final %.2f, "
        "split %.2f; MW tyres %.2f/%.2f grip; MW suspension spring %.1f/%.1f kN/m prog %.2f damp %.1f/%.1f sway %.1f travel %.3f; "
        "rest of the handling of %s, no limiter", name, mw->mass, inertia[0], inertia[5], inertia[10],
        *std::max_element(torque, torque + 9) * 1000.0f / scale, scale, mw->redLine, mw->finalGear, mw->torqueSplit,
        mw->tireGrip[0], mw->tireGrip[2], f[1] * 0.9f, f[9] * 0.9f, f[0], f[2] * 0.9f, f[3] * 0.9f, f[4], f[5], physicsFrom);
}

// The cop cars to add after the game's `base` types: the configured CopModel first, then every car of MW's heat rosters
// (mw_tables.h) and mw_copcars.h whose converted geometry is installed. from = the template's type, -1 if missing.
int CollectCopTypes(const BYTE* old, int base, char names[kMaxCopTypes][16], int* from) {
    *from = -1;
    for (int i = 0; i < base; ++i)
        if (!_stricmp(reinterpret_cast<const char*>(old + i * kTypeStride), kCopTemplate)) *from = i;
    if (*from < 0) return 0;
    // U2's loops compare the type index with a signed byte (0x610150: cmp eax, imm8; jl)
    const int room = std::min(kMaxCopTypes, 127 - base);
    char seen[32][16];
    int n = 0, numSeen = 0;
    auto consider = [&](const char* vehicle) {
        char name[16], path[64];
        if (!vehicle[0] || lstrlenA(vehicle) > 15 || !_stricmp(vehicle, "copheli")) return;   // the helicopter isn't a car
        lstrcpyA(name, vehicle);
        CharUpperA(name);
        for (int i = 0; i < numSeen; ++i) if (!lstrcmpA(seen[i], name)) return;
        if (numSeen < 32) lstrcpyA(seen[numSeen++], name);
        for (int i = 0; i < base; ++i)
            if (!_stricmp(reinterpret_cast<const char*>(old + i * kTypeStride), name)) {
                Log("cartypes: %s is one of the game's own car types; nothing to add", name);
                return;
            }
        wsprintfA(path, "CARS\\%s\\GEOMETRY.BIN", name);
        if (GetFileAttributesA(path) == INVALID_FILE_ATTRIBUTES) { Log("cartypes: %s not converted (no %s)", name, path); return; }
        if (n >= room) { Log("cartypes: no room for %s (%d car types + %d cop types)", name, base, n); return; }
        lstrcpyA(names[n++], name);
    };
    consider(g_cfg.copModel);
    for (const auto& h : mw::kHeat)
        for (int i = 0; i < h.numCopTypes; ++i) consider(h.cops[i].vehicle);
    for (const auto& c : mwcars::kCopCars) consider(c.name);   // + MW's Rhino SUVs (copsuv, copsuvl), not in the rosters
    return n;
}

// A table of our own: the game's types, then the cop cars.
// B99 (live51 / live54 crash in the crib's Car List): U2's Car List builder 0x4E0160 sets an item's +0x918 to
// [0x8A1CCC] + type x 0x890 and its scroll handler 0x4B04C0 reads +0x844 of it (0x4B0601); one item had type -1,
// i.e. the entry before the table (both crash pointers = base - 0x890). In GlobalB that reads the bytes before
// U2's table; before a fresh VirtualAlloc it is an unmapped page. So the table keeps one leading entry holding
// the same 0x890 bytes that precede U2's table, and index -1 reads what it reads in the unmodded game.
bool BuildTypeTable(const BYTE* old, int base, const char names[kMaxCopTypes][16], int n, int from) {
    BYTE* block = static_cast<BYTE*>(VirtualAlloc(nullptr, (base + n + 2) * kTypeStride, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    if (!block) return false;
    __try { memcpy(block, old - kTypeStride, kTypeStride); }
    __except (EXCEPTION_EXECUTE_HANDLER) { Log("cartypes: bytes before U2's table unreadable; leading entry left zero"); }
    g_baseTypes = base;
    g_types = block + kTypeStride;
    memcpy(g_types, old, base * kTypeStride);
    for (int k = 0; k < n; ++k) FillCopType(g_types + (base + k) * kTypeStride, names[k], base + k, old + from * kTypeStride, old);
    return true;
}

// The loops over the types end after the cop cars: U2's own limits are raised, limits another mod already set to the
// whole table stay; anything else is a mod that counts differently.
bool RaiseTypeLimits(int total) {
    for (int pass = 0; pass < 2; ++pass) {
        for (DWORD at : kTypeBytesLimits) {
            const int live = *reinterpret_cast<const int*>(at);
            if (live == total * kTypeStride) continue;
            if (live != kTypes * kTypeStride) { Log("cartypes: car type limit at 0x%06X is 0x%X", at, live); return false; }
            if (pass) PatchDwordNow(at, total * kTypeStride);
        }
        for (DWORD at : kTypeCountLimits) {
            const int live = *reinterpret_cast<const BYTE*>(at);
            if (live == total) continue;
            if (live != kTypes) { Log("cartypes: car type limit at 0x%06X is %d", at, live); return false; }
            const BYTE with = BYTE(total);
            if (pass) PatchBytesNow(at, &with, 1);
        }
    }
    FlushInstructionCache(GetCurrentProcess(), nullptr, 0);
    return true;
}

// B122: GlobalB's car type chunk 0x34600 (types at the next 16-byte boundary after its 8-byte header, 0x636BE0) with the
// cop types already in it, for the mod that counts them (NFSU2Unlimiter: size / 0x890, one config per type name). The
// header stands in the last 16 bytes of the leading entry while the loaders run.
char g_copNames[kMaxCopTypes][16];
namespace {
int __cdecl CarInfoLoaderHook(DWORD* chunk) {
    const auto next = reinterpret_cast<int(__cdecl*)(DWORD*)>(g_nextCarInfoLoader);
    if (chunk[0] != 0x34600 || g_types || g_typesFailed) return next(chunk);
    const BYTE* old = reinterpret_cast<const BYTE*>((DWORD(chunk) + 0x17) & ~0xFu);
    const int base = (int(chunk[1]) - int(old - reinterpret_cast<const BYTE*>(chunk + 2))) / kTypeStride;
    int from = -1, n = 0;
    if (base > 0) n = CollectCopTypes(old, base, g_copNames, &from);
    if (!n || !BuildTypeTable(old, base, g_copNames, n, from)) {
        char why[96];
        sprintf_s(why, from < 0 ? "car type %s missing (%d types)" : "no cop car could be added (%s, %d types)", kCopTemplate, base);
        TypesFail(why);
        return next(chunk);
    }
    BYTE saved[16];
    DWORD* head = reinterpret_cast<DWORD*>(g_types - 16);
    memcpy(saved, head, 16);
    head[0] = 0x34600;
    head[1] = 8 + (base + n) * kTypeStride;
    const int r = next(head);
    memcpy(head, saved, 16);
    if (*reinterpret_cast<BYTE**>(kTypeTable) != g_types || !RaiseTypeLimits(base + n)) {
        TypesFail("another mod counts the car types in a way this mod doesn't know");
        return r;
    }
    g_copTypes = n;
    Log("cartypes: %d car types loaded, %d cop cars added after them", base, n);
    return r;
}
}  // namespace

// The first frame, once GlobalB has loaded the types and before the world first loads, while U2 only reads the table:
// the cop cars go in (unless they went in as the chunk loaded, CarInfoLoaderHook) and get their car parts.
void AddCopType() {
    static bool done = false;
    if (done || !g_manager || g_typesFailed) return;
    BYTE* old = *reinterpret_cast<BYTE**>(kTypeTable);
    if (!old) return;
    done = true;
    if (g_nextCarInfoLoader) {
        if (!g_copTypes) { TypesFail("the car types were loaded in a way this mod didn't see"); return; }
    } else {
        int from = -1;
        const int n = CollectCopTypes(old, kTypes, g_copNames, &from);
        if (from < 0) { Log("cartypes: template %s missing; no cop car types", kCopTemplate); return; }
        if (!n) return;
        if (!BuildTypeTable(old, kTypes, g_copNames, n, from) || !RaiseTypeLimits(kTypes + n)) {
            TypesFail("car type loops differ from U2 v1.2");
            return;
        }
        *reinterpret_cast<BYTE**>(kTypeTable) = g_types;   // the GlobalB copy stays in place for anything holding it
        g_copTypes = n;
    }
    const int n = g_copTypes;
    bool parts = true;
    for (int k = 0; k < n; ++k) parts &= AddCopParts(g_copNames[k], kCopTemplate);
    // U2 lists its traffic models in the manager once, at boot (0x41AAF0, flag +0x90C), before this runs; nothing is
    // streamed yet, so the list is emptied and the flag cleared, and the next traffic setup lists all of them again.
    if (g_manager[0x90C]) {
        BYTE* head = g_manager + 0x900;
        *reinterpret_cast<BYTE**>(head) = head;
        *reinterpret_cast<BYTE**>(head + 4) = head;
        *reinterpret_cast<int*>(g_manager + 0x908) = 0;
        g_manager[0x90C] = 0;
        Log("cartypes: traffic model list cleared, to be listed again with the cop cars");
    }
    if (!parts) {   // a car without parts can't be drawn: U2's traffic must never pick one
        for (int k = 0; k < n; ++k) memset(g_types + (g_baseTypes + k) * kTypeStride + 0x854, 0, 10);
        TypesFail("the cop cars got no car parts");
        return;
    }
    for (int k = 0; k < n; ++k) Log("cartypes: %s added as car type %d (a copy of %s)", g_copNames[k], g_baseTypes + k, kCopTemplate);
}

bool IsPoliceSlotId(int id) { return g_policeSlots > 0 && id >= g_firstPoliceId && id < g_firstPoliceId + g_policeSlots; }
int PoliceSlotCount() { return g_policeSlots; }
bool IsCopType(int typeIndex) { return IsCop(typeIndex); }
int BaseTypeCount() { return g_baseTypes; }

const char* CopTypeName(int type) {
    BYTE* types = *reinterpret_cast<BYTE**>(kTypeTable);
    return types && IsCopType(type) ? reinterpret_cast<const char*>(types + type * kTypeStride) : "?";
}

int CopTypeByName(const char* vehicle) {
    BYTE* types = *reinterpret_cast<BYTE**>(kTypeTable);
    for (int i = g_baseTypes; types && vehicle && i < g_baseTypes + g_copTypes; ++i)
        if (!_stricmp(reinterpret_cast<const char*>(types + i * kTypeStride), vehicle)) return i;
    return -1;
}

// ---- cop car models on demand ----
// MW creates each new unit as a vehicle of the type its heat roster picked. U2 builds a traffic car's model once, from
// its slot, and streams traffic models through the traffic manager's records (0x81E810 list +0x900; record: +0x10 a
// RideInfo of the model (type first), +0x8F8 car loader handle, +0x900 load time (0 = not loaded), +0x904 last use,
// +0x908 cars using it, +0x90C cars given it, +0x914 unload flag). Stand-in for MW's vehicle creation: the heat's
// models are streamed in the way U2's streamer does it (0x412950), and a police car is given the new model the way
// U2 re-rides its traffic cars at runtime (0x420030), out of sight, just before it is placed as a new unit.
constexpr DWORD kCarLoader = 0x8A3288;   // CarLoader: +0x58 list of loaded rides (handle at +0x123C)
constexpr DWORD kLoaderLoad = 0x63BC70, kLoaderService = 0x63BCD0, kLoaderIsLoaded = 0x610910;
constexpr DWORD kRideAssign = 0x413440, kCarSetRide = 0x601110;

BYTE* ModelRecord(int type) {
    if (!g_manager) return nullptr;
    BYTE* head = g_manager + 0x900;
    int guard = 0;
    for (BYTE* e = *reinterpret_cast<BYTE**>(head); e && e != head && guard < kNewRecords; e = *reinterpret_cast<BYTE**>(e), ++guard)
        if (*reinterpret_cast<int*>(e + 0x10) == type) return e;
    return nullptr;
}

bool RequestModel(int type) {
    BYTE* e = ModelRecord(type);
    if (!e) return false;
    int& loadedAt = *reinterpret_cast<int*>(e + 0x900);
    if (loadedAt != 0 && loadedAt != 0x7FFFFFFF) return true;
    __try {   // 0x412950: handle = loader.Load(ride, 0, 0), load time, flags cleared, loaded count + 1, loader serviced
        *reinterpret_cast<void**>(e + 0x8F8) = reinterpret_cast<void*(__thiscall*)(void*, void*, int, int)>(kLoaderLoad)(
            reinterpret_cast<void*>(kCarLoader), e + 0x10, 0, 0);
        loadedAt = *reinterpret_cast<int*>(game::kSimTicks);
        if (!loadedAt) loadedAt = 1;
        e[0x914] = 0;
        *reinterpret_cast<int*>(e + 0x90C) = 0;
        ++*reinterpret_cast<int*>(g_manager);
        reinterpret_cast<void(__thiscall*)(void*, int, int)>(kLoaderService)(reinterpret_cast<void*>(kCarLoader), 0, 0);
    } __except (EXCEPTION_EXECUTE_HANDLER) { Log("cartypes: streaming car type %d failed", type); return false; }
    Log("cartypes: streaming in %s (car type %d)", *reinterpret_cast<BYTE**>(kTypeTable) + type * kTypeStride, type);
    return true;
}

bool ModelReady(int type) {   // 0x61CA50's test: the loader's ride with this handle (+0x123C), 0x610910
    BYTE* e = ModelRecord(type);
    if (!e || !*reinterpret_cast<int*>(e + 0x900) || *reinterpret_cast<int*>(e + 0x900) == 0x7FFFFFFF) return false;
    DWORD handle = *reinterpret_cast<DWORD*>(e + 0x8F8);
    BYTE* head = reinterpret_cast<BYTE*>(kCarLoader) + 0x58;
    int guard = 0;
    __try {
        for (BYTE* r = *reinterpret_cast<BYTE**>(head); r && r != head && guard < 64; r = *reinterpret_cast<BYTE**>(r), ++guard)
            if (*reinterpret_cast<DWORD*>(r + 0x123C) == handle)
                return reinterpret_cast<int(__thiscall*)(void*, void*)>(kLoaderIsLoaded)(reinterpret_cast<void*>(kCarLoader), r) != 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    return false;
}

// Diagnostic (-ridedump, task 1 of 2026-10-25): what a re-ridden car keeps of its old type. Raw bytes of the car,
// its driver (+0x2C), navigator (+0x30) and simulator (+0x34) before the re-ride and 3 s after, appended to
// scripts\ridedump.bin (record: 'RDMP', phase, car, old type, new type, then 0xA00 + 0x800 + 0x600 + 0x400 bytes);
// the car type table goes to scripts\cartypes.bin once.
struct RideDump { BYTE* car; int oldType, newType; DWORD due; };
std::vector<RideDump> g_rideDumps;
bool RideDumpOn() { static int on = -1; if (on < 0) on = strstr(GetCommandLineA(), "-ridedump") != nullptr; return on != 0; }
void AppendFile(const char* path, const void* data, DWORD size) {
    HANDLE f = CreateFileA(path, FILE_APPEND_DATA, FILE_SHARE_READ, nullptr, OPEN_ALWAYS, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;
    DWORD w = 0;
    WriteFile(f, data, size, &w, nullptr);
    CloseHandle(f);
}
void CopyGuarded(BYTE* to, const BYTE* from, DWORD size) {
    memset(to, 0xCD, size);
    if (!from) return;
    __try { memcpy(to, from, size); } __except (EXCEPTION_EXECUTE_HANDLER) {}
}
void WriteRideDump(BYTE* car, int phase, int oldType, int newType) {
    static BYTE buf[20 + 0xA00 + 0x800 + 0x600 + 0x400];
    static bool typesDone = false;
    if (!typesDone) {
        typesDone = true;
        DeleteFileA("scripts\\cartypes.bin");
        AppendFile("scripts\\cartypes.bin", *reinterpret_cast<BYTE**>(kTypeTable), (g_baseTypes + g_copTypes) * kTypeStride);
    }
    int* h = reinterpret_cast<int*>(buf);
    h[0] = 'PMDR'; h[1] = phase; h[2] = int(DWORD(car)); h[3] = oldType; h[4] = newType;
    BYTE* p = buf + 20;
    CopyGuarded(p, car, 0xA00); p += 0xA00;
    BYTE* sub[3] = {};
    __try { for (int i = 0; i < 3; ++i) sub[i] = *reinterpret_cast<BYTE**>(car + 0x2C + 4 * i); } __except (EXCEPTION_EXECUTE_HANDLER) {}
    CopyGuarded(p, sub[0], 0x800); p += 0x800;
    CopyGuarded(p, sub[1], 0x600); p += 0x600;
    CopyGuarded(p, sub[2], 0x400);
    AppendFile("scripts\\ridedump.bin", buf, sizeof(buf));
    Log("ridedump: car %p phase %d type %d -> %d (driver %p nav %p sim %p, sim mode %d)", car, phase, oldType, newType,
        sub[0], sub[1], sub[2], *reinterpret_cast<int*>(car + 0x28));
}
void UpdateRideDumps() {
    DWORD now = GetTickCount();
    for (auto it = g_rideDumps.begin(); it != g_rideDumps.end();) {
        if (int(now - it->due) < 0) { ++it; continue; }
        WriteRideDump(it->car, 1, it->oldType, it->newType);
        it = g_rideDumps.erase(it);
    }
}

bool ReRide(void* carPtr, int type) {
    BYTE* car = static_cast<BYTE*>(carPtr);
    BYTE* e = ModelRecord(type);
    if (!car || !e || !ModelReady(type)) return false;
    BYTE* slot = *reinterpret_cast<BYTE**>(car + 0x14);
    if (!slot || *reinterpret_cast<int*>(slot + 0x10) == type) return false;
    BYTE* old = ModelRecord(*reinterpret_cast<int*>(slot + 0x10));
    copdamage::Reset(car);   // B28/NF1: a re-ridden car is another vehicle (MW ResetDamage)
    if (RideDumpOn()) {
        WriteRideDump(car, 0, *reinterpret_cast<int*>(slot + 0x10), type);
        g_rideDumps.push_back({car, *reinterpret_cast<int*>(slot + 0x10), type, GetTickCount() + 3000});
    }
    __try {   // 0x420030 per car: slot ride = the record's ride (0x413440), slot +0x908 = its type, car.SetRide (0x601110)
        // SetRide replaces the car's collision body (+0x3C) under a live rigid body: re-riding a car in physics left a
        // unit without collision (a ghost inside the player's car, hidden test 2026-10-22). The car drops its
        // simulator first (sim mode 0); the caller's placement (Car::Reset in physics) builds a new one on the new body.
        if (*reinterpret_cast<int*>(car + 0x28) != 0)
            reinterpret_cast<void(__thiscall*)(void*, int)>(game::kSetSimMode)(car, 0);
        reinterpret_cast<void*(__thiscall*)(void*, void*)>(kRideAssign)(slot + 0x10, e + 0x10);
        *reinterpret_cast<int*>(slot + 0x908) = *reinterpret_cast<int*>(slot + 0x10);
        reinterpret_cast<void(__thiscall*)(void*, void*)>(kCarSetRide)(car, *reinterpret_cast<void**>(car + 0x10));
    } __except (EXCEPTION_EXECUTE_HANDLER) { Log("cartypes: re-riding car %p to type %d failed", car, type); return false; }
    if (old && old != e && *reinterpret_cast<int*>(old + 0x908) > 0) --*reinterpret_cast<int*>(old + 0x908);   // 0x41AC40
    ++*reinterpret_cast<int*>(e + 0x908);                                                                      // 0x420030
    ++*reinterpret_cast<int*>(e + 0x90C);
    *reinterpret_cast<int*>(e + 0x904) = *reinterpret_cast<int*>(game::kSimTicks);
    return true;
}
unsigned long* AddTrafficSlotsOriginal() { return &g_origAddTraffic; }

DWORD g_origAudioAddCar = 0;
BYTE* g_carAudio = nullptr;   // U2's car audio (0x4690E0's this): +0xAC player, +0xB0 AI racer engines, +0xB4 traffic
unsigned long* AudioAddCarOriginal() { return &g_origAudioAddCar; }

// Diagnostic for the cop engine work: U2's AI racer engine manager (car audio +0xB0) and its engine objects
// (0x476990 children: list +0x10 linked through +4, capacity +0x14, count +0x18; object +0x10 index, +0x7C engine
// id, +0x80 engine table record, +0xD0 engine class), logged once the world has its cars.
void LogEngineAudio() {
    static int done = 0;
    if (done >= 8 || !g_carAudio) return;
    static DWORD first = 0;
    DWORD now = GetTickCount();
    if (!first) first = now;
    if (now - first < 5000u + 15000u * done) return;
    ++done;
    Log("engines: audio messages in use %d", *reinterpret_cast<int*>(0x82B968));   // AUD_Csis_SlotPools live count
    if (done > 2) return;
    __try {
        BYTE* m = *reinterpret_cast<BYTE**>(g_carAudio + 0xB0);
        Log("engines: car audio 0x%08X vt 0x%08X; AI engines 0x%08X; traffic 0x%08X", DWORD(g_carAudio),
            *reinterpret_cast<DWORD*>(g_carAudio), DWORD(m), *reinterpret_cast<DWORD*>(g_carAudio + 0xB4));
        if (!m) return;
        const DWORD* mw = reinterpret_cast<const DWORD*>(m);
        Log("engines: manager vt 0x%08X +C 0x%X list 0x%08X cap %d count %d", mw[0], mw[3], mw[4], mw[5], mw[6]);
        int k = 0;
        for (BYTE* o = reinterpret_cast<BYTE*>(mw[4]); o && k < 12; o = *reinterpret_cast<BYTE**>(o + 4), ++k) {
            const DWORD* w = reinterpret_cast<const DWORD*>(o);
            BYTE* slot = reinterpret_cast<BYTE*>(w[0x74 / 4]);
            Log("engines:  obj 0x%08X vt 0x%08X idx %d type 0x%X +74 0x%08X (slot id 0x%X class %d) id %d class %d +78 %d +8C %d +94 %d",
                DWORD(o), w[0], w[4], w[6], DWORD(slot), slot ? slot[1] : 0, slot ? *reinterpret_cast<int*>(slot + 4) : -1,
                w[0x7C / 4], w[0xD0 / 4], w[0x78 / 4], w[0x8C / 4], w[0x94 / 4]);
            if (k == 0) {
                const DWORD* vt = reinterpret_cast<const DWORD*>(w[0]);
                Log("engines:  vtable %08X %08X %08X %08X %08X %08X %08X %08X %08X %08X %08X %08X %08X %08X", vt[0], vt[1], vt[2],
                    vt[3], vt[4], vt[5], vt[6], vt[7], vt[8], vt[9], vt[10], vt[11], vt[12], vt[13]);
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { Log("engines: exception while logging"); }
}

// B63 (live15: cops honk in pursuits): U2's traffic horn test 0x475B30 (from the traffic sound update 0x47E6E0: player
// close ahead of the car). A cop that borrowed a traffic car keeps that car's traffic sound object; cars of a cop type
// never answer yes.
DWORD g_origTrafficHorn = 0;
int __fastcall TrafficHornHook(BYTE* self) {
    __try {
        BYTE* car = *reinterpret_cast<BYTE**>(*reinterpret_cast<BYTE**>(self + 0x44) + 0x30);
        BYTE* ride = *reinterpret_cast<BYTE**>(car + 0x10);
        if (ride && IsCopType(*reinterpret_cast<int*>(ride))) return 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    return reinterpret_cast<int(__fastcall*)(BYTE*)>(g_origTrafficHorn)(self);
}
unsigned long* TrafficHornOriginal() { return &g_origTrafficHorn; }

int __fastcall AudioAddCarHook(void* self, void* edx, void* car) {
    g_carAudio = static_cast<BYTE*>(self);
    __try {
        BYTE* slot = *reinterpret_cast<BYTE**>(static_cast<BYTE*>(car) + 0x14);
        if (copengine::AddCar(self, car)) return 0;      // police: MW's cop engine in U2's AI racer engines
        if (slot && *reinterpret_cast<int*>(slot + 4) == 3 && slot[1] >= kFirstPoliceId) return 0;   // past the 16 sounds
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    return reinterpret_cast<int(__fastcall*)(void*, void*, void*)>(g_origAudioAddCar)(self, edx, car);
}

// U2 adds the event's traffic slots (0x4FE9F0), at most 16, ids 0x32 + i. Its traffic AI keeps per-car records of 16
// indexed by slot id - 0x32 (intersections, chunk 0x34123); with those enlarged to 24 (EnlargeIntersections) the
// police get slots of their own, ids 0x42.., added the way 0x4FE9F0 adds traffic (each slot starts with the traffic
// manager's generic ride, +0x10; 0x412BE0 picks the models later and pursuit.cpp AssignCopSlots gives these the cop
// model). Without the enlarged records, the police take the last of U2's 16 traffic slots instead.
// P7: MW creates every cop car it needs (0x41ECD0: the pool's car of that model, else a new PVehicle), so its cop
// manager's peak is its own caps: [Traffic] PoliceCars units (MW AICopManager +0x98: 8, ctor 0x43C8B0), the largest
// roadblock layout (0x8EB5E8 / 0x8EBC68 tables: 5 cars), a HEAVY_ROADBLOCK's SUVs (0x41F130: 4; RAM takes 2) and Cross
// (0x41F480: 1). U2 adaptation: U2 can't create cars, so that peak is the number of police slots (18), within the world's car array
// (64 once moved, PatchWorldCars; else 25) and the intersection records (24 police ids).
int MwRoadblockCars() {
    int most = 0;
    for (const auto& r : mw::kRoadblocks) most = std::max(most, r.cars);
    for (const auto& r : mw::kRoadblocksSpikes) most = std::max(most, r.cars);
    return most;
}
constexpr int kMwHeavySupportCars = 4;   // MW 0x41F130, strategy 4 HEAVY_ROADBLOCK
constexpr int kMwLeaderSupportCars = 1;  // NF10: MW 0x41F480, strategy 5 CROSS_FOLLOW (copcross)
void AddPoliceSlots(int want) {
    alignas(16) static BYTE slot[0x960];
    BYTE* ride = *reinterpret_cast<BYTE**>(0x4FEA71) + 0x10;   // the manager U2's own loop uses;   // 0x40BDE0
    for (int i = 0; i < want; ++i) {
        reinterpret_cast<void(__thiscall*)(void*, int, int, void*, const char*, int, int)>(kSlotBuild)(
            slot, kFirstPoliceId + i, 3, ride, reinterpret_cast<const char*>(0x783FE5), -1, 0);
        reinterpret_cast<void(__thiscall*)(void*, void*)>(kAddSlot)(reinterpret_cast<void*>(kRaceParams), slot);
        reinterpret_cast<void(__thiscall*)(void*)>(0x4022C0)(slot + 0x394);   // the slot's ride info destructor
    }
}

void __cdecl AddTrafficSlotsHook() {
    reinterpret_cast<void(__cdecl*)()>(g_origAddTraffic)();
    g_policeSlots = 0;
    if (g_typesFailed) return;   // B122: no cop cars, no police slots
    __try {
        int count = *reinterpret_cast<int*>(kRaceParams + 0x74), lastId = -1, traffic = 0;
        BYTE* slots = *reinterpret_cast<BYTE**>(kRaceParams + 0x70);
        for (int i = 0; i < count; ++i) {
            BYTE* slot = slots + i * kSlotSize;
            if (*reinterpret_cast<int*>(slot + 4) != 3) continue;
            ++traffic;
            if (slot[1] > lastId) lastId = slot[1];
        }
        if (g_isectOk && traffic > 0) {
            int want = g_cfg.policeCars + MwRoadblockCars() + kMwHeavySupportCars + kMwLeaderSupportCars;
            if (want > kIsectCars - 16) want = kIsectCars - 16;
            if (want > g_worldCap - count) want = g_worldCap - count;
            if (want < 0) want = 0;
            AddPoliceSlots(want);
            g_policeSlots = *reinterpret_cast<int*>(kRaceParams + 0x74) - count;
            g_firstPoliceId = kFirstPoliceId;
            if (g_policeSlots > 0)
                Log("carpool: %d police cars added on top of %d traffic cars (slots 0x%X-0x%X, %d cars in all; MW: %d units + %d "
                    "roadblock + %d support, world cap %d)", g_policeSlots, traffic, g_firstPoliceId, g_firstPoliceId + g_policeSlots - 1,
                    count + g_policeSlots, g_cfg.policeCars, MwRoadblockCars(), kMwHeavySupportCars + kMwLeaderSupportCars, g_worldCap);
            return;
        }
        int want = traffic > 1 ? g_cfg.policeCars : 0;
        if (want > traffic - 1) want = traffic - 1;   // at least one civilian
        g_policeSlots = want;
        g_firstPoliceId = lastId - want + 1;
        if (want > 0) Log("carpool: %d of the %d traffic cars are police cars (slots 0x%X-0x%X)", want, traffic, g_firstPoliceId, lastId);
    } __except (EXCEPTION_EXECUTE_HANDLER) { Log("carpool: exception setting up police slots"); }
}


bool PatchNisMemory() {
    bool ok = true;
    for (int pass = 0; pass < 2 && ok; ++pass) {
        g_dryRun = pass == 0;
        ok &= PatchDword(0x435C58, 1600000, 3000000);
        const BYTE old1[] = {0xB9, 0x00, 0xEB, 0x88, 0x00, 0xE8, 0xCC, 0x39, 0x1B, 0x00};
        BYTE jmp1[10] = {0xE9, 0, 0, 0, 0, 0x90, 0x90, 0x90, 0x90, 0x90};
        *reinterpret_cast<DWORD*>(jmp1 + 1) = DWORD(&NisAllocStub) - (0x435C7A + 5);
        ok &= PatchBytes(0x435C7A, old1, jmp1, sizeof(jmp1));
        const BYTE old2[] = {0x8A, 0x46, 0x10, 0x83, 0xC4, 0x04};
        BYTE jmp2[6] = {0xE9, 0, 0, 0, 0, 0x90};
        *reinterpret_cast<DWORD*>(jmp2 + 1) = DWORD(&NisFreeStub) - (0x437695 + 5);
        ok &= PatchBytes(0x437695, old2, jmp2, sizeof(jmp2));
    }
    g_dryRun = false;
    if (!ok) Log("nis: scene loader code differs from U2 v1.2; big scenes use the track streamer's memory");
    return ok;
}

// Release soak 2026-11-25 (RideInfo pool 12 -> 32 in 60 min, never down): U2's CarLoader (0x8A3288) keeps one entry per
// loaded ride in its +0x58 list (entry = a CarLoadedRideInfoSlotPool slot): +8 load handles (0x63BC70 +1, 0x63AE00 -1),
// +0xC a second count, +0x910 car type record (name first), +0x123C handle. 0x63AE00 frees an entry (0x63A000) only when both
// counts are 0; a full pool makes the next load purge (0x63A1B0) in a loop. Logged with the pools: handle, the two
// counts, type, and whether a traffic-manager record still points at it (rec) or not (orphan).
void LogLoaderRides() {
    char line[1400];
    int n = 0, count = 0, orphans = 0;
    __try {
        BYTE* head = reinterpret_cast<BYTE*>(kCarLoader) + 0x58;
        int guard = 0;
        for (BYTE* e = *reinterpret_cast<BYTE**>(head); e && e != head && guard < 128; e = *reinterpret_cast<BYTE**>(e), ++guard) {
            ++count;
            const DWORD handle = *reinterpret_cast<DWORD*>(e + 0x123C);
            const char* type = *reinterpret_cast<const char* const*>(e + 0x910);   // car type record (name first), 0x637840
            bool rec = false;
            if (g_manager) {
                BYTE* rh = g_manager + 0x900;
                int g2 = 0;
                for (BYTE* r = *reinterpret_cast<BYTE**>(rh); r && r != rh && g2 < kNewRecords; r = *reinterpret_cast<BYTE**>(r), ++g2)
                    if (*reinterpret_cast<DWORD*>(r + 0x8F8) == handle) rec = true;
            }
            if (!rec) ++orphans;
            if (n < 1300)
                n += wsprintfA(line + n, " %.15s:%d/%d%s", type ? type : "?",
                               *reinterpret_cast<int*>(e + 8), *reinterpret_cast<int*>(e + 0xC), rec ? "" : "*");
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) { Log("loader rides: unreadable"); return; }
    line[n] = 0;
    Log("loader rides: %d (%d orphan*, loads/second count):%s", count, orphans, line);
}

}  // namespace carpool
