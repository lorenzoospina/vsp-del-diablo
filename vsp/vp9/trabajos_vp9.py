# Trabajos VSP para un video VP9 entero, con NUESTRO armador (sin nada de Samsung): cabeceras/FRAME_CONTEXT de libvpx 1.3.
# Uso: python3 trabajos_vp9.py video.ivf carpeta_volcado trabajos.bin mapa.txt
import sys, struct
from armar_vp9 import *
ivf, vd, salida, mapa = sys.argv[1:5]
d = open(ivf, 'rb').read(); p = 32; paq = []
def partir(pk):                               # superframe -> cuadros (indice al final del paquete)
    b = pk[-1]
    if b & 0xe0 == 0xc0:
        nf, mag = (b & 7) + 1, ((b >> 3) & 3) + 1; ti = 2 + mag * nf
        if len(pk) >= ti and pk[-ti] == b:
            out, q = [], 0
            for i in range(nf):
                sz = int.from_bytes(pk[len(pk) - ti + 1 + i * mag: len(pk) - ti + 1 + (i + 1) * mag], 'little'); out.append(pk[q:q+sz]); q += sz
            return out
    return [pk]
while p + 12 <= len(d):
    n = struct.unpack('<I', d[p:p+4])[0]
    for c in partir(d[p+12:p+12+n]):
        if not ((c[0] >> 3) & 1): paq.append(c)          # show_existing_frame (perfil 0): no se decodifica nada
    p += 12 + n
def leer_hdr(f):
    h = {}
    for x in open('%s/hdr_%02d.txt' % (vd, f)):
        q = x.split()
        if len(q) == 2 and q[1].lstrip('-').isdigit(): h[q[0]] = int(q[1])
        elif len(q) > 1 and q[1] == 'mask': h[q[0]] = (int(q[2]), [int(y) for y in q[4:]])
        else: h[q[0]] = [int(y) for y in q[1:]]
    return h
IOVA = 0x20000000; PPA, SEG, BORDE, FR = 0x200000, 0x600000, 0x680000, 0x700000   # BORDE: franja de 32 px entre tiles (al(H,64)*48 bytes)
h0 = leer_hdr(0); W, H = h0['width'], h0['height']
YSZ = al(W, 64) * al(H, 64); SLOT = al(YSZ * 3 // 2, 4096)
def y_de(i): return IOVA + FR + i * SLOT
TAM = FR + 12 * SLOT
SCAN = tabla_escaneos()
trabajos, lineas = [], []
for f, pk in enumerate(paq):
    h = leer_hdr(f); fc = open('%s/fc_%02d.bin' % (vd, f), 'rb').read(); intra = h['frame_type'] == 0 or h['intra_only']
    sbc, sbr = (W + 63) // 64, (H + 63) // 64
    r = registros(h, leer_hdr(f - 1) if f else None)
    tb = tabla_probs(fc, intra, h['seg_tree_probs'], h['seg_pred_probs'])
    nt = 1 << h['log2_tile_cols']; pos = h['uncomp_bytes'] + h['first_partition_size']
    for t in range(nt):
        if t < nt - 1: ln = struct.unpack('>I', pk[pos:pos+4])[0]; pos += 4
        else: ln = len(pk) - pos
        ini = pos; pos += ln
        c0, c1 = (t * sbc) >> h['log2_tile_cols'], ((t + 1) * sbc) >> h['log2_tile_cols']
        if t > 0:                                   # tiles 2..n: sin tablas ni reset (como la libreria)
            e = [(0x1028, 0), (0x1040, 0), (0x1044, c0 << 16 | c0), (0x1060, c0 << 16 | sbr << 8 | (c1 - c0)),
                 (0x1080, (IOVA + (ini & ~15)) >> 4), (0x8008, 6), (0x8004, ini & 15), (0x8000, 0x80000000 | ((ln & ~3) + 0x400)),
                 (0x1028, 1), (0x1030, 0xa)]
            y = y_de(h['new_fb_idx'])
            dump = (y - IOVA, YSZ * 3 // 2) if t == nt - 1 else (0, 0)     # todos los cuadros, tambien los ocultos
            trabajos.append((pk + bytes(64), e, dump)); lineas.append('cuadro %d tile %d escrituras %d %s' % (f, t, len(e), 'volcado' if dump[1] else ''))
            continue
        e = [(0x1028, 0)]
        for i in range(0, 0x800, 4): e.append((0x3000 + i, struct.unpack('<I', tb[i:i+4])[0]))
        for i in range(0x800, 0xF40, 4): e.append((0x2800 + i - 0x800, struct.unpack('<I', tb[i:i+4])[0]))
        for i in range(0, len(SCAN), 4): e.append((0x4000 + i, struct.unpack('<I', SCAN[i:i+4])[0]))
        for o in range(0x1200, 0x1240, 4): e.append((o, r[o]))
        e += [(0x1020, r[0x1020]), (0x0404, (IOVA + BORDE) >> 4), (0x1024, r[0x1024]), (0x1180, r[0x1180]),
              (0x103c, r[0x103c]), (0x1040, 0), (0x1044, c0 << 16 | c0), (0x104c, r[0x104c]), (0x1048, r[0x1048]),
              (0x1050, 0), (0x1054, 0), (0x1058, 0), (0x105c, 0), (0x1060, c0 << 16 | sbr << 8 | (c1 - c0)), (0x1064, 0)]
        e += [(o, r[o]) for o in (0x1068, 0x106c, 0x1070, 0x1074, 0x1078, 0x107c, 0x1184, 0x118c, 0x1190, 0x1194, 0x1198, 0x1160, 0x1164, 0x1168, 0x116c, 0x1170)] + [(0x1188, 0)]
        for k in range(3):
            e += [(0x11b0 + 4*k, r.get(0x11b0 + 4*k, 0)), (0x11bc + 4*k, r.get(0x11bc + 4*k, 0)), (0x11c8 + 4*k, r.get(0x11c8 + 4*k, 0))]
        y = y_de(h['new_fb_idx'])
        e += [(0x1088, y >> 4), (0x108c, (y + YSZ) >> 4), (0x1090, (IOVA + PPA) >> 4), (0x1094, (IOVA + SEG) >> 4)]
        if not intra:
            for k in range(3):
                ry = y_de(h['active_ref_idx'][k]); e += [(0x2400 + 4*k, ry >> 4), (0x2500 + 4*k, (ry + YSZ) >> 4)]
            e += [(0x2600, (IOVA + PPA) >> 4), (0x2604, 0), (0x2608, 0)]
        e += [(0x1080, (IOVA + (ini & ~15)) >> 4), (0x8008, 6), (0x8004, ini & 15), (0x8000, 0x80000000 | ((ln & ~3) + 0x400)),
              (0x1028, 1), (0x1030, 0xa)]
        dump = (y - IOVA, YSZ * 3 // 2) if t == nt - 1 else (0, 0)     # todos los cuadros, tambien los ocultos
        trabajos.append((pk + bytes(64), e, dump)); lineas.append('cuadro %d tile %d escrituras %d %s' % (f, t, len(e), 'volcado' if dump[1] else ''))
out = [b'VSPN', struct.pack('<II', TAM, len(trabajos))]
for s, e, dm in trabajos: out += [struct.pack('<II', *dm), struct.pack('<II', 0, len(s)), s, struct.pack('<I', len(e))] + [struct.pack('<II', o, v) for o, v in e]
open(salida, 'wb').write(b''.join(out)); open(mapa, 'w').write('\n'.join(lineas) + '\nW %d H %d stride %d filas %d\n' % (W, H, al(W, 64), al(H, 64)))
print('trabajos %d, buffer %d KB, max escrituras %d' % (len(trabajos), TAM >> 10, max(len(e) for _, e, _ in trabajos)))
