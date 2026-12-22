/*
 * gui.c - BootMgr's graphical UI, in the same style as PartMgr's: drawn straight to the screen (GOP) through an
 * off-screen buffer, anti-aliased DejaVu Sans at 1x or 2x (HiDPI), light/dark theme, and a mouse/trackpad
 * pointer when the firmware offers one. Every click becomes the same key the text UI uses, so BootMgr.c has one
 * set of logic.
 */
#include "ui.h"
#include "font.h"
#include "icons.h"

static EFI_GRAPHICS_OUTPUT_PROTOCOL *Gop;
static UINT32 *Fb;                 /* back buffer, 0x00RRGGBB */
static UINT32 *Saved, *Dim;        /* the main screen as last drawn, and dimmed (under a dialog) */
static BOOLEAN DimOk;
static INTN SW, SH, S = 1;
static const FONT *FR, *FB;
static EFI_SIMPLE_POINTER_PROTOCOL *Sp;
static EFI_ABSOLUTE_POINTER_PROTOCOL *Ap;
static INTN Mx = -1, My = -1;
static BOOLEAN Btn;
static VIEW *Last;

/* theme (same palette as PartMgr) */
typedef struct { UINT32 bg, panel, panel2, line, text, dim, dis, accent, selrow, red, green, yellow, orange, shadow, field, segtext; } PAL;
static const PAL Dark  = { 0x1C1C1E, 0x2C2C2E, 0x3A3A3C, 0x48484A, 0xF2F2F7, 0x98989D, 0x5C5C60, 0x0A84FF, 0x15406E, 0xFF453A, 0x32D74B, 0xFFD60A, 0xFF9F0A, 0x0A0A0B, 0x111113, 0x101010 };
static const PAL Light = { 0xF2F2F7, 0xFFFFFF, 0xE5E5EA, 0xD1D1D6, 0x1C1C1E, 0x6E6E73, 0xB0B0B5, 0x007AFF, 0xD3E5FF, 0xD70015, 0x248A3D, 0xA05A00, 0xFF9500, 0xB8B8BF, 0xF7F7F9, 0x101010 };
static PAL P;
#define C_BG     P.bg
#define C_PANEL  P.panel
#define C_PANEL2 P.panel2
#define C_LINE   P.line
#define C_TEXT   P.text
#define C_DIM    P.dim
#define C_ACCENT P.accent
#define C_SELROW P.selrow
#define C_RED    P.red
#define C_GREEN  P.green
#define C_YELLOW P.yellow
#define C_ORANGE P.orange

/* ---------------------------------------------------------------- hit regions */
typedef struct { INTN x, y, w, h; UINT16 scan; CHAR16 ch; UINT32 val; } HIT;
static HIT Hits[128]; static UINTN NHits;
static UINT32 ClickRow, DropTo;
static VOID Hit(INTN x, INTN y, INTN w, INTN h, UINT16 scan, CHAR16 ch, UINT32 val) {
    if (NHits < 128) { HIT *t = &Hits[NHits++]; t->x = x; t->y = y; t->w = w; t->h = h; t->scan = scan; t->ch = ch; t->val = val; }
}

/* ---------------------------------------------------------------- drawing */
static VOID Fill(INTN x, INTN y, INTN w, INTN h, UINT32 c) {
    if (x < 0) { w += x; x = 0; } if (y < 0) { h += y; y = 0; }
    if (x + w > SW) w = SW - x; if (y + h > SH) h = SH - y;
    if (w <= 0 || h <= 0) return;
    for (INTN j = 0; j < h; j++) { UINT32 *p = Fb + (y + j) * SW + x; for (INTN i = 0; i < w; i++) p[i] = c; }
}
static UINT32 Mix(UINT32 a, UINT32 b, UINT32 t) {   /* t/255 of a over b */
    UINT32 r = (((a >> 16) & 255) * t + ((b >> 16) & 255) * (255 - t)) / 255;
    UINT32 g = (((a >> 8) & 255) * t + ((b >> 8) & 255) * (255 - t)) / 255;
    UINT32 bl = ((a & 255) * t + (b & 255) * (255 - t)) / 255;
    return (r << 16) | (g << 8) | bl;
}
static VOID Blend(INTN x, INTN y, UINT32 c, UINT32 t) { if (x >= 0 && y >= 0 && x < SW && y < SH) Fb[y * SW + x] = Mix(c, Fb[y * SW + x], t); }
static VOID Round(INTN x, INTN y, INTN w, INTN h, INTN r, UINT32 c) {
    if (r * 2 > h) r = h / 2; if (r * 2 > w) r = w / 2;
    if (r < 0) r = 0;
    Fill(x + r, y, w - 2 * r, h, c); Fill(x, y + r, r, h - 2 * r, c); Fill(x + w - r, y + r, r, h - 2 * r, c);
    for (INTN j = 0; j < r; j++) for (INTN i = 0; i < r; i++) {
        UINT32 in = 0;
        for (INTN sj = 0; sj < 4; sj++) for (INTN si = 0; si < 4; si++) {
            INTN dx = (r - i) * 8 - si * 2 - 1, dy = (r - j) * 8 - sj * 2 - 1;
            if (dx * dx + dy * dy <= r * r * 64) in++;
        }
        if (!in) continue;
        UINT32 t = in * 255 / 16;
        Blend(x + i, y + j, c, t); Blend(x + w - 1 - i, y + j, c, t); Blend(x + i, y + h - 1 - j, c, t); Blend(x + w - 1 - i, y + h - 1 - j, c, t);
    }
}
static VOID Frame(INTN x, INTN y, INTN w, INTN h, INTN t, UINT32 c) { Fill(x, y, w, t, c); Fill(x, y + h - t, w, t, c); Fill(x, y, t, h, c); Fill(x + w - t, y, t, h, c); }

static INTN TextW(const FONT *f, CHAR16 *s) { INTN w = 0; for (; *s; s++) w += (*s >= 32 && *s < 127) ? f->g[*s - 32].adv : f->g['?' - 32].adv; return w; }
static INTN Text(INTN x, INTN y, const FONT *f, CHAR16 *s, UINT32 c, INTN maxw) {
    INTN x0 = x, dots = maxw > 0 && TextW(f, s) > maxw ? TextW(f, L"...") : 0;
    for (; *s; s++) {
        CHAR16 ch = (*s >= 32 && *s < 127) ? *s : '?';
        const GLYPH *g = &f->g[ch - 32];
        if (dots && x - x0 + g->adv > maxw - dots) { Text(x, y, f, L"...", c, 0); return x - x0 + dots; }
        const unsigned char *b = f->bits + g->off;
        for (INTN j = 0; j < g->h; j++) for (INTN i = 0; i < g->w; i++) {
            UINTN k = j * g->w + i; UINT32 a = (b[k >> 1] >> ((k & 1) * 4)) & 15;
            if (a) Blend(x + g->x + i, y + g->y + j, c, a * 17);
        }
        x += g->adv;
    }
    return x - x0;
}
static VOID Icon(INTN x, INTN y, UINTN id, UINT32 c) {
    const ICONIMG *im = &(S == 2 ? Icons36 : Icons18)[id];
    for (INTN j = 0; j < im->n; j++) for (INTN i = 0; i < im->n; i++) {
        UINTN k = j * im->n + i; UINT32 a = (im->bits[k >> 1] >> ((k & 1) * 4)) & 15;
        if (a) Blend(x + i, y + j, c, a * 17);
    }
}
#define ICON (18 * S)
static VOID TextC(INTN cx, INTN y, const FONT *f, CHAR16 *s, UINT32 c) { Text(cx - TextW(f, s) / 2, y, f, s, c, 0); }

static VOID Blit(INTN x, INTN y, INTN w, INTN h) {
    if (x < 0) { w += x; x = 0; } if (y < 0) { h += y; y = 0; }
    if (x + w > SW) w = SW - x; if (y + h > SH) h = SH - y;
    if (w > 0 && h > 0) Gop->Blt(Gop, (EFI_GRAPHICS_OUTPUT_BLT_PIXEL *)Fb, EfiBltBufferToVideo, x, y, x, y, w, h, SW * 4);
}

/* ---------------------------------------------------------------- pointer */
static const char *Arrow[] = {
    "X           ", "XX          ", "X.X         ", "X..X        ", "X...X       ", "X....X      ", "X.....X     ",
    "X......X    ", "X.......X   ", "X........X  ", "X.........X ", "X......XXXXX", "X...X..X    ", "X..XX..X    ",
    "X.X  X..X   ", "XX   X..X   ", "X     X..X  ", "      X..X  ", "       XX   " };
static VOID CursorDraw(BOOLEAN on) {
    if (Mx < 0 || (!Sp && !Ap)) return;
    INTN w = 12 * S, h = 19 * S;
    if (!on) { Blit(Mx, My, w, h); return; }
    UINT32 buf[24 * 38];
    for (INTN j = 0; j < h; j++) for (INTN i = 0; i < w; i++) {
        INTN x = Mx + i, y = My + j; char c = Arrow[j / S][i / S];
        UINT32 under = (x < SW && y < SH) ? Fb[y * SW + x] : 0;
        buf[j * w + i] = c == 'X' ? 0x000000 : c == '.' ? 0xFFFFFF : under;
    }
    INTN bw = Mx + w > SW ? SW - Mx : w, bh = My + h > SH ? SH - My : h;
    if (bw > 0 && bh > 0) Gop->Blt(Gop, (EFI_GRAPHICS_OUTPUT_BLT_PIXEL *)buf, EfiBltBufferToVideo, 0, 0, Mx, My, bw, bh, w * 4);
}
static VOID Present(VOID) { Blit(0, 0, SW, SH); CursorDraw(TRUE); }

/* ---------------------------------------------------------------- init */
BOOLEAN GuiInit(BOOLEAN wantPointer, UINT32 theme) {
    P = theme == THEME_LIGHT ? Light : Dark;
    EFI_GUID gg = EFI_GRAPHICS_OUTPUT_PROTOCOL_GUID;
    if (EFI_ERROR(BS->HandleProtocol(ST->ConsoleOutHandle, &gg, (VOID **)&Gop)) &&
        EFI_ERROR(BS->LocateProtocol(&gg, NULL, (VOID **)&Gop))) return FALSE;
    if (!Gop || !Gop->Mode || !Gop->Mode->Info) return FALSE;
    SW = Gop->Mode->Info->HorizontalResolution; SH = Gop->Mode->Info->VerticalResolution;
    if (SW < 800 || SH < 560) return FALSE;
    S = (SW >= 1900 && SH >= 1150) ? 2 : 1;
    FR = S == 2 ? &Reg30 : &Reg15; FB = S == 2 ? &Bold30 : &Bold15;
    Fb = AllocatePool(SW * SH * 4); Saved = AllocatePool(SW * SH * 4); Dim = AllocatePool(SW * SH * 4);
    if (!Fb || !Saved || !Dim) return FALSE;
    SetMem(Saved, SW * SH * 4, 0);
    Sp = NULL; Ap = NULL; Mx = My = -1; Btn = FALSE;
    if (wantPointer) {
        EFI_GUID ag = EFI_ABSOLUTE_POINTER_PROTOCOL_GUID, sg = EFI_SIMPLE_POINTER_PROTOCOL_GUID;
        {   /* like the shell's "connect -r": USB and I2C trackpads often have no driver until asked (PartMgr does this too) */
            EFI_HANDLE *hs = NULL; UINTN n = 0;
            if (!EFI_ERROR(BS->LocateHandleBuffer(AllHandles, NULL, NULL, &n, &hs)) && hs) {
                for (UINTN i = 0; i < n; i++) BS->ConnectController(hs[i], NULL, NULL, TRUE);
                FreePool(hs);
            }
        }
        if (EFI_ERROR(BS->HandleProtocol(ST->ConsoleInHandle, &ag, (VOID **)&Ap))) { Ap = NULL; BS->LocateProtocol(&ag, NULL, (VOID **)&Ap); }
        if (EFI_ERROR(BS->HandleProtocol(ST->ConsoleInHandle, &sg, (VOID **)&Sp))) { Sp = NULL; BS->LocateProtocol(&sg, NULL, (VOID **)&Sp); }
        if (Ap && (!Ap->Mode || Ap->Mode->AbsoluteMaxX <= Ap->Mode->AbsoluteMinX || Ap->Mode->AbsoluteMaxY <= Ap->Mode->AbsoluteMinY)) Ap = NULL;
        if (Ap) Ap->Reset(Ap, FALSE);
        if (Sp) Sp->Reset(Sp, FALSE);
    }   /* the arrow only appears once the pointer has really moved, so a dead trackpad leaves no stuck cursor */
    ST->ConOut->EnableCursor(ST->ConOut, FALSE);
    return TRUE;
}
VOID GuiDone(VOID) {
    if (!Fb) return;
    Fill(0, 0, SW, SH, 0); Blit(0, 0, SW, SH);
    FreePool(Fb); if (Saved) FreePool(Saved); if (Dim) FreePool(Dim);
    Fb = Saved = Dim = NULL; Last = NULL;
}

/* ---------------------------------------------------------------- events */
static BOOLEAN Inside(HIT *h) { return Mx >= h->x && Mx < h->x + h->w && My >= h->y && My < h->y + h->h; }
/* the boot-order strip: segments can be dragged to a new place */
static INTN StripX0, StripW; static UINT32 StripN;
static BOOLEAN BarArm, BarOn; static UINT32 BarRow, BarTo; static INTN BarX0;
UINT32 GuiDragTo(VOID) { return DropTo; }
static UINT32 SegAt(INTN x) {
    if (!StripN || StripW <= 0) return 0;
    INTN i = (x - StripX0) * (INTN)StripN / StripW;
    if (i < 0) i = 0; if (i >= (INTN)StripN) i = StripN - 1;
    return (UINT32)i;
}
static BOOLEAN PollPointer(EFI_INPUT_KEY *k) {
    BOOLEAN click = FALSE, release = FALSE, moved = FALSE, b = Btn, apb = FALSE, spb = FALSE, got = FALSE; INTN ox = Mx, oy = My;
    if (Ap) {
        EFI_ABSOLUTE_POINTER_STATE st;
        if (!EFI_ERROR(Ap->GetState(Ap, &st))) {
            EFI_ABSOLUTE_POINTER_MODE *m = Ap->Mode;
            /* only follow it when its own position changes: some firmwares report one fixed point forever, which
               would drag the cursor back there on every poll and cancel the trackpad */
            static UINT64 lx = (UINT64)-1, ly = (UINT64)-1;
            if (st.CurrentX != lx || st.CurrentY != ly) {
                INTN nx = (INTN)((st.CurrentX - m->AbsoluteMinX) * (UINT64)(SW - 1) / (m->AbsoluteMaxX - m->AbsoluteMinX));
                INTN ny = (INTN)((st.CurrentY - m->AbsoluteMinY) * (UINT64)(SH - 1) / (m->AbsoluteMaxY - m->AbsoluteMinY));
                if ((lx != (UINT64)-1 || (st.ActiveButtons & 1)) && (nx != Mx || ny != My)) { Mx = nx; My = ny; moved = TRUE; }
                lx = st.CurrentX; ly = st.CurrentY;
            }
            apb = (st.ActiveButtons & 1) != 0; got = TRUE;
        }
    }
    if (Sp) {
        EFI_SIMPLE_POINTER_STATE st;
        if (!EFI_ERROR(Sp->GetState(Sp, &st))) {
            INT64 rx = Sp->Mode->ResolutionX ? (INT64)Sp->Mode->ResolutionX : 8, ry = Sp->Mode->ResolutionY ? (INT64)Sp->Mode->ResolutionY : 8;
            INTN dx = (INTN)(st.RelativeMovementX * 6 * S / rx), dy = (INTN)(st.RelativeMovementY * 6 * S / ry);
            if (!dx && st.RelativeMovementX) dx = st.RelativeMovementX > 0 ? 1 : -1;
            if (!dy && st.RelativeMovementY) dy = st.RelativeMovementY > 0 ? 1 : -1;
            if (dx || dy) {
                if (Mx < 0) { Mx = SW / 2; My = SH / 2; }
                Mx += dx; My += dy; moved = TRUE;
                if (Mx < 0) Mx = 0; if (My < 0) My = 0; if (Mx >= SW) Mx = SW - 1; if (My >= SH) My = SH - 1;
            }
            spb = st.LeftButton != 0; got = TRUE;
        }
    }
    if (got) b = apb || spb;
    click = b && !Btn; release = !b && Btn; Btn = b;
    if (BarArm) {
        if (moved && !BarOn && (Mx - BarX0 > 4 * S || BarX0 - Mx > 4 * S)) BarOn = TRUE;
        if (BarOn && moved) { BarTo = SegAt(Mx); GuiDraw(Last); }
        if (release) {
            BOOLEAN was = BarOn; BarArm = BarOn = FALSE; ClickRow = BarRow; DropTo = BarTo;
            if (was) GuiDraw(Last);
            k->ScanCode = was && BarTo != BarRow ? UI_DRAG : UI_ROW; k->UnicodeChar = 0;
            return TRUE;
        }
        if (moved && !BarOn) { INTN cx = Mx, cy = My; Mx = ox; My = oy; CursorDraw(FALSE); Mx = cx; My = cy; CursorDraw(TRUE); }
        return FALSE;
    }
    if (moved) {
        INTN cx = Mx, cy = My; Mx = ox; My = oy; CursorDraw(FALSE); Mx = cx; My = cy; CursorDraw(TRUE);
    }
    if (!click) return FALSE;
    for (UINTN i = NHits; i-- > 0;) if (Inside(&Hits[i])) {
        if (Hits[i].scan == UI_BAR && Last) {            /* a click on a segment, or the start of a drag */
            BarArm = TRUE; BarOn = FALSE; BarRow = Hits[i].val; BarTo = BarRow; BarX0 = Mx;
            return FALSE;
        }
        k->ScanCode = Hits[i].scan; k->UnicodeChar = Hits[i].ch;
        if (Hits[i].scan == UI_ROW || Hits[i].scan == UI_TOG) ClickRow = Hits[i].val;
        return TRUE;
    }
    return FALSE;
}
#ifdef GUI_SELFTEST
static int StepN;
#endif
EFI_INPUT_KEY GuiKey(VOID) {
#ifdef GUI_SELFTEST     /* make test builds: -DGUI_SELFTEST feeds a drag, a switch click and a row click, 3 s apart */
    if (StepN < 3) {
        EFI_INPUT_KEY t; BS->Stall(3000000); t.UnicodeChar = 0;
        if (StepN == 0) { ClickRow = 3; DropTo = 0; t.ScanCode = UI_DRAG; }
        else if (StepN == 1) { ClickRow = 1; t.ScanCode = UI_TOG; }
        else { ClickRow = 2; t.ScanCode = UI_ROW; }
        StepN++; return t;
    }
#endif
    EFI_INPUT_KEY k;
    for (;;) {
        if (!EFI_ERROR(ST->ConIn->ReadKeyStroke(ST->ConIn, &k))) return k;
        k.ScanCode = 0; k.UnicodeChar = 0;
        if (Sp || Ap) { if (PollPointer(&k)) return k; }
        BS->Stall(10000);
    }
}
UINT32 GuiClickRow(VOID) { return ClickRow; }
VOID GuiPointerInfo(CHAR16 *out, UINTN size) {
    CHAR16 *a = Ap ? L"absolute (touch/tablet)" : L"", *r = Sp ? L"mouse/trackpad" : L"";
    if (Ap || Sp) SPrint(out, size, L"Pointer: %s%s%s. The arrow appears once it moves.", a, Ap && Sp ? L" and " : L"", r);
    else SPrint(out, size, L"Pointer: none found (keyboard only)");
}

/* ---------------------------------------------------------------- the main screen */
static UINT32 CatColor(UINT8 cat) {
    switch (cat) {
    case CAT_OC:    return C_ORANGE;
    case CAT_WIN:   return 0x64D2FF;
    case CAT_OS:    return 0x32D74B;
    case CAT_SHELL: return 0xBF5AF2;
    case CAT_DISK:  return 0x5E5CE6;
    case CAT_USB:   return 0x40C8E0;
    case CAT_NET:   return 0xFFD60A;
    }
    return 0x8E8E93;
}
static const UINT8 CatIcon[] = { IC_CAT_UNKNOWN, IC_GEAR, IC_GRID, IC_MONITOR, IC_TERMINAL, IC_HDD, IC_USB, IC_NETWORK };

static VOID KeyName(CHAR16 ch, UINT16 scan, CHAR16 *out) {
    out[0] = 0;
    if (scan == 0x17) { StrCpy(out, L"Esc"); return; }
    if (ch == ' ') StrCpy(out, L"Space");
    else if (ch == CHAR_CARRIAGE_RETURN) StrCpy(out, L"Enter");
    else if (ch > ' ' && ch < 127) { out[0] = (ch >= 'a' && ch <= 'z') ? ch - 32 : ch; out[1] = 0; }
}
static INTN CapW(CHAR16 *name) { return name[0] ? TextW(FR, name) + 12 * S : 0; }
static INTN BtnW(CHAR16 *label, CHAR16 ch, UINT16 scan) { CHAR16 k[8]; KeyName(ch, scan, k); return TextW(FR, label) + 28 * S + (k[0] ? CapW(k) + 8 * S : 0); }
static INTN IBtnW(CHAR16 *label, CHAR16 ch, UINT16 scan) { return BtnW(label, ch, scan) + ICON + 7 * S; }
static VOID Cap(INTN x, INTN y, INTN h, CHAR16 *name, UINT32 fg) {          /* the key's name in a small outlined box */
    INTN w = CapW(name), ch = FR->height + 2 * S;
    if (!w) return;
    INTN cy = y + (h - ch) / 2;
    Round(x, cy, w, ch, 4 * S, Mix(fg, C_PANEL2, 90));
    Round(x + S, cy + S, w - 2 * S, ch - 2 * S, 3 * S, Mix(C_PANEL2, C_PANEL, 160));
    Text(x + 6 * S, cy + S, FR, name, fg, 0);
}
static VOID Button(INTN x, INTN y, INTN w, INTN h, CHAR16 *label, CHAR16 key, BOOLEAN on, BOOLEAN primary, INTN icon) {
    UINT32 bg = !on ? C_PANEL : primary ? C_ACCENT : C_PANEL2, fg = !on ? P.dis : primary ? 0xFFFFFF : C_TEXT;
    CHAR16 kn[8]; KeyName(key, 0, kn);
    INTN tw = TextW(FR, label), kw = kn[0] ? CapW(kn) + 8 * S : 0, iw = icon >= 0 ? ICON + 7 * S : 0;
    INTN cx = x + (w - (iw + tw + kw)) / 2;
    Round(x, y, w, h, 7 * S, bg);
    if (icon >= 0) Icon(cx, y + (h - ICON) / 2, (UINTN)icon, fg);
    Text(cx + iw, y + (h - FR->height) / 2, FR, label, fg, 0);
    if (kn[0]) Cap(cx + iw + tw + 8 * S, y, h, kn, on ? (primary ? 0xFFFFFF : C_DIM) : P.dis);
    if (on) Hit(x, y, w, h, 0, key, 0);
}
static VOID Switch(INTN x, INTN y, BOOLEAN on, BOOLEAN dim) {          /* the on/off pill of a row */
    INTN w = 34 * S, h = 18 * S;
    Round(x, y, w, h, h / 2, on ? (dim ? Mix(C_GREEN, C_PANEL, 120) : C_GREEN) : C_PANEL2);
    INTN r = h - 4 * S;
    Round(on ? x + w - r - 2 * S : x + 2 * S, y + 2 * S, r, r, r / 2, 0xFFFFFF);
}
static VOID Tag(INTN *x, INTN y, CHAR16 *s, UINT32 c) {                /* a small coloured pill; advances *x */
    INTN w = TextW(FR, s) + 16 * S, h = FR->height + 2 * S;
    Round(*x, y, w, h, h / 2, Mix(c, C_PANEL, 55));
    Text(*x + 8 * S, y + S, FR, s, c, 0);
    *x += w + 6 * S;
}

VOID GuiDraw(VIEW *v) {
    Last = v; NHits = 0;
    INTN m = 18 * S, lh = FR->height, y = 0;
    Fill(0, 0, SW, SH, C_BG);
    /* title */
    y = 14 * S;
    Icon(m, y, IC_ORDER, C_ACCENT);
    Text(m + ICON + 8 * S, y, FB, L"Boot Option Manager", C_TEXT, 0);
    Text(m + ICON + 8 * S + TextW(FB, L"Boot Option Manager") + 10 * S, y, FR, L"OpenCore tool", C_DIM, 0);
    {
        INTN h = lh + 10 * S, by = y - 5 * S, x = SW - m;
        struct { CHAR16 *l; CHAR16 k; INTN ic; } tb[] = { { L"Quit", 'q', IC_QUIT }, { L"Help", 'h', IC_HELP }, { L"Restore", 'i', IC_RESTORE }, { L"Backup", 'b', IC_SAVE } };
        for (UINTN i = 0; i < 4; i++) {
            INTN w = IBtnW(tb[i].l, tb[i].k, 0);
            if (x - w < m + 520 * S) { w = BtnW(tb[i].l, tb[i].k, 0); if (x - w < m + 520 * S) break; x -= w; Button(x, by, w, h, tb[i].l, tb[i].k, TRUE, FALSE, -1); }
            else { x -= w; Button(x, by, w, h, tb[i].l, tb[i].k, TRUE, FALSE, tb[i].ic); }
            x -= 8 * S;
        }
    }
    y += lh + 16 * S;
    Text(m, y, FR, v->Info, C_DIM, SW - 2 * m);
    y += lh + 10 * S;

    /* boot-order strip */
    INTN bx = m, bw = SW - 2 * m, bh = 54 * S, bary = y;
    StripX0 = bx + 3 * S; StripW = bw - 6 * S; StripN = v->NOrd;
    Round(bx, y, bw, bh, 10 * S, C_PANEL);
    if (v->NOrd) {
        CHAR16 *hint = L"Boot order, first to last. Drag a segment to reorder it";
        Text(SW - m - TextW(FR, hint), bary - lh - 10 * S, FR, hint, C_DIM, 0);
    }
    INTN sx0 = -1, sx1 = -1;
    for (UINT32 r = 0; r < v->NOrd && r < v->NRows; r++) {
        VROW *w = &v->Row[r];
        INTN x0 = StripX0 + (INTN)((INT64)r * StripW / (INT64)v->NOrd), x1 = StripX0 + (INTN)((INT64)(r + 1) * StripW / (INT64)v->NOrd);
        BOOLEAN lifted = BarOn && r == BarRow;
        UINT32 fc = CatColor(w->Cat);
        if (!w->On) fc = Mix(fc, C_PANEL, 90);
        if (lifted) {
            Frame(x0 + S, y + 3 * S, x1 - x0 - 2 * S, bh - 6 * S, S, C_DIM);     /* where it was */
            INTN nx = StripX0 + (INTN)((INT64)BarTo * StripW / (INT64)v->NOrd); x1 += nx - x0; x0 = nx;
        }
        Round(x0 + S, y + 3 * S, x1 - x0 - 2 * S, bh - 6 * S, 7 * S, fc);
        CHAR16 lab[120]; SPrint(lab, sizeof(lab), L"%d  %s", (INTN)r + 1, w->Desc);
        INTN avail = x1 - x0 - 2 * ICON - 8 * S, lw = ICON + 6 * S + TextW(FR, lab);
        if (avail > 24 * S) {
            INTN tw = lw - ICON - 6 * S; if (tw > avail - ICON) tw = avail - ICON;
            INTN lx = (x0 + x1 - (ICON + 6 * S + tw)) / 2;
            Icon(lx, y + (bh - ICON) / 2, CatIcon[w->Cat < 8 ? w->Cat : 0], P.segtext);
            Text(lx + ICON + 6 * S, y + (bh - lh) / 2, FR, lab, P.segtext, tw);
        } else if (ICON + 8 * S <= x1 - x0) Icon((x0 + x1 - ICON) / 2, y + (bh - ICON) / 2, CatIcon[w->Cat < 8 ? w->Cat : 0], P.segtext);
        if (!lifted) Hit(x0, y, x1 - x0, bh, UI_BAR, 0, r);
        if (r == v->Sel) { sx0 = x0; sx1 = x1; }
    }
    if (BarOn && BarTo < v->NOrd) {                  /* where it would land */
        INTN ix = StripX0 + (INTN)((INT64)(BarTo > BarRow ? BarTo + 1 : BarTo) * StripW / (INT64)v->NOrd);
        Fill(ix - S, y + S, 2 * S, bh - 2 * S, C_TEXT);
    }
    if (sx0 >= 0) Frame(sx0, y, sx1 - sx0, bh, 2 * S, C_TEXT);
    if (!v->NOrd) TextC(bx + bw / 2, y + (bh - lh) / 2, FR, L"BootOrder is empty. Use \"In order\" on an entry below to add it.", C_DIM);
    y += bh + 14 * S;

    /* toolbar */
    struct { CHAR16 *l; CHAR16 k; BOOLEAN on; INTN ic; } tb[] = {
        { L"Up", '[', v->CanUp, IC_UP }, { L"Down", ']', v->CanDown, IC_DOWN },
        { v->SelOn ? L"Disable" : L"Enable", ' ', v->CanToggle, IC_TOGGLE },
        { v->SelInOrder ? L"Not in order" : L"In order", 'o', v->HasSel, IC_ORDER },
        { v->SelNext ? L"Clear next" : L"Next boot", 'n', v->CanBoot, IC_NEXT },
        { L"Add", 'a', v->CanEdit, IC_NEW }, { L"Rename", 'r', v->CanToggle, IC_NAME }, { L"Delete", 'x', v->HasSel, IC_DELETE },
    };
    INTN x = m, th = lh + 16 * S;
    INTN wb = IBtnW(L"Boot now", CHAR_CARRIAGE_RETURN, 0);
    for (UINTN i = 0; i < sizeof(tb) / sizeof(tb[0]); i++) {
        INTN w = IBtnW(tb[i].l, tb[i].k, 0);
        if (x + w > SW - m - wb - 16 * S) { w = BtnW(tb[i].l, tb[i].k, 0); if (x + w > SW - m - wb - 16 * S) break; Button(x, y, w, th, tb[i].l, tb[i].k, tb[i].on, FALSE, -1); }
        else Button(x, y, w, th, tb[i].l, tb[i].k, tb[i].on, FALSE, tb[i].ic);
        x += w + 8 * S;
    }
    Button(SW - m - wb, y, wb, th, L"Boot now", CHAR_CARRIAGE_RETURN, v->CanBoot, TRUE, IC_PLAY);
    y += th + 14 * S;

    /* table */
    INTN tx = m, tw = SW - 2 * m, rh = lh + 14 * S;
    INTN cx[7] = { 0, 44, 150, 214, 560, 0, 0 };
    for (int i = 0; i < 5; i++) cx[i] = tx + 12 * S + cx[i] * S * (tw - 24 * S) / (1240 * S);
    CHAR16 *hd[5] = { L"#", L"Entry", L"On", L"Description", L"Location" };
    INTN detailh = 2 * (lh + 2 * S) + 16 * S;
    INTN bottom = SH - m - (lh + 8 * S) * 3 - detailh - 10 * S;
    Round(tx, y, tw, bottom - y, 10 * S, C_PANEL);
    for (int i = 0; i < 5; i++) Text(cx[i], y + 8 * S, FB, hd[i], C_DIM, 0);
    Text(tx + tw - 12 * S - TextW(FB, L"Status"), y + 8 * S, FB, L"Status", C_DIM, 0);
    y += rh;
    Fill(tx, y - 3 * S, tw, S, C_LINE);
    UINT32 fit = (UINT32)((bottom - y - 6 * S) / rh), top = 0;
    if (fit < 1) fit = 1;
    if (v->Sel >= fit) top = v->Sel - fit + 1;
    for (UINT32 r = top; r < v->NRows && r < top + fit; r++, y += rh) {
        VROW *w = &v->Row[r];
        if (r == v->Sel) Round(tx + 4 * S, y, tw - 8 * S, rh - 2 * S, 6 * S, C_SELROW);
        BOOLEAN live = w->InOrder && w->On && !w->Missing;
        UINT32 fg = w->Missing ? C_RED : live ? C_TEXT : C_DIM;
        INTN ty = y + (rh - lh) / 2 - S;
        Text(cx[0], ty, FR, w->Pos, C_DIM, cx[1] - cx[0] - 6 * S);
        Text(cx[1], ty, FR, w->Entry, C_DIM, cx[2] - cx[1] - 8 * S);
        if (!w->Missing) { Switch(cx[2], y + (rh - 18 * S) / 2 - S, w->On, !w->InOrder); Hit(cx[2] - 4 * S, y, 42 * S, rh, UI_TOG, 0, r); }
        Icon(cx[3], y + (rh - ICON) / 2 - S, CatIcon[w->Cat < 8 ? w->Cat : 0], live ? CatColor(w->Cat) : Mix(CatColor(w->Cat), C_PANEL, 110));
        Text(cx[3] + ICON + 8 * S, ty, FR, w->Desc, fg, cx[4] - cx[3] - ICON - 16 * S);
        Text(cx[4], ty, FR, w->Dev, C_DIM, tx + tw - 12 * S - 200 * S - cx[4]);
        INTN tgx = tx + tw - 12 * S;
        {   /* tags, right-aligned: measure first */
            CHAR16 *tg[5]; UINT32 tc[5]; UINTN nt = 0;
            if (w->OC) { tg[nt] = L"OpenCore"; tc[nt++] = C_ORANGE; }
            if (w->Cur) { tg[nt] = L"current"; tc[nt++] = C_GREEN; }
            if (w->Next) { tg[nt] = L"next boot"; tc[nt++] = C_ACCENT; }
            if (w->Missing) { tg[nt] = L"missing"; tc[nt++] = C_RED; }
            else if (!w->InOrder) { tg[nt] = L"not in order"; tc[nt++] = C_DIM; }
            else if (!w->On) { tg[nt] = L"disabled"; tc[nt++] = C_DIM; }
            INTN tot = 0; for (UINTN q = 0; q < nt; q++) tot += TextW(FR, tg[q]) + 22 * S;
            INTN px = tgx - tot + 6 * S;
            for (UINTN q = 0; q < nt; q++) Tag(&px, y + (rh - (lh + 2 * S)) / 2 - S, tg[q], tc[q]);
        }
        Hit(tx, y, tw, rh, UI_ROW, 0, r);
    }
    /* the selected entry's full device path */
    y = bottom + 10 * S;
    Round(tx, y, tw, detailh, 8 * S, C_PANEL);
    {
        INTN pw = tw - 2 * 14 * S;
        CHAR16 l1[300], l2[300]; UINTN i = 0, j = 0;
        l1[0] = l2[0] = 0;
        if (v->HasSel) {
            CHAR16 *p = v->Path, tmp[300]; UINTN n = StrLen(p), cut = n < 299 ? n : 299;
            for (;;) { StrnCpy(tmp, p, cut); tmp[cut] = 0; if (cut <= 1 || TextW(FR, tmp) <= pw) break; cut--; }
            for (i = 0; i < cut && i < 299; i++) l1[i] = p[i];
            l1[i] = 0;
            for (j = 0; cut + j < n && j < 299; j++) l2[j] = p[cut + j];
            l2[j] = 0;
        }
        Text(tx + 14 * S, y + 8 * S, FR, v->HasSel ? l1 : L"No boot entries found.", v->HasSel ? C_TEXT : C_DIM, pw);
        if (l2[0]) Text(tx + 14 * S, y + 8 * S + lh + 2 * S, FR, l2, C_TEXT, pw);
    }
    /* footer */
    y = bottom + 10 * S + detailh + 10 * S;
    {
        CHAR16 t[220]; SPrint(t, sizeof(t), L"%d entr%s, %d in the boot order. Changes are written to NVRAM at once; a snapshot is kept in \\BootMgr.auto.bak.",
                              v->NRows, v->NRows == 1 ? L"y" : L"ies", v->NOrd);
        Text(m, y, FR, t, C_DIM, SW - 2 * m);
    }
    y += lh + 8 * S;
    if (v->Status[0]) { Icon(m, y + (lh - ICON) / 2, IC_WARN, C_RED); Text(m + ICON + 8 * S, y, FR, v->Status, C_RED, SW - 2 * m - ICON - 8 * S); }
    y += lh + 8 * S;
    if (v->Msg[0]) {
        UINT32 c = v->MsgKind == 2 ? C_RED : v->MsgKind == 1 ? C_GREEN : C_DIM;
        Icon(m, y + (lh - ICON) / 2, v->MsgKind == 2 ? IC_WARN : v->MsgKind == 1 ? IC_OK : IC_INFO, c);
        Text(m + ICON + 8 * S, y, FR, v->Msg, c, SW - 2 * m - ICON - 8 * S);
    }
    if (!BarOn) { CopyMem(Saved, Fb, SW * SH * 4); DimOk = FALSE; }
    Present();
}

/* ---------------------------------------------------------------- dialogs */
#define MAXL 40
static UINTN Wrap(CHAR16 *text, CHAR16 lines[MAXL][200], INTN maxw) {
    UINTN n = 0; CHAR16 *p = text;
    while (*p && n < MAXL) {
        CHAR16 line[200]; UINTN k = 0;
        while (*p && *p != '\n' && *p != '\r' && k < 199) line[k++] = *p++;
        line[k] = 0;
        while (*p == '\r') p++;
        if (*p == '\n') p++;
        CHAR16 *s = line;
        do {
            UINTN cut = StrLen(s);
            while (TextW(FR, s) > maxw && cut > 1) {
                CHAR16 save = s[cut]; s[cut] = 0; INTN w = TextW(FR, s); s[cut] = save;
                if (w <= maxw) { UINTN c2 = cut; while (c2 > 0 && s[c2] != ' ') c2--; if (c2 > 0) cut = c2; break; }
                cut--;
            }
            if (n < MAXL) { StrnCpy(lines[n], s, cut); lines[n][cut] = 0; n++; }
            s += cut; while (*s == ' ') s++;
        } while (*s && n < MAXL);
    }
    return n;
}
typedef struct { CHAR16 *l; CHAR16 key; UINT16 scan; BOOLEAN primary, danger; } DBTN;
static CHAR16 WrapBuf[MAXL][200];
static VOID Card(CHAR16 *title, CHAR16 *text, BOOLEAN warn, INTN extra, DBTN *b, UINTN nb, INTN *ox, INTN *oy, INTN *ow) {
    if (!DimOk) { for (INTN i = 0; i < SW * SH; i++) Dim[i] = Mix(0, Saved[i], 140); DimOk = TRUE; }
    CopyMem(Fb, Dim, SW * SH * 4);
    NHits = 0;
    INTN w = 640 * S; if (w > SW - 40 * S) w = SW - 40 * S;
    INTN pad = 22 * S, lh = FR->height + 4 * S;
    UINTN n = text ? Wrap(text, WrapBuf, w - 2 * pad) : 0;
    INTN h = pad + FB->height + 14 * S + (INTN)n * lh + extra + 18 * S + (FR->height + 16 * S) + pad;
    if (h > SH - 20 * S) h = SH - 20 * S;
    INTN x = (SW - w) / 2, y = (SH - h) / 2;
    Round(x + 4 * S, y + 6 * S, w, h, 14 * S, P.shadow);
    Round(x, y, w, h, 14 * S, C_PANEL);
    INTN yy = y + pad;
    Icon(x + pad, yy + (FB->height - ICON) / 2, warn ? IC_WARN : IC_INFO, warn ? C_RED : C_ACCENT);
    Text(x + pad + ICON + 10 * S, yy, FB, title, C_TEXT, w - 2 * pad - ICON - 10 * S);
    yy += FB->height + 14 * S;
    for (UINTN i = 0; i < n && yy < y + h - pad; i++, yy += lh) Text(x + pad, yy, FR, WrapBuf[i], C_TEXT, w - 2 * pad);
    *ox = x + pad; *oy = yy; *ow = w - 2 * pad;
    INTN bh = FR->height + 16 * S, bx = x + w - pad, by = y + h - pad - bh;
    for (UINTN i = nb; i-- > 0;) {
        INTN bw = BtnW(b[i].l, b[i].key, b[i].scan); bx -= bw;
        Round(bx, by, bw, bh, 7 * S, b[i].danger ? C_RED : b[i].primary ? C_ACCENT : C_PANEL2);
        {
            CHAR16 kn[8]; KeyName(b[i].key, b[i].scan, kn);
            UINT32 fg = (b[i].danger || b[i].primary) ? 0xFFFFFF : C_TEXT;
            INTN tw = TextW(FR, b[i].l), kw = kn[0] ? CapW(kn) + 8 * S : 0, cx = bx + (bw - (tw + kw)) / 2;
            Text(cx, by + 8 * S, FR, b[i].l, fg, 0);
            if (kn[0]) Cap(cx + tw + 8 * S, by, bh, kn, fg == 0xFFFFFF ? 0xFFFFFF : C_DIM);
        }
        Hit(bx, by, bw, bh, b[i].scan, b[i].key, 0);
        bx -= 10 * S;
    }
}
static VOID Restore(VOID) { NHits = 0; if (Last) GuiDraw(Last); else { CopyMem(Fb, Saved, SW * SH * 4); Present(); } }

VOID GuiNote(CHAR16 *title, CHAR16 *text, BOOLEAN warn) {
    DBTN b[1] = { { L"OK", CHAR_CARRIAGE_RETURN, 0, TRUE, FALSE } };
    INTN x, y, w; Card(title, text, warn, 0, b, 1, &x, &y, &w); Present();
    for (;;) { EFI_INPUT_KEY k = GuiKey(); if (k.UnicodeChar || k.ScanCode == 0x17) break; }
    Restore();
}
BOOLEAN GuiAsk(CHAR16 *title, CHAR16 *text, BOOLEAN warn) {
    DBTN b[2] = { { L"No", 'n', 0, FALSE, FALSE }, { L"Yes", 'y', 0, !warn, warn } };
    INTN x, y, w; Card(title, text, warn, 0, b, 2, &x, &y, &w); Present();
    BOOLEAN r;
    for (;;) {
        EFI_INPUT_KEY k = GuiKey();
        if (k.UnicodeChar == 'y' || k.UnicodeChar == 'Y') { r = TRUE; break; }
        if (k.UnicodeChar == 'n' || k.UnicodeChar == 'N' || k.ScanCode == 0x17) { r = FALSE; break; }
    }
    Restore();
    return r;
}
BOOLEAN GuiInput(CHAR16 *title, CHAR16 *text, CHAR16 *buf, UINTN max) {
    DBTN b[2] = { { L"Cancel", 0, 0x17, FALSE, FALSE }, { L"OK", CHAR_CARRIAGE_RETURN, 0, TRUE, FALSE } };
    INTN fh = FR->height + 14 * S, x, y, w;
    UINTN len = StrLen(buf); BOOLEAN r;
    for (;;) {
        Card(title, text, FALSE, fh + 12 * S, b, 2, &x, &y, &w);
        y += 8 * S;
        Round(x, y, w, fh, 6 * S, P.field); Frame(x, y, w, fh, S, C_ACCENT);
        INTN tw = Text(x + 10 * S, y + 7 * S, FR, buf, C_TEXT, w - 24 * S);
        Fill(x + 10 * S + tw + S, y + 6 * S, 2 * S, FR->height + 2 * S, C_ACCENT);
        Present();
        EFI_INPUT_KEY k = GuiKey();
        if (k.ScanCode == 0x17) { r = FALSE; break; }
        if (k.UnicodeChar == CHAR_CARRIAGE_RETURN) { r = TRUE; break; }
        if (k.UnicodeChar == CHAR_BACKSPACE) { if (len) buf[--len] = 0; continue; }
        if (k.UnicodeChar >= 32 && k.UnicodeChar < 127 && len + 1 < max) { buf[len++] = k.UnicodeChar; buf[len] = 0; }
    }
    Restore();
    return r;
}
int GuiChoose(CHAR16 *title, CHAR16 *text, CHAR16 **items, UINTN n, UINTN def) {
    DBTN b[2] = { { L"Cancel", 0, 0x17, FALSE, FALSE }, { L"OK", CHAR_CARRIAGE_RETURN, 0, TRUE, FALSE } };
    INTN ih = FR->height + 10 * S, x, y, w, vis = n < 10 ? (INTN)n : 10;
    UINTN sel = def, top = 0; int r;
    if (!n) return -1;
    for (;;) {
        if (sel < top) top = sel;
        if (sel >= top + (UINTN)vis) top = sel - vis + 1;
        Card(title, text, FALSE, vis * ih + 12 * S, b, 2, &x, &y, &w);
        y += 6 * S;
        Round(x, y, w, vis * ih, 6 * S, P.field);
        for (UINTN i = top; i < n && i < top + (UINTN)vis; i++) {
            INTN iy = y + (INTN)(i - top) * ih;
            if (i == sel) Round(x + 3 * S, iy + S, w - 6 * S, ih - 2 * S, 5 * S, C_SELROW);
            Text(x + 12 * S, iy + 5 * S, FR, items[i], C_TEXT, w - 24 * S);
            Hit(x, iy, w, ih, UI_ROW, 0, (UINT32)i);
        }
        Present();
        EFI_INPUT_KEY k = GuiKey();
        if (k.ScanCode == 0x17) { r = -1; break; }
        if (k.UnicodeChar == CHAR_CARRIAGE_RETURN) { r = (int)sel; break; }
        if (k.ScanCode == 1 && sel > 0) sel--;
        if (k.ScanCode == 2 && sel + 1 < n) sel++;
        if (k.ScanCode == 5) sel = 0;
        if (k.ScanCode == 6) sel = n - 1;
        if (k.ScanCode == 9) sel = sel > 10 ? sel - 10 : 0;
        if (k.ScanCode == 10) sel = sel + 10 < n ? sel + 10 : n - 1;
        if (k.ScanCode == UI_ROW) { if (ClickRow == sel) { r = (int)sel; break; } sel = ClickRow; }
    }
    Restore();
    return r;
}
