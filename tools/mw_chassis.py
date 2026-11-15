"""Prints MW's pvehicle physics references and the chassis / tires / brakes collections MW resolves for cars
(own name, else the pvehicle's reference, else 'cops', else 'default'), from attributes.bin. Research aid for the
own-chassis cop port (HANDOVER §3b 1).
usage: python mw_chassis.py <car> [<car> ...]"""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import dump_vault as dv  # noqa: E402

MW = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'Need For Speed Most Wanted Black Edition',
                  'GLOBAL', 'attributes.bin')


def main():
    v = dv.Vault(MW)
    cols = {(v.name(ck), c['name']): c for (ck, kk), c in v.collections.items()}
    for car in sys.argv[1:]:
        pv = cols.get(('pvehicle', car))
        pvv = v.values(pv) if pv else {}
        print('== pvehicle %s: %s' % (car, {k: pvv[k] for k in pvv if k in (
            'chassis', 'tires', 'engine', 'transmission', 'brakes', 'induction', 'MASS', 'TENSOR_SCALE')}))
        for cls in ('chassis', 'tires', 'brakes'):
            ref = pvv.get(cls)
            name = (ref[0] if isinstance(ref, list) and ref else str(ref or '')).split('/')[-1]
            for nm in (car, name, 'cops', 'default'):
                c = cols.get((cls, nm)) if nm else None
                if c:
                    print('  %s/%s: %s' % (cls, nm, v.values(c)))
                    break


if __name__ == '__main__':
    main()
