# armar_h265.py - "Cerebro" HEVC para el VSP, SIN nada de Samsung (Proyecto WINSOC).
# Lee el .h265 (cabeceras via ffmpeg trace_headers), calcula POC (8.3.1), RPS (7.4.8 / 8.3.2), DPB, listas de
# referencia (8.3.4, con repeticion ciclica y list_entry), pesos, y arma los registros del VSP:
#   - parametros de slice: programar_h265.py (validado 1032/1032 contra Samsung)
#   - contextos CABAC: cabac265_hw.py (validado 20944/20944)
#   - referencias / POCs / IDs / direcciones / BSM: este archivo
# Salida: trabajos.bin (VSPN, igual que H.264) + mapa.txt ("k poc slot offset ancho_mem alto_mem").
# Uso: python3 armar_h265.py video.h265 trabajos.bin mapa.txt [variante_1034: rbsp|crudo|cero]
# Limites: 8 bits 4:2:0, sin tiles, sin largo plazo (falla con aviso), sin listas de escalado (falla con aviso).
import sys, re, struct, subprocess, os
AQUI = os.path.dirname(os.path.abspath(__file__)); sys.path.insert(0, AQUI)
from programar_h264 import cabeceras
import programar_h265
os.chdir(AQUI); import cabac265_hw
IOVA = 0x20000000
STREAM_MAX = 0x100000

def leer_nals(video):
    tr = subprocess.run(['ffmpeg', '-hide_banner', '-i', video, '-c', 'copy', '-bsf:v', 'trace_headers', '-f', 'null', '-'],
                        capture_output=True, text=True).stderr
    nals, cur = [], None
    for l in tr.splitlines():
        m = re.search(r'\]\s+(\d+)\s+(\w+(?:\[[^\]]*\])*)\s+([01]+) = (-?\d+)', l)
        if not m: continue
        pos, nom, bits, v = int(m.group(1)), m.group(2), m.group(3), int(m.group(4))
        if nom == 'forbidden_zero_bit': cur = {'_lista': [], '_fin': 0}; nals.append(cur)
        cur['_lista'].append((nom, v)); cur.setdefault(nom, v)
        cur['_fin'] = max(cur['_fin'], pos + len(bits))     # HEVC: incluye byte_alignment() (asi queda el BSM de Samsung)
    return nals

def partir_nals(d):
    pos, i = [], 0
    while True:
        j = d.find(b'\x00\x00\x01', i)
        if j < 0: break
        pos.append((j - 1 if j > 0 and d[j - 1] == 0 else j, j + 3)); i = j + 3
    return [(sc, ini, pos[k + 1][0] if k + 1 < len(pos) else len(d)) for k, (sc, ini) in enumerate(pos)]

def largo_rbsp(nal):
    n, ceros, epb = len(nal), 0, 0
    for b in nal:
        if ceros >= 2 and b == 3: epb += 1; ceros = 0; continue
        ceros = ceros + 1 if b == 0 else 0
    return n - epb

class Lector:            # recorre la lista ordenada de elementos (nombre, valor) de una NAL
    def __init__(s, lista, i=0): s.l, s.i = lista, i
    def ver(s): return re.sub(r'\[.*', '', s.l[s.i][0]) if s.i < len(s.l) else None
    def toma(s, nom, defecto=None):
        if s.ver() == nom: v = s.l[s.i][1]; s.i += 1; return v
        return defecto
    def busca(s, nom):
        while s.i < len(s.l) and s.ver() != nom: s.i += 1
        return s.i < len(s.l)

def leer_rps(L, idx, sets, num_sets):
    """st_ref_pic_set(idx) -> (neg [(dpoc, usado)], pos [(dpoc, usado)]) (7.3.7 / 7.4.8)"""
    inter = L.toma('inter_ref_pic_set_prediction_flag', 0) if idx != 0 else 0
    if inter:
        delta_idx = (L.toma('delta_idx_minus1', 0) + 1) if idx == num_sets else 1
        sign = L.toma('delta_rps_sign', 0); absd = L.toma('abs_delta_rps_minus1', 0) + 1
        drps = (1 - 2 * sign) * absd
        ref = sets[idx - delta_idx]; rneg, rpos = ref
        nref = len(rneg) + len(rpos)
        usado, usar = [], []
        for j in range(nref + 1):
            u = L.toma('used_by_curr_pic_flag', 0); d = 1 if u else L.toma('use_delta_flag', 1)
            usado.append(u); usar.append(d)
        # 7-61 / 7-62
        neg, pos = [], []
        for j in range(len(rpos) - 1, -1, -1):
            dp = rpos[j][0] + drps
            if dp < 0 and usar[len(rneg) + j]: neg.append((dp, usado[len(rneg) + j]))
        if drps < 0 and usar[nref]: neg.append((drps, usado[nref]))
        for j in range(len(rneg)):
            dp = rneg[j][0] + drps
            if dp < 0 and usar[j]: neg.append((dp, usado[j]))
        for j in range(len(rneg) - 1, -1, -1):
            dp = rneg[j][0] + drps
            if dp > 0 and usar[j]: pos.append((dp, usado[j]))
        if drps > 0 and usar[nref]: pos.append((drps, usado[nref]))
        for j in range(len(rpos)):
            dp = rpos[j][0] + drps
            if dp > 0 and usar[len(rneg) + j]: pos.append((dp, usado[len(rneg) + j]))
        return neg, pos
    nn = L.toma('num_negative_pics', 0); npos = L.toma('num_positive_pics', 0)
    neg, pos, acc = [], [], 0
    for i in range(nn):
        acc -= L.toma('delta_poc_s0_minus1', 0) + 1; neg.append((acc, L.toma('used_by_curr_pic_s0_flag', 0)))
    acc = 0
    for i in range(npos):
        acc += L.toma('delta_poc_s1_minus1', 0) + 1; pos.append((acc, L.toma('used_by_curr_pic_s1_flag', 0)))
    return neg, pos

class Pic:
    def __init__(s, slot, poc): s.slot, s.poc, s.ref = slot, poc, True

def main():
    video, salida, mapa = sys.argv[1], sys.argv[2], sys.argv[3]
    var1034 = sys.argv[4] if len(sys.argv) > 4 else 'rbsp'
    datos = open(video, 'rb').read()
    nals = leer_nals(video); trozos = partir_nals(datos)
    nals = nals[len(nals) - len(trozos):]
    assert [x['nal_unit_type'] for x in nals] == [(datos[i] >> 1) & 63 for _, i, _ in trozos], 'NALs no cuadran'
    # registros de slice ya validados (programar_h265 trabaja sobre cabeceras(); una entrada por slice VCL)
    base = programar_h265.programar(cabeceras(video))
    base = base[len(base) - sum(1 for n in nals if n['nal_unit_type'] < 32):]
    spss, ppss, sps_sets = {}, {}, {}
    dpb, libres, trabajos, lineas, dumps = [], [], [], [], {}
    prev_tid0 = 0; actual = None; k_slice = 0; nslots = 0; tam = 0
    for n, (sc, ini, fin) in zip(nals, trozos):
        t = n['nal_unit_type']
        if t == 33:
            sid = n.get('sps_seq_parameter_set_id', 0); spss[sid] = n
            L = Lector(n['_lista']); sets = []
            if L.busca('num_short_term_ref_pic_sets'):
                ns = L.toma('num_short_term_ref_pic_sets')
                for i in range(ns): sets.append(leer_rps(L, i, sets, ns))
            sps_sets[sid] = sets
            assert n.get('long_term_ref_pics_present_flag', 0) == 0, 'referencias de largo plazo: pendiente'
            continue
        if t == 34: ppss[n.get('pps_pic_parameter_set_id', 0)] = n; continue
        if t >= 32: continue
        pps = ppss[n.get('slice_pic_parameter_set_id', 0)]; sid = pps.get('pps_seq_parameter_set_id', 0); sps = spss[sid]
        assert pps.get('tiles_enabled_flag', 0) == 0, 'tiles: pendiente'
        assert sps.get('scaling_list_enabled_flag', 0) == 0, 'listas de escalado: pendiente'
        lctb = sps['log2_min_luma_coding_block_size_minus3'] + 3 + sps['log2_diff_max_min_luma_coding_block_size']; ctb = 1 << lctb
        Wc = (sps['pic_width_in_luma_samples'] + ctb - 1) // ctb; Hc = (sps['pic_height_in_luma_samples'] + ctb - 1) // ctb
        ancho, alto = Wc * ctb, Hc * ctb                       # memoria alineada a CTU (como Samsung: 176x144 -> 192x192)
        tam_y = ancho * alto; tam_mv = ((ancho // 16) * (alto // 16) * 64 + 0xFFF) & ~0xFFF
        tam_slot = ((tam_y * 3 // 2 + 0xFFF) & ~0xFFF) + tam_mv
        if not nslots:
            nslots = sps['sps_max_dec_pic_buffering_minus1'] + 2; libres = list(range(nslots))
            tam = (STREAM_MAX + nslots * tam_slot + 0xFFFF) & ~0xFFFF
        dir_ = lambda slot: (IOVA + STREAM_MAX + slot * tam_slot, IOVA + STREAM_MAX + slot * tam_slot + tam_y,
                             IOVA + STREAM_MAX + slot * tam_slot + ((tam_y * 3 // 2 + 0xFFF) & ~0xFFF))
        primero = n.get('first_slice_segment_in_pic_flag', 0)
        irap = 16 <= t <= 23; idr = t in (19, 20)
        if primero:
            if actual: dumps[len(trabajos) - 1] = (dir_(actual.slot)[0] - IOVA, tam_y * 3 // 2)
            # POC (8.3.1)
            maxl = 1 << (sps['log2_max_pic_order_cnt_lsb_minus4'] + 4)
            lsb = n.get('slice_pic_order_cnt_lsb', 0)
            if idr: msb = 0
            else:
                plsb, pmsb = prev_tid0 & (maxl - 1), prev_tid0 - (prev_tid0 & (maxl - 1))
                if lsb < plsb and plsb - lsb >= maxl // 2: msb = pmsb + maxl
                elif lsb > plsb and lsb - plsb > maxl // 2: msb = pmsb - maxl
                else: msb = pmsb
            poc = msb + lsb
            tid = n.get('nuh_temporal_id_plus1', 1) - 1
            if tid == 0 and not (6 <= t <= 9) and not (t <= 14 and t % 2 == 0): prev_tid0 = poc   # no RADL/RASL/SLNR
            # RPS del cuadro
            L = Lector(n['_lista'])
            neg, pos = [], []
            if not idr:
                if L.busca('short_term_ref_pic_set_sps_flag'):
                    if L.toma('short_term_ref_pic_set_sps_flag'):
                        sets = sps_sets[sid]; idx = L.toma('short_term_ref_pic_set_idx', 0) if len(sets) > 1 else 0
                        neg, pos = sets[idx]
                    else:
                        neg, pos = leer_rps(L, len(sps_sets[sid]), sps_sets[sid], len(sps_sets[sid]))
            antes = [poc + d for d, u in neg if u]; despues = [poc + d for d, u in pos if u]
            todos = set(poc + d for d, u in neg + pos)
            # marcado (8.3.2): lo que no esta en el RPS deja de ser referencia
            dpb = [] if idr else [p for p in dpb if p.poc in todos]
            usados = {p.slot for p in dpb}
            libres = [s for s in range(nslots) if s not in usados]
            actual = Pic(libres.pop(0), poc); actual.antes = antes; actual.despues = despues
            lineas.append('%d %d %d %x %d %d' % (len(lineas), poc, actual.slot, len(lineas) * (tam_y * 3 // 2), ancho, alto))
            pic_poc = {p.poc: p for p in dpb}
            faltan = [x for x in antes + despues if x not in pic_poc]
            if faltan: print('AVISO: referencias que no estan en la DPB:', faltan, file=sys.stderr)
            actual.cur_before = [pic_poc[x] for x in antes if x in pic_poc]
            actual.cur_after = [pic_poc[x] for x in despues if x in pic_poc]
            actual.nslice = 0
        tipo, r, s, _, _ = base[k_slice]; k_slice += 1
        regs = dict((o, (v[0] if isinstance(v, tuple) else v)) for o, v in r.items())
        # listas de referencia (8.3.4): repeticion ciclica hasta num_ref_idx
        nl0 = ((s['num_ref_idx_l0_active_minus1'] + 1) if 'num_ref_idx_l0_active_minus1' in s else pps['num_ref_idx_l0_default_active_minus1'] + 1) if tipo else 0
        nl1 = ((s['num_ref_idx_l1_active_minus1'] + 1) if 'num_ref_idx_l1_active_minus1' in s else pps['num_ref_idx_l1_default_active_minus1'] + 1) if tipo == 2 else 0
        t0 = actual.cur_before + actual.cur_after; t1 = actual.cur_after + actual.cur_before
        L0 = [t0[i % len(t0)] for i in range(max(nl0, len(t0)))] if t0 else []
        L1 = [t1[i % len(t1)] for i in range(max(nl1, len(t1)))] if t1 else []
        Ls = Lector(n['_lista'])
        if pps.get('lists_modification_present_flag', 0):
            if Ls.busca('ref_pic_list_modification_flag_l0') and Ls.toma('ref_pic_list_modification_flag_l0'):
                L0 = [L0[Ls.toma('list_entry_l0', 0)] for _ in range(nl0)]
            if tipo == 2 and Ls.busca('ref_pic_list_modification_flag_l1') and Ls.toma('ref_pic_list_modification_flag_l1'):
                L1 = [L1[Ls.toma('list_entry_l1', 0)] for _ in range(nl1)]
        L0, L1 = L0[:nl0], L1[:nl1]
        y, uv, mv = dir_(actual.slot)
        regs[0x1040] = (Hc << 16) | Wc
        regs[0x1050] = actual.poc & 0xFFFFFFFF
        regs[0x1058] = 0
        for o in (0x106C, 0x1070, 0x1078, 0x107C): regs[o] = 0
        def ids(L):
            v = 0
            for i in range(4, -1, -1): v = (v << 6) | (L[i].slot if i < len(L) else 0)
            return v if L else 0
        regs[0x1068] = ids(L0); regs[0x1074] = ids(L1)        # a confirmar con varias referencias
        for i, p in enumerate(L0 + L1): regs[0x1200 + 4 * i] = p.poc & 0xFFFFFFFF
        for l, Lx in ((0, L0), (1, L1)):
            for i, p in enumerate(Lx):
                py, puv, pmv = dir_(p.slot)
                regs[0x2400 + 0x80 * l + 4 * i] = py >> 4; regs[0x2500 + 0x80 * l + 4 * i] = puv >> 4; regs[0x2600 + 0x80 * l + 4 * i] = pmv >> 4
        regs[0x1088] = y >> 4; regs[0x108C] = uv >> 4; regs[0x1090] = mv >> 4
        regs[0x1080] = IOVA >> 4; regs[0x1010] = 0xD0
        for i in range(64): regs.setdefault(0x1400 + 4 * i, 0)                 # sin escalado: Samsung escribe ceros
        it = 0 if tipo == 0 else ((2 if s.get('cabac_init_flag', 0) else 1) if tipo == 1 else (1 if s.get('cabac_init_flag', 0) else 2))
        qp = 26 + pps['init_qp_minus26'] + s['slice_qp_delta']
        for i, c in enumerate(cabac265_hw.contextos(it, qp)): regs[0x1800 + 4 * i] = c
        nal = datos[ini:fin]
        regs[0x1034] = {'rbsp': largo_rbsp(nal), 'crudo': len(nal), 'cero': 0}[var1034]
        # BSM: codec HEVC antes, despues configurar y saltar la cabecera (incluye byte_alignment)
        esc = [(0x1028, 0), (0x1020, 7), (0x1080, IOVA >> 4), (0x8008, 6), (0x8004, 0x80000004), (0x8000, 0x80000000 | (4 + len(nal) + 0x400))]
        b = n['_fin']
        while b: m_ = min(16, b); esc.append((0x8008, (m_ << 24) | 1)); b -= m_
        esc += sorted(regs.items())
        esc += [(0x1008, 0x7FF), (0x1004, 0x1035), (0x00A0, 0xFF), (0x1038, 0xFFFFF), (0x1028, 1), (0x1030, 0xA)]
        trabajos.append((b'\x00\x00\x00\x01' + nal, esc)); actual.nslice += 1
        # el cuadro actual entra a la DPB (toda imagen HEVC es referencia hasta que un RPS la saque)
        if primero: dpb.append(actual)
    if actual: dumps[len(trabajos) - 1] = (dir_(actual.slot)[0] - IOVA, tam_y * 3 // 2)
    out = [b'VSPN', struct.pack('<II', tam, len(trabajos))]
    for k, (s_, esc) in enumerate(trabajos):
        s_ = s_ + b'\0' * (-len(s_) % 4)
        out += [struct.pack('<II', *dumps.get(k, (0, 0))), struct.pack('<II', 0, len(s_)), s_, struct.pack('<I', len(esc))] + [struct.pack('<II', o, v & 0xFFFFFFFF) for o, v in esc]
    open(salida, 'wb').write(b''.join(out)); open(mapa, 'w').write('\n'.join(lineas) + '\n')
    print('trabajos: %d | cuadros: %d | slots: %d | buffer: %d MB | 1034=%s' % (len(trabajos), len(lineas), nslots, tam >> 20, var1034))

main()
