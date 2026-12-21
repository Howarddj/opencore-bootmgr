/* ui.h - what the main screen shows, built by BootMgr.c and drawn by the text UI or the graphical one (gui.c). */
#ifndef BOOTMGR_UI_H
#define BOOTMGR_UI_H
#include <efi.h>
#include <efilib.h>

#define VMAXROWS 128
typedef struct {
    CHAR16 Pos[8], Entry[12], Desc[80], Dev[120], Tag[24];
    UINT8 Cat;                                  /* CAT_*: icon and colour of the row */
    BOOLEAN On, InOrder, Missing, Cur, Next, OC;
} VROW;

typedef struct {
    VROW Row[VMAXROWS];
    UINT32 NRows, NOrd, Sel;
    CHAR16 Info[200];                           /* BootCurrent / BootNext / OpenCore version */
    CHAR16 Path[512];                           /* full device path of the selected entry */
    CHAR16 Status[160];                         /* warning (red) */
    CHAR16 Msg[160];                            /* last action (green, or neutral) */
    UINT8 MsgKind;                              /* 0 neutral, 1 ok, 2 error */
    BOOLEAN CanUp, CanDown, CanToggle, CanBoot, HasSel, SelOn, SelInOrder, SelNext, CanEdit;
} VIEW;

enum { CAT_OTHER, CAT_OC, CAT_WIN, CAT_OS, CAT_SHELL, CAT_DISK, CAT_USB, CAT_NET };
enum { THEME_DARK = 1, THEME_LIGHT = 2 };

/* gui.c */
BOOLEAN GuiInit(BOOLEAN wantPointer, UINT32 theme);
VOID GuiDone(VOID);
VOID GuiDraw(VIEW *v);
EFI_INPUT_KEY GuiKey(VOID);                          /* keys, and clicks turned into the same keys */
VOID GuiNote(CHAR16 *title, CHAR16 *text, BOOLEAN warn);
BOOLEAN GuiAsk(CHAR16 *title, CHAR16 *text, BOOLEAN warn);
BOOLEAN GuiInput(CHAR16 *title, CHAR16 *text, CHAR16 *buf, UINTN max);
int GuiChoose(CHAR16 *title, CHAR16 *text, CHAR16 **items, UINTN n, UINTN def);
UINT32 GuiClickRow(VOID);                            /* after UI_ROW / UI_TOG / UI_DRAG: the row that was clicked */
UINT32 GuiDragTo(VOID);                              /* after UI_DRAG: the position it was dropped on */
VOID GuiPointerInfo(CHAR16 *out, UINTN size);

/* synthetic scan codes GuiKey returns for clicks that aren't a key */
#define UI_ROW  0x7F01
#define UI_TOG  0x7F02      /* the on/off switch of a row was clicked */
#define UI_DRAG 0x7F03      /* a segment of the boot-order strip was dragged to a new place */
#define UI_BAR  0x7F04      /* internal */
#endif
