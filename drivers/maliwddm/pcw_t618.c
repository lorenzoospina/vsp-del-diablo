// SPDX-License-Identifier: GPL-2.0
/* T618 (WINSOC): sin contadores de rendimiento (pcw.c necesita el header que genera ctrpp). */
#include "maliwddm.h"
void MwPcwInit(void) {}
void MwPcwExit(void) {}
void MwPcwAttach(MW_ADAPTER *A) { UNREFERENCED_PARAMETER(A); }
void MwPcwDetach(MW_ADAPTER *A) { UNREFERENCED_PARAMETER(A); }
