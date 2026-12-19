"""Offline fixtures only. Exercise import, pairing and incompatible input rejection."""
import json
from pathlib import Path
import tempfile
import unittest

from unified import digest, imported, references, summarize


def packet(df=17, addr=0xabc123, payload=0):
    head = bytes([df*8+1])+addr.to_bytes(3, 'big')
    if df >= 16:
        head += payload.to_bytes(7, 'big')
    crc = 0
    for byte in head:
        crc ^= byte << 16
        for _ in range(8):
            crc = ((crc << 1) ^ (0xfff409 if crc & 0x800000 else 0)) & 0xffffff
    if df not in (11, 17, 18):
        crc ^= addr
    return head+crc.to_bytes(3, 'big')


class UnifiedTests(unittest.TestCase):
    def test_time_order_and_collisions(self):
        word, other = packet(), packet(payload=1)
        base = [(300,word),(900,word),(1400,word)]
        _, row = summarize([(301,word),(900,word),(1400,other)],base)
        self.assertEqual((row['matches'],row['near'],row['conflict'],row['duplicates']),
                         (1,1,1,0))
        self.assertEqual(row['unique'],1)
        self.assertEqual(row['es_parity_fail'],0)
        _, row = summarize(base+[(900,word)],base)
        self.assertEqual((row['duplicates'],row['extra']),(1,1))

    def test_no_clock(self):
        word = packet()
        _, row = summarize([(None,word),(None,word)],[(1,word)],False)
        self.assertEqual(row['payload_matches'],1)
        for k in ('matches','duplicates','near','missed','extra','conflict'):
            self.assertIsNone(row[k])

    def test_private_import(self):
        with tempfile.TemporaryDirectory() as tmp:
            exe,log,meta = [Path(tmp)/s for s in ('dummy','events','metadata')]
            exe.write_bytes(b'inert test file')
            log.write_text(json.dumps(dict(sample=0,hex=packet().hex(),corrected=True)))
            info = dict(decoder='dump1090',revision='0'*40,license='fixture',build='fixture',
                        options='fixture',iq_sha256='f'*64,origin='pair',rate=2000000,
                        converted=False,validated_only=True,format='cu8',binary=str(exe),
                        events=str(log),binary_sha256=digest(exe),events_sha256=digest(log))
            def load(**updates):
                meta.write_text(json.dumps({**info,**updates}))
                return references([meta],{'f'*64})
            entry = next(iter(load().values()))
            self.assertEqual(imported(entry), ([(0,packet())],1))
            for bad in (dict(rate=2400000),dict(converted=True),dict(iq_sha256='0'*64),
                        dict(origin='ticks'),dict(validated_only=False),dict(revision='')):
                self.assertRaises(ValueError,load,**bad)
            log.write_text('{}')
            self.assertRaises(ValueError,load)

    def test_invalid_es(self):
        word = packet()[:-1]+bytes([packet()[-1]^1])
        _, row = summarize([(1,word)],[])
        self.assertEqual(row['es_parity_fail'],1)


if __name__ == '__main__':
    unittest.main()
