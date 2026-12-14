# vsp-del-diablo

Decodificación de video por hardware en **Windows 11 ARM64** sobre la **Unisoc T618** (Samsung Galaxy Tab A8, SM-X200),
parte del proyecto WINSOC. El objetivo es que Windows (Chrome, Edge, Steam, reproductores) use el decodificador de video
del chip (**VSP**) a través de DXVA / D3D11 Video, en vez de decodificar con la CPU.

Este repositorio parte de [wddm-mali-g52](README-wddm-mali.md) (driver WDDM para la Mali-G52, GPL-2.0; créditos y licencias
originales intactos), con el port a la T618 y el trabajo nuevo del VSP.

## Qué hay

| Carpeta | Qué es |
|---|---|
| `drivers/maliwddm` | Driver WDDM de la Mali-G52 portado a la T618 (`#if MW_T618`; `dpu_t618.c`, `dvfs_t618.c`). v638: brillo por MIPI DSI (DCS 0x51) y apagado de luz en D3; **sin** tocar reguladores ni frecuencias de CPU. |
| `vsp/lib` | Librería del VSP en C99 sin libc (apta para kernel): programador de registros H.264 (`vsp_h264.c`), lector de cabeceras SPS/PPS/slice (`vsp_h264_parse.c`) y "cerebro" (POC, DPB, MMCO, listas, pesos, buffers: `vsp_h264_dec.c`). Escrito desde la norma ITU-T H.264 y de mediciones del hardware; **sin código ni datos de Samsung/Unisoc**. |
| `vsp/driver` | `WinsocVsp.sys`: enciende el VSP (compuerta del PMU), IOMMU propio, ejecuta trabajos, mantenimiento de caché, permisos para apps. |
| `vsp/mft` | `WinsocVspMft.dll`: decodificador H.264 de Media Foundation sobre el VSP (síncrono y asíncrono) + `mftest`. |
| `vsp/herramientas` | `vspdec` (decodifica un .h264 completo en la tablet), `vsppruebam`, `armar_h265.py` (cerebro HEVC en Python, laboratorio). |
| `video/` | Backend de video del UMD (DXVA / D3D11 Video). Aquí va el backend VSP. |

## Estado (dic-2026)

- H.264 en el VSP: I/P/B, pirámide de B, pesos explícitos, direct temporal, CRF, CAVLC/CABAC, matrices de escalado,
  open-GOP: **idéntico bit a bit a ffmpeg**. 1080p ≈ 11 ms por cuadro en el hardware (límite de ancho del VSP: 1920).
- MFT de Media Foundation: funciona cargado directamente (1080p ≈ 15 ms/cuadro con copia); Windows aún no lo elige solo.
- HEVC y VP9: registros, CABAC, listas de escalado, tablas de probabilidad y contadores descifrados; falta probar en hardware.
- Siguiente: backend VSP en `video/vdec.c` para DXVA (lo que usan Chrome/Edge/Steam).

## Reglas del proyecto

Nada que toque reguladores, voltajes o frecuencias de CPU. Nada de firmware, librerías ni datos de Samsung en este repo.
