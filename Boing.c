/*
 * VagaFileManager - two-pane file manager for AmigaOS 4.1
 * Copyright (C) 2026 vagappc
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

/* Finestra "Special Boing Thanks" (pulsante della finestra Informazioni).
 *
 * In alto un riquadro come la demo Boing: griglia viola su fondo grigio,
 * pavimento in prospettiva, la sfera a scacchi rossi e bianchi che ruota
 * e rimbalza, con la sua ombra sulla parete.  Sotto, i ringraziamenti in
 * ordine casuale a ogni apertura.
 *
 * Memoria: niente immagini nel programma.  La sfera e' calcolata
 * all'apertura (una sola volta per pixel, in virgola mobile) in tabelle
 * intere; a ogni fotogramma solo aritmetica intera, cosi' va bene anche
 * sulle CPU senza FPU (A1222).  Tutto viene liberato alla chiusura.
 * Ogni fotogramma ridisegna solo il rettangolo che contiene la sfera e
 * l'ombra, vecchie e nuove (WritePixelArray ARGB); ogni 2 secondi, e
 * all'apertura, l'intero riquadro.
 */

#include "VagaFileManager.h"
#include <devices/timer.h>
#include <gadgets/space.h>
#include <proto/space.h>
#include <proto/graphics.h>

#define GID_BOING_OK   9101

#define BOING_TICK_US  40000    /* 25 fotogrammi al secondo */
#define BOING_FULL     50       /* ridisegno completo ogni 50 fotogrammi */
#define BOING_MIN_W    320
#define BOING_MIN_H    200

#define COL_BG     0xFF7F8B99UL     /* grigio azzurro dell'originale */
#define COL_GRID   0xFF9B30C8UL     /* viola */

/* ---- ringraziamenti ---- */

struct Thanks
{
    CONST_STRPTR nick;
    ULONG msg;
};

static const struct Thanks gThanks[] =
{
    { "ldg72",     MSG_THANKS_LDG72 },
    { "Flash",     MSG_THANKS_FLASH },
    { "Kaffeine",  MSG_THANKS_KAFFEINE },
    { "ACube",     MSG_THANKS_ACUBE },
    { "AlfredONE", MSG_THANKS_ALFREDONE },
    { "emeck",     MSG_THANKS_EMECK },
};
#define THANKS_COUNT (sizeof(gThanks) / sizeof(gThanks[0]))

/* ---- scena ---- */

struct BoingScene
{
    LONG w, h;                  /* riquadro */
    ULONG *bg;                  /* sfondo w*h ARGB */
    ULONG *tmp;                 /* rettangolo da comporre */
    LONG tmpSize;               /* pixel di tmp */

    LONG r, d;                  /* raggio e diametro della sfera */
    UWORD *lon;                 /* per pixel: longitudine 0..65535 */
    UBYTE *lat;                 /* per pixel: fascia di latitudine */
    UBYTE *shade;               /* per pixel: luce 0..255 */
    UBYTE *alpha;               /* per pixel: copertura 0..255 */
    LONG shadowDx, shadowDy;

    LONG x, y;                  /* posizione (16.16) dell'angolo in alto a sinistra */
    LONG vx, vy, g;             /* velocita' e gravita' (16.16) */
    LONG floorY;                /* y massima dell'angolo (16.16) */
    UWORD phase;                /* rotazione */
    LONG prevX, prevY;          /* ultimo rettangolo disegnato (pixel) */
    BOOL drawn;
    ULONG ticks;
};

/* radice quadrata senza libm (Newton), solo per 0 <= v <= ~4 */
static float BoingSqrt(float v)
{
    float s = (v > 1.0f) ? v : 1.0f;
    int i;
    if (v <= 0.0f) return 0.0f;
    for (i = 0; i < 8; i++) s = 0.5f * (s + v / s);
    return s;
}

/* atan2 approssimata (errore ~0.005 rad): basta per i bordi degli scacchi */
static float BoingAtan2(float y, float x)
{
    const float pi = 3.14159265f;
    float ax = x < 0 ? -x : x, ay = y < 0 ? -y : y;
    float a, z;
    if (ax < 1e-6f && ay < 1e-6f) return 0.0f;
    if (ax >= ay)
    {
        z = ay / ax;
        a = (pi / 4.0f) * z - z * (z - 1.0f) * (0.2447f + 0.0663f * z);
    }
    else
    {
        z = ax / ay;
        a = pi / 2.0f - ((pi / 4.0f) * z - z * (z - 1.0f) * (0.2447f + 0.0663f * z));
    }
    if (x < 0) a = pi - a;
    if (y < 0) a = -a;
    return a;
}

static void PutPix(struct BoingScene *s, LONG x, LONG y, ULONG c)
{
    if (x >= 0 && y >= 0 && x < s->w && y < s->h) s->bg[y * s->w + x] = c;
}

static void Line(struct BoingScene *s, LONG x0, LONG y0, LONG x1, LONG y1, ULONG c)
{
    LONG dx = x1 > x0 ? x1 - x0 : x0 - x1, sx = x0 < x1 ? 1 : -1;
    LONG dy = y1 > y0 ? y0 - y1 : y1 - y0, sy = y0 < y1 ? 1 : -1;
    LONG err = dx + dy, e2;
    for (;;)
    {
        PutPix(s, x0, y0, c);
        if (x0 == x1 && y0 == y1) break;
        e2 = 2 * err;
        if (e2 >= dy) { err += dy; x0 += sx; }
        if (e2 <= dx) { err += dx; y0 += sy; }
    }
}

/* Sfondo: parete a griglia e pavimento in prospettiva. */
static void DrawBackground(struct BoingScene *s)
{
    LONG w = s->w, h = s->h, i, n;
    LONG left = w * 16 / 100, right = w * 84 / 100;
    LONG top = h * 12 / 100, bottom = h * 80 / 100, floorB = h * 95 / 100;
    LONG fl = w * 6 / 100, fr = w * 94 / 100;
    LONG cells = 14, step;

    for (i = 0; i < w * h; i++) s->bg[i] = COL_BG;

    step = (right - left) / cells;
    if (step < 4) step = 4;
    right = left + step * cells;
    /* parete */
    for (i = 0; i <= cells; i++)
        Line(s, left + i * step, top, left + i * step, bottom, COL_GRID);
    for (n = bottom; n >= top; n -= step)
        Line(s, left, n, right, n, COL_GRID);
    Line(s, left, top, right, top, COL_GRID);
    /* pavimento: linee verso il basso che si allargano */
    for (i = 0; i <= cells; i++)
        Line(s, left + i * step, bottom, fl + (fr - fl) * i / cells, floorB, COL_GRID);
    for (n = 1; n <= 3; n++)
    {
        LONG y = bottom + (floorB - bottom) * n * n / 9;
        LONG xl = left + (fl - left) * n * n / 9;
        LONG xr = right + (fr - right) * n * n / 9;
        Line(s, xl, y, xr, y, COL_GRID);
    }

    /* la sfera tocca il pavimento a meta' della sua profondita' */
    s->floorY = ((bottom + floorB) / 2 - s->d) << 16;
}

/* Tabelle per pixel della sfera (inclinata come l'originale). */
static BOOL BuildBall(struct BoingScene *s)
{
    const float ct = 0.93969f, st = 0.34202f;          /* 20 gradi */
    const float lx = -0.45f, ly = -0.55f, lz = 0.70f;  /* luce in alto a sinistra */
    const float pi = 3.14159265f;
    LONG d = s->d, r = s->r, px, py;

    s->lon   = (UWORD *)IExec->AllocVecTags(d * d * sizeof(UWORD), AVT_Type, MEMF_PRIVATE, TAG_DONE);
    s->lat   = (UBYTE *)IExec->AllocVecTags(d * d, AVT_Type, MEMF_PRIVATE, TAG_DONE);
    s->shade = (UBYTE *)IExec->AllocVecTags(d * d, AVT_Type, MEMF_PRIVATE, TAG_DONE);
    s->alpha = (UBYTE *)IExec->AllocVecTags(d * d, AVT_Type, MEMF_PRIVATE, AVT_ClearWithValue, 0, TAG_DONE);
    if (!s->lon || !s->lat || !s->shade || !s->alpha) return FALSE;

    for (py = 0; py < d; py++)
    {
        for (px = 0; px < d; px++)
        {
            LONG k = py * d + px;
            float fx = ((float)px + 0.5f - (float)r) / (float)r;
            float fy = ((float)py + 0.5f - (float)r) / (float)r;
            float dist2 = fx * fx + fy * fy;
            float dist = BoingSqrt(dist2);
            float cover = ((float)r - dist * (float)r) + 0.5f;
            float nz, tx, ty, l, a;
            int band;

            if (cover <= 0.0f) { s->alpha[k] = 0; continue; }
            if (cover > 1.0f) cover = 1.0f;
            if (dist2 > 1.0f) { fx /= dist; fy /= dist; dist2 = 1.0f; }
            nz = BoingSqrt(1.0f - dist2);

            s->alpha[k] = (UBYTE)(cover * 255.0f);
            /* luce diffusa */
            l = fx * lx + fy * ly + nz * lz;
            if (l < 0.0f) l = 0.0f;
            s->shade[k] = (UBYTE)(255.0f * (0.30f + 0.70f * l));
            /* coordinate della sfera inclinata */
            tx = fx * ct - fy * st;
            ty = fx * st + fy * ct;
            /* latitudine: 8 fasce da pi/8 (sin = ty) */
            band = 0;
            if (ty > -0.92388f) band++;
            if (ty > -0.70711f) band++;
            if (ty > -0.38268f) band++;
            if (ty >  0.0f)     band++;
            if (ty >  0.38268f) band++;
            if (ty >  0.70711f) band++;
            if (ty >  0.92388f) band++;
            s->lat[k] = (UBYTE)band;
            /* longitudine: 16 spicchi da pi/8 */
            a = BoingAtan2(tx, nz);                 /* -pi..pi */
            s->lon[k] = (UWORD)(LONG)((a + pi) * (65536.0f / (2.0f * pi)));
        }
    }
    return TRUE;
}

static void FreeScene(struct BoingScene *s)
{
    if (s->bg) IExec->FreeVec(s->bg);
    if (s->tmp) IExec->FreeVec(s->tmp);
    if (s->lon) IExec->FreeVec(s->lon);
    if (s->lat) IExec->FreeVec(s->lat);
    if (s->shade) IExec->FreeVec(s->shade);
    if (s->alpha) IExec->FreeVec(s->alpha);
    memset(s, 0, sizeof(*s));
}

static BOOL SetupScene(struct BoingScene *s, LONG w, LONG h)
{
    LONG span, fall;

    FreeScene(s);
    if (w < 64 || h < 64) return FALSE;
    s->w = w;
    s->h = h;
    s->r = h / 5;                       /* come l'originale: grande */
    if (s->r < 14) s->r = 14;
    if (s->r > 56) s->r = 56;
    s->d = s->r * 2;
    s->shadowDx = s->r / 2;
    s->shadowDy = -s->r / 8;

    s->bg = (ULONG *)IExec->AllocVecTags(w * h * 4, AVT_Type, MEMF_PRIVATE, TAG_DONE);
    /* rettangolo massimo: sfera + ombra + spostamento di un fotogramma */
    span = s->d + s->r + 16;
    s->tmpSize = span * span;
    s->tmp = (ULONG *)IExec->AllocVecTags(s->tmpSize * 4, AVT_Type, MEMF_PRIVATE, TAG_DONE);
    if (!s->bg || !s->tmp || !BuildBall(s)) { FreeScene(s); return FALSE; }
    DrawBackground(s);

    /* rimbalzo: cade dall'alto del riquadro al pavimento in 15 fotogrammi */
    s->x = ((w - s->d) / 3) << 16;
    s->y = (h / 12) << 16;
    fall = s->floorY - s->y;
    if (fall < (8 << 16)) fall = 8 << 16;
    s->g = (LONG)(((long long)fall * 2) / (15 * 15));
    if (s->g < 1) s->g = 1;
    s->vy = 0;
    s->vx = (w >= 400) ? (3 << 16) : (2 << 16);
    s->phase = 0;
    s->drawn = FALSE;
    s->ticks = 0;
    return TRUE;
}

static void StepScene(struct BoingScene *s)
{
    LONG maxX = (s->w - s->d - s->shadowDx - 1) << 16;

    s->x += s->vx;
    if (s->x < 0) { s->x = -s->x; s->vx = -s->vx; }
    if (s->x > maxX) { s->x = 2 * maxX - s->x; s->vx = -s->vx; }

    s->vy += s->g;
    s->y += s->vy;
    if (s->y > s->floorY)
    {
        s->y = s->floorY;
        s->vy = -(s->g * 15);           /* stessa altezza a ogni rimbalzo */
    }
    if (s->y < 0) s->y = 0;
    /* la sfera gira nel verso in cui si muove */
    s->phase += (s->vx > 0) ? 1100 : (UWORD)-1100;
}

static ULONG Blend(ULONG dst, ULONG src, ULONG a)
{
    ULONG ia = 255 - a;
    ULONG r = (((src >> 16) & 0xFF) * a + ((dst >> 16) & 0xFF) * ia) / 255;
    ULONG g = (((src >> 8) & 0xFF) * a + ((dst >> 8) & 0xFF) * ia) / 255;
    ULONG b = ((src & 0xFF) * a + (dst & 0xFF) * ia) / 255;
    return 0xFF000000UL | (r << 16) | (g << 8) | b;
}

/* Compone nel buffer 'out' (larghezza ow) il rettangolo rx,ry,rw,rh del
   riquadro: sfondo, ombra, sfera. */
static void Compose(struct BoingScene *s, ULONG *out, LONG ow,
                    LONG rx, LONG ry, LONG rw, LONG rh)
{
    LONG bx = s->x >> 16, by = s->y >> 16, d = s->d;
    LONG x, y;

    for (y = 0; y < rh; y++)
        memcpy(out + y * ow, s->bg + (ry + y) * s->w + rx, rw * 4);

    /* ombra: la sagoma della sfera, scura e trasparente */
    for (y = 0; y < d; y++)
    {
        LONG oy = by + s->shadowDy + y - ry;
        if (oy < 0 || oy >= rh) continue;
        for (x = 0; x < d; x++)
        {
            LONG ox = bx + s->shadowDx + x - rx;
            ULONG a = s->alpha[y * d + x];
            if (!a || ox < 0 || ox >= rw) continue;
            out[oy * ow + ox] = Blend(out[oy * ow + ox], 0xFF000000UL, (a * 90) >> 8);
        }
    }

    /* sfera */
    for (y = 0; y < d; y++)
    {
        LONG oy = by + y - ry;
        if (oy < 0 || oy >= rh) continue;
        for (x = 0; x < d; x++)
        {
            LONG k = y * d + x, ox = bx + x - rx;
            ULONG a = s->alpha[k], sh, c;
            if (!a || ox < 0 || ox >= rw) continue;
            sh = s->shade[k];
            if (((((UWORD)(s->lon[k] + s->phase)) >> 12) + s->lat[k]) & 1)
                c = 0xFF000000UL | (((220 * sh) >> 8) << 16);                  /* rosso */
            else
            {
                ULONG v = (255 * sh) >> 8;
                c = 0xFF000000UL | (v << 16) | (v << 8) | v;                    /* bianco */
            }
            out[oy * ow + ox] = Blend(out[oy * ow + ox], c, a);
        }
    }
}

static void DrawScene(struct BoingScene *s, struct RastPort *rp, struct IBox *box, BOOL full)
{
    LONG bx = s->x >> 16, by = s->y >> 16;
    LONG x0, y0, x1, y1, rw, rh;

    if (full || !s->drawn)
    {
        /* tutto il riquadro, una striscia alla volta nel buffer piccolo */
        LONG span = s->tmpSize / s->w, y;
        if (span < 1) span = 1;
        for (y = 0; y < s->h; y += span)
        {
            LONG hh = (y + span > s->h) ? s->h - y : span;
            Compose(s, s->tmp, s->w, 0, y, s->w, hh);
            IGraphics->WritePixelArray((uint8 *)s->tmp, 0, 0, s->w * 4, PIXF_A8R8G8B8,
                                       rp, box->Left, box->Top + y, s->w, hh);
        }
        s->drawn = TRUE;
    }
    else
    {
        /* solo il rettangolo che contiene sfera e ombra, prima e ora */
        x0 = (bx < s->prevX ? bx : s->prevX);
        y0 = (by < s->prevY ? by : s->prevY) + (s->shadowDy < 0 ? s->shadowDy : 0);
        x1 = (bx > s->prevX ? bx : s->prevX) + s->d + s->shadowDx;
        y1 = (by > s->prevY ? by : s->prevY) + s->d;
        if (x0 < 0) x0 = 0;
        if (y0 < 0) y0 = 0;
        if (x1 > s->w) x1 = s->w;
        if (y1 > s->h) y1 = s->h;
        rw = x1 - x0;
        rh = y1 - y0;
        if (rw > 0 && rh > 0 && rw * rh <= s->tmpSize)
        {
            Compose(s, s->tmp, rw, x0, y0, rw, rh);
            IGraphics->WritePixelArray((uint8 *)s->tmp, 0, 0, rw * 4, PIXF_A8R8G8B8,
                                       rp, box->Left + x0, box->Top + y0, rw, rh);
        }
        else
        {
            s->drawn = FALSE;           /* troppo grande: tutto, la prossima volta */
        }
    }
    s->prevX = bx;
    s->prevY = by;
}

/* ---- finestra ---- */

static Object *MakeColumnLabel(CONST_STRPTR text, ULONG style)
{
    return IIntuition->NewObject(NULL, "button.gadget",
        GA_ReadOnly, TRUE,
        GA_Underscore, 0,
        GA_Text, (ULONG)text,
        BUTTON_BevelStyle, BVS_NONE,
        BUTTON_Transparent, TRUE,
        BUTTON_Justification, BCJ_LEFT,
        BUTTON_SoftStyle, style,
        TAG_DONE);
}

/* titolo in grassetto, centrato nella finestra */
static Object *MakeTitleLabel(CONST_STRPTR text)
{
    return IIntuition->NewObject(NULL, "button.gadget",
        GA_ReadOnly, TRUE,
        GA_Underscore, 0,
        GA_Text, (ULONG)text,
        BUTTON_BevelStyle, BVS_NONE,
        BUTTON_Transparent, TRUE,
        BUTTON_Justification, BCJ_CENTER,
        BUTTON_SoftStyle, FSF_BOLD,
        TAG_DONE);
}

/* ordine casuale diverso a ogni apertura */
static void ShuffleThanks(UBYTE *order)
{
    struct DateStamp ds;
    ULONG seed, i;

    IDOS->DateStamp(&ds);
    seed = (ULONG)ds.ds_Tick * 2654435761UL + (ULONG)ds.ds_Minute * 40503UL + 1;
    for (i = 0; i < THANKS_COUNT; i++) order[i] = (UBYTE)i;
    for (i = THANKS_COUNT - 1; i > 0; i--)
    {
        ULONG j;
        UBYTE t;
        seed = seed * 1103515245UL + 12345UL;
        j = (seed >> 16) % (i + 1);
        t = order[i]; order[i] = order[j]; order[j] = t;
    }
}

void ShowBoingThanks(struct Screen *scr)
{
    struct BoingScene scene;
    struct MsgPort *timerPort = NULL;
    struct TimeRequest *tr = NULL;
    BOOL timerOpen = FALSE, timerPending = FALSE;
    Object *winObj = NULL, *spaceGad = NULL, *nickCol, *textCol;
    struct Window *win = NULL;
    UBYTE order[THANKS_COUNT];
    ULONG winSig = 0, i;
    BOOL done = FALSE;

    memset(&scene, 0, sizeof(scene));
    ShuffleThanks(order);

    spaceGad = IIntuition->NewObject(ISpace->SPACE_GetClass(), NULL,
        SPACE_MinWidth, BOING_MIN_W,
        SPACE_MinHeight, BOING_MIN_H,
        SPACE_Transparent, TRUE,
        TAG_DONE);

    nickCol = IIntuition->NewObject(NULL, "layout.gadget",
        LAYOUT_Orientation, LAYOUT_ORIENT_VERT, TAG_DONE);
    textCol = IIntuition->NewObject(NULL, "layout.gadget",
        LAYOUT_Orientation, LAYOUT_ORIENT_VERT, TAG_DONE);
    if (nickCol && textCol)
    {
        for (i = 0; i < THANKS_COUNT; i++)
        {
            const struct Thanks *t = &gThanks[order[i]];
            IIntuition->SetAttrs(nickCol, LAYOUT_AddChild, (ULONG)MakeColumnLabel(t->nick, FSF_BOLD), TAG_DONE);
            IIntuition->SetAttrs(textCol, LAYOUT_AddChild, (ULONG)MakeColumnLabel(LS(t->msg), 0), TAG_DONE);
        }
    }

    winObj = IIntuition->NewObject(NULL, "window.class",
        WA_Title, (ULONG)"Special Boing Thanks",
        WA_Activate, TRUE, WA_DepthGadget, TRUE, WA_DragBar, TRUE, WA_CloseGadget, TRUE,
        WA_SizeGadget, FALSE, WA_PubScreen, (ULONG)scr,
        WINDOW_Position, WPOS_CENTERMOUSE,
        WINDOW_Layout, (ULONG)IIntuition->NewObject(NULL, "layout.gadget",
            LAYOUT_Orientation, LAYOUT_ORIENT_VERT, LAYOUT_SpaceOuter, TRUE,
            LAYOUT_AddChild, (ULONG)spaceGad, CHILD_WeightedHeight, 0,
            LAYOUT_AddChild, (ULONG)MakeTitleLabel("Special Boing Thanks"), CHILD_WeightedHeight, 0,
            /* l'elenco in un riquadro, staccato dai bordi */
            LAYOUT_AddChild, (ULONG)IIntuition->NewObject(NULL, "layout.gadget",
                LAYOUT_Orientation, LAYOUT_ORIENT_HORIZ,
                LAYOUT_BevelStyle, BVS_GROUP,
                LAYOUT_LeftSpacing, 10,
                LAYOUT_RightSpacing, 10,
                LAYOUT_TopSpacing, 6,
                LAYOUT_BottomSpacing, 8,
                LAYOUT_InnerSpacing, 12,
                LAYOUT_AddChild, (ULONG)nickCol, CHILD_WeightedWidth, 0,
                LAYOUT_AddChild, (ULONG)textCol, CHILD_WeightedWidth, 100,
            TAG_DONE), CHILD_WeightedHeight, 0,
            LAYOUT_AddChild, (ULONG)IIntuition->NewObject(NULL, "layout.gadget",
                LAYOUT_Orientation, LAYOUT_ORIENT_HORIZ,
                LAYOUT_AddChild, (ULONG)IIntuition->NewObject(NULL, "layout.gadget", TAG_DONE), CHILD_WeightedWidth, 100,
                LAYOUT_AddChild, (ULONG)IIntuition->NewObject(NULL, "button.gadget",
                    GA_ID, GID_BOING_OK, GA_RelVerify, TRUE, GA_Text, (ULONG)LS(MSG_BTN_OK), TAG_DONE),
                    CHILD_WeightedWidth, 0,
                LAYOUT_AddChild, (ULONG)IIntuition->NewObject(NULL, "layout.gadget", TAG_DONE), CHILD_WeightedWidth, 100,
            TAG_DONE), CHILD_WeightedHeight, 0,
        TAG_DONE), TAG_DONE);
    if (!winObj) return;

    win = (struct Window *)IIntuition->IDoMethod(winObj, WM_OPEN);
    if (win)
    {
        timerPort = (struct MsgPort *)IExec->AllocSysObjectTags(ASOT_PORT, TAG_DONE);
        if (timerPort)
            tr = (struct TimeRequest *)IExec->AllocSysObjectTags(ASOT_IOREQUEST,
                ASOIOR_Size, sizeof(struct TimeRequest),
                ASOIOR_ReplyPort, (ULONG)timerPort, TAG_DONE);
        if (tr && IExec->OpenDevice(TIMERNAME, UNIT_MICROHZ, (struct IORequest *)tr, 0) == 0)
            timerOpen = TRUE;
        if (timerOpen)
        {
            tr->Request.io_Command = TR_ADDREQUEST;
            tr->Time.Seconds = 0;
            tr->Time.Microseconds = 1000;       /* primo fotogramma subito */
            IExec->SendIO((struct IORequest *)tr);
            timerPending = TRUE;
        }
        IIntuition->GetAttr(WINDOW_SigMask, winObj, &winSig);
    }

    while (win && !done)
    {
        ULONG timerSig = timerPort ? (1UL << timerPort->mp_SigBit) : 0;
        ULONG wait = IExec->Wait(winSig | timerSig | SIGBREAKF_CTRL_C);

        if (wait & SIGBREAKF_CTRL_C) done = TRUE;
        if (wait & winSig)
        {
            ULONG res;
            WORD code = 0;
            while ((res = IIntuition->IDoMethod(winObj, WM_HANDLEINPUT, &code)) != WMHI_LASTMSG)
            {
                switch (res & WMHI_CLASSMASK)
                {
                    case WMHI_CLOSEWINDOW: done = TRUE; break;
                    case WMHI_GADGETUP:
                        if ((res & WMHI_GADGETMASK) == GID_BOING_OK) done = TRUE;
                        break;
                    default: break;
                }
            }
        }
        if (timerPending && (wait & timerSig) && IExec->CheckIO((struct IORequest *)tr))
        {
            struct IBox *box = NULL;

            IExec->WaitIO((struct IORequest *)tr);
            timerPending = FALSE;
            if (done) break;

            IIntuition->GetAttr(SPACE_AreaBox, spaceGad, (ULONG *)&box);
            if (box && box->Width > 0 && box->Height > 0)
            {
                /* riquadro nuovo o cambiato (font, layout): scena da rifare */
                if (box->Width != scene.w || box->Height != scene.h)
                    SetupScene(&scene, box->Width, box->Height);
                if (scene.bg)
                {
                    StepScene(&scene);
                    DrawScene(&scene, win->RPort, box,
                              (scene.ticks % BOING_FULL) == 0);
                    scene.ticks++;
                }
            }
            tr->Request.io_Command = TR_ADDREQUEST;
            tr->Time.Seconds = 0;
            tr->Time.Microseconds = BOING_TICK_US;
            IExec->SendIO((struct IORequest *)tr);
            timerPending = TRUE;
        }
    }

    if (timerPending)
    {
        IExec->AbortIO((struct IORequest *)tr);
        IExec->WaitIO((struct IORequest *)tr);
    }
    if (timerOpen) IExec->CloseDevice((struct IORequest *)tr);
    if (tr) IExec->FreeSysObject(ASOT_IOREQUEST, tr);
    if (timerPort) IExec->FreeSysObject(ASOT_PORT, timerPort);
    IIntuition->DisposeObject(winObj);
    FreeScene(&scene);
}
