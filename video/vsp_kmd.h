/*
 * vsp_kmd.h - Las llamadas del backend VSP (video/vdec_vsp.c) a traves de maliwddm. Proyecto WINSOC.
 *
 * El proceso de GPU de Chrome/Edge (integridad baja, token restringido) no puede abrir \\.\WinsocVsp. Por eso el
 * UMD manda cada llamada a maliwddm en un escape privado (MW_ESCAPE_VSP_CALL) sobre un dispositivo D3D propio, y
 * maliwddm (drivers/maliwddm/vspproxy.c) la hace de kernel a kernel en una sesion de WinsocVsp.sys que abre para
 * ese dispositivo. WinsocVsp es exclusivo (un handle a la vez): la sesion se abre con la primera llamada y se
 * cierra con VSP_KMD_CLOSE (al destruir el decodificador) o al irse el dispositivo.
 *
 * Compartido por video/vdec_vsp.c y maliwddm. C plano, sin biblioteca de C.
 * SPDX-License-Identifier: GPL-2.0-only
 */
#ifndef VSP_KMD_H
#define VSP_KMD_H

#define MW_ESCAPE_VSP_CALL      11

#define VSP_KMD_VERSION         1
#define VSP_KMD_MAGIC           0x50535657u     /* "WVSP" */

/* Ioctl: estos dos los responde maliwddm; los demas son IOCTL_VSP_* de WinsocVsp. */
#define VSP_KMD_PROBE           0u              /* sin llamada: VSP_KMD_INFO en Data; sin dispositivo */
#define VSP_KMD_CLOSE           1u              /* cerrar la sesion del dispositivo (suelta el VSP) */

/* Los IOCTL de WinsocVsp (vsp/driver/winsocvsp.h): CTL_CODE(FILE_DEVICE_UNKNOWN, 0x900 + n, METHOD_BUFFERED, ANY) */
#define VSP_KMD_IOCTL(n)        ((0x22u << 16) | ((0x900u + (n)) << 2))
#define VSP_KMD_MAPEAR          VSP_KMD_IOCTL(1)
#define VSP_KMD_EJECUTAR        VSP_KMD_IOCTL(3)
#define VSP_KMD_INFO_IOCTL      VSP_KMD_IOCTL(4)
#define VSP_KMD_CACHE           VSP_KMD_IOCTL(5)

/* tamanos exactos de cada llamada (los de winsocvsp.h) */
#define VSP_KMD_MAPEO_SIZE      16u             /* va (8), largo (4), iova (4) */
#define VSP_KMD_CACHE_SIZE      12u
#define VSP_KMD_INFO_SIZE       20u
#define VSP_KMD_ESCR            1400u
#define VSP_KMD_TRABAJO_SIZE    (8u + VSP_KMD_ESCR * 2u + VSP_KMD_ESCR * 4u)   /* 8408 */

#define VSP_KMD_DATA            8416u           /* >= VSP_KMD_TRABAJO_SIZE, multiplo de 8 */

typedef struct VSP_KMD_CALL {
    unsigned int Code;          /* MW_ESCAPE_VSP_CALL */
    unsigned int Version;       /* VSP_KMD_VERSION */
    unsigned int Ioctl;
    unsigned int InSize;
    unsigned int OutSize;
    unsigned int Returned;      /* salida */
    int Status;                 /* salida: NTSTATUS de la llamada */
    unsigned int Magic;         /* salida: VSP_KMD_MAGIC */
    unsigned long long Data[VSP_KMD_DATA / 8];
} VSP_KMD_CALL;

typedef struct VSP_KMD_INFO {
    unsigned int On;            /* el camino esta prendido (UmdVsp, 1 por defecto en la T618) */
    unsigned int Sesion;        /* 1 si algun dispositivo tiene el VSP ahora */
    unsigned int SesionesHechas;
    unsigned int Llamadas;
    unsigned int Trabajos;      /* IOCTL_VSP_EJECUTAR hechos por este camino */
    unsigned int Rechazos;
    int UltimoStatus;
    unsigned int UltimoPid;
} VSP_KMD_INFO;

/* 0 si la llamada es de las permitidas y con los tamanos exactos. */
static inline int vsp_kmd_check(const VSP_KMD_CALL *c, unsigned int size, int with_device)
{
    if (size < sizeof(VSP_KMD_CALL) || c->Code != MW_ESCAPE_VSP_CALL || c->Version != VSP_KMD_VERSION)
        return 1;
    if (c->Ioctl == VSP_KMD_PROBE)
        return 0;
    if (!with_device)
        return 2;
    switch (c->Ioctl) {
    case VSP_KMD_CLOSE:
        return 0;
    case VSP_KMD_MAPEAR:
        return c->InSize == VSP_KMD_MAPEO_SIZE && c->OutSize == VSP_KMD_MAPEO_SIZE ? 0 : 3;
    case VSP_KMD_EJECUTAR:
        return c->InSize == VSP_KMD_TRABAJO_SIZE && c->OutSize == VSP_KMD_TRABAJO_SIZE ? 0 : 3;
    case VSP_KMD_CACHE:
        return c->InSize == VSP_KMD_CACHE_SIZE && c->OutSize == 0 ? 0 : 3;
    case VSP_KMD_INFO_IOCTL:
        return c->InSize == 0 && c->OutSize == VSP_KMD_INFO_SIZE ? 0 : 3;
    }
    return 4;
}

#endif
