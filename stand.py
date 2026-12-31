# Liest den Tag des Datenstands aus dem Kopf einer .osm.pbf-Datei (Feld osmosis_replication_timestamp)
import datetime, struct, sys, zlib

def fields(b):
    i = 0
    def num():
        nonlocal i
        r = s = 0
        while True:
            c = b[i]; i += 1; r |= (c & 127) << s; s += 7
            if c < 128: return r
    while i < len(b):
        k = num(); t = k & 7
        if t == 0: yield k >> 3, num()
        elif t == 2: n = num(); yield k >> 3, b[i:i + n]; i += n
        else: raise ValueError('Dateikopf unbekannt')

with open(sys.argv[1], 'rb') as f:
    size = dict(fields(f.read(struct.unpack('>I', f.read(4))[0])))[3]
    blob = dict(fields(f.read(size)))
head = dict(fields(blob[1] if 1 in blob else zlib.decompress(blob[3])))
print(datetime.datetime.fromtimestamp(head[32], datetime.timezone.utc).date())
