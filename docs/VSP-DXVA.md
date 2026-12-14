# Plan: DXVA (D3D11 Video) sobre el VSP de la T618

Objetivo: que Chrome, Edge, Steam (CEF y Remote Play), mpv, ffmpeg -hwaccel d3d11va y el decodificador H.264 de Microsoft
(que usa DXVA si la GPU ofrece perfiles) decodifiquen con el VSP.

## Camino de los datos (igual que el de VDPU383 de este proyecto)

```
App (D3D11 Video, DXVA_PicParams_H264 + slices)
  -> UMD maliumd (Mesa d3d10umd) -> video/vdec.c  [NUEVO: backend VSP]
       vsp/lib/vsp_h264.c arma las escrituras de registros desde los parametros DXVA
  -> escape privado de maliwddm (MW_ESCAPE_VSP_CALL, NUEVO; como MW_ESCAPE_VDEC_CALL)
  -> maliwddm: reenvia kernel a kernel a WinsocVsp.sys (IoCallDriver / IOCTL interno)
  -> WinsocVsp.sys: IOMMU (paginas de la textura destino y de las referencias importadas desde maliwddm),
       ejecuta el trabajo, espera, devuelve el estado
```

## Piezas

1. **UMD (`video/vdec.c`)**: backend `VDEC_BACKEND_VSP` elegido cuando no hay VDPU383 y maliwddm reporta VSP.
   - H.264: `DXVA_PicParams_H264` + `DXVA_Slice_H264_Short` -> `VspH264Pic` / `VspH264Slice` (la libreria ya tiene esos
     campos). Las referencias vienen de la app (indices de superficie = IDs). El lector de bits salta la cabecera
     del slice: con slices "short" hay que leer la cabecera nosotros (vsp_h264_parse) para contar los bits.
   - Limite: ancho <= 1920 (el VSP falla por encima); mas grande -> no ofrecer el perfil.
2. **Superficies**: el VSP escribe NV12 lineal con paso = ancho alineado a 16 y UV justo despues de Y (alto alineado a 16).
   Si la textura de D3D tiene ese mismo paso/offset -> cero copias (vdecexport.c ya exporta las paginas de una
   asignacion de maliwddm). Si no coincide -> superficie propia + copia en la GPU.
   Buffer de info de MB por superficie: (ancho/16)*(alto/16)*80 bytes x 3 (uno por slice, rotando).
3. **maliwddm**: escape `MW_ESCAPE_VSP_CALL` (lista de escrituras + IOVA de la NAL + superficies por token) ->
   WinsocVsp; contador/diagnostico `T_Vsp*`; ajuste `UmdVideo` igual que hoy.
4. **WinsocVsp.sys**: interfaz kernel para maliwddm: importar paginas por token (IOMMU del VSP, tabla de 64K entradas),
   ejecutar trabajo, mantenimiento de cache, espera durmiendo (ya hecho). Mapear hasta VSP+0x14000 para VP9.
5. **Compilacion**: el UMD lo compila `.github/workflows/mesa.yml` (Windows ARM64 + clang-cl) en este repo de GitHub;
   el driver y el resto se compilan con clang/lld-link.

## Estado de partida (14-dic-2026)
- Libreria H.264 del VSP: bit-exacta contra ffmpeg (I/P/B, piramide, pesos, temporal, CRF, escalado, open-GOP).
- WinsocVsp.sys instalado en la tablet (servicio), con permisos e IOCTL de cache. MFT de Media Foundation funcionando
  cargado directo (Windows no lo elige solo: los MFT de hardware se descubren por interfaces de dispositivo PnP / GPU).
