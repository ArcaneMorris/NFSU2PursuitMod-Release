#include "speechseq.h"
#include <algorithm>
#include <stdexcept>

namespace speechseq {
namespace {
struct Reader {
    const std::vector<uint8_t>& d;
    void Need(size_t p, size_t n) const {
        if (p > d.size() || n > d.size() - p) throw std::runtime_error("TRUNCATED SPEECH DATA");
    }
    unsigned U8(size_t p) const { Need(p, 1); return d[p]; }
    unsigned U16(size_t p) const { Need(p, 2); return d[p] | unsigned(d[p+1]) << 8; }
    uint32_t U32(size_t p) const { return U16(p) | uint32_t(U16(p+2)) << 16; }
    std::string Text(size_t p) const {
        Need(p, 1); size_t end = p;
        while (end < d.size() && d[end]) ++end;
        if (end == d.size()) throw std::runtime_error("UNTERMINATED SEQUENCE NAME");
        return std::string(d.begin()+p, d.begin()+end);
    }
};
size_t Align4(size_t n) { return (n+3) & ~size_t(3); }
struct Pick { size_t bank; int row; };
}

void Random::Seed(uint32_t seed) {
    words_[0]=seed+0xf22d0e56u; words_[1]=words_[0]-0x69fbe76du;
    words_[2]=words_[1]+0x3df3b646u; words_[3]=words_[2]+0x40dde76du;
    words_[4]=words_[3]-0x68cd851fu; words_[5]=words_[4]+0xd1a9fbe7u;
    for (auto& h:history_) h={0,0};
    cursor_=0;
}
uint32_t Random::Next() {
    uint32_t value=words_[4]+words_[5];
    uint32_t carry=(value<words_[4] || value<words_[5])?1u:0u;
    words_[4]=value;
    value+=carry+words_[3]; carry=value<words_[3]; words_[3]=value;
    value+=carry+words_[2]; carry=value<words_[2]; words_[2]=value;
    value+=carry+words_[1]; carry=value<words_[1]; words_[1]=value;
    words_[0]+=value+carry;
    if (!++words_[5] && !++words_[4] && !++words_[3] && !++words_[2] && !++words_[1]) ++words_[0];
    return words_[0];
}
unsigned Random::Pick(unsigned count, int tag) {
    if (!count) return 0;
    auto draw=[&]() { return ((Next()>>16)*count)>>16; };
    unsigned current=draw(), best=current;
    if (tag==-1) return current&0xffff;
    const int limit=std::min(int(count/2),10);
    int bestAge=-1;
    for (int attempt=0;attempt<32;++attempt) {
        int age=-1, seen=0, index=cursor_;
        for (int scan=0;scan<33;++scan) {
            if (seen>=limit || scan==32) break;
            const auto& h=history_[index];
            if (h.tag==uint16_t(tag)) {
                if (h.sample==current) { age=seen; break; }
                ++seen;
            }
            index=(index+31)%32;
        }
        if (age==-1 || age>bestAge) { bestAge=age; best=current; }
        if (age==-1 || attempt==31) break;
        current=draw();
    }
    cursor_=(cursor_+1)%32; history_[cursor_]={uint16_t(best),uint16_t(tag)};
    // Original 0x83483D returns the last draw, although history stores the best draw.
    return current&0xffff;
}

bool Database::Load(const std::vector<uint8_t>& idx, const std::vector<uint8_t>& evt, std::string& error) {
    banks_.clear(); events_.clear(); error.clear();
    try {
        Reader x{idx}, e{evt};
        if (x.U32(0) != 1 || e.U8(0) != 3 || e.U8(1) != 0x12)
            throw std::runtime_error("UNSUPPORTED IDX/EVT VERSION");
        const unsigned nb = x.U32(4), ne = e.U16(0x10);
        if (!nb || nb > 4096 || !ne || ne > 4096) throw std::runtime_error("INVALID SPEECH COUNTS");
        x.Need(0x58, size_t(nb)*16); e.Need(0x18, size_t(ne)*2);
        for (unsigned i=0; i<nb; ++i) {
            const size_t record=0x58+i*16, h=x.U32(record+8), bytes=x.U32(record+4);
            if (x.U32(record)!=(0x01000000u|i)) throw std::runtime_error("UNSUPPORTED IDX MODULE/ORDER");
            x.Need(h, bytes);
            if (bytes < 12) throw std::runtime_error("SHORT BANK HEADER");
            // 0x832616/0x8349D8: sample rows, followed by the aggregate selector masks.
            Bank b{}; b.index=i; b.id=x.U16(h); b.speaker=x.U16(h+2);
            b.dimensions=x.U8(h+4)&0x7f; b.exhaustible=(x.U8(h+4)&0x80)!=0;
            const unsigned rows=x.U8(h+5), stride=b.dimensions+2;
            b.repeatWindow=x.U8(h+6); b.subvariants=x.U8(h+7); b.subvariantLimit=x.U16(h+10);
            size_t masks=Align4(12+size_t(stride)*rows);
            if (masks+size_t(b.dimensions)*4 > bytes) throw std::runtime_error("BANK SELECTORS OUTSIDE HEADER");
            for (unsigned j=0; j<rows; ++j) {
                std::vector<uint8_t> attrs;
                for (int k=0; k<b.dimensions; ++k) {
                    const unsigned value=x.U8(h+14+j*stride+k);
                    if (value > 31) throw std::runtime_error("INVALID BANK SELECTOR VALUE");
                    attrs.push_back(uint8_t(value));
                }
                b.attributes.push_back(attrs);
            }
            for (int k=0; k<b.dimensions; ++k) b.masks.push_back(x.U32(h+masks+k*4));
            banks_.push_back(b);
        }
        // 0x83493F: trailing 32B symbol bindings correspond to the event-offset table.
        const size_t bindings=e.U32(4), strings=bindings+size_t(ne)*32;
        e.Need(bindings,size_t(ne)*32);
        for (unsigned i=0; i<ne; ++i) {
            const size_t h=size_t(e.U16(0x18+2*i))*4;
            e.Need(h,12);
            Event v{}; v.name=e.Text(strings+e.U32(bindings+i*32));
            v.id=e.U16(h); v.timeout=e.U16(h+2); v.priority=e.U16(h+4);
            const unsigned branches=e.U8(h+6);
            v.conditions=e.U8(h+7); v.repeatLimit=e.U8(h+8)&15;
            v.chance=e.U8(h+9); v.flags=e.U8(h+10);
            e.Need(h+12, branches*2);
            for (unsigned j=0; j<branches; ++j) {
                const size_t p=h+size_t(e.U16(h+12+j*2))*4;
                e.Need(p,8);
                Branch branch{};
                // Low five bits weight; high bits select MW's weight scale (0x8335D2).
                // Cross-scale weights require native scale data; reject rather than approximate.
                branch.weight=int(e.U8(p)); branch.chance=e.U8(p+1);
                branch.mode=e.U8(p+2)&3; branch.variables=e.U8(p+3);
                const unsigned groups=e.U8(p+2)>>2;
                if (groups > 12) throw std::runtime_error("TOO MANY SEQUENCE GROUPS");
                e.Need(p+8, groups);
                for (unsigned k=0; k<groups; ++k) {
                    const size_t g=p+size_t(e.U8(p+8+k))*4;
                    e.Need(g,8);
                    Group group{}; group.bank=e.U16(g); group.parameter=e.U8(g+2); group.type=e.U8(g+3);
                    const unsigned selectors=e.U8(g+4);
                    if (selectors > 31) throw std::runtime_error("TOO MANY GROUP SELECTORS");
                    e.Need(g+8,selectors*8);
                    for (unsigned q=0; q<selectors; ++q) {
                        const size_t s=g+8+q*8;
                        group.selectors.push_back({e.U32(s),int(e.U8(s+4)),int(e.U8(s+6)),int(e.U8(s+5))});
                    }
                    branch.groups.push_back(group);
                }
                v.branches.push_back(branch);
            }
            events_.push_back(v);
        }
        return true;
    } catch (const std::exception& ex) {
        banks_.clear(); events_.clear(); error=ex.what(); return false;
    }
}
const Event* Database::Find(const char* name) const {
    if (!name) return nullptr;
    for (const auto& e:events_) if (e.name==name) return &e;
    return nullptr;
}
void Database::ResetHistory() { for (auto& b:banks_) b.recent.clear(); }

bool Database::Resolve(const char* name, const std::vector<uint32_t>& params, Random& rng,
                       std::vector<Clip>& clips, std::string& error, uint32_t skipParams) {
    clips.clear(); error.clear();
    const Event* event=Find(name);
    auto fail=[&](const char* why) { error=why; return false; };
    if (!event) return fail("UNKNOWN NATIVE SEQUENCE");
    if (params.empty() || params[0]!=uint32_t(event->id)) return fail("NATIVE EVENT ID MISMATCH");
    if (event->conditions || event->flags || event->repeatLimit)
        return fail("NATIVE EVENT CALLBACK/FLAGS/REPEAT GATE REQUIRES ADAPTER");
    if (rng.Pick(100) > unsigned(event->chance)) return fail("NATIVE EVENT CHANCE REJECTED");
    if (event->branches.empty()) return fail("NO NATIVE BRANCH");
    std::vector<size_t> order; unsigned total=0, scale=unsigned(event->branches[0].weight)>>5;
    for (size_t i=0;i<event->branches.size();++i) {
        if ((unsigned(event->branches[i].weight)>>5)!=scale) return fail("NATIVE CROSS-SCALE WEIGHTS REQUIRE DATA");
        order.push_back(i); total+=unsigned(event->branches[i].weight)&31;
    }
    // 0x8335F7: weighted order without replacement, then zero-weight branches in file order.
    std::vector<size_t> weighted;
    while (total) {
        unsigned pick=rng.Pick(total);
        for (auto it=order.begin();it!=order.end();++it) {
            const unsigned w=unsigned(event->branches[*it].weight)&31;
            if (pick < w) { total-=w; weighted.push_back(*it); order.erase(it); break; }
            pick-=w;
        }
    }
    weighted.insert(weighted.end(),order.begin(),order.end());
    for (size_t branchIndex:weighted) {
        const Branch& branch=event->branches[branchIndex];
        if (branch.mode || branch.variables) { error="NATIVE BRANCH STATE/VARIABLE ADAPTER REQUIRED"; continue; }
        if (rng.Pick(100)>=unsigned(branch.chance)) { error="NATIVE BRANCH CHANCE REJECTED"; continue; }
        std::vector<Pick> picks;
        bool valid=true;
        for (const auto& group:branch.groups) {
            bool skip=false;
            for (const auto& s:group.selectors) if (s.parameter<32 && (skipParams>>s.parameter&1)) skip=true;
            if (skip) continue;
            size_t bank=banks_.size();
            if (group.type>2 || (group.type && size_t(group.parameter)>=params.size())) {
                error="NATIVE BANK PARAMETER UNAVAILABLE"; valid=false; break;
            }
            for (size_t j=0;j<banks_.size();++j) if (banks_[j].id==group.bank &&
                (group.type!=1 || banks_[j].speaker==int(params[group.parameter]))) { bank=j; break; }
            if (bank==banks_.size()) { error="NATIVE BANK/SPEAKER UNAVAILABLE"; valid=false; break; }
            const Bank& b=banks_[bank];
            if (b.exhaustible || b.subvariants || group.type==2) { error="NATIVE EXHAUSTION/SUBVARIANT ADAPTER REQUIRED";valid=false;break; }
            if (size_t(b.dimensions)!=group.selectors.size()) { error="NATIVE SELECTOR DIMENSION MISMATCH";valid=false;break; }
            for (const auto& selector:group.selectors) {
                if (selector.parameter>=254 || selector.operation!=255 || selector.variable!=255)
                    return fail("NATIVE STATE/CACHED SELECTOR ADAPTER REQUIRED");
                if (selector.parameter && size_t(selector.parameter)>=params.size())
                    return fail("NATIVE SAMPLE PARAMETER UNAVAILABLE");
            }
            std::vector<int> fresh; int oldest=-1,age=-1;
            for (size_t row=0;row<b.attributes.size();++row) {
                bool eligible=true;
                for (int k=0;k<b.dimensions;++k) {
                    const auto& s=group.selectors[k];
                    const uint32_t bit=uint32_t(1)<<b.attributes[row][k];
                    if (!(s.mask&bit)) {eligible=false;break;}
                    if (s.parameter && !(params[s.parameter]&bit)) {
                        eligible=false;break;
                    }
                }
                if (!eligible) continue;
                auto last=std::find(b.recent.rbegin(),b.recent.rend(),int(row));
                if (last==b.recent.rend()) fresh.push_back(int(row));
                else if (int(last-b.recent.rbegin())>age) { age=int(last-b.recent.rbegin());oldest=int(row); }
            }
            // 0x833382 / 0x8329BE: prefer unremembered samples; fallback to least recently used.
            int row=fresh.empty()?oldest:fresh[rng.Pick(unsigned(fresh.size()),b.index)];
            if (row<0) {error="NO NATIVE SAMPLE MATCHES REQUEST MASKS";valid=false;break;}
            picks.push_back({bank,row});
        }
        if (!valid) continue;
        // Commit history only when every required group resolved; never return a broken sentence.
        for (const auto& pick:picks) {
            Bank& b=banks_[pick.bank];
            clips.push_back({b.index,pick.row,b.id,b.speaker});
            if (b.repeatWindow) {
                b.recent.push_back(pick.row);
                if (b.recent.size()>size_t(b.repeatWindow)) b.recent.erase(b.recent.begin());
            }
        }
        error.clear(); return true;
    }
    if (error.empty()) error="NO ELIGIBLE NATIVE BRANCH";
    return false;
}
} // namespace speechseq
