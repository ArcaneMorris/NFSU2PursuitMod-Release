"""List MW solids whose name matches a regex and pickle them (usage: <BUN> <regex> <out.pkl>)."""
import sys, re, pickle
import os; sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import nfsgeom
sol = nfsgeom.read_mw(sys.argv[1])
print(len(sol), 'solids')
pat = re.compile(sys.argv[2], re.I)
hits = [s for s in sol if pat.search(s.name)]
for s in hits:
    nv = sum(m.nverts for m in s.materials); nt = sum(m.ntris for m in s.materials)
    print(s.name, 'mats', len(s.materials), 'verts', nv, 'tris', nt, 'streams', [len(x) for x in s.streams], 'idx', len(s.indices))
pickle.dump(hits, open(sys.argv[3], 'wb'))
