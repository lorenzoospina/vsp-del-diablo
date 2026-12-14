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
    unsigned long frecuencia;   /* 0 = 256 MHz, 1 = 307.2, 2 = 384 */
    unsigned short off[VSP_MAX_ESCR];
    unsigned long  val[VSP_MAX_ESCR];
} VSP_TRABAJO;

typedef struct {
    unsigned long version;      /* version del driver */
    unsigned long encendido;    /* 1 si el dominio de energia esta prendido */
    unsigned long pwr_estado;   /* PMU+0xBC bits 15:8 */
    unsigned long irqs;         /* interrupciones atendidas */
    unsigned long timeouts;
} VSP_INFO;

#endif
