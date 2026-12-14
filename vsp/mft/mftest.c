/* mftest.exe directo|sistema video.mp4 [salida.yuv [cada]]
 * directo: fuente MP4 de Media Foundation (comprimido) -> NUESTRO MFT (WinsocVspMft.dll, cargado a mano) -> NV12.
 * sistema: Source Reader de Windows decodificando a NV12 (Windows elige el decodificador, como un reproductor). */
#define COBJMACROS
#define CINTERFACE
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <initguid.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mftransform.h>
#include <mferror.h>
#include <dxgi.h>

DEFINE_GUID(CLSID_WinsocVspMft, 0x5e1b2c3a, 0x7d4f, 0x4a8b, 0x9c, 0x61, 0x0b, 0x57, 0xa1, 0x1c, 0x0d, 0xe5);
DEFINE_GUID(IID_IMFTransform, 0xbf94c121, 0x5b05, 0x4e6f, 0x80, 0x00, 0xba, 0x59, 0x89, 0x61, 0x41, 0x4d);
DEFINE_GUID(IID_IDXGIFactory1, 0x770aae78, 0xf26f, 0x4dba, 0xa8, 0x29, 0x25, 0x3c, 0x83, 0xd1, 0xb3, 0x87);
DEFINE_GUID(IID_IClassFactory, 0x00000001, 0, 0, 0xC0, 0, 0, 0, 0, 0, 0, 0x46);
DEFINE_GUID(IID_IMFSourceReader, 0x70ae66f2, 0xc809, 0x4e4f, 0x89, 0x15, 0xbd, 0xcb, 0x40, 0x6b, 0x79, 0x93);
void *memset(void *d, int c, size_t n) { volatile unsigned char *a = (volatile unsigned char *)d; while (n--) *a++ = (unsigned char)c; return d; }
void *memcpy(void *d, const void *s, size_t n) { volatile unsigned char *a = (volatile unsigned char *)d; const unsigned char *b = (const unsigned char *)s; while (n--) *a++ = *b++; return d; }
int memcmp(const void *a, const void *b, size_t n) { const unsigned char *x = (const unsigned char *)a, *y = (const unsigned char *)b; for (; n; n--, x++, y++) if (*x != *y) return *x - *y; return 0; }
int _fltused = 0;

static HANDLE out;
static void P(const char *s) { DWORD n = 0, w; while (s[n]) n++; WriteFile(out, s, n, &w, 0); }
static void D(long long v) { char b[24]; int i = 23; unsigned long long u = v < 0 ? -v : v; b[i] = 0; do { b[--i] = (char)('0' + u % 10); u /= 10; } while (u); if (v < 0) b[--i] = '-'; P(b + i); }
static void H(DWORD v) { char b[11]; int i; b[0] = '0'; b[1] = 'x'; for (i = 0; i < 8; i++) b[2 + i] = "0123456789ABCDEF"[(v >> (28 - 4 * i)) & 15]; b[10] = 0; P(b); }
static void Fallar(const char *m, HRESULT hr) { P("ERROR: "); P(m); P(" "); H((DWORD)hr); P("\r\n"); ExitProcess(1); }
static WCHAR *ArgW(WCHAR **c)
{
    WCHAR *s = *c, *r; while (*s == L' ') s++;
    if (*s == L'"') { r = ++s; while (*s && *s != L'"') s++; } else { r = s; while (*s && *s != L' ') s++; }
    if (*s) *s++ = 0; *c = s; return r;
}

static HANDLE fsal; static DWORD cada = 1, nout, nguard;
static void Guardar(IMFSample *s)
{
    IMFMediaBuffer *b; BYTE *p; DWORD n, w; LONGLONG t = 0;
    IMFSample_GetSampleTime(s, &t);
    if (fsal && (nout % cada) == 0 && SUCCEEDED(IMFSample_ConvertToContiguousBuffer(s, &b))) {
        if (SUCCEEDED(IMFMediaBuffer_Lock(b, &p, 0, &n))) { WriteFile(fsal, p, n, &w, 0); IMFMediaBuffer_Unlock(b); nguard++; }
        IMFMediaBuffer_Release(b);
    }
    if (nout < 3 || nout % 60 == 0) { P("  cuadro "); D(nout); P(" pts(ms) "); D(t / 10000); P("\r\n"); }
    nout++;
}

void mainCRTStartup(void)
{
    WCHAR *cl = GetCommandLineW(), *modo, *video, *sal, *c; IMFSourceReader *rd = 0; HRESULT hr; LONGLONG f0, f1, fr;
    IMFAttributes *at = 0; DWORD nin = 0;
    out = GetStdHandle((DWORD)-11);
    ArgW(&cl); modo = ArgW(&cl); video = ArgW(&cl); sal = ArgW(&cl); c = ArgW(&cl);
    if (*c) { cada = 0; while (*c >= L'0' && *c <= L'9') cada = cada * 10 + (*c++ - L'0'); if (!cada) cada = 1; }
    if (*sal) fsal = CreateFileW(sal, GENERIC_WRITE, 0, 0, CREATE_ALWAYS, 0, 0);
    if (fsal == INVALID_HANDLE_VALUE) fsal = 0;
    CoInitializeEx(0, COINIT_MULTITHREADED);
    if (FAILED(hr = MFStartup(MF_VERSION, 0))) Fallar("MFStartup", hr);
    QueryPerformanceFrequency((LARGE_INTEGER *)&fr);
    MFCreateAttributes(&at, 2);
    if (modo[0] == L'l') {          /* listar: decodificadores H.264 en el orden en que Windows los ofrece */
        MFT_REGISTER_TYPE_INFO in; IMFActivate **lista = 0; UINT32 n = 0, i; IMFPluginControl *pc = 0; CLSID c;
        in.guidMajorType = MFMediaType_Video; in.guidSubtype = MFVideoFormat_H264;
        if (SUCCEEDED(MFGetPluginControl(&pc)) && SUCCEEDED(IMFPluginControl_GetPreferredClsid(pc, MF_Plugin_Type_MFT, L"{34363248-0000-0010-8000-00AA00389B71}", &c))) { P("preferido segun Media Foundation: "); H(c.Data1); P("\r\n"); }
        else P("Media Foundation no reporta preferido para H.264\r\n");
        {   /* adaptadores DXGI: ID de fabricante y LUID (Windows asocia los MFT de hardware a la GPU) */
            IDXGIFactory1 *fa = 0; IDXGIAdapter1 *ad; UINT k;
            if (SUCCEEDED(CreateDXGIFactory1(&IID_IDXGIFactory1, (void **)&fa))) {
                for (k = 0; SUCCEEDED(IDXGIFactory1_EnumAdapters1(fa, k, &ad)); k++) {
                    DXGI_ADAPTER_DESC1 de; char a[130]; int j;
                    IDXGIAdapter1_GetDesc1(ad, &de);
                    for (j = 0; j < 128 && de.Description[j]; j++) a[j] = de.Description[j] < 128 ? (char)de.Description[j] : '?'; a[j] = 0;
                    P("adaptador "); D(k); P(": "); P(a); P("  VendorId "); H(de.VendorId); P(" DeviceId "); H(de.DeviceId);
                    P(" LUID "); H(de.AdapterLuid.HighPart); P(":"); H(de.AdapterLuid.LowPart); P(" flags "); H(de.Flags); P("\r\n");
                    IDXGIAdapter1_Release(ad);
                }
            }
        }
        {   /* 1) solo hardware, sin ordenar: ve Windows nuestro MFT? con que atributos? */
            IMFActivate **l2 = 0; UINT32 n2 = 0, j;
            hr = MFTEnumEx(MFT_CATEGORY_VIDEO_DECODER, MFT_ENUM_FLAG_HARDWARE, &in, 0, &l2, &n2);
            P("solo HARDWARE sin ordenar: "); H((DWORD)hr); P(" -> "); D(n2); P("\r\n");
            for (j = 0; j < n2; j++) {
                UINT32 na = 0, a; IMFActivate_GetCount(l2[j], &na); P("  atributos: "); D(na); P("\r\n");
                for (a = 0; a < na; a++) { GUID g; PROPVARIANT v; v.vt = 0; IMFActivate_GetItemByIndex(l2[j], a, &g, &v);
                    P("    "); H(g.Data1); P(" tipo "); D(v.vt); if (v.vt == 19) { P(" = "); H(v.ulVal); } P("\r\n"); }
            }
            /* 2) solo hardware, ordenado y filtrado */
            hr = MFTEnumEx(MFT_CATEGORY_VIDEO_DECODER, MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_SORTANDFILTER, &in, 0, &l2, &n2);
            P("solo HARDWARE ordenado: "); H((DWORD)hr); P(" -> "); D(n2); P("\r\n");
        }
        hr = MFTEnumEx(MFT_CATEGORY_VIDEO_DECODER, MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_ASYNCMFT | MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_SORTANDFILTER, &in, 0, &lista, &n);
        P("(ordenado como un reproductor)\r\n");
        P("MFTEnumEx "); H((DWORD)hr); P(" -> "); D(n); P(" decodificadores:\r\n");
        for (i = 0; i < n; i++) {
            WCHAR *nom = 0; UINT32 l; GUID g; DWORD w;
            IMFActivate_GetGUID(lista[i], &MFT_TRANSFORM_CLSID_Attribute, &g);
            P("  "); D(i); P(": "); H(g.Data1); P("  ");
            if (SUCCEEDED(IMFActivate_GetAllocatedString(lista[i], &MFT_FRIENDLY_NAME_Attribute, &nom, &l))) { char a[200]; UINT32 j; for (j = 0; j < l && j < 199; j++) a[j] = nom[j] < 128 ? (char)nom[j] : '?'; a[j] = 0; P(a); }
            { UINT32 f = 0, me = 0; IMFActivate_GetUINT32(lista[i], &MF_TRANSFORM_FLAGS_Attribute, &f); P("  flags "); H(f);
              P(SUCCEEDED(IMFActivate_GetUINT32(lista[i], &MFT_CODEC_MERIT_Attribute, &me)) ? "  merito " : "  sin merito "); H(me); }
            P("\r\n");
        }
        ExitProcess(0);
    }
    if (modo[0] == L's') { IMFAttributes_SetUINT32(at, &MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, TRUE); }   /* como los reproductores */
    if (modo[0] == L's' && modo[1] == L'b') {   /* "sb": sistema bloqueando (solo en este proceso) el decodificador de Microsoft */
        IMFPluginControl *pc = 0; static const CLSID ms = { 0x62ce7e72, 0x4c71, 0x4d20, { 0xb1, 0x5d, 0x45, 0x28, 0x31, 0xa8, 0x7d, 0x9d } };
        if (SUCCEEDED(MFGetPluginControl(&pc))) { hr = IMFPluginControl_SetDisabled(pc, MF_Plugin_Type_MFT, &ms, TRUE); P("bloqueado el de Microsoft en este proceso: "); H((DWORD)hr); P("\r\n"); }
    }
    if (FAILED(hr = MFCreateSourceReaderFromURL(video, at, &rd))) Fallar("MFCreateSourceReaderFromURL", hr);
    IMFSourceReader_SetStreamSelection(rd, MF_SOURCE_READER_ALL_STREAMS, FALSE);
    IMFSourceReader_SetStreamSelection(rd, MF_SOURCE_READER_FIRST_VIDEO_STREAM, TRUE);
    if (modo[0] == L's') {
        IMFMediaType *mt; MFCreateMediaType(&mt);
        IMFMediaType_SetGUID(mt, &MF_MT_MAJOR_TYPE, &MFMediaType_Video); IMFMediaType_SetGUID(mt, &MF_MT_SUBTYPE, &MFVideoFormat_NV12);
        if (FAILED(hr = IMFSourceReader_SetCurrentMediaType(rd, MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, mt))) Fallar("SetCurrentMediaType NV12 (Windows no encontro decodificador)", hr);
        P("modo sistema: Windows eligio el decodificador\r\n");
        QueryPerformanceCounter((LARGE_INTEGER *)&f0);
        for (;;) {
            DWORD idx, fl; LONGLONG ts; IMFSample *s = 0;
            if (FAILED(hr = IMFSourceReader_ReadSample(rd, MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, &idx, &fl, &ts, &s))) Fallar("ReadSample", hr);
            if (s) { Guardar(s); IMFSample_Release(s); }
            if (fl & MF_SOURCE_READERF_ENDOFSTREAM) break;
        }
    } else {
        HMODULE dll = LoadLibraryW(L"WinsocVspMft.dll"); IClassFactory *cf; IMFTransform *t; IMFMediaType *tin, *tout; MFT_OUTPUT_DATA_BUFFER ob; DWORD st;
        HRESULT (STDAPICALLTYPE *gco)(REFCLSID, REFIID, void **);
        if (!dll) Fallar("LoadLibrary WinsocVspMft.dll", GetLastError());
        gco = (void *)GetProcAddress(dll, "DllGetClassObject");
        if (FAILED(hr = gco(&CLSID_WinsocVspMft, &IID_IClassFactory, (void **)&cf))) Fallar("DllGetClassObject", hr);
        if (FAILED(hr = IClassFactory_CreateInstance(cf, 0, &IID_IMFTransform, (void **)&t))) Fallar("CreateInstance", hr);
        if (FAILED(hr = IMFSourceReader_GetCurrentMediaType(rd, MF_SOURCE_READER_FIRST_VIDEO_STREAM, &tin))) Fallar("tipo nativo", hr);
        if (FAILED(hr = IMFTransform_SetInputType(t, 0, tin, 0))) Fallar("SetInputType (MFT no acepta este video)", hr);
        if (FAILED(hr = IMFTransform_GetOutputAvailableType(t, 0, 0, &tout))) Fallar("GetOutputAvailableType", hr);
        if (FAILED(hr = IMFTransform_SetOutputType(t, 0, tout, 0))) Fallar("SetOutputType", hr);
        P("modo directo: nuestro MFT cargado\r\n");
        QueryPerformanceCounter((LARGE_INTEGER *)&f0);
        for (;;) {
            DWORD idx, fl; LONGLONG ts; IMFSample *s = 0; int fin;
            if (FAILED(hr = IMFSourceReader_ReadSample(rd, MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, &idx, &fl, &ts, &s))) Fallar("ReadSample", hr);
            fin = (fl & MF_SOURCE_READERF_ENDOFSTREAM) != 0;
            if (s) {
                while ((hr = IMFTransform_ProcessInput(t, 0, s, 0)) == MF_E_NOTACCEPTING) {
                    memset(&ob, 0, sizeof ob);
                    if (FAILED(IMFTransform_ProcessOutput(t, 0, 1, &ob, &st))) break;
                    Guardar(ob.pSample); IMFSample_Release(ob.pSample);
                }
                if (FAILED(hr)) Fallar("ProcessInput", hr);
                IMFSample_Release(s); nin++;
            }
            for (;;) { memset(&ob, 0, sizeof ob); if (FAILED(IMFTransform_ProcessOutput(t, 0, 1, &ob, &st))) break; Guardar(ob.pSample); IMFSample_Release(ob.pSample); }
            if (fin) break;
        }
        IMFTransform_ProcessMessage(t, MFT_MESSAGE_COMMAND_DRAIN, 0);
        for (;;) { memset(&ob, 0, sizeof ob); if (FAILED(IMFTransform_ProcessOutput(t, 0, 1, &ob, &st))) break; Guardar(ob.pSample); IMFSample_Release(ob.pSample); }
        IMFTransform_Release(t);
    }
    QueryPerformanceCounter((LARGE_INTEGER *)&f1);
    if (fsal) CloseHandle(fsal);
    P("cuadros "); D(nout); P(" (guardados "); D(nguard); P("), muestras de entrada "); D(nin);
    P(", promedio "); D(nout ? (f1 - f0) * 1000000 / fr / nout : 0); P(" us por cuadro, total "); D((f1 - f0) * 1000 / fr); P(" ms\r\n");
    ExitProcess(0);
}
