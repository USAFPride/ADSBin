"""Offline maintenance evidence checks only. No port access or flash operations."""
import hashlib
from pathlib import Path
import struct
import sys
import zlib

APP='1e8eba7556d71382f91a71343fbebeead4ad1771a5746cdd9e7cd60814adf36c'
ELF='8b500dbfe194eaddbc8336470698b970eb3b4a9bf29b5b899904919d90e78e22'
BOOT='b1f4b3af7d3db71bc9394fa5a9c4e739a40edcf07f061e7f77dc955bc2f33296'
TABLE='19be4388cd8b5f37890c91419f9a5ef182ba88efd24dbc5bdf1cd2f13c12f04d'

def require(ok,reason):
    if not ok:
        raise ValueError(reason)

def digest(data):
    return hashlib.sha256(data).hexdigest()

def archive(root):
    app=(root/'adsbin.bin').read_bytes()
    require(digest(app)==APP and len(app)==1260064,'unverified rollback image')
    require(digest((root/'adsbin.elf').read_bytes())==ELF and app[176:208].hex()==ELF,'wrong rollback ELF')
    require(digest((root/'bootloader/bootloader.bin').read_bytes())==BOOT,'wrong archived bootloader')
    require(digest((root/'partition_table/partition-table.bin').read_bytes())==TABLE,'wrong archived table')
    return app

def active(data):
    require(len(data)==8192,'OTA length')
    seqs=[]
    for index in (0,4096):
        record=data[index:index+32]
        if record==b'\xff'*32:
            continue
        seq,state,crc=struct.unpack('<I20xII',record)
        require(0<seq<0xffffffff and state in (2,0xffffffff),'unsettled OTA record')
        require(zlib.crc32(record[:4],0xffffffff)==crc,'OTA checksum')
        seqs.append(seq)
    require(seqs and len(set(seqs))==len(seqs),'missing or ambiguous OTA selection')
    return 0x20000+((max(seqs)-1)%2)*0x300000

def inspect(folder,offset,app):
    require(offset in (0x20000,0x320000),'unexpected boot offset')
    require(digest((folder/'boot.bin').read_bytes())==BOOT,'bootloader mismatch')
    require(digest((folder/'table.bin').read_bytes())==TABLE,'partition mismatch')
    require(active((folder/'ota.bin').read_bytes())==offset,'boot and OTA disagree')
    first=(folder/'slot1.bin').read_bytes()
    require(len(first)==0x300000 and first==(folder/'slot2.bin').read_bytes(),'inconsistent slot reads')
    require(first[:len(app)]==app,'running image differs from rollback')
    require(first[len(app):]==b'\xff'*(len(first)-len(app)),'unexpected slot tail')
    print('Preflight passed',hex(offset),'slot SHA256',digest(first))

if __name__=='__main__':
    app=archive(Path(sys.argv[1]))
    print('Verified archive only',APP)
    if len(sys.argv)>2:
        inspect(Path(sys.argv[2]),int(sys.argv[3],0),app)
