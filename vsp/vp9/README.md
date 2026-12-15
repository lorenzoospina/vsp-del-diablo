# VP9 en el VSP (Unisoc T618) - en progreso

- `armar_vp9.py`: arma, desde la cabecera y el FRAME_CONTEXT de un cuadro (formato de libvpx 1.3), las tres tablas
  que la CPU carga en el VSP (probabilidades 0x3000-0x37FF + 0x2800-0x2F3F, escaneos 0x4000-0x4BDF) y los registros
  de configuracion (1020, 1024, 103C, 1048, 1180, 1200-123C, cuantizacion, referencias).
- `vp9_publico.json`: tablas publicas de libvpx 1.3 (licencia BSD): cuantizacion, probabilidades de cuadro clave, escaneos.

Estado (14-dic-2026): un cuadro clave decodificado por el VSP real identico a ffmpeg; el armador reproduce 1575 registros
y 62496 palabras de tablas en 36 cuadros de prueba sin diferencias. Falta: direcciones y BSM por tile, referencias,
adaptacion de probabilidades con los contadores del hardware, version en C y el puente DXVA.
