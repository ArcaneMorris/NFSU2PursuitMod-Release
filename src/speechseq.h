// MW speech data selector port. Native addresses and adaptations: speechseq.cpp.
// Platform-independent so the original IDX/EVT fixtures can be tested without launching U2.
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace speechseq {
// 0x834630 seed, 0x83458F generator, 0x8346FF ranged/history sampler.
// U2 adaptation: own the state instead of sharing MW middleware globals.
class Random {
public:
    explicit Random(uint32_t seed=0) { Seed(seed); }
    void Seed(uint32_t seed);
    uint32_t Next();
    unsigned Pick(unsigned count, int tag=-1);
private:
    uint32_t words_[6]{};
    struct History { uint16_t sample, tag; } history_[32]{};
    int cursor_=0;
};
struct Clip {
    int bankIndex;       // IDX record index, NOT the native bank id
    int sample;
    int nativeBank;
    int speaker;
};
struct Group {
    int bank, parameter, type;
    struct Selector { uint32_t mask; int parameter, variable, operation; };
    std::vector<Selector> selectors;
};
struct Branch { int weight, chance, mode, variables; std::vector<Group> groups; };
struct Event {
    std::string name;
    int id, timeout, priority, chance, flags, repeatLimit, conditions;
    std::vector<Branch> branches;
};
struct Bank {
    int index, id, speaker, dimensions, repeatWindow, subvariants, subvariantLimit;
    bool exhaustible;
    std::vector<std::vector<uint8_t>> attributes;
    std::vector<uint32_t> masks;
    std::vector<int> recent;
};
class Database {
public:
    bool Load(const std::vector<uint8_t>& idx, const std::vector<uint8_t>& evt, std::string& error);
    const Event* Find(const char* name) const;
    const std::vector<Bank>& Banks() const { return banks_; }
    const std::vector<Event>& Events() const { return events_; }
    // params[0] is the native event id; params[1..] are the original request words.
    // Unsupported callback conditions reject explicitly. No guessed callback values or fallback clips.
    // skipParams (U2 adaptation, B26): bit n set = groups whose sample selectors read params[n] are left out of the
    // sentence (the Disp911Report place name, which needs a MW location U2 doesn't have).
    bool Resolve(const char* name, const std::vector<uint32_t>& params, Random& rng,
                 std::vector<Clip>& clips, std::string& error, uint32_t skipParams=0);
    void ResetHistory();
private:
    std::vector<Bank> banks_;
    std::vector<Event> events_;
};
} // namespace speechseq
