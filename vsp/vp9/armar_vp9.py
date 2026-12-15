# Armador VP9 PROPIO para el VSP (T618): de la cabecera (campos de libvpx) y el FRAME_CONTEXT tras las cabeceras,
# arma tablas y registros. Solo usa datos publicos (libvpx 1.3, BSD) y el mapa de registros descifrado.
import json, struct
P = json.load(open(__import__('os').path.join(__import__('os').path.dirname(__file__), 'vp9_publico.json')))
def nib(s): return bytes((s[2*i] & 15) | ((s[2*i+1] & 15) << 4) for i in range(len(s) // 2))
def tabla_escaneos():
    t = b''
    for tam, f in (('4x4', nib), ('8x8', bytes), ('16x16', bytes)):
        for p in ('default', 'row', 'col'): t += f(P['%s_scan_%s' % (p, tam)])
    t += b''.join(struct.pack('<H', x) for x in P['default_scan_32x32'])
    return t + bytes(3040 - len(t))
# FRAME_CONTEXT de libvpx 1.3 (2039 bytes)
FC_YMODE, FC_UV, FC_PART, FC_COEF, FC_INTERP, FC_INTERM, FC_INTRAINTER, FC_COMPINTER, FC_SREF, FC_CREF, FC_TX, FC_SKIP, FC_MV = 0, 36, 126, 174, 1902, 1910, 1931, 1935, 1940, 1950, 1955, 1967, 1970
TX_POS = [0x5e4, 0x5e5, 0x5e6, 0x5e8, 0x5e9, 0x5ea, 0x5e0, 0x5e1, 0x5e2, 0x5e3, 0x5dc, 0x5dd]
def tabla_probs(fc, intra, seg_tree, seg_pred):
    tb = bytearray(0xF40)
    def vec(dst, src, n, k, paso):            # n vectores de k probabilidades, cada uno en 'paso' bytes
        for i in range(n): tb[dst + paso*i: dst + paso*i + k] = bytes(src[k*i: k*i + k])
    if intra:
        vec(0x000, P['kf_partition'], 16, 3, 4); vec(0x048, P['kf_y_mode'], 100, 9, 12); vec(0x4f8, P['kf_uv_mode'], 10, 9, 12)
    else:
        vec(0x000, fc[FC_PART:], 16, 3, 4); vec(0x048, fc[FC_YMODE:], 4, 9, 12); vec(0x4f8, fc[FC_UV:], 10, 9, 12)
    tb[0x40:0x47] = bytes(seg_tree); tb[0x5d4:0x5d7] = bytes(seg_pred)
    vec(0x570, fc[FC_INTERM:], 7, 3, 4); vec(0x58c, fc[FC_INTERP:], 4, 2, 4)
    tb[0x59c:0x59f] = fc[FC_MV:FC_MV + 3]
    for c in range(2):
        b = FC_MV + 3 + 33*c
        tb[0x630 + c] = fc[b]; tb[0x5a0 + 12*c: 0x5aa + 12*c] = fc[b+1:b+11]; tb[0x5b8 + c] = fc[b+11]
        tb[0x610 + 12*c: 0x61a + 12*c] = fc[b+12:b+22]
        for j in range(2): tb[0x5bc + 8*c + 4*j: 0x5bf + 8*c + 4*j] = fc[b+22+3*j: b+25+3*j]
        tb[0x5cc + 4*c: 0x5cf + 4*c] = fc[b+28:b+31]; tb[0x628 + c] = fc[b+31]; tb[0x62c + c] = fc[b+32]
    tb[0x5d8:0x5db] = fc[FC_SKIP:FC_SKIP + 3]
    for i, p in enumerate(TX_POS): tb[p] = fc[FC_TX + i]
    tb[0x5ec:0x5f0] = fc[FC_INTRAINTER:FC_INTRAINTER + 4]; tb[0x5f0:0x5f5] = fc[FC_COMPINTER:FC_COMPINTER + 5]
    tb[0x5f8:0x5fd] = fc[FC_CREF:FC_CREF + 5]
    for i in range(5): tb[0x600 + i] = fc[FC_SREF + 2*i]; tb[0x608 + i] = fc[FC_SREF + 2*i + 1]
    vec(0x634, fc[FC_COEF:], 576, 3, 4)
    return bytes(tb)
def al(x, a): return (x + a - 1) // a * a
def clamp(x, a, b): return max(a, min(b, x))
def nivel_lf(h, seg):
    base = h['filter_level']
    if h['seg_enabled'] and (h['seg_%d' % seg][0] >> 1) & 1:            # SEG_LVL_ALT_LF
        d = h['seg_%d' % seg][1][1]; base = clamp(d if h['seg_abs_delta'] else base + d, 0, 63)
    out = []
    sh = base >> 5
    for ref in range(4):
        for mode in range(2):
            if not h['mode_ref_delta_enabled']: out.append(base); continue
            if ref == 0: out.append(clamp(base + h['ref_deltas'][0] * (1 << sh), 0, 63) if mode == 0 else 0)
            else: out.append(clamp(base + h['ref_deltas'][ref] * (1 << sh) + h['mode_deltas'][mode] * (1 << sh), 0, 63))
    return out
def qidx(h, seg):
    q = h['base_qindex']
    if h['seg_enabled'] and h['seg_%d' % seg][0] & 1:
        d = h['seg_%d' % seg][1][0]; q = clamp(d if h['seg_abs_delta'] else q + d, 0, 255)
    return q
def registros(h, prev=None):
    # prev = hdr del cuadro decodificado justo antes (None en el primero). Bits deducidos de las trazas de real360 (40/40 cuadros):
    #  bit26: vectores del cuadro anterior usables (libvpx use_prev_frame_mvs: anterior mostrado, mismo tamano, sin error_res)
    #  bits17-19,22: el cuadro anterior fue inter (no clave ni intra_only)
    #  bit16: sign_bias de ALTREF (adapt360 cuadro 19: compuesta posible pero no usada); bit12: modo SELECT (comp_pred_mode == 2)
    W, H = h['width'], h['height']; intra = h['frame_type'] == 0 or h['intra_only']
    sbc, sbr = (W + 63) // 64, (H + 63) // 64
    r = {}
    r[0x1020] = 0x11000106 | ((0 if intra else 1) << 16)
    r[0x1024] = (al(H, 64) // 32) << 8 | al(W, 64) // 32
    r[0x103c] = (0x80000000 if h['filter_level'] else 0) | sbc * sbr     # bit31: filtro de bloques activo (Samsung lo apaga con filter_level 0)
    prev_ok = prev is not None and prev['show_frame'] and prev['width'] == h['width'] and prev['height'] == h['height'] and not prev['intra_only']
    prev_inter = prev is not None and prev['frame_type'] != 0 and not prev['intra_only']
    r[0x1048] = (h['seg_enabled'] | h['seg_update_map'] << 1 | h['seg_temporal_update'] << 2) | (h['tx_mode'] & 7) << 5 | \
                h['interp_filter'] << 8 | (0 if intra else h['allow_hp']) << 23 | 1 << 25 | (0 if intra or h['error_resilient'] or not prev_ok else 1) << 26 | \
                (1 if intra else 0) << 27 | h['frame_parallel'] << 28 | h['error_resilient'] << 29 | \
                (0 if intra or not prev_inter else 0x4E0000) | (0 if intra else (h['sign_bias'][3] & 1) << 16 | (h['comp_pred_mode'] == 2) << 12)
    r[0x1180] = H << 16 | W
    r[0x104c] = sum((h['seg_%d' % k][0] & 15) << (4 * k) for k in range(8)) if h['seg_enabled'] else 0   # funciones activas por segmento
    for s in range(8):
        lv = nivel_lf(h, s)
        r[0x1200 + 8*s] = lv[0] | lv[1] << 8 | lv[2] << 16 | lv[3] << 24
        r[0x1204 + 8*s] = lv[4] | lv[5] << 8 | lv[6] << 16 | lv[7] << 24
    dq = []
    for s in range(8):
        q = qidx(h, s)
        dq.append(P['dc_q'][clamp(q + h['y_dc_delta_q'], 0, 255)] | P['ac_q'][q] << 11)
        dq.append(P['dc_q'][clamp(q + h['uv_dc_delta_q'], 0, 255)] | P['ac_q'][clamp(q + h['uv_ac_delta_q'], 0, 255)] << 11)
    for o, v in zip([0x1068, 0x106c, 0x1070, 0x1074, 0x1078, 0x107c, 0x1160, 0x1164, 0x1168, 0x116c, 0x1170, 0x1184, 0x118c, 0x1190, 0x1194, 0x1198], dq): r[o] = v
    if not intra:
        for k in range(3): r[0x11b0 + 4*k] = 0x40004000; r[0x11bc + 4*k] = 0x10100000 | al(W, 64); r[0x11c8 + 4*k] = H << 16 | W
    return r
