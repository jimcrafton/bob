/* A small C header for bobimport's tests (tests/importTests.cpp): one of each case
   it binds or deliberately leaves out. Self-contained, so no SDK is needed. */
#ifndef BOB_SAMPLE_H
#define BOB_SAMPLE_H

typedef unsigned long DWORD;
typedef int BOOL;
typedef unsigned short WCHAR;
typedef const WCHAR* LPCWSTR;
typedef void* HANDLE;
typedef void* LPVOID;

struct HWND__ {
    int unused;
};
typedef struct HWND__* HWND;

struct HINSTANCE__ {
    int unused;
};
typedef struct HINSTANCE__* HINSTANCE;
typedef HINSTANCE HMODULE;

typedef long long (*WNDPROC)(HWND window, unsigned int message, unsigned long long wParam, long long lParam);

typedef struct tagPOINT {
    long x;
    long y;
} POINT, *LPPOINT;

typedef struct tagWINDOW_INFO {
    DWORD cbSize;
    HWND hwnd;
    POINT origin;
    WNDPROC lpfnProc;
    WCHAR title[32];
    LPCWSTR lpszName;
} WINDOW_INFO;

#pragma pack(push, 1)
typedef struct tagPACKED {
    unsigned char tag;
    DWORD value;
} PACKED;
#pragma pack(pop)

typedef union tagVALUE {
    long long integer;
    double real;
} VALUE;

/* Shaped like LARGE_INTEGER: a nameless struct, its named twin, and the whole. */
typedef union _QUAD {
    struct {
        DWORD LowPart;
        long HighPart;
    };
    struct {
        DWORD LowPart;
        long HighPart;
    } u;
    long long QuadPart;
} QUAD;

typedef struct tagFLAGS {
    unsigned int ready : 1;
    unsigned int count : 7;
} FLAGS;

typedef enum tagCOLOR {
    COLOR_RED = 1,
    COLOR_GREEN = 2,
    COLOR_BIG = 300
} COLOR;

#define SAMPLE_COUNT 42
#define SAMPLE_NEGATIVE ((int)0x80000000)
#define SAMPLE_UNSIGNED 0xFFFFFFFFu
#define SAMPLE_RATIO 1.5
#define SAMPLE_HANDLE ((HANDLE)(long long)-1)
#define SAMPLE_MACRO(x) ((x) + 1)

BOOL SampleMove(HWND hWnd, const POINT* lpPoint, DWORD dwFlags);
HWND SampleCreate(LPCWSTR lpszClassName, WNDPROC lpfnWndProc, LPVOID lpParam);
DWORD SampleCount(void);
COLOR SampleColor(COLOR color);
long long SampleStore(VALUE value);
int SamplePrint(const char* format, ...);
void SampleFill(WINDOW_INFO* info, PACKED* packed);
HMODULE SampleModule(HINSTANCE hInstance, HANDLE hFile);
int SampleLog(const char* text, const unsigned char* data, const unsigned short* words);
HANDLE SampleLoad(HINSTANCE hInstance, LPCWSTR lpName);

#endif
