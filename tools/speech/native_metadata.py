"""Export inherited MW speech scheduling attributes and match their IDs to EVT.

Read-only prerequisite for the trigger/queue port; no tuning or inferred defaults.
Usage: native_metadata.py <MW directory> <output.json>
"""
import hashlib
import json
from pathlib import Path
import struct
import sys

sys.path.insert(0,str(Path(__file__).resolve().parents[1]))
from dump_vault import Vault


def main():
    root,output=map(Path,sys.argv[1:])
    attribute_path=root/'GLOBAL'/'attributes.bin'
    evt=(root/'SOUND'/'SPEECH'/'copspeech.evt').read_bytes()
    vault=Vault(str(attribute_path))
    speech=0xc593dd47
    u16=lambda p:struct.unpack_from('<H',evt,p)[0]
    u32=lambda p:struct.unpack_from('<I',evt,p)[0]
    count=u16(16);bindings=u32(4);strings=bindings+count*32
    names={}
    for i in range(count):
        offset=strings+u32(bindings+32*i)
        name=evt[offset:evt.index(0,offset)].decode('ascii')
        names[name.lower()]=u16(u16(24+2*i)*4)
    records=[]
    for (cls,_),collection in sorted(vault.collections.items()):
        if cls!=speech:continue
        values=vault.values(collection)
        # Vault exposes these native little-endian Int16/UInt32 fields as raw hex.
        values['priority']=struct.unpack('<h',bytes.fromhex(values['priority']))[0]
        values['SpeechID']=struct.unpack('<I',bytes.fromhex(values['SpeechID']))[0]
        name=collection['name'];event_id=names.get(name)
        # Some original attributes intentionally or accidentally differ from the EVT name binding.
        # Preserve both as evidence; do not silently replace either id.
        records.append(dict(name=name,key='0x%08x'%collection['key'],evt_id=event_id,
                            id_matches=event_id==values['SpeechID'] if event_id is not None else None,
                            values=values))
    report=dict(attributes_sha256=hashlib.sha256(attribute_path.read_bytes()).hexdigest(),
                evt_sha256=hashlib.sha256(evt).hexdigest(),class_hash='0xc593dd47',
                source='MW inherited speech attributes; native eligibility0x70C600 / queue0x713B20',
                fields=vault.classes[speech]['fields'],collections=records)
    tune=0xbc683501
    report['speechtune']=dict(class_hash='0xbc683501',fields=vault.classes[tune]['fields'],
        collections=[dict(name=c['name'],values=vault.values(c))
                     for (cls,_),c in vault.collections.items() if cls==tune])
    with output.open('w',encoding='utf-8',newline='\n') as stream:
        stream.write(json.dumps(report,indent=2)+'\n')
    print('%d inherited speech collections; %d EVT name matches; ID discrepancies: %s'%(
        len(records),sum(r['evt_id'] is not None for r in records),
        [r['name'] for r in records if r['id_matches'] is False]))


if __name__=='__main__':main()
