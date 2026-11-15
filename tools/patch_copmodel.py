"""One-off source patch: cop-model detection (run from src/)."""


def edit(p, pairs):
    s = open(p).read()
    for a, b in pairs:
        assert a in s, (p, a[:70])
        s = s.replace(a, b, 1)
    open(p, 'w').write(s)


edit('game.h', [('constexpr DWORD kGoalSlotPool    = 0x81CB70;  // SlotPool* used for AIGoal objects',
                 'constexpr DWORD kGoalSlotPool    = 0x81CB70;  // SlotPool* used for AIGoal objects\n'
                 'constexpr DWORD kCarTypeTable    = 0x8A1CCC;  // CarTypeInfo* (GlobalB chunk 0x34600), 0x890 bytes each, name first\n'
                 'constexpr int   kCarTypeStride   = 0x890;')])

edit('config.h', [('    bool recruitRacers = true;       // free-roam racers (car class 2) can be pressed into service',
                   '    bool recruitRacers = false;      // free-roam racers (car class 2) can be pressed into service\n'
                   '    char copModel[32] = "4DR_SEDAN02";  // U2 traffic slot that carries the ported MW cop model\n'
                   '    bool copModelOnly = true;        // only cars of that model act as police (MW: police are police cars)')])

edit('config.cpp', [
    ('    c.recruitRacers = B("Pursuit", "UseRacersAsCops", c.recruitRacers);',
     '    c.recruitRacers = B("Pursuit", "UseRacersAsCops", c.recruitRacers);\n'
     '    if (Str("Pursuit", "CopModel", c.copModel, buf, sizeof(buf))) {\n'
     '        char* e = buf + strlen(buf);\n'
     '        while (e > buf && (e[-1] == \' \' || e[-1] == \'\\t\')) *--e = 0;\n'
     '        if (buf[0]) strcpy_s(c.copModel, buf);\n'
     '    }\n'
     '    c.copModelOnly = B("Pursuit", "CopModelOnly", c.copModelOnly);'),
    ('    "UseRacersAsCops = 1\\n"',
     '    "UseRacersAsCops = 0\\n"\n'
     '    "CopModel = 4DR_SEDAN02       ; traffic model replaced by the Most Wanted cop car (tools/convert_cop.py)\\n"\n'
     '    "CopModelOnly = 1             ; 1 = only that model acts as police, 0 = any traffic car can be drafted\\n"'),
])

CALIB = r'''
// ---- car model lookup --------------------------------------------------------------------------
// U2 keeps each car's CarTypeInfo index somewhere in its car object; rather than hard-code a guess,
// find the field at runtime: the one that, for every traffic car, indexes a CarTypeInfo whose name
// is a U2 traffic model.
int g_typeOffset = -1;      // byte offset of the type index inside the car (or inside *[car+ptrOffset])
int g_typePtrOffset = -1;   // >= 0: index lives at [*(car + g_typePtrOffset) + g_typeOffset]
double g_nextCalibration = 0;

const char* kTrafficModels[] = {"4DR_SEDAN", "4DR_SEDAN02", "TAXI", "TAXI02", "SUV", "PICKUP", "MINIVAN", "COUPE",
                                "HATCHBACK", "HATCHBACK02", "BUS", "AMBULANCE", "FIRETRUCK", "PANELVAN", "PARCELVAN"};

const char* TypeName(int idx) {
    __try {
        const char* base = Read<const char*>(kCarTypeTable);
        if (!base || idx < 0 || idx > 256) return nullptr;
        const char* n = base + idx * kCarTypeStride;
        for (int i = 0; i < 24; ++i) {
            if (!n[i]) return i ? n : nullptr;
            if (n[i] < 32 || n[i] > 126) return nullptr;
        }
        return nullptr;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}

bool IsTrafficModel(const char* n) {
    if (!n) return false;
    for (const char* t : kTrafficModels) if (!strcmp(n, t)) return true;
    return false;
}

int ReadTypeIndex(void* car, int ptrOff, int off) {
    __try {
        const BYTE* base = reinterpret_cast<const BYTE*>(car);
        if (ptrOff >= 0) base = *reinterpret_cast<const BYTE* const*>(base + ptrOff);
        if (!base) return -1;
        return *reinterpret_cast<const int*>(base + off);
    } __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
}

void CalibrateTypeOffset(const std::vector<void*>& traffic) {
    int best = -1, bestPtr = -1, bestScore = 0;
    auto score = [&](int ptrOff, int off) {
        int s = 0;
        for (void* car : traffic) if (IsTrafficModel(TypeName(ReadTypeIndex(car, ptrOff, off)))) s++;
        return s;
    };
    for (int off = 0; off < 0x1000; off += 4) {
        int s = score(-1, off);
        if (s > bestScore) { bestScore = s; best = off; bestPtr = -1; }
    }
    if (bestScore < int(traffic.size())) {
        for (int p = 0; p < 0x100; p += 4)
            for (int off = 0; off < 0x40; off += 4) {
                int s = score(p, off);
                if (s > bestScore) { bestScore = s; best = off; bestPtr = p; }
            }
    }
    if (bestScore == int(traffic.size())) {
        g_typeOffset = best;
        g_typePtrOffset = bestPtr;
        if (bestPtr >= 0) Log("car model field found: [car+0x%X]+0x%X (all %d traffic cars matched)", bestPtr, best, bestScore);
        else Log("car model field found: car+0x%X (all %d traffic cars matched)", best, bestScore);
    } else {
        Log("car model field not found yet (best %d/%d); drafting any traffic car meanwhile", bestScore, int(traffic.size()));
    }
}
'''

edit('pursuit.cpp', [
    ('''    int cls = 0, driverType = 0, goal = 0;
    bool inWorld = false, usable = false, patrol = false, cop = false;
};''', '''    int cls = 0, driverType = 0, goal = 0;
    bool inWorld = false, usable = false, patrol = false, cop = false;
    bool copModel = false;
    char model[24] = "";
};'''),
    ('struct RawCar { bool inWorld; int cls, driverType, goal; void* ai; Vec3 pos; };',
     'struct RawCar { bool inWorld; int cls, driverType, goal; void* ai; Vec3 pos; };\n' + CALIB),
    ('''        bool aiKind = ci.driverType == 2 || ci.driverType == 3 || ci.driverType == 4;
        ci.usable = ci.inWorld && ai && aiKind && (ci.cls == 3 || (ci.cls == 2 && g_cfg.recruitRacers));''',
     '''        if (g_typeOffset >= 0) {
            const char* n = TypeName(ReadTypeIndex(car, g_typePtrOffset, g_typeOffset));
            if (n) strncpy_s(ci.model, n, _TRUNCATE);
            ci.copModel = n && !_stricmp(n, g_cfg.copModel);
        }
        bool aiKind = ci.driverType == 2 || ci.driverType == 3 || ci.driverType == 4;
        bool modelOk = !g_cfg.copModelOnly || g_typeOffset < 0 || ci.copModel;
        ci.usable = ci.inWorld && ai && aiKind && modelOk && (ci.cls == 3 || (ci.cls == 2 && g_cfg.recruitRacers));'''),
    ('''        size_t k;
        ci.cop = FindCopIndex(car, &k);
        ci.patrol = !ci.cop && IsPatrol(car);
    }
}''', '''        size_t k;
        ci.cop = FindCopIndex(car, &k);
        ci.patrol = !ci.cop && IsPatrol(car);
    }
    if (g_typeOffset < 0 && g_now >= g_nextCalibration) {
        g_nextCalibration = g_now + 3.0;
        std::vector<void*> traffic;
        for (auto& c : g_cars) if (c.car && c.inWorld && c.cls == 3) traffic.push_back(c.car);
        if (traffic.size() >= 4) CalibrateTypeOffset(traffic);
    }
}'''),
    ('void UpdatePatrols() {', '''void UpdatePatrols() {
    if (g_cfg.copModelOnly && g_typeOffset >= 0) {
        // The ported MW cop cars cruising in traffic *are* the patrol units.
        g_patrols.clear();
        for (auto& c : g_cars) if (c.usable && c.copModel && !c.cop && c.dist < kPatrolRadius * 1.3f) g_patrols.push_back(c.car);
        for (auto& c : g_cars) c.patrol = !c.cop && IsPatrol(c.car);
        return;
    }'''),
    ('''        Log("  [%2d] %p class %d driver %d goal %d world %d usable %d patrol %d cop %d dist %.0f", i, c.car, c.cls,''',
     '''        Log("  [%2d] %p %-12s class %d driver %d goal %d world %d usable %d patrol %d cop %d dist %.0f", i, c.car, c.model, c.cls,'''),
    ('''"%2d  %p %3d %3d %4d %6.0f %4.0f  %s%s%s%s %s", i, c.car, c.cls, c.driverType''',
     '''"%2d  %-11s %3d %3d %4d %6.0f %4.0f  %s%s%s%s %s", i, c.model, c.cls, c.driverType'''),
    ('"IDX CAR      CLS DRV GOAL  DIST  KMH  FLAGS"', '"IDX MODEL       CLS DRV GOAL  DIST  KMH  FLAGS"'),
])
print('patched')
