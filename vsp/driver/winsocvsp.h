/* winsocvsp.h - interfaz entre el driver WinsocVsp (kernel) y el decodificador de usuario. */
#ifndef WINSOCVSP_H
#define WINSOCVSP_H

#define WINSOCVSP_NOMBRE L"\\\\.\\WinsocVsp"
#define VSP_IOCTL(n) CTL_CODE(FILE_DEVICE_UNKNOWN, 0x900 + (n), METHOD_BUFFERED, FILE_ANY_ACCESS)

/* Mapear un buffer de la app en el IOMMU del VSP. Entrada: VSP_MAPEO (va, largo). Salida: VSP_MAPEO (iova). */
#define IOCTL_VSP_MAPEAR     VSP_IOCTL(1)
/* Desmapear. Entrada: VSP_MAPEO (iova). */
#define IOCTL_VSP_DESMAPEAR  VSP_IOCTL(2)
/* Ejecutar un slice: escrituras + GO + esperar IRQ. Entrada: VSP_TRABAJO. Salida: ULONG int_raw. */
#define IOCTL_VSP_EJECUTAR   VSP_IOCTL(3)
/* Version / estado. Salida: VSP_INFO. */
#define IOCTL_VSP_INFO       VSP_IOCTL(4)
/* Mantenimiento de cache para memoria CON cache: op 1 = limpiar (la CPU escribio, el VSP va a leer),
 * op 2 = limpiar+invalidar (el VSP escribio, la CPU va a leer). Rango en IOVA. */
#define IOCTL_VSP_CACHE      VSP_IOCTL(5)
typedef struct { unsigned long iova; unsigned long largo; unsigned long op; } VSP_CACHE_OP;

typedef struct {
    unsigned long long va;      /* direccion en la app (entrada) */
    unsigned long      largo;   /* bytes (entrada) */
    unsigned long      iova;    /* direccion vista por el VSP (salida) */
} VSP_MAPEO;

#define VSP_MAX_ESCR 1400
typedef struct {
    unsigned long n;
    unsigned long frecuencia;   /* banderas (NUNCA frecuencias): bits 0-2 de prueba; VSP_B_ACUMULAR, VSP_B_CONTADORES */
    unsigned short off[VSP_MAX_ESCR];
    unsigned long  val[VSP_MAX_ESCR];
} VSP_TRABAJO;

/* v4: trabajos grandes (VP9 carga ~1700 escrituras de tablas por cuadro) y los contadores de VP9 */
#define IOCTL_VSP_EJECUTAR_G VSP_IOCTL(6)   /* entrada y salida: VSP_TRABAJO_G (la salida, 24 ULONG de diagnostico como IOCTL 3) */
#define IOCTL_VSP_CONTADORES VSP_IOCTL(7)   /* salida: VSP_NCONT ULONG leidos de 0x10000.. (conteos de simbolos de VP9) */
#define VSP_MAX_ESCR_G 4096
#define VSP_NCONT      3302
#define IOCTL_VSP_SONDA      VSP_IOCTL(8)   /* prueba del VAU: buffer propio fuera de la ventana */
typedef struct {
    unsigned long n;
    unsigned long frecuencia;   /* banderas de prueba (nunca frecuencias) */
    unsigned short off[VSP_MAX_ESCR_G];
    unsigned long  val[VSP_MAX_ESCR_G];
} VSP_TRABAJO_G;

typedef struct {
    unsigned long version;      /* version del driver */
    unsigned long encendido;    /* 1 si el dominio de energia esta prendido */
    unsigned long pwr_estado;   /* PMU+0xBC bits 15:8 */
    unsigned long irqs;         /* interrupciones atendidas */
    unsigned long timeouts;
    unsigned long tabla_ppn;    /* pagina fisica de la tabla del IOMMU */
} VSP_INFO;

/* Por IOCTL_VSP_EJECUTAR (el unico que deja pasar maliwddm, con su tamano fijo) para VP9:
 *  VSP_B_ACUMULAR: guardar las escrituras sin ejecutar; el siguiente EJECUTAR normal corre todo junto (hasta 4096).
 *  VSP_B_CONTADORES: no ejecuta; devuelve el trozo k = (banderas >> 10) & 1 de los contadores (VSP_NCONT_TROZO ULONG). */
#define VSP_B_ACUMULAR    0x100u
#define VSP_B_CONTADORES  0x200u
#define VSP_NCONT_TROZO   1651u
#endif
