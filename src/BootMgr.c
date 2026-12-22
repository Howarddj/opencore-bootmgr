/*
 * BootMgr.efi - EFI boot option manager, built to run as an OpenCore "Tool".
 *
 * Lists, reorders, enables/disables, renames, deletes and creates UEFI
 * Boot#### load options, sets BootNext, boots an entry directly, and can
 * back up / restore the whole boot configuration to a file on the ESP.
 *
 * Built with gnu-efi. MIT licensed.
 */
#include "ui.h"

#define VERSION_STR  L"0.2.3"
#define MAXE         128
#define MAXITEMS     400
#define DESC_MAX     80

#ifndef LOAD_OPTION_ACTIVE
#define LOAD_OPTION_ACTIVE 0x00000001
#endif

#define VAR_ATTR (EFI_VARIABLE_NON_VOLATILE | EFI_VARIABLE_BOOTSERVICE_ACCESS | EFI_VARIABLE_RUNTIME_ACCESS)

#define A_NORMAL (EFI_LIGHTGRAY | EFI_BACKGROUND_BLACK)
#define A_TITLE  (EFI_WHITE | EFI_BACKGROUND_BLUE)
#define A_SEL    (EFI_BLACK | EFI_BACKGROUND_LIGHTGRAY)
#define A_DIM    (EFI_DARKGRAY | EFI_BACKGROUND_BLACK)
#define A_OC     (EFI_YELLOW | EFI_BACKGROUND_BLACK)
#define A_OK     (EFI_LIGHTGREEN | EFI_BACKGROUND_BLACK)
#define A_ERR    (EFI_LIGHTRED | EFI_BACKGROUND_BLACK)
#define A_KEYS   (EFI_LIGHTCYAN | EFI_BACKGROUND_BLACK)

#define SC_UP   0x01
#define SC_DOWN 0x02
#define SC_HOME 0x05
#define SC_END  0x06
#define SC_DEL  0x08
#define SC_PGUP 0x09
#define SC_PGDN 0x0A
#define SC_ESC  0x17

static EFI_GUID gGlobal = { 0x8BE4DF61, 0x93CA, 0x11d2, { 0xAA, 0x0D, 0x00, 0xE0, 0x98, 0x03, 0x2B, 0x8C } };
static EFI_GUID gOcVendor = { 0x4D1FDA02, 0x38C7, 0x4A6A, { 0x9C, 0xC6, 0x4B, 0xCC, 0xA8, 0xB3, 0x01, 0x02 } };

static EFI_HANDLE gImage;
static UINTN Sel;
static UINTN Cols = 80, Rows = 25;

/* ------------------------------------------------------------------ */
/* Console helpers                                                     */
/* ------------------------------------------------------------------ */

static void SetupConsole(void)
{
    UINTN c = 80, r = 25;
    if (!EFI_ERROR(uefi_call_wrapper(ST->ConOut->QueryMode, 4, ST->ConOut, ST->ConOut->Mode->Mode, &c, &r))) {
        Cols = c; Rows = r;
    }
    if (Cols > 400) Cols = 400;
    if (Rows < 16) Rows = 16;
    uefi_call_wrapper(ST->ConOut->EnableCursor, 2, ST->ConOut, FALSE);
}

static void At(UINTN row, UINTN attr, CHAR16 *s)
{
    CHAR16 buf[512];
    UINTN w = Cols - 1, i = 0;
    if (w > 500) w = 500;
    for (; s[i] && i < w; i++) buf[i] = s[i];
    for (; i < w; i++) buf[i] = L' ';
    buf[w] = 0;
    uefi_call_wrapper(ST->ConOut->SetCursorPosition, 3, ST->ConOut, 0, row);
    uefi_call_wrapper(ST->ConOut->SetAttribute, 2, ST->ConOut, attr);
    uefi_call_wrapper(ST->ConOut->OutputString, 2, ST->ConOut, buf);
}

static void ClearAll(void)
{
    uefi_call_wrapper(ST->ConOut->SetAttribute, 2, ST->ConOut, A_NORMAL);
    uefi_call_wrapper(ST->ConOut->ClearScreen, 1, ST->ConOut);
}

static EFI_INPUT_KEY GetKey(void)
{
    EFI_INPUT_KEY k;
    UINTN idx;
    for (;;) {
        uefi_call_wrapper(BS->WaitForEvent, 3, 1, &ST->ConIn->WaitForKey, &idx);
        if (!EFI_ERROR(uefi_call_wrapper(ST->ConIn->ReadKeyStroke, 2, ST->ConIn, &k)))
            return k;
    }
}

static BOOLEAN Gfx, gNoMouse, gGuiOk;
static UINT32 gTheme;
static VIEW *Vw;
static CHAR16 gOcVer[64];
static EFI_INPUT_KEY Key(void) { return Gfx ? GuiKey() : GetKey(); }
static void Cls(void) { if (!Gfx) ClearAll(); }

/* append s to dst at *pos, padded/truncated to width (0 = natural length) */
static void Put(CHAR16 *dst, UINTN *pos, CHAR16 *s, UINTN width)
{
    UINTN i = 0;
    for (; s[i] && (!width || i < width); i++) dst[(*pos)++] = s[i];
    for (; width && i < width; i++) dst[(*pos)++] = L' ';
    dst[*pos] = 0;
}

static void Hex4(UINT16 v, CHAR16 *out)
{
    static const CHAR16 d[] = L"0123456789ABCDEF";
    out[0] = d[(v >> 12) & 15]; out[1] = d[(v >> 8) & 15];
    out[2] = d[(v >> 4) & 15];  out[3] = d[v & 15];
    out[4] = 0;
}

static CHAR16 Up(CHAR16 c) { return (c >= L'a' && c <= L'z') ? c - 32 : c; }

static BOOLEAN ContainsCI(CHAR16 *hay, CHAR16 *needle)
{
    UINTN nl = StrLen(needle), hl = StrLen(hay), i, j;
    if (!nl) return TRUE;
    for (i = 0; i + nl <= hl; i++) {
        for (j = 0; j < nl; j++)
            if (Up(hay[i + j]) != Up(needle[j])) break;
        if (j == nl) return TRUE;
    }
    return FALSE;
}

static BOOLEAN EndsWithEfi(CHAR16 *s)
{
    UINTN l = StrLen(s);
    return l > 4 && s[l - 4] == L'.' && Up(s[l - 3]) == L'E' && Up(s[l - 2]) == L'F' && Up(s[l - 1]) == L'I';
}

/* ------------------------------------------------------------------ */
/* NVRAM helpers                                                       */
/* ------------------------------------------------------------------ */

static void *GetVar(CHAR16 *name, EFI_GUID *g, UINTN *size)
{
    UINTN sz = 0;
    UINT32 a;
    EFI_STATUS st = uefi_call_wrapper(RT->GetVariable, 5, name, g, &a, &sz, NULL);
    void *buf;
    if (st != EFI_BUFFER_TOO_SMALL || sz == 0) return NULL;
    buf = AllocatePool(sz);
    if (!buf) return NULL;
    st = uefi_call_wrapper(RT->GetVariable, 5, name, g, &a, &sz, buf);
    if (EFI_ERROR(st)) { FreePool(buf); return NULL; }
    if (size) *size = sz;
    return buf;
}

static EFI_STATUS SetBootVar(UINT16 num, void *data, UINTN size)
{
    CHAR16 name[16] = L"Boot";
    Hex4(num, name + 4);
    return uefi_call_wrapper(RT->SetVariable, 5, name, &gGlobal, size ? VAR_ATTR : 0, size, data);
}

/* ------------------------------------------------------------------ */
/* Boot entries                                                        */
/* ------------------------------------------------------------------ */

typedef struct {
    UINT16   num;
    BOOLEAN  inOrder, missing, isOC;
    UINT8   *raw;
    UINTN    size;
    UINT32   attr;
    CHAR16   desc[DESC_MAX];
    UINTN    dpOff, dpLen, optOff;
    CHAR16  *pathStr;
} ENT;

static ENT   E[MAXE];
static UINTN N, NOrd;
static UINT16 BootNextV, BootCurrentV;
static BOOLEAN HasNext, HasCurrent;

static void FreeEnts(void)
{
    UINTN i;
    for (i = 0; i < N; i++) {
        if (E[i].raw) FreePool(E[i].raw);
        if (E[i].pathStr) FreePool(E[i].pathStr);
    }
    ZeroMem(E, sizeof(E));
    N = NOrd = 0;
}

static void Parse(ENT *e)
{
    UINTN maxc, l = 0, i;
    CHAR16 *d;
    UINT16 fl;
    e->dpOff = e->dpLen = 0;
    e->optOff = e->size;
    e->attr = 0;
    if (!e->raw || e->size < 8) { StrCpy(e->desc, L"<invalid entry>"); return; }
    e->attr = *(UINT32 *)e->raw;
    fl = *(UINT16 *)(e->raw + 4);
    d = (CHAR16 *)(e->raw + 6);
    maxc = (e->size - 6) / 2;
    while (l < maxc && d[l]) l++;
    if (l >= maxc) { StrCpy(e->desc, L"<invalid entry>"); return; }
    for (i = 0; i < l && i < DESC_MAX - 1; i++) e->desc[i] = d[i];
    e->desc[i] = 0;
    e->dpOff = 6 + (l + 1) * 2;
    if (e->dpOff + fl > e->size) { e->dpOff = 0; StrCpy(e->desc, L"<invalid entry>"); return; }
    e->dpLen = fl;
    e->optOff = e->dpOff + fl;
    if (fl >= sizeof(EFI_DEVICE_PATH)) {
        EFI_DEVICE_PATH *dp = AllocatePool(fl);
        if (dp) {
            CopyMem(dp, e->raw + e->dpOff, fl);
            e->pathStr = DevicePathToStr(dp);
            FreePool(dp);
        }
    }
    e->isOC = ContainsCI(e->desc, L"OpenCore") ||
              (e->pathStr && (ContainsCI(e->pathStr, L"\\EFI\\OC\\") || ContainsCI(e->pathStr, L"OpenCore")));
}

static BOOLEAN HaveNum(UINT16 n)
{
    UINTN i;
    for (i = 0; i < N; i++) if (E[i].num == n) return TRUE;
    return FALSE;
}

static void AddEnt(UINT16 num, BOOLEAN inOrder)
{
    CHAR16 name[16] = L"Boot";
    ENT *e;
    if (N >= MAXE || HaveNum(num)) return;
    e = &E[N++];
    e->num = num;
    e->inOrder = inOrder;
    Hex4(num, name + 4);
    e->raw = GetVar(name, &gGlobal, &e->size);
    if (!e->raw) {
        e->missing = TRUE;
        StrCpy(e->desc, L"<variable missing - listed in BootOrder only>");
        return;
    }
    Parse(e);
}

static BOOLEAN ParseBootName(CHAR16 *n, UINT16 *out)
{
    UINTN i;
    UINT16 v = 0;
    if (StrLen(n) != 8 || n[0] != L'B' || n[1] != L'o' || n[2] != L'o' || n[3] != L't') return FALSE;
    for (i = 4; i < 8; i++) {
        CHAR16 c = n[i];
        UINT16 d;
        if (c >= L'0' && c <= L'9') d = c - L'0';
        else if (c >= L'A' && c <= L'F') d = c - L'A' + 10;
        else return FALSE;
        v = (v << 4) | d;
    }
    *out = v;
    return TRUE;
}

static void Load(void)
{
    UINTN osz = 0, no, i, sz;
    UINT16 *ord, *p;
    CHAR16 name[256];
    EFI_GUID g;
    EFI_STATUS st;

    FreeEnts();
    ord = GetVar(L"BootOrder", &gGlobal, &osz);
    no = ord ? osz / 2 : 0;
    for (i = 0; i < no; i++) AddEnt(ord[i], TRUE);
    NOrd = N;
    if (ord) FreePool(ord);

    name[0] = 0;
    ZeroMem(&g, sizeof(g));
    for (;;) {
        UINT16 num;
        sz = sizeof(name);
        st = uefi_call_wrapper(RT->GetNextVariableName, 3, &sz, name, &g);
        if (st == EFI_NOT_FOUND || EFI_ERROR(st)) break;
        if (CompareGuid(&g, &gGlobal) == 0 && ParseBootName(name, &num))
            AddEnt(num, FALSE);
    }

    HasNext = HasCurrent = FALSE;
    p = GetVar(L"BootNext", &gGlobal, &sz);
    if (p) { if (sz >= 2) { BootNextV = *p; HasNext = TRUE; } FreePool(p); }
    p = GetVar(L"BootCurrent", &gGlobal, &sz);
    if (p) { if (sz >= 2) { BootCurrentV = *p; HasCurrent = TRUE; } FreePool(p); }
}

static EFI_STATUS WriteOrder(void)
{
    UINT16 buf[MAXE];
    UINTN i, n = 0;
    for (i = 0; i < N; i++) if (E[i].inOrder) buf[n++] = E[i].num;
    return uefi_call_wrapper(RT->SetVariable, 5, L"BootOrder", &gGlobal, n ? VAR_ATTR : 0, n * 2, buf);
}

static UINT16 FreeNum(void)
{
    UINT16 n;
    for (n = 0; n < 0xFFFF; n++) if (!HaveNum(n)) return n;
    return 0xFFFF;
}

static UINT8 *BuildOpt(UINT32 attr, CHAR16 *desc, UINT8 *dp, UINTN dpLen, UINT8 *opt, UINTN optLen, UINTN *outSize)
{
    UINTN dl = (StrLen(desc) + 1) * 2, total = 6 + dl + dpLen + optLen;
    UINT8 *b = AllocatePool(total);
    if (!b) return NULL;
    *(UINT32 *)b = attr;
    *(UINT16 *)(b + 4) = (UINT16)dpLen;
    CopyMem(b + 6, desc, dl);
    CopyMem(b + 6 + dl, dp, dpLen);
    if (optLen) CopyMem(b + 6 + dl + dpLen, opt, optLen);
    *outSize = total;
    return b;
}

/* ------------------------------------------------------------------ */
/* Files on the volume this tool was loaded from (backups)             */
/* ------------------------------------------------------------------ */

static EFI_FILE_HANDLE OpenSelfRoot(void)
{
    EFI_LOADED_IMAGE *li;
    EFI_FILE_IO_INTERFACE *fs;
    EFI_FILE_HANDLE root;
    if (EFI_ERROR(uefi_call_wrapper(BS->HandleProtocol, 3, gImage, &LoadedImageProtocol, (void **)&li))) return NULL;
    if (EFI_ERROR(uefi_call_wrapper(BS->HandleProtocol, 3, li->DeviceHandle, &FileSystemProtocol, (void **)&fs))) return NULL;
    if (EFI_ERROR(uefi_call_wrapper(fs->OpenVolume, 2, fs, &root))) return NULL;
    return root;
}

/* backup file: "OCBM" u32 version(1) u32 orderBytes u32 count | order | {u16 num u32 size data}* */
static EFI_STATUS SaveBackup(CHAR16 *fname)
{
    EFI_FILE_HANDLE root = OpenSelfRoot(), f;
    EFI_STATUS st;
    UINTN i, sz;
    UINT32 hdr[4], cnt = 0, ordBytes = (UINT32)(NOrd * 2);
    UINT16 ord[MAXE];

    if (!root) return EFI_NOT_FOUND;
    /* remove old file, then create anew */
    if (!EFI_ERROR(uefi_call_wrapper(root->Open, 5, root, &f, fname, EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE, 0)))
        uefi_call_wrapper(f->Delete, 1, f);
    st = uefi_call_wrapper(root->Open, 5, root, &f, fname,
                           EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE | EFI_FILE_MODE_CREATE, 0);
    if (EFI_ERROR(st)) { uefi_call_wrapper(root->Close, 1, root); return st; }

    for (i = 0; i < N; i++) if (E[i].raw) cnt++;
    for (i = 0; i < NOrd; i++) ord[i] = E[i].num;
    hdr[0] = 0x4D42434F; /* "OCBM" */
    hdr[1] = 1; hdr[2] = ordBytes; hdr[3] = cnt;
    sz = sizeof(hdr); st = uefi_call_wrapper(f->Write, 3, f, &sz, hdr);
    if (!EFI_ERROR(st) && ordBytes) { sz = ordBytes; st = uefi_call_wrapper(f->Write, 3, f, &sz, ord); }
    for (i = 0; i < N && !EFI_ERROR(st); i++) {
        UINT8 h[6];
        if (!E[i].raw) continue;
        *(UINT16 *)h = E[i].num;
        *(UINT32 *)(h + 2) = (UINT32)E[i].size;
        sz = 6; st = uefi_call_wrapper(f->Write, 3, f, &sz, h);
        if (EFI_ERROR(st)) break;
        sz = E[i].size; st = uefi_call_wrapper(f->Write, 3, f, &sz, E[i].raw);
    }
    uefi_call_wrapper(f->Close, 1, f);
    uefi_call_wrapper(root->Close, 1, root);
    return st;
}

static EFI_STATUS RestoreBackup(CHAR16 *fname)
{
    EFI_FILE_HANDLE root = OpenSelfRoot(), f;
    EFI_FILE_INFO *info;
    EFI_STATUS st;
    UINT8 *buf, *p, *end;
    UINTN size, i;
    UINT32 *h;
    UINT16 newOrder[MAXE];
    UINTN nOrd;

    if (!root) return EFI_NOT_FOUND;
    st = uefi_call_wrapper(root->Open, 5, root, &f, fname, EFI_FILE_MODE_READ, 0);
    if (EFI_ERROR(st)) { uefi_call_wrapper(root->Close, 1, root); return st; }
    info = LibFileInfo(f);
    size = info ? (UINTN)info->FileSize : 0;
    if (info) FreePool(info);
    if (size < 16 || size > 1024 * 1024 || !(buf = AllocatePool(size))) {
        uefi_call_wrapper(f->Close, 1, f); uefi_call_wrapper(root->Close, 1, root);
        return EFI_BAD_BUFFER_SIZE;
    }
    st = uefi_call_wrapper(f->Read, 3, f, &size, buf);
    uefi_call_wrapper(f->Close, 1, f);
    uefi_call_wrapper(root->Close, 1, root);
    if (EFI_ERROR(st)) { FreePool(buf); return st; }

    h = (UINT32 *)buf;
    end = buf + size;
    if (h[0] != 0x4D42434F || h[1] != 1 || 16 + (UINTN)h[2] > size || h[2] / 2 > MAXE) { FreePool(buf); return EFI_COMPROMISED_DATA; }
    nOrd = h[2] / 2;
    CopyMem(newOrder, buf + 16, h[2]);
    p = buf + 16 + h[2];

    /* validate everything before touching NVRAM */
    {
        UINT8 *q = p;
        UINT32 c;
        for (c = 0; c < h[3]; c++) {
            UINT32 sz2;
            if (q + 6 > end) { FreePool(buf); return EFI_COMPROMISED_DATA; }
            sz2 = *(UINT32 *)(q + 2);
            if (q + 6 + sz2 > end) { FreePool(buf); return EFI_COMPROMISED_DATA; }
            q += 6 + sz2;
        }
    }
    /* remove current entries, then write the saved ones */
    for (i = 0; i < N; i++) SetBootVar(E[i].num, NULL, 0);
    {
        UINT32 c;
        for (c = 0; c < h[3]; c++) {
            UINT16 num = *(UINT16 *)p;
            UINT32 sz2 = *(UINT32 *)(p + 2);
            st = SetBootVar(num, p + 6, sz2);
            p += 6 + sz2;
        }
    }
    uefi_call_wrapper(RT->SetVariable, 5, L"BootOrder", &gGlobal, nOrd ? VAR_ATTR : 0, nOrd * 2, newOrder);
    FreePool(buf);
    return st;
}

static BOOLEAN gBackedUp;
static CHAR16 gStatus[200];
static UINTN  gStatusAttr = A_NORMAL;

static void Status(UINTN attr, CHAR16 *msg) { StrnCpy(gStatus, msg, 199); gStatus[199] = 0; gStatusAttr = attr; }

/* snapshot the boot config once per session, before the first change */
static void EnsureBackup(void)
{
    if (gBackedUp) return;
    gBackedUp = TRUE;
    if (EFI_ERROR(SaveBackup(L"\\BootMgr.auto.bak")))
        Status(A_ERR, L"Warning: could not write \\BootMgr.auto.bak (volume read-only?)");
}

/* ------------------------------------------------------------------ */
/* Generic UI: picker, confirm, text input                             */
/* ------------------------------------------------------------------ */

typedef struct { CHAR16 text[150]; CHAR16 name[130]; UINTN tag; } ITEM;

static void Header(CHAR16 *title)
{
    CHAR16 t[300];
    UINTN p = 0;
    Put(t, &p, L" ", 0);
    Put(t, &p, title, 0);
    At(0, A_TITLE, t);
}

/* returns selected index or -1 on Esc */
static INTN Pick(CHAR16 *title, CHAR16 *hint, ITEM *it, UINTN n, UINTN sel)
{
    UINTN top = 0, visible, i;
    if (!n) return -1;
    if (sel >= n) sel = 0;
    if (Gfx) {
        static CHAR16 *ptr[MAXITEMS + 2];
        for (i = 0; i < n && i < MAXITEMS + 2; i++) ptr[i] = it[i].text;
        return GuiChoose(title, hint, ptr, n, sel);
    }
    ClearAll();
    visible = Rows - 5;
    for (;;) {
        EFI_INPUT_KEY k;
        Header(title);
        if (sel < top) top = sel;
        if (sel >= top + visible) top = sel - visible + 1;
        for (i = 0; i < visible; i++) {
            UINTN idx = top + i;
            CHAR16 line[300];
            UINTN p = 0;
            if (idx < n) { Put(line, &p, L" ", 0); Put(line, &p, it[idx].text, 0); }
            else line[0] = 0;
            At(2 + i, idx == sel && idx < n ? A_SEL : A_NORMAL, line);
        }
        At(Rows - 2, A_KEYS, hint);
        At(Rows - 1, A_KEYS, L" Up/Down: move   Enter: select   Esc: back");
        k = GetKey();
        if (k.ScanCode == SC_ESC) return -1;
        if (k.UnicodeChar == CHAR_CARRIAGE_RETURN) return (INTN)sel;
        if (k.ScanCode == SC_UP && sel) sel--;
        else if (k.ScanCode == SC_DOWN && sel + 1 < n) sel++;
        else if (k.ScanCode == SC_PGUP) sel = sel > visible ? sel - visible : 0;
        else if (k.ScanCode == SC_PGDN) sel = sel + visible < n ? sel + visible : n - 1;
        else if (k.ScanCode == SC_HOME) sel = 0;
        else if (k.ScanCode == SC_END) sel = n - 1;
    }
}

static BOOLEAN AskYN(CHAR16 *msg, BOOLEAN warn)
{
    CHAR16 t[300];
    UINTN p = 0;
    if (Gfx) return GuiAsk(warn ? L"Please confirm" : L"Boot Option Manager", msg, warn);
    Put(t, &p, L" ", 0); Put(t, &p, msg, 0); Put(t, &p, L"  (y/n)", 0);
    At(Rows - 3, A_ERR, t);
    for (;;) {
        EFI_INPUT_KEY k = GetKey();
        CHAR16 c = Up(k.UnicodeChar);
        if (c == L'Y') return TRUE;
        if (c == L'N' || k.ScanCode == SC_ESC) return FALSE;
    }
}
static BOOLEAN Confirm(CHAR16 *msg) { return AskYN(msg, TRUE); }

static BOOLEAN ReadLine(CHAR16 *prompt, CHAR16 *buf, UINTN max)
{
    UINTN len = StrLen(buf);
    if (Gfx) return GuiInput(L"Boot Option Manager", prompt, buf, max);
    for (;;) {
        CHAR16 t[300];
        UINTN p = 0;
        EFI_INPUT_KEY k;
        Put(t, &p, L" ", 0); Put(t, &p, prompt, 0); Put(t, &p, buf, 0); Put(t, &p, L"_", 0);
        At(Rows - 3, A_OK, t);
        k = GetKey();
        if (k.ScanCode == SC_ESC) return FALSE;
        if (k.UnicodeChar == CHAR_CARRIAGE_RETURN) return len > 0;
        if (k.UnicodeChar == CHAR_BACKSPACE) { if (len) buf[--len] = 0; }
        else if (k.UnicodeChar >= 0x20 && len + 1 < max) { buf[len++] = k.UnicodeChar; buf[len] = 0; }
    }
}

/* ------------------------------------------------------------------ */
/* Adding entries: volume scan + file browser                          */
/* ------------------------------------------------------------------ */

static EFI_HANDLE *gVols;
static UINTN gNVols;

typedef struct { UINTN vol; CHAR16 path[200]; } CAND;
static CAND *gCand;
static ITEM *gItems;
static UINTN gNCand, gNHidden;

static void FindVolumes(void)
{
    if (gVols) { FreePool(gVols); gVols = NULL; }
    gNVols = 0;
    if (EFI_ERROR(uefi_call_wrapper(BS->LocateHandleBuffer, 5, ByProtocol, &FileSystemProtocol, NULL, &gNVols, &gVols))) {
        gVols = NULL; gNVols = 0;
    }
}

static EFI_FILE_HANDLE VolRoot(UINTN v)
{
    EFI_FILE_IO_INTERFACE *fs;
    EFI_FILE_HANDLE root;
    if (EFI_ERROR(uefi_call_wrapper(BS->HandleProtocol, 3, gVols[v], &FileSystemProtocol, (void **)&fs))) return NULL;
    if (EFI_ERROR(uefi_call_wrapper(fs->OpenVolume, 2, fs, &root))) return NULL;
    return root;
}

static void VolLabel(UINTN v, CHAR16 *out, UINTN max)
{
    EFI_FILE_HANDLE root = VolRoot(v);
    CHAR16 *lbl = NULL, *ds, *hd;
    EFI_FILE_SYSTEM_INFO *fi = NULL;
    CHAR16 tmp[300];
    UINTN p = 0;
    if (root) {
        fi = LibFileSystemInfo(root);
        if (fi && fi->VolumeLabel[0]) lbl = fi->VolumeLabel;
    }
    Put(tmp, &p, lbl ? lbl : L"(no label)", 40);
    Put(tmp, &p, L"  ", 0);
    ds = DevicePathToStr(DevicePathFromHandle(gVols[v]));
    if (ds) {
        hd = ds;
        { UINTN i, l = StrLen(ds); for (i = 0; i + 3 <= l; i++) if (ds[i] == L'H' && ds[i + 1] == L'D' && ds[i + 2] == L'(') { hd = ds + i; break; } }
        Put(tmp, &p, hd, 70);
        FreePool(ds);
    }
    StrnCpy(out, tmp, max - 1);
    out[max - 1] = 0;
    if (fi) FreePool(fi);
    if (root) uefi_call_wrapper(root->Close, 1, root);
}

static BOOLEAN AlreadyHave(UINTN v, CHAR16 *path)
{
    EFI_DEVICE_PATH *dp = FileDevicePath(gVols[v], path);
    UINTN sz, i;
    BOOLEAN found = FALSE;
    if (!dp) return FALSE;
    sz = DevicePathSize(dp);
    for (i = 0; i < N && !found; i++)
        if (E[i].raw && E[i].dpLen == sz && CompareMem(E[i].raw + E[i].dpOff, dp, sz) == 0) found = TRUE;
    FreePool(dp);
    return found;
}

static BOOLEAN SkipDirName(CHAR16 *n)
{
    return StrCmp(n, L"Drivers") == 0 || StrCmp(n, L"Tools") == 0 || StrCmp(n, L"Resources") == 0 ||
           StrCmp(n, L"ACPI") == 0 || StrCmp(n, L"Kexts") == 0;
}

static void ScanDir(UINTN v, EFI_FILE_HANDLE root, CHAR16 *path, UINTN depth)
{
    EFI_FILE_HANDLE d;
    UINT8 *buf = AllocatePool(2048);
    if (!buf) return;
    if (EFI_ERROR(uefi_call_wrapper(root->Open, 5, root, &d, path, EFI_FILE_MODE_READ, 0))) { FreePool(buf); return; }
    for (;;) {
        EFI_FILE_INFO *fi = (EFI_FILE_INFO *)buf;
        UINTN sz = 2048;
        CHAR16 sub[200];
        if (EFI_ERROR(uefi_call_wrapper(d->Read, 3, d, &sz, buf)) || sz == 0) break;
        if (fi->FileName[0] == L'.' ) continue;
        if (StrLen(path) + StrLen(fi->FileName) + 2 >= 200) continue;
        SPrint(sub, sizeof(sub), L"%s\\%s", path, fi->FileName);
        if (fi->Attribute & EFI_FILE_DIRECTORY) {
            if (depth < 3 && !SkipDirName(fi->FileName)) ScanDir(v, root, sub, depth + 1);
        } else if (EndsWithEfi(fi->FileName) && gNCand < MAXITEMS) {
            if (AlreadyHave(v, sub)) { gNHidden++; continue; }
            gCand[gNCand].vol = v;
            StrCpy(gCand[gNCand].path, sub);
            gNCand++;
        }
    }
    uefi_call_wrapper(d->Close, 1, d);
    FreePool(buf);
}

static void DefaultDesc(UINTN v, CHAR16 *path, CHAR16 *out, UINTN max)
{
    UINTN l = StrLen(path), i, last = 0, prev = 0;
    CHAR16 file[100], dir[100];
    for (i = 0; i < l; i++) if (path[i] == L'\\') { prev = last; last = i; }
    StrnCpy(file, path + last + 1, 99); file[99] = 0;
    dir[0] = 0;
    if (last > prev + 1) { UINTN n = last - prev - 1; if (n > 99) n = 99; CopyMem(dir, path + prev + 1, n * 2); dir[n] = 0; }
    if (ContainsCI(file, L"bootmgfw")) StrCpy(out, L"Windows Boot Manager");
    else if (StrCmp(dir, L"OC") == 0 && ContainsCI(file, L"OpenCore")) StrCpy(out, L"OpenCore");
    else if (ContainsCI(file, L"bootx64")) StrCpy(out, L"UEFI fallback loader");
    else if (dir[0] && !ContainsCI(dir, L"Boot")) StrCpy(out, dir);
    else { StrnCpy(out, file, max - 1); out[max - 1] = 0; }
}

static void CommitNew(UINTN v, CHAR16 *path)
{
    CHAR16 desc[DESC_MAX];
    EFI_DEVICE_PATH *dp;
    UINT8 *raw;
    UINTN rawSize;
    UINT16 num;
    BOOLEAN front;
    EFI_STATUS st;
    UINTN i;

    DefaultDesc(v, path, desc, DESC_MAX);
    if (Gfx) {
        if (!GuiInput(L"Add boot entry", path, desc, DESC_MAX)) { Status(A_DIM, L"Add cancelled."); return; }
    } else {
        ClearAll();
        Header(L"Add boot entry");
        At(2, A_NORMAL, path);
        if (!ReadLine(L"Description: ", desc, DESC_MAX)) { Status(A_DIM, L"Add cancelled."); return; }
    }
    front = AskYN(L"Put it first in the boot order?", FALSE);
    dp = FileDevicePath(gVols[v], path);
    if (!dp) { Status(A_ERR, L"Could not build a device path."); return; }
    raw = BuildOpt(LOAD_OPTION_ACTIVE, desc, (UINT8 *)dp, DevicePathSize(dp), NULL, 0, &rawSize);
    FreePool(dp);
    if (!raw) { Status(A_ERR, L"Out of memory."); return; }
    EnsureBackup();
    num = FreeNum();
    st = SetBootVar(num, raw, rawSize);
    FreePool(raw);
    if (EFI_ERROR(st)) { SPrint(gStatus, sizeof(gStatus), L"SetVariable failed: %r", st); gStatusAttr = A_ERR; return; }
    Load();
    for (i = 0; i < N; i++) if (E[i].num == num) break;
    if (i < N) {
        /* move the new entry to the right place in the in-memory list, then write BootOrder */
        ENT t = E[i];
        UINTN dst = front ? 0 : NOrd;
        UINTN j;
        for (j = i; j > dst; j--) E[j] = E[j - 1];
        E[dst] = t;
        E[dst].inOrder = TRUE;
        NOrd++;
        WriteOrder();
        Sel = dst;
    }
    { CHAR16 h[5]; Hex4(num, h); SPrint(gStatus, sizeof(gStatus), L"Added Boot%s.", h); }
    gStatusAttr = A_OK;
}

static void ScanFlow(void)
{
    UINTN v, i;
    INTN r;
    CHAR16 title[100];
    FindVolumes();
    gNCand = gNHidden = 0;
    if (!Gfx) { ClearAll(); At(Rows / 2, A_NORMAL, L" Scanning EFI partitions..."); }
    for (v = 0; v < gNVols; v++) {
        EFI_FILE_HANDLE root = VolRoot(v);
        if (!root) continue;
        ScanDir(v, root, L"\\EFI", 0);
        uefi_call_wrapper(root->Close, 1, root);
    }
    if (!gNCand) { Status(A_DIM, L"No new boot loaders found (existing entries are hidden)."); return; }
    for (i = 0; i < gNCand; i++) {
        CHAR16 lbl[200], *s;
        UINTN p = 0;
        VolLabel(gCand[i].vol, lbl, 200);
        s = lbl;
        gItems[i].text[0] = 0;
        { CHAR16 tmp[150]; UINTN q = 0; Put(tmp, &q, gCand[i].path, 56); Put(tmp, &q, L" ", 0); Put(tmp, &q, s, 60); p = 0; Put(gItems[i].text, &p, tmp, 0); gItems[i].text[148] = 0; }
        gItems[i].tag = i;
    }
    SPrint(title, sizeof(title), L"Boot loaders found on EFI partitions (%d already have entries)", (INTN)gNHidden);
    r = Pick(title, L" Choose a loader to create a boot entry for it.", gItems, gNCand, 0);
    if (r >= 0) CommitNew(gCand[r].vol, gCand[r].path);
}

static void BrowseFlow(void)
{
    INTN r;
    UINTN v;
    CHAR16 path[200];
    FindVolumes();
    for (;;) {
        UINTN i;
        for (i = 0; i < gNVols && i < MAXITEMS; i++) { VolLabel(i, gItems[i].text, 150); gItems[i].tag = i; }
        r = Pick(L"Browse: choose a volume", L" Enter: open volume", gItems, gNVols, 0);
        if (r < 0) return;
        v = (UINTN)r;
        StrCpy(path, L"\\");
        for (;;) {
            EFI_FILE_HANDLE root = VolRoot(v), d;
            UINT8 *buf;
            UINTN n = 0, nd;
            CHAR16 title[260];
            if (!root) { Status(A_ERR, L"Cannot open that volume."); break; }
            buf = AllocatePool(2048);
            StrCpy(gItems[n].text, L"..  (up)"); gItems[n].tag = 0; n++;
            for (nd = 0; nd < 2; nd++) {   /* pass 0: directories, pass 1: .efi files */
                if (EFI_ERROR(uefi_call_wrapper(root->Open, 5, root, &d, path, EFI_FILE_MODE_READ, 0))) break;
                for (;;) {
                    EFI_FILE_INFO *fi = (EFI_FILE_INFO *)buf;
                    UINTN sz = 2048;
                    BOOLEAN isDir;
                    if (EFI_ERROR(uefi_call_wrapper(d->Read, 3, d, &sz, buf)) || sz == 0) break;
                    if (fi->FileName[0] == L'.') continue;
                    isDir = (fi->Attribute & EFI_FILE_DIRECTORY) != 0;
                    if (n >= MAXITEMS) break;
                    if (nd == 0 && isDir) {
                        SPrint(gItems[n].text, sizeof(gItems[n].text), L"[%s]", fi->FileName);
                        StrnCpy(gItems[n].name, fi->FileName, 129); gItems[n].name[129] = 0;
                        gItems[n].tag = 1; n++;
                    } else if (nd == 1 && !isDir && EndsWithEfi(fi->FileName)) {
                        StrnCpy(gItems[n].text, fi->FileName, 149); gItems[n].text[149] = 0;
                        StrnCpy(gItems[n].name, fi->FileName, 129); gItems[n].name[129] = 0;
                        gItems[n].tag = 2; n++;
                    }
                }
                uefi_call_wrapper(d->Close, 1, d);
            }
            FreePool(buf);
            uefi_call_wrapper(root->Close, 1, root);
            SPrint(title, sizeof(title), L"Browse: %s", path);
            r = Pick(title, L" Choose an .efi file to create a boot entry for it.", gItems, n, 0);
            if (r < 0) { StrCpy(path, L"\\"); break; }
            if (r == 0) {
                UINTN l = StrLen(path), i;
                if (l <= 1) break;               /* at root: back to volume list */
                for (i = l; i > 0 && path[i - 1] != L'\\'; i--) ;
                path[i > 1 ? i - 1 : 1] = 0;
                if (i <= 1) StrCpy(path, L"\\");
            } else if (gItems[r].tag == 1) {
                CHAR16 np[200];
                if (StrLen(path) + StrLen(gItems[r].name) + 2 >= 200) continue;
                SPrint(np, sizeof(np), L"%s%s%s", path, StrCmp(path, L"\\") == 0 ? L"" : L"\\", gItems[r].name);
                StrCpy(path, np);
            } else {
                CHAR16 np[200];
                if (StrLen(path) + StrLen(gItems[r].name) + 2 >= 200) continue;
                SPrint(np, sizeof(np), L"%s%s%s", path, StrCmp(path, L"\\") == 0 ? L"" : L"\\", gItems[r].name);
                CommitNew(v, np);
                return;
            }
        }
    }
}

static void AddMenu(void)
{
    INTN r;
    StrCpy(gItems[0].text, L"Scan EFI partitions for boot loaders (recommended)");
    StrCpy(gItems[1].text, L"Browse volumes for an .efi file");
    r = Pick(L"Add boot entry", L" Create a new Boot#### entry.", gItems, 2, 0);
    if (r == 0) ScanFlow();
    else if (r == 1) BrowseFlow();
}

/* ------------------------------------------------------------------ */
/* Actions on the selected entry                                       */
/* ------------------------------------------------------------------ */

static void Reselect(UINT16 num)
{
    UINTN i;
    for (i = 0; i < N; i++) if (E[i].num == num) { Sel = i; return; }
    if (Sel >= N) Sel = N ? N - 1 : 0;
}

static void Say(UINTN attr, CHAR16 *fmt, UINT16 num)
{
    CHAR16 h[5];
    Hex4(num, h);
    SPrint(gStatus, sizeof(gStatus), fmt, h);
    gStatusAttr = attr;
}

static void ActMove(INTN dir)
{
    ENT t;
    UINTN a = Sel, b;
    if (!N || !E[Sel].inOrder) { Status(A_DIM, L"Only entries in the boot order can be moved."); return; }
    if (dir < 0) { if (!a) return; b = a - 1; }
    else { if (a + 1 >= NOrd) return; b = a + 1; }
    EnsureBackup();
    t = E[a]; E[a] = E[b]; E[b] = t;
    WriteOrder();
    Sel = b;
    Say(A_OK, L"Moved Boot%s.", E[b].num);
}

static void ActToggleActive(void)
{
    ENT *e = &E[Sel];
    EFI_STATUS st;
    if (!N || e->missing || !e->raw) return;
    if (e->isOC && (e->attr & LOAD_OPTION_ACTIVE) && !Confirm(L"This is the OpenCore entry. Disable it?")) return;
    EnsureBackup();
    *(UINT32 *)e->raw = e->attr ^ LOAD_OPTION_ACTIVE;
    st = SetBootVar(e->num, e->raw, e->size);
    if (EFI_ERROR(st)) { SPrint(gStatus, sizeof(gStatus), L"SetVariable failed: %r", st); gStatusAttr = A_ERR; return; }
    { UINT16 num = e->num; Load(); Reselect(num); Say(A_OK, L"Toggled Boot%s.", num); }
}

static void ActToggleOrder(void)
{
    ENT t;
    UINT16 num;
    UINTN i;
    if (!N) return;
    num = E[Sel].num;
    EnsureBackup();
    if (E[Sel].inOrder) {
        t = E[Sel];
        for (i = Sel; i + 1 < N; i++) E[i] = E[i + 1];
        E[N - 1] = t;
        E[N - 1].inOrder = FALSE;
        NOrd--;
        Say(A_OK, L"Boot%s removed from BootOrder (entry kept).", num);
    } else {
        t = E[Sel];
        for (i = Sel; i > NOrd; i--) E[i] = E[i - 1];
        E[NOrd] = t;
        E[NOrd].inOrder = TRUE;
        NOrd++;
        Say(A_OK, L"Boot%s appended to BootOrder.", num);
    }
    WriteOrder();
    Load();
    Reselect(num);
}

static void ActDelete(void)
{
    UINT16 num;
    if (!N) return;
    num = E[Sel].num;
    if (E[Sel].isOC && !Confirm(L"This looks like the OpenCore entry! Delete anyway?")) return;
    if (!Confirm(E[Sel].missing ? L"Remove this dangling BootOrder item?" : L"Delete this boot entry?")) return;
    EnsureBackup();
    if (!E[Sel].missing) SetBootVar(num, NULL, 0);
    E[Sel].inOrder = FALSE;
    WriteOrder();
    if (HasNext && BootNextV == num)
        uefi_call_wrapper(RT->SetVariable, 5, L"BootNext", &gGlobal, 0, 0, NULL);
    Load();
    if (Sel >= N && N) Sel = N - 1;
    Say(A_OK, L"Deleted Boot%s.", num);
}

static void ActRename(void)
{
    CHAR16 desc[DESC_MAX];
    UINT8 *raw;
    UINTN rawSize;
    ENT *e = &E[Sel];
    UINT16 num;
    EFI_STATUS st;
    if (!N || e->missing || !e->dpOff) return;
    StrCpy(desc, e->desc);
    if (!ReadLine(L"New description: ", desc, DESC_MAX)) return;
    raw = BuildOpt(e->attr, desc, e->raw + e->dpOff, e->dpLen, e->raw + e->optOff, e->size - e->optOff, &rawSize);
    if (!raw) return;
    EnsureBackup();
    num = e->num;
    st = SetBootVar(num, raw, rawSize);
    FreePool(raw);
    if (EFI_ERROR(st)) { SPrint(gStatus, sizeof(gStatus), L"SetVariable failed: %r", st); gStatusAttr = A_ERR; return; }
    Load(); Reselect(num);
    Say(A_OK, L"Renamed Boot%s.", num);
}

static void ActBootNext(void)
{
    UINT16 num;
    EFI_STATUS st;
    if (!N || E[Sel].missing) return;
    num = E[Sel].num;
    if (HasNext && BootNextV == num) {
        uefi_call_wrapper(RT->SetVariable, 5, L"BootNext", &gGlobal, 0, 0, NULL);
        Load(); Reselect(num);
        Say(A_OK, L"BootNext cleared (Boot%s).", num);
        return;
    }
    st = uefi_call_wrapper(RT->SetVariable, 5, L"BootNext", &gGlobal, VAR_ATTR, 2, &num);
    if (EFI_ERROR(st)) { SPrint(gStatus, sizeof(gStatus), L"SetVariable failed: %r", st); gStatusAttr = A_ERR; return; }
    Load(); Reselect(num);
    Say(A_OK, L"Boot%s will be booted once on the next restart.", num);
    if (AskYN(L"Restart now?", FALSE))
        uefi_call_wrapper(RT->ResetSystem, 4, EfiResetCold, EFI_SUCCESS, 0, NULL);
}

static void ActBootNow(void)
{
    ENT *e = &E[Sel];
    EFI_DEVICE_PATH *dp;
    EFI_HANDLE h;
    EFI_STATUS st;
    EFI_LOADED_IMAGE *li;
    if (!N || e->missing || !e->dpOff) return;
    if (!(e->attr & LOAD_OPTION_ACTIVE) && !AskYN(L"This entry is disabled. Try to boot it anyway?", TRUE)) return;
    dp = AllocatePool(e->dpLen);
    if (!dp) return;
    CopyMem(dp, e->raw + e->dpOff, e->dpLen);
    st = uefi_call_wrapper(BS->LoadImage, 6, FALSE, gImage, dp, NULL, 0, &h);
    FreePool(dp);
    if (EFI_ERROR(st)) { SPrint(gStatus, sizeof(gStatus), L"LoadImage failed: %r", st); gStatusAttr = A_ERR; return; }
    if (!EFI_ERROR(uefi_call_wrapper(BS->HandleProtocol, 3, h, &LoadedImageProtocol, (void **)&li)) && e->size > e->optOff) {
        li->LoadOptions = e->raw + e->optOff;
        li->LoadOptionsSize = (UINT32)(e->size - e->optOff);
    }
    if (Gfx) GuiDone(); else ClearAll();
    st = uefi_call_wrapper(BS->StartImage, 3, h, NULL, NULL);
    SetupConsole();
    if (Gfx) { Gfx = GuiInit(!gNoMouse, gTheme); if (!Gfx) { ClearAll(); } }
    else ClearAll();
    SPrint(gStatus, sizeof(gStatus), L"Loader returned: %r", st);
    gStatusAttr = A_NORMAL;
}

static void ActBackup(void)
{
    EFI_STATUS st = SaveBackup(L"\\BootMgr.bak");
    if (EFI_ERROR(st)) { SPrint(gStatus, sizeof(gStatus), L"Backup failed: %r", st); gStatusAttr = A_ERR; }
    else Status(A_OK, L"Saved \\BootMgr.bak on the volume BootMgr.efi was started from.");
}

static void ActRestore(void)
{
    INTN r;
    EFI_STATUS st;
    CHAR16 *file;
    StrCpy(gItems[0].text, L"\\BootMgr.bak        (saved manually with B)");
    StrCpy(gItems[1].text, L"\\BootMgr.auto.bak   (state before the first change this session)");
    r = Pick(L"Restore boot configuration", L" Replaces ALL current Boot#### entries and BootOrder.", gItems, 2, 0);
    if (r < 0) return;
    file = r == 0 ? L"\\BootMgr.bak" : L"\\BootMgr.auto.bak";
    Cls();
    if (!Confirm(L"Replace the current boot configuration with this backup?")) return;
    st = RestoreBackup(file);
    Load();
    Sel = 0;
    if (EFI_ERROR(st)) { SPrint(gStatus, sizeof(gStatus), L"Restore failed: %r", st); gStatusAttr = A_ERR; }
    else Status(A_OK, L"Boot configuration restored.");
}

/* ------------------------------------------------------------------ */
/* Main screen                                                         */
/* ------------------------------------------------------------------ */

static void Draw(void)
{
    UINTN visible = Rows - 9, top = 0, i;
    CHAR16 t[512], *ocv;
    UINTN p;
    ocv = gOcVer;

    p = 0;
    Put(t, &p, L" OpenCore Boot Option Manager ", 0);
    Put(t, &p, VERSION_STR, 0);
    if (ocv[0]) { Put(t, &p, L"   [OpenCore ", 0); Put(t, &p, ocv, 0); Put(t, &p, L"]", 0); }
    At(0, A_TITLE, t);

    p = 0;
    Put(t, &p, L" BootCurrent: ", 0);
    if (HasCurrent) { CHAR16 h[5]; Hex4(BootCurrentV, h); Put(t, &p, L"Boot", 0); Put(t, &p, h, 0); } else Put(t, &p, L"-", 0);
    Put(t, &p, L"    BootNext: ", 0);
    if (HasNext) { CHAR16 h[5]; Hex4(BootNextV, h); Put(t, &p, L"Boot", 0); Put(t, &p, h, 0); } else Put(t, &p, L"-", 0);
    Put(t, &p, L"    Entries: ", 0);
    { CHAR16 n[16]; SPrint(n, sizeof(n), L"%d", (INTN)N); Put(t, &p, n, 0); }
    At(1, A_NORMAL, t);

    At(2, A_DIM, L" Pos  Entry     On   Description");

    if (Sel >= top + visible) top = Sel - visible + 1;
    if (Sel < top) top = Sel;
    /* keep stable scroll: recompute top so Sel is visible, preferring a page-aligned window */
    if (Sel >= visible) top = Sel - visible + 1; else top = 0;

    for (i = 0; i < visible; i++) {
        UINTN idx = top + i, attr;
        if (idx >= N) { At(3 + i, A_NORMAL, L""); continue; }
        {
            ENT *e = &E[idx];
            CHAR16 h[5], pos[8];
            p = 0;
            if (e->inOrder) SPrint(pos, sizeof(pos), L"%d", (INTN)idx + 1); else StrCpy(pos, L"--");
            Hex4(e->num, h);
            Put(t, &p, L" ", 0);
            Put(t, &p, pos, 5);
            Put(t, &p, L"Boot", 0); Put(t, &p, h, 0); Put(t, &p, L"  ", 0);
            Put(t, &p, (e->attr & LOAD_OPTION_ACTIVE) ? L"[x]" : L"[ ]", 5);
            Put(t, &p, e->desc, 40);
            Put(t, &p, L" ", 0);
            if (e->isOC) Put(t, &p, L"OC ", 0);
            if (HasCurrent && BootCurrentV == e->num) Put(t, &p, L"CUR ", 0);
            if (HasNext && BootNextV == e->num) Put(t, &p, L"NEXT ", 0);
            attr = idx == Sel ? A_SEL : e->isOC ? A_OC : (!(e->attr & LOAD_OPTION_ACTIVE) || !e->inOrder) ? A_DIM : A_NORMAL;
            At(3 + i, attr, t);
        }
    }

    At(Rows - 6, A_DIM, L" ------------------------------------------------------------------------------");
    if (N && E[Sel].pathStr) {
        UINTN l = StrLen(E[Sel].pathStr), w = Cols - 3;
        CHAR16 line[512];
        p = 0; Put(line, &p, L" ", 0); Put(line, &p, E[Sel].pathStr, w);
        At(Rows - 5, A_NORMAL, line);
        if (l > w) { p = 0; Put(line, &p, L" ", 0); Put(line, &p, E[Sel].pathStr + w, w); At(Rows - 4, A_NORMAL, line); }
        else At(Rows - 4, A_NORMAL, L"");
    } else { At(Rows - 5, A_NORMAL, L""); At(Rows - 4, A_NORMAL, L""); }

    { CHAR16 sl[260]; UINTN q = 0; Put(sl, &q, L" ", 0); Put(sl, &q, gStatus, 0); At(Rows - 3, gStatusAttr, sl); }
    At(Rows - 2, A_KEYS, L" Up/Dn:select  [ ]:move  Space:enable  O:in order  Enter:boot  N:next boot");
    At(Rows - 1, A_KEYS, L" A:add  R:rename  Del/X:delete  B:backup  I:restore  Esc:exit");
}

/* ------------------------------------------------------------------ */
/* Graphical view, drag, help, startup                                 */
/* ------------------------------------------------------------------ */

static UINT8 Category(ENT *e)
{
    CHAR16 *d = e->desc, *p = e->pathStr ? e->pathStr : L"";
    if (e->isOC) return CAT_OC;
    if (ContainsCI(d, L"windows") || ContainsCI(p, L"bootmgfw") || ContainsCI(d, L"microsoft")) return CAT_WIN;
    if (ContainsCI(d, L"shell") || ContainsCI(p, L"shell")) return CAT_SHELL;
    if (ContainsCI(p, L"MAC(") || ContainsCI(p, L"IPv4") || ContainsCI(p, L"IPv6") || ContainsCI(d, L"network") || ContainsCI(d, L"pxe") || ContainsCI(d, L"http")) return CAT_NET;
    if (ContainsCI(p, L"USB(") || ContainsCI(d, L"usb")) return CAT_USB;
    if (ContainsCI(d, L"ubuntu") || ContainsCI(d, L"linux") || ContainsCI(d, L"arch") || ContainsCI(d, L"debian") || ContainsCI(d, L"fedora") ||
        ContainsCI(d, L"mac") || ContainsCI(d, L"grub") || ContainsCI(d, L"refind") || ContainsCI(d, L"systemd") || ContainsCI(d, L"boot")) return CAT_OS;
    if (ContainsCI(p, L"HD(") || ContainsCI(p, L"Sata") || ContainsCI(p, L"NVMe") || ContainsCI(p, L"Pci(")) return CAT_DISK;
    return CAT_OTHER;
}

/* the last file or folder of a device path, for the Location column */
static void Where(CHAR16 *path, CHAR16 *out, UINTN max)
{
    UINTN n, i, k = 0;
    out[0] = 0;
    if (!path) return;
    n = StrLen(path);
    for (i = n; i > 0 && path[i - 1] != L'/' ; i--) ;
    if (i > 0 && path[i - 1] == L'/') {                 /* from the last component back to the "HD(" part */
        UINTN j = i - 1;
        while (j > 0 && path[j - 1] != L')') j--;
        for (k = 0; j + k < n && k < max - 1; k++) out[k] = path[j + k];
        out[k] = 0;
    } else StrnCpy(out, path, max - 1), out[max - 1] = 0;
}

static void BuildView(VIEW *v)
{
    UINTN i;
    v->NRows = N < VMAXROWS ? N : VMAXROWS;
    v->NOrd = NOrd < v->NRows ? NOrd : v->NRows;
    v->Sel = Sel;
    for (i = 0; i < v->NRows; i++) {
        ENT *e = &E[i]; VROW *r = &v->Row[i];
        CHAR16 h[5];
        Hex4(e->num, h);
        if (e->inOrder) SPrint(r->Pos, sizeof(r->Pos), L"%d", (INTN)i + 1); else StrCpy(r->Pos, L"-");
        SPrint(r->Entry, sizeof(r->Entry), L"Boot%s", h);
        StrnCpy(r->Desc, e->desc, 79); r->Desc[79] = 0;
        Where(e->pathStr, r->Dev, 120);
        r->Cat = Category(e);
        r->On = (e->attr & LOAD_OPTION_ACTIVE) != 0;
        r->InOrder = e->inOrder; r->Missing = e->missing; r->OC = e->isOC;
        r->Cur = HasCurrent && BootCurrentV == e->num;
        r->Next = HasNext && BootNextV == e->num;
    }
    {
        CHAR16 c[12], n[12];
        CHAR16 *s = v->Info; UINTN p = 0;
        if (HasCurrent) { CHAR16 h[5]; Hex4(BootCurrentV, h); SPrint(c, sizeof(c), L"Boot%s", h); } else StrCpy(c, L"none");
        if (HasNext) { CHAR16 h[5]; Hex4(BootNextV, h); SPrint(n, sizeof(n), L"Boot%s", h); } else StrCpy(n, L"none");
        SPrint(s, sizeof(v->Info), L"Started from %s     BootNext: %s     Version %s", c, n, VERSION_STR);
        p = StrLen(s);
        if (gOcVer[0]) SPrint(s + p, sizeof(v->Info) - p * 2, L"     OpenCore %s", gOcVer);
    }
    v->Path[0] = 0;
    v->HasSel = N != 0;
    if (N) {
        ENT *e = &E[Sel];
        if (e->pathStr) { StrnCpy(v->Path, e->pathStr, 511); v->Path[511] = 0; }
        else StrCpy(v->Path, L"(no device path)");
        v->SelOn = (e->attr & LOAD_OPTION_ACTIVE) != 0;
        v->SelInOrder = e->inOrder;
        v->SelNext = HasNext && BootNextV == e->num;
        v->CanToggle = !e->missing && e->raw != NULL;
        v->CanBoot = !e->missing && e->dpOff != 0;
        v->CanUp = e->inOrder && Sel > 0;
        v->CanDown = e->inOrder && Sel + 1 < NOrd;
    } else v->SelOn = v->SelInOrder = v->SelNext = v->CanToggle = v->CanBoot = v->CanUp = v->CanDown = FALSE;
    v->CanEdit = TRUE;
    v->Status[0] = v->Msg[0] = 0; v->MsgKind = 0;
    if (gStatusAttr == A_ERR) StrnCpy(v->Status, gStatus, 159);
    else { StrnCpy(v->Msg, gStatus, 159); v->MsgKind = gStatusAttr == A_OK ? 1 : 0; }
}

/* drag in the boot-order strip: move the entry at position a to position b */
static void ActDrag(UINTN a, UINTN b)
{
    ENT t;
    UINT16 num;
    if (a >= NOrd || b >= NOrd || a == b) return;
    EnsureBackup();
    t = E[a]; num = t.num;
    if (a < b) for (; a < b; a++) E[a] = E[a + 1];
    else for (; a > b; a--) E[a] = E[a - 1];
    E[b] = t;
    WriteOrder();
    Reselect(num);
    Say(A_OK, L"Moved Boot%s.", num);
}

static void ActHelp(void)
{
    CHAR16 t[1100], pi[200];
    pi[0] = 0;
    if (Gfx) GuiPointerInfo(pi, sizeof(pi));
    SPrint(t, sizeof(t),
        L"Boot Option Manager %s\n\n"
        L"Edits the firmware's Boot#### entries and BootOrder. Changes are written to NVRAM at once, and the first change of a session saves \\BootMgr.auto.bak.\n\n"
        L"Up / Down: select    [ ] or PgUp / PgDn: move in the order    Space: enable or disable\n"
        L"O: add or remove from the boot order    Enter: boot now    N: boot it once next time\n"
        L"A: add    R: rename    Del or X: delete    B: backup    I: restore    Esc: quit\n\n"
        L"%s\n%s",
        VERSION_STR,
        Gfx ? L"Click a row to select it, click the switch to enable or disable, and drag a segment of the strip to reorder." : L"Start with the argument \"text\" or \"theme=light\" to change how it looks.", pi);
    if (Gfx) GuiNote(L"Help", t, FALSE);
    else { ClearAll(); Header(L"Help"); At(2, A_NORMAL, L" Keys: see the bottom of the main screen. Press any key."); GetKey(); ClearAll(); }
}

static EFI_GUID OcVendorGuid = { 0x4D1EDE05, 0x38C7, 0x4A6A, { 0x9C, 0xC6, 0x4B, 0xCC, 0xA8, 0xB3, 0x8C, 0x14 } };
static CHAR8 *Find8(CHAR8 *h, UINTN n, CHAR8 *w)
{
    UINTN m = 0, i;
    while (w[m]) m++;
    for (i = 0; i + m <= n; i++) if (!CompareMem(h + i, w, m)) return h + i;
    return NULL;
}
/* light or dark: OpenCanopy's Chardonnay pictures are light; failing that, the picker's background colour */
static UINT32 DetectTheme(EFI_LOADED_IMAGE *li)
{
    EFI_FILE_IO_INTERFACE *fs = NULL; EFI_FILE *root = NULL, *f = NULL;
    if (li && !EFI_ERROR(BS->HandleProtocol(li->DeviceHandle, &FileSystemProtocol, (VOID **)&fs)) && fs &&
        !EFI_ERROR(fs->OpenVolume(fs, &root)) &&
        !EFI_ERROR(root->Open(root, &f, L"\\EFI\\OC\\config.plist", EFI_FILE_MODE_READ, 0))) {
        UINTN n = 1 << 20; CHAR8 *b = AllocatePool(n);
        if (b && !EFI_ERROR(f->Read(f, &n, b))) {
            CHAR8 *k = Find8(b, n, (CHAR8 *)"<key>PickerVariant</key>");
            if (k) {
                CHAR8 *v = Find8(k, n - (UINTN)(k - b), (CHAR8 *)"<string>"), *e = v ? Find8(v, n - (UINTN)(v - b), (CHAR8 *)"</string>") : NULL;
                if (e && Find8(v, (UINTN)(e - v), (CHAR8 *)"Chardonnay")) { FreePool(b); f->Close(f); root->Close(root); return THEME_LIGHT; }
                if (e && !Find8(v, (UINTN)(e - v), (CHAR8 *)"Auto")) { FreePool(b); f->Close(f); root->Close(root); return THEME_DARK; }
            }
        }
        if (b) FreePool(b);
        f->Close(f);
    }
    if (root) root->Close(root);
    {
        UINT8 c[4]; UINTN cs = sizeof(c); UINT32 at;
        if (!EFI_ERROR(RT->GetVariable(L"DefaultBackgroundColor", &OcVendorGuid, &at, &cs, c)) && cs >= 3) {
            UINT32 luma = (c[2] * 299 + c[1] * 587 + c[0] * 114) / 1000;
            if (luma > 140) return THEME_LIGHT;
        }
    }
    return THEME_DARK;
}

EFI_STATUS efi_main(EFI_HANDLE image, EFI_SYSTEM_TABLE *st)
{
    BOOLEAN quit = FALSE, wantText = FALSE;
    EFI_LOADED_IMAGE *li = NULL;
    InitializeLib(image, st);
    BS->SetWatchdogTimer(0, 0, 0, NULL);
    gImage = image;
    gCand = AllocateZeroPool(sizeof(CAND) * MAXITEMS);
    gItems = AllocateZeroPool(sizeof(ITEM) * (MAXITEMS + 2));
    Vw = AllocateZeroPool(sizeof(VIEW));
    if (!gCand || !gItems || !Vw) return EFI_OUT_OF_RESOURCES;
    SetupConsole();
    if (!EFI_ERROR(BS->HandleProtocol(image, &LoadedImageProtocol, (VOID **)&li)) && li && li->LoadOptions && li->LoadOptionsSize >= 2) {
        /* Misc > Tools > Arguments: "text", "nomouse", "theme=light" or "theme=dark" */
        CHAR16 *o = li->LoadOptions; UINTN n = li->LoadOptionsSize / 2, i;
        for (i = 0; i + 3 < n; i++) {
            if ((o[i] == 't' || o[i] == 'T') && o[i + 1] == 'e' && o[i + 2] == 'x' && o[i + 3] == 't') wantText = TRUE;
            if (i + 6 < n && o[i] == 'n' && o[i + 1] == 'o' && o[i + 2] == 'm' && o[i + 3] == 'o' && o[i + 4] == 'u') gNoMouse = TRUE;
            if (i + 7 < n && !StrnCmp(o + i, L"theme=", 6)) gTheme = (o[i + 6] == 'l' || o[i + 6] == 'L') ? THEME_LIGHT : THEME_DARK;
        }
    }
    {
        UINTN sz = 0;
        CHAR8 *v = GetVar(L"opencore-version", &gOcVendor, &sz);
        gOcVer[0] = 0;
        if (v) { UINTN k; for (k = 0; k < sz && k < 62 && v[k]; k++) gOcVer[k] = v[k]; gOcVer[k] = 0; FreePool(v); }
    }
#ifdef FORCE_TEXT
    wantText = TRUE;
#endif
#ifdef FORCE_LIGHT
    gTheme = THEME_LIGHT;
#endif
    if (!wantText) { if (!gTheme) gTheme = DetectTheme(li); Gfx = GuiInit(!gNoMouse, gTheme); }
    gGuiOk = Gfx;
    Cls();
    Load();
    Status(A_NORMAL, L"");

    while (!quit) {
        EFI_INPUT_KEY k;
        CHAR16 c;
        if (Gfx) { BuildView(Vw); GuiDraw(Vw); } else Draw();
        k = Key();
        c = Up(k.UnicodeChar);
        Status(A_NORMAL, L"");
        if (k.ScanCode == UI_ROW) { UINT32 r = GuiClickRow(); if (r < N) Sel = r; }
        else if (k.ScanCode == UI_TOG) { UINT32 r = GuiClickRow(); if (r < N) { Sel = r; ActToggleActive(); } }
        else if (k.ScanCode == UI_DRAG) { UINT32 a = GuiClickRow(), b = GuiDragTo(); if (a < N) { Sel = a; ActDrag(a, b); } }
        else if (k.ScanCode == SC_ESC || c == L'Q') quit = TRUE;
        else if (k.ScanCode == SC_UP) { if (Sel) Sel--; }
        else if (k.ScanCode == SC_DOWN) { if (Sel + 1 < N) Sel++; }
        else if (k.ScanCode == SC_HOME) Sel = 0;
        else if (k.ScanCode == SC_END) Sel = N ? N - 1 : 0;
        else if (k.ScanCode == SC_PGUP || c == L'[') ActMove(-1);
        else if (k.ScanCode == SC_PGDN || c == L']') ActMove(+1);
        else if (k.UnicodeChar == L' ') ActToggleActive();
        else if (c == L'O') ActToggleOrder();
        else if (k.UnicodeChar == CHAR_CARRIAGE_RETURN) ActBootNow();
        else if (c == L'N') ActBootNext();
        else if (c == L'R') ActRename();
        else if (c == L'A') { AddMenu(); Cls(); }
        else if (k.ScanCode == SC_DEL || c == L'X') ActDelete();
        else if (c == L'B') ActBackup();
        else if (c == L'I') { ActRestore(); Cls(); }
        else if (c == L'H' || c == L'?') ActHelp();
        if (Sel >= N && N) Sel = N - 1;
    }

    FreeEnts();
    FreePool(gCand); FreePool(gItems); FreePool(Vw);
    if (gVols) FreePool(gVols);
    if (Gfx) GuiDone();
    ClearAll();
    uefi_call_wrapper(ST->ConOut->EnableCursor, 2, ST->ConOut, TRUE);
    return EFI_SUCCESS;
}
