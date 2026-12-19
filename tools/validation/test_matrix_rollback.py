from pathlib import Path
import tempfile,struct,zlib
from verify_rollback import active,archive,inspect
def record(seq,state=2):
    head=struct.pack('<I',seq)
    return head+bytes(20)+struct.pack('<II',state,zlib.crc32(head,0xffffffff))+bytes(4064)
def rejects(fn,*args):
    try:
        fn(*args)
    except ValueError:
        return
    raise AssertionError('expected rejection')
blank=b'\xff'*4096
assert active(record(1)+blank)==0x20000
assert active(record(1)+record(2))==0x320000
assert active(record(3)+record(2))==0x20000
rejects(active,blank*2)
rejects(active,record(0)+blank)
rejects(active,record(2)+record(2))
rejects(active,record(1,1)+blank)
rejects(active,b'x'+record(1)[1:]+blank)
import sys
root=Path(sys.argv[1])
app=archive(root)
with tempfile.TemporaryDirectory() as d:
    folder=Path(d)
    (folder/'boot.bin').write_bytes((root/'bootloader/bootloader.bin').read_bytes())
    (folder/'table.bin').write_bytes((root/'partition_table/partition-table.bin').read_bytes())
    (folder/'ota.bin').write_bytes(record(1)+blank)
    for name in ('slot1','slot2'):
        (folder/(name+'.bin')).write_bytes(app.ljust(0x300000,b'\xff'))
    inspect(folder,0x20000,app)
    rejects(inspect,folder,0x320000,app)
    (folder/'slot2.bin').write_bytes(app)
    rejects(inspect,folder,0x20000,app)
print('Synthetic rollback tests passed')
