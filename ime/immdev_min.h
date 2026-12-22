/* Minimal IME DDK declarations (the parts of immdev.h that mingw-w64 does not ship).
 * Layouts are the documented Windows IMM32 ABI. */
#ifndef XIVIME_IMMDEV_MIN_H
#define XIVIME_IMMDEV_MIN_H

#include <windows.h>
#include <imm.h>

typedef struct
{
    HWND hWnd;
    BOOL fOpen;
    POINT ptStatusWndPos;
    POINT ptSoftKbdPos;
    DWORD fdwConversion;
    DWORD fdwSentence;
    union
    {
        LOGFONTA A;
        LOGFONTW W;
    } lfFont;
    COMPOSITIONFORM cfCompForm;
    CANDIDATEFORM cfCandForm[4];
    HIMCC hCompStr;
    HIMCC hCandInfo;
    HIMCC hGuideLine;
    HIMCC hPrivate;
    DWORD dwNumMsgBuf;
    HIMCC hMsgBuf;
    DWORD fdwInit;
    DWORD dwReserve[3];
} XIM_INPUTCONTEXT;

typedef struct
{
    DWORD dwPrivateDataSize;
    DWORD fdwProperty;
    DWORD fdwConversionCaps;
    DWORD fdwSentenceCaps;
    DWORD fdwUICaps;
    DWORD fdwSCSCaps;
    DWORD fdwSelectCaps;
} XIM_IMEINFO;

typedef struct
{
    DWORD dwSize;
    DWORD dwCompReadAttrLen;
    DWORD dwCompReadAttrOffset;
    DWORD dwCompReadClauseLen;
    DWORD dwCompReadClauseOffset;
    DWORD dwCompReadStrLen;
    DWORD dwCompReadStrOffset;
    DWORD dwCompAttrLen;
    DWORD dwCompAttrOffset;
    DWORD dwCompClauseLen;
    DWORD dwCompClauseOffset;
    DWORD dwCompStrLen;
    DWORD dwCompStrOffset;
    DWORD dwCursorPos;
    DWORD dwDeltaStart;
    DWORD dwResultReadClauseLen;
    DWORD dwResultReadClauseOffset;
    DWORD dwResultReadStrLen;
    DWORD dwResultReadStrOffset;
    DWORD dwResultClauseLen;
    DWORD dwResultClauseOffset;
    DWORD dwResultStrLen;
    DWORD dwResultStrOffset;
    DWORD dwPrivateSize;
    DWORD dwPrivateOffset;
} XIM_COMPOSITIONSTRING;

typedef struct
{
    DWORD dwSize;
    DWORD dwCount;
    DWORD dwOffset[32];
    DWORD dwPrivateSize;
    DWORD dwPrivateOffset;
} XIM_CANDIDATEINFO;

typedef struct
{
    UINT message;
    WPARAM wParam;
    LPARAM lParam;
} XIM_TRANSMSG;

typedef struct
{
    UINT uMsgCount;
    XIM_TRANSMSG TransMsg[1];
} XIM_TRANSMSGLIST;

XIM_INPUTCONTEXT *WINAPI ImmLockIMC( HIMC );
BOOL WINAPI ImmUnlockIMC( HIMC );
HIMCC WINAPI ImmCreateIMCC( DWORD );
HIMCC WINAPI ImmReSizeIMCC( HIMCC, DWORD );
void *WINAPI ImmLockIMCC( HIMCC );
BOOL WINAPI ImmUnlockIMCC( HIMCC );
DWORD WINAPI ImmGetIMCCSize( HIMCC );
BOOL WINAPI ImmGenerateMessage( HIMC );

#ifndef IMMGWL_IMC
#define IMMGWL_IMC 0
#define IMMGWL_PRIVATE (sizeof(LONG_PTR))
#endif
#ifndef CS_IME
#define CS_IME 0x00010000
#endif
#ifndef NI_CONTEXTUPDATED
#define NI_CONTEXTUPDATED 0x0003
#endif
#ifndef IMC_SETOPENSTATUS
#define IMC_SETOPENSTATUS 0x0006
#endif
#ifndef VK_DBE_SBCSCHAR
#define VK_DBE_SBCSCHAR 0xF3
#define VK_DBE_DBCSCHAR 0xF4
#endif

#endif
