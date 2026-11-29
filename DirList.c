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

/*
 * Modulo: DirList.c
 * -----------------
 * Modello delle directory: lettura e filtro delle voci, hook di disegno e
 * ordinamento, helper sui percorsi, notifiche del filesystem, navigazione,
 * titolo/barra di stato e selezione.
 */

#include "VagaFileManager.h"

/* ===== Hook di disegno e ordinamento =====
   Gli hook sono per-pannello: h_Data contiene l'indice del pannello.  Ogni
   volta che un hook viene invocato rendiamo attivo il pannello corretto,
   cosi' le macro gNames/gIcons/... puntano ai dati giusti anche con due
   pannelli aperti. */

static void ActivatePaneFromHook(struct Hook *hook)
{
    ULONG p = (ULONG)hook->h_Data;
    if (p < 2) gActivePane = (int)p;
}

uint32 IconHookFunc(struct Hook *hook, APTR gadget, APTR node)
{
    uint32 index = MAX_ENTRIES;
    (void)gadget;
    uint32 result = 0;
    int save = gActivePane;

    ActivatePaneFromHook(hook);
    IListBrowser->GetListBrowserNodeAttrs((struct Node *)node,
                                          LBNA_UserData, &index,
                                          TAG_DONE);
    if (index < MAX_ENTRIES)
        result = (uint32)gIcons[index];
    gActivePane = save;
    return result;
}

CONST_STRPTR TypeStringEx(struct ExamineData *ed)
{
    if (EXD_IS_LINK(ed))
    {
        if (EXD_IS_DIRECTORY(ed)) return (CONST_STRPTR)LS(MSG_TYPE_DIR_LINK);
        return (CONST_STRPTR)LS(MSG_TYPE_LINK);
    }
    if (EXD_IS_DIRECTORY(ed)) return (CONST_STRPTR)LS(MSG_TYPE_DRAWER);
    if (EXD_IS_FILE(ed)) return (CONST_STRPTR)LS(MSG_TYPE_FILE);
    if (EXD_IS_SOFTLINK(ed)) return (CONST_STRPTR)LS(MSG_TYPE_SOFTLINK);
    return (CONST_STRPTR)LS(MSG_TYPE_OTHER);
}

uint32 TypeRankEx(struct ExamineData *ed)
{
    if (EXD_IS_DIRECTORY(ed)) return 0;
    if (EXD_IS_FILE(ed)) return 1;
    if (EXD_IS_LINK(ed)) return 2;
    return 3;
}

/* Separatore decimale delle dimensioni (dalle impostazioni locali). */
char gSizeDecimalPoint = '.';

/* Dimensione in formato leggibile, in base 1024, come "ls -h": sotto 1K
   i byte senza suffisso (512), poi un decimale sotto 10 (1.9M) e nessuno
   da 10 in su (19M, 190M).  Arrotondato al valore piu' vicino: 1023.6K
   diventa 1.0M.  Usata dalla colonna Dimensione, dalla finestra di
   avanzamento e da Calcola dimensione. */
void FormatHumanSize(uint64 n, STRPTR buf, ULONG bufSize)
{
    static const char units[] = "KMGTPE";
    uint64 unit = 1;
    int u;

    if (!buf || bufSize == 0) return;
    if (n < 1024)
    {
        snprintf(buf, bufSize, "%lu", (unsigned long)n);
        return;
    }

    for (u = 0; u < 6; u++)
    {
        uint64 whole, rem, tenths, ints;

        unit *= 1024;
        whole = n / unit;
        rem = n % unit;

        /* un decimale, se il valore arrotondato resta sotto 10 */
        tenths = whole * 10 + (rem * 10 + unit / 2) / unit;
        if (tenths < 100)
        {
            snprintf(buf, bufSize, "%lu%c%lu%c",
                     (unsigned long)(tenths / 10), gSizeDecimalPoint,
                     (unsigned long)(tenths % 10), units[u]);
            return;
        }

        /* intero, se arrotondato resta sotto 1024 (altrimenti unita' dopo) */
        ints = whole + ((rem >= unit - rem) ? 1 : 0);
        if (ints < 1024 || u == 5)
        {
            snprintf(buf, bufSize, "%lu%c", (unsigned long)ints, units[u]);
            return;
        }
    }
}

void SizeStringEx(struct ExamineData *ed, STRPTR buf, ULONG bufSize)
{
    if (EXD_IS_FILE(ed) && !EXD_IS_DIRECTORY(ed))
        FormatHumanSize((uint64)ed->FileSize, buf, bufSize);
    else
    {
        strncpy(buf, "-", bufSize - 1);
        buf[bufSize - 1] = '\0';
    }
}

void DateStringEx(struct ExamineData *ed, STRPTR buf, ULONG bufSize)
{
    struct DateTime dt;
    buf[0] = '\0';
    memset(&dt, 0, sizeof(dt));
    dt.dat_Stamp = ed->Date;
    dt.dat_Format = FORMAT_DOS;
    dt.dat_StrDate = buf;
    if (!IDOS->DateToStr(&dt))
    {
        strncpy(buf, "-", bufSize - 1);
        buf[bufSize - 1] = '\0';
    }
}

int CompareDateStamp(const struct DateStamp *a, const struct DateStamp *b)
{
    if (a->ds_Days != b->ds_Days) return (a->ds_Days < b->ds_Days) ? -1 : 1;
    if (a->ds_Minute != b->ds_Minute) return (a->ds_Minute < b->ds_Minute) ? -1 : 1;
    if (a->ds_Tick != b->ds_Tick) return (a->ds_Tick < b->ds_Tick) ? -1 : 1;
    return 0;
}

int CompareEntries(const void *a, const void *b)
{
    const struct DirEntryInfo *ea = (const struct DirEntryInfo *)a;
    const struct DirEntryInfo *eb = (const struct DirEntryInfo *)b;
    int c;

    switch (gSortMode)
    {
        case SORT_BY_TYPE:
            if (ea->typeRank != eb->typeRank) return (ea->typeRank < eb->typeRank) ? -1 : 1;
            return IUtility->Stricmp(ea->name, eb->name);
        case SORT_BY_NAME:
            return IUtility->Stricmp(ea->name, eb->name);
        case SORT_BY_DATE:
            /* dal file più aggiornato (discendente) */
            c = CompareDateStamp(&eb->dateStamp, &ea->dateStamp);
            if (c != 0) return c;
            return IUtility->Stricmp(ea->name, eb->name);
        case SORT_BY_SIZE:
            /* dal file più grande (discendente) */
            if (ea->fileSize != eb->fileSize) return (ea->fileSize > eb->fileSize) ? -1 : 1;
            return IUtility->Stricmp(ea->name, eb->name);
        default:
            break;
    }
    return IUtility->Stricmp(ea->name, eb->name);
}

uint32 ListIconRenderHook(struct Hook *hook, struct Node *node, struct LBDrawMsg *msg)
{
    ULONG index = MAX_ENTRIES;
    struct DiskObject *dobj;
    struct Rectangle *b;
    int32 size, cy;
    int save;

    if (msg->lbdm_MethodID != LB_DRAW) return LBCB_UNKNOWN;

    save = gActivePane;
    ActivatePaneFromHook(hook);
    IListBrowser->GetListBrowserNodeAttrs(node, LBNA_UserData, &index, TAG_DONE);
    if (index >= (ULONG)gEntryCount) { gActivePane = save; return LBCB_OK; }
    dobj = gIcons[index];
    if (!dobj) { gActivePane = save; return LBCB_OK; }

    b = &msg->lbdm_Bounds;
    size = b->MaxY - b->MinY + 1;
    if (size < 8) size = 8;
    if (size > 24) size = 24;
    cy = b->MinY + ((b->MaxY - b->MinY + 1) - size) / 2;

    IIcon->DrawIconState(msg->lbdm_RastPort, dobj, NULL,
        b->MinX + 1, cy,
        msg->lbdm_State == LBR_SELECTED ? IDS_SELECTED : IDS_NORMAL,
        ICONDRAWA_Borderless, TRUE,
        ICONDRAWA_EraseBackground, FALSE,
        ICONDRAWA_Width, size,
        ICONDRAWA_Height, size,
        TAG_DONE);
    gActivePane = save;
    return LBCB_OK;
}

uint32 SortCompareHook(struct Hook *hook, APTR obj, struct LBSortMsg *msg)
{
    ULONG a = (ULONG)msg->lbsm_UserDataA;
    (void)obj;
    ULONG b = (ULONG)msg->lbsm_UserDataB;
    int32 c = 0;
    int save = gActivePane;

    ActivatePaneFromHook(hook);
    if (a >= (ULONG)gEntryCount || b >= (ULONG)gEntryCount) { gActivePane = save; return 0; }

    switch (msg->lbsm_Column)
    {
        case COL_NAME:
            c = IUtility->Stricmp(gNames[a], gNames[b]);
            break;
        case COL_TYPE:
            if (gTypeRank[a] != gTypeRank[b])
            {
                uint32 r = (uint32)((gTypeRank[a] < gTypeRank[b]) ? -1 : 1);
                gActivePane = save;
                return r;
            }
            c = IUtility->Stricmp(gNames[a], gNames[b]);
            break;
        case COL_SIZE:
            if (gFileSize[a] != gFileSize[b])
            {
                uint32 r = (uint32)((gFileSize[a] > gFileSize[b]) ? -1 : 1);
                gActivePane = save;
                return r;
            }
            c = IUtility->Stricmp(gNames[a], gNames[b]);
            break;
        case COL_DATE:
            c = CompareDateStamp(&gDateStamp[b], &gDateStamp[a]);
            if (c != 0) { gActivePane = save; return (uint32)c; }
            c = IUtility->Stricmp(gNames[a], gNames[b]);
            break;
        case COL_COMMENT:
            c = IUtility->Stricmp(gComment[a], gComment[b]);
            break;
        default:
            c = IUtility->Stricmp(gNames[a], gNames[b]);
            break;
    }
    gActivePane = save;
    if (c < 0) return (uint32)-1;
    if (c > 0) return 1;
    return 0;
}

/* ===== Percorsi e file .info ===== */

BOOL HasInfoFile(CONST_STRPTR fullPath)
{
    char infoPath[PATH_MAX_LEN + 8];
    BPTR lock;
    if (!fullPath) return FALSE;
    if (strlen(fullPath) + 5 >= sizeof(infoPath)) return FALSE;
    strcpy(infoPath, fullPath);
    strcat(infoPath, ".info");
    lock = IDOS->Lock(infoPath, SHARED_LOCK);
    if (lock) { IDOS->UnLock(lock); return TRUE; }
    return FALSE;
}

/* TRUE se la cartella contiene solo file .info (almeno uno), come
   ENVARC:Sys con i def_*.info: senza "Mostra file .info" sembrerebbe
   vuota, quindi la prima volta la voce si accende da sola. */
static BOOL DirHasOnlyInfoFiles(CONST_STRPTR drawer)
{
    APTR ctx;
    struct ExamineData *ed;
    BOOL any = FALSE, other = FALSE;

    if (!drawer || !drawer[0]) return FALSE;
    ctx = IDOS->ObtainDirContextTags(EX_StringNameInput, (ULONG)drawer,
                                     EX_DataFields, EXF_NAME, TAG_END);
    if (!ctx) return FALSE;
    while (!other && (ed = IDOS->ExamineDir(ctx)) != NULL)
    {
        if (PathIsInfo(ed->Name)) any = TRUE;
        else other = TRUE;
    }
    IDOS->ReleaseDirContext(ctx);
    return (any && !other) ? TRUE : FALSE;
}

/* TRUE se nella cartella esiste almeno un file <qualcosa>.info: serve a
   decidere se, nella vista a icone, filtrare solo i file con icona. */
BOOL DirHasInfoFiles(CONST_STRPTR drawer)
{
    APTR ctx;
    struct ExamineData *ed;
    BOOL found = FALSE;

    if (!drawer || !drawer[0]) return FALSE;
    ctx = IDOS->ObtainDirContextTags(EX_StringNameInput, (ULONG)drawer,
                                     EX_DataFields, EXF_NAME, TAG_END);
    if (!ctx) return FALSE;
    while ((ed = IDOS->ExamineDir(ctx)) != NULL)
    {
        if (PathIsInfo(ed->Name))
        {
            found = TRUE;
            break;
        }
    }
    IDOS->ReleaseDirContext(ctx);
    return found;
}

BOOL BuildChildPath(CONST_STRPTR currentPath, CONST_STRPTR name, STRPTR outPath, ULONG outSize)
{
    if (!currentPath || !name || !outPath || outSize == 0) return FALSE;
    /* un nome con ':' o '/' (es. "Thumbs.db:encryptable" da NTFS su un
       disco di rete) per AddPart() sarebbe un volume o un percorso */
    if (strpbrk(name, ":/")) return FALSE;
    strncpy(outPath, currentPath, outSize - 1);
    outPath[outSize - 1] = '\0';
    return IDOS->AddPart(outPath, name, outSize) ? TRUE : FALSE;
}

BOOL GetParentPath(CONST_STRPTR currentPath, STRPTR outPath, ULONG outSize)
{
    BPTR lock, parent;
    BOOL ok = FALSE;
    if (!currentPath || !outPath || outSize == 0) return FALSE;
    outPath[0] = '\0';

    /* Already at root */
    if (currentPath[0] == '\0') return FALSE;

    lock = IDOS->Lock(currentPath, SHARED_LOCK);
    if (lock)
    {
        parent = IDOS->ParentDir(lock);
        if (parent)
        {
            if (IDOS->NameFromLock(parent, outPath, outSize)) ok = TRUE;
            IDOS->UnLock(parent);
        }
        else
        {
            /* No parent (e.g. volume/assign root) -> go to devices/assigns list */
            outPath[0] = '\0';
            ok = TRUE;
        }
        IDOS->UnLock(lock);
    }
    return ok;
}

BOOL IsDirectoryPath(CONST_STRPTR path)
{
    BPTR lock;
    BOOL isDir = FALSE;
    if (!path) return FALSE;
    lock = IDOS->Lock(path, SHARED_LOCK);
    if (lock)
    {
        struct ExamineData *ed = IDOS->ExamineObjectTags(EX_FileLockInput, lock,
            EX_DataFields, EXF_NAME | EXF_TYPE, TAG_END);
        if (ed)
        {
            isDir = EXD_IS_DIRECTORY(ed) ? TRUE : FALSE;
            IDOS->FreeDosObject(DOS_EXAMINEDATA, ed);
        }
        IDOS->UnLock(lock);
    }
    return isDir;
}

BOOL IsRootPath(CONST_STRPTR path)
{
    /* defence in depth: the label shown in the path gadget also means
       the root view */
    return (path == NULL || path[0] == '\0' ||
            strcmp(path, LS(MSG_ROOT_ASSIGNS)) == 0);
}

/* ===== Dati delle voci dei pannelli ===== */

BOOL AllocPaneArrays(int p)
{
    if (!gPanes[p].data)
        gPanes[p].data = (struct PaneData *)IExec->AllocVecTags(sizeof(struct PaneData),
            AVT_Type, MEMF_PRIVATE, AVT_ClearWithValue, 0, TAG_DONE);
    return gPanes[p].data ? TRUE : FALSE;
}

/* Il primo pannello e' allocato all'avvio (se non riesce, VFM non parte);
   il secondo al primo uso.  Se la memoria manca proprio in quel momento,
   il secondo pannello usa i dati del primo invece di bloccare tutto. */
struct PaneData *PaneArrays(int p)
{
    if (!gPanes[p].data && !AllocPaneArrays(p))
    {
        LOGERR("no memory for the entries of pane %ld", (long)p);
        if (p != 0) return PaneArrays(0);
    }
    return gPanes[p].data;
}

void FreePaneArrays(int p)
{
    if (gPanes[p].data) { IExec->FreeVec(gPanes[p].data); gPanes[p].data = NULL; }
}

/* ===== Appunti ===== */

static LONG gClipCapacity = 0;

/* Spazio per almeno 'count' percorsi negli appunti: cresce a blocchi di
   16, fino a MAX_CLIPBOARD, conservando quelli gia' presenti. */
BOOL ClipboardReserve(LONG count)
{
    char (*grown)[PATH_MAX_LEN];
    LONG cap;

    if (count <= gClipCapacity) return TRUE;
    if (count > MAX_CLIPBOARD) return FALSE;
    cap = (count + 15) & ~15;
    if (cap > MAX_CLIPBOARD) cap = MAX_CLIPBOARD;
    grown = (char (*)[PATH_MAX_LEN])IExec->AllocVecTags(cap * PATH_MAX_LEN,
        AVT_Type, MEMF_PRIVATE, TAG_DONE);
    if (!grown) return FALSE;
    if (gClipboard)
    {
        IExec->CopyMem(gClipboard, grown, gClipCapacity * PATH_MAX_LEN);
        IExec->FreeVec(gClipboard);
    }
    gClipboard = grown;
    gClipCapacity = cap;
    return TRUE;
}

/* Fa crescere un array allocato su richiesta (preferiti, plugin) fino a
   'need' elementi, a blocchi di 'step' e al massimo 'max'.  Il blocco
   precedente non viene liberato subito ma tenuto in *retired fino alla
   crescita successiva (o a FreeGrownArray): i menu puntano ai nomi
   contenuti nell'array e vengono ricostruiti solo dopo la modifica. */
BOOL GrowArray(void **arr, void **retired, LONG *cap, LONG need,
               LONG elemSize, LONG step, LONG max)
{
    APTR grown;
    LONG newCap;

    if (need <= *cap) return TRUE;
    if (need > max) return FALSE;
    newCap = ((need + step - 1) / step) * step;
    if (newCap > max) newCap = max;
    grown = IExec->AllocVecTags(newCap * elemSize, AVT_Type, MEMF_PRIVATE,
                                AVT_ClearWithValue, 0, TAG_DONE);
    if (!grown) { LOGERR("out of memory (%ld x %ld)", (long)newCap, (long)elemSize); return FALSE; }
    if (*retired) IExec->FreeVec(*retired);
    *retired = *arr;
    if (*arr) IExec->CopyMem(*arr, grown, *cap * elemSize);
    *arr = grown;
    *cap = newCap;
    return TRUE;
}

void FreeGrownArray(void **arr, void **retired, LONG *cap)
{
    if (*arr) { IExec->FreeVec(*arr); *arr = NULL; }
    if (*retired) { IExec->FreeVec(*retired); *retired = NULL; }
    *cap = 0;
}

void FreeClipboard(void)
{
    if (gClipboard) { IExec->FreeVec(gClipboard); gClipboard = NULL; }
    gClipCapacity = 0;
}

void FreeEntries(struct List *list)
{
    LONG i;
    if (list)
    {
        IListBrowser->FreeListBrowserList(list);
        IExec->NewList(list);
    }
    for (i = 0; i < gEntryCount; i++)
    {
        if (gIcons[i]) { IIcon->FreeDiskObject(gIcons[i]); gIcons[i] = NULL; }
        gIsDir[i] = FALSE;
        gNames[i][0] = '\0';
    }
    gEntryCount = 0;
}

BOOL DosListNameToC(BSTR bname, STRPTR out, ULONG outSize)
{
    UBYTE *b;
    ULONG len;
    if (!bname || !out || outSize < 2) return FALSE;
    b = (UBYTE *)BADDR(bname);
    if (!b) return FALSE;
    len = b[0];
    if (len + 2 > outSize) len = outSize - 2;
    IExec->CopyMem(b + 1, out, len);
    out[len] = ':';
    out[len + 1] = '\0';
    return TRUE;
}

BOOL RootNameExists(struct DirEntryInfo *entries, LONG count, CONST_STRPTR name)
{
    LONG i;
    for (i = 0; i < count; i++)
    {
        if (IUtility->Stricmp(entries[i].name, name) == 0) return TRUE;
    }
    return FALSE;
}

/* Filtro rapido: accetta le wildcard AmigaDOS (#?, ?, [], ~, ...) e
   anche le piu' comuni * e ?.  Gli asterischi vengono tradotti in #?
   prima di passare il pattern a dos.library.  Il pattern tokenizzato
   viene riusato per tutte le voci della stessa directory. */
static char gLastFilter[NAME_MAX_LEN];
static char gLastParsed[NAME_MAX_LEN * 4 + 8];
static BOOL gLastFilterValid = FALSE;

/* ===== Lettura e filtro delle directory ===== */

/* Buffer di lavoro riusato da ReadDirectory.  La directory viene riletta
   molto spesso (navigazione, refresh, filtro rapido); riallocare e
   azzerare ~500 KB a ogni lettura era sprecato.  Il buffer non viene
   azzerato: ReadDirectory scrive tutti i campi delle voci che usa. */
static struct DirEntryInfo *gDirScratch = NULL;

static struct DirEntryInfo *GetDirScratch(void)
{
    if (!gDirScratch)
        gDirScratch = (struct DirEntryInfo *)IExec->AllocVecTags(
            MAX_ENTRIES * sizeof(struct DirEntryInfo),
            AVT_Type, MEMF_PRIVATE, TAG_DONE);
    return gDirScratch;
}

/* Nomi (senza ".info") dei file .info della cartella letta: dicono quali
   voci hanno un'icona senza un accesso al disco per ogni file. */
typedef char InfoName[NAME_MAX_LEN];
static InfoName *gInfoScratch = NULL;

static InfoName *GetInfoScratch(void)
{
    if (!gInfoScratch)
        gInfoScratch = (InfoName *)IExec->AllocVecTags(
            MAX_ENTRIES * sizeof(InfoName), AVT_Type, MEMF_PRIVATE, TAG_DONE);
    return gInfoScratch;
}

static int CompareInfoNames(const void *a, const void *b)
{
    return (int)IUtility->Stricmp((CONST_STRPTR)a, (CONST_STRPTR)b);
}

void FreeDirectoryScratch(void)
{
    if (gDirScratch) { IExec->FreeVec(gDirScratch); gDirScratch = NULL; }
    if (gInfoScratch) { IExec->FreeVec(gInfoScratch); gInfoScratch = NULL; }
}

/* Handler dei volumi di rete (tooltype NETHANDLERS, nomi separati da '|'):
   su questi volumi i file senza .info hanno l'icona standard invece di
   quella di DefIcons, che dovrebbe aprire e leggere ogni file. */
char gNetHandlers[256] = "smb2-handler";

static BOOL IsNetHandler(CONST_STRPTR handler)
{
    CONST_STRPTR s = gNetHandlers;
    CONST_STRPTR name = IDOS->FilePart(handler);
    while (*s)
    {
        char item[64];
        ULONG n = 0;
        while (*s == '|' || *s == ' ') s++;
        while (*s && *s != '|' && n < sizeof(item) - 1) item[n++] = *s++;
        while (n > 0 && item[n - 1] == ' ') n--;
        item[n] = '\0';
        if (n > 0 && !IUtility->Stricmp(item, name)) return TRUE;
    }
    return FALSE;
}

/* Icona di un file senza .info su un volume di rete, scelta dal nome:
   l'estensione indica l'icona di default di DefIcons (ENV:Sys/def_<tipo>),
   senza aprire il file.  GetIconTags carica l'icona con tutti i suoi
   colori (PNG/glow); se il tipo non c'e', l'icona di default del progetto
   o del cassetto. */
static const struct { CONST_STRPTR ext; CONST_STRPTR type; CONST_STRPTR alt; } gExtIcons[] =
{
    { "jpg", "jpeg", "picture" },  { "jpeg", "jpeg", "picture" },
    { "png", "png", "picture" },   { "gif", "gif", "picture" },
    { "bmp", "bmp", "picture" },   { "tif", "tiff", "picture" },
    { "tiff", "tiff", "picture" }, { "iff", "ilbm", "picture" },
    { "ilbm", "ilbm", "picture" }, { "webp", "picture", NULL },
    { "mp3", "mp3", "sound" },     { "wav", "wav", "sound" },
    { "ogg", "sound", NULL },      { "flac", "sound", NULL },
    { "aiff", "sound", NULL },     { "8svx", "8svx", "sound" },
    { "mod", "mod", "sound" },
    { "mpg", "mpeg", "video" },    { "mpeg", "mpeg", "video" },
    { "avi", "avi", "video" },     { "mov", "mov", "video" },
    { "mp4", "video", "mpeg" },    { "mkv", "video", "mpeg" },
    { "lha", "lha", "lharc" },     { "lzh", "lha", "lharc" },
    { "lzx", "lzx", NULL },        { "zip", "zip", NULL },
    { "gz", "gzip", NULL },        { "tgz", "gzip", NULL },
    { "adf", "adf", NULL },        { "adz", "adz", NULL },
    { "dms", "dms", NULL },
    { "txt", "ascii", "text" },    { "text", "ascii", "text" },
    { "doc", "doc", "ascii" },     { "pdf", "pdf", NULL },
    { "html", "html", NULL },      { "htm", "html", NULL },
    { "guide", "guide", NULL },    { "rexx", "rexx", "script" },
    { "c", "c", "ascii" },         { "h", "c", "ascii" },
    { NULL, NULL, NULL }
};

static struct DiskObject *NetDefaultIcon(CONST_STRPTR name, BOOL isDir)
{
    struct DiskObject *d = NULL;
    CONST_STRPTR ext = isDir ? NULL : strrchr(name, '.');
    int i;

    if (ext && ext[1])
    {
        for (i = 0; gExtIcons[i].ext; i++)
        {
            if (IUtility->Stricmp(ext + 1, gExtIcons[i].ext)) continue;
            d = IIcon->GetIconTags(NULL, ICONGETA_GetDefaultName, (ULONG)gExtIcons[i].type, TAG_DONE);
            if (!d && gExtIcons[i].alt)
                d = IIcon->GetIconTags(NULL, ICONGETA_GetDefaultName, (ULONG)gExtIcons[i].alt, TAG_DONE);
            break;
        }
    }
    if (!d)
        d = IIcon->GetIconTags(NULL, ICONGETA_GetDefaultType, isDir ? WBDRAWER : WBPROJECT, TAG_DONE);
    return d;
}

/* TRUE se la cartella sta su un device gestito da un handler di rete. */
static BOOL IsNetworkDrawer(CONST_STRPTR drawer)
{
    char dev[NAME_MAX_LEN];
    char handler[256];
    BPTR lock;
    LONG ok;
    ULONG len;
    struct DosList *dl;

    if (!gNetHandlers[0] || !drawer || !drawer[0]) return FALSE;
    lock = IDOS->Lock(drawer, SHARED_LOCK);
    if (!lock) return FALSE;
    ok = IDOS->DevNameFromLock(lock, dev, sizeof(dev), DN_DEVICEONLY);
    IDOS->UnLock(lock);
    if (!ok) return FALSE;
    len = strlen(dev);
    if (len > 0 && dev[len - 1] == ':') dev[--len] = '\0';
    if (len == 0) return FALSE;

    handler[0] = '\0';
    dl = IDOS->LockDosList(LDF_DEVICES | LDF_READ);
    dl = IDOS->FindDosEntry(dl, dev, LDF_DEVICES);
    if (dl && dl->dol_misc.dol_handler.dol_Handler)
    {
        UBYTE *b = (UBYTE *)BADDR(dl->dol_misc.dol_handler.dol_Handler);
        if (b)
        {
            ULONG n = b[0];
            if (n > sizeof(handler) - 1) n = sizeof(handler) - 1;
            IExec->CopyMem(b + 1, handler, n);
            handler[n] = '\0';
        }
    }
    IDOS->UnLockDosList(LDF_DEVICES | LDF_READ);
    return handler[0] ? IsNetHandler(handler) : FALSE;
}

/* TRUE se il pattern contiene una wildcard (Amiga o *). */
BOOL VFMHasWildcard(CONST_STRPTR pattern)
{
    if (!pattern) return FALSE;
    for (; *pattern; pattern++)
        if (strchr("*?#[~'", *pattern)) return TRUE;
    return FALSE;
}

/* Traduce un pattern utente in un pattern dos.library e lo tokenizza.
   Accetta le wildcard AmigaDOS (#?, ?, [], ~, ...) e anche * (convertito
   in #?).  Senza wildcard il pattern diventa "contiene": #?testo#?.
   Usata dalla quick filter e da Find. */
BOOL VFMParsePattern(CONST_STRPTR pattern, STRPTR parsed, LONG parsedSize)
{
    char translated[NAME_MAX_LEN * 2 + 2];
    ULONG i, o = 0;
    BOOL inClass = FALSE, quote = FALSE, hasWildcard;

    if (!pattern || !parsed || parsedSize <= 0) return FALSE;

    hasWildcard = VFMHasWildcard(pattern);
    if (!hasWildcard)
    {
        translated[o++] = '#';
        translated[o++] = '?';
    }

    for (i = 0; pattern[i] && o + 3 < sizeof(translated); i++)
    {
        char c = pattern[i];

        if (quote)
        {
            translated[o++] = c;
            quote = FALSE;
            continue;
        }
        if (c == '\'')
        {
            translated[o++] = c;
            quote = TRUE;
            continue;
        }
        if (c == '[')
        {
            inClass = TRUE;
            translated[o++] = c;
            continue;
        }
        if (c == ']')
        {
            inClass = FALSE;
            translated[o++] = c;
            continue;
        }
        if (c == '*' && !inClass)
        {
            translated[o++] = '#';
            translated[o++] = '?';
        }
        else
        {
            translated[o++] = c;
        }
    }
    if (!hasWildcard) { translated[o++] = '#'; translated[o++] = '?'; }
    translated[o] = '\0';

    return (IDOS->ParsePatternNoCase(translated, parsed, parsedSize) >= 0) ? TRUE : FALSE;
}

static BOOL EntryMatchesFilter(CONST_STRPTR name)
{
    if (!gFilterText[0]) return TRUE;
    if (!name) return FALSE;

    if (IUtility->Stricmp(gLastFilter, gFilterText) != 0)
    {
        strncpy(gLastFilter, gFilterText, sizeof(gLastFilter) - 1);
        gLastFilter[sizeof(gLastFilter) - 1] = '\0';
        gLastFilterValid = VFMParsePattern(gFilterText, gLastParsed,
                                           (LONG)sizeof(gLastParsed));
    }

    if (!gLastFilterValid) return TRUE;
    return IDOS->MatchPatternNoCase(gLastParsed, name) ? TRUE : FALSE;
}

/* Legge il contenuto di una directory, applica il filtro della vista e
   riempie i nodi del ListBrowser.  Ritorna il numero di voci lette. */
LONG ReadDirectory(CONST_STRPTR drawer, struct List *list)
{
    APTR context;
    struct ExamineData *ed;
    struct DirEntryInfo *entries;
    LONG count = 0, i;
    BOOL netVolume = FALSE;

    FreeEntries(list);

    entries = GetDirScratch();
    if (!entries) return 0;

    if (IsRootPath(drawer))
    {
        /* Home view: mounted volumes + assigns (skips unmounted devices like CD0:) */
        ULONG flags = LDF_VOLUMES | LDF_ASSIGNS | LDF_READ;
        struct DosList *dl = IDOS->LockDosList(flags);
        while (count < MAX_ENTRIES && (dl = IDOS->NextDosEntry(dl, flags)) != NULL)
        {
            char nameBuf[NAME_MAX_LEN];
            CONST_STRPTR tstr = LS(MSG_TYPE_ASSIGN);
            if (!DosListNameToC(dl->dol_Name, nameBuf, sizeof(nameBuf))) continue;
            if (RootNameExists(entries, count, nameBuf)) continue;
            if (!EntryMatchesFilter(nameBuf)) continue;

            switch (dl->dol_Type)
            {
                case DLT_DEVICE:     tstr = LS(MSG_TYPE_DEVICE); break;
                case DLT_VOLUME:     tstr = LS(MSG_TYPE_VOLUME); break;
                case DLT_LOCK:       tstr = LS(MSG_TYPE_ASSIGN); break;
                case DLT_LATE:       tstr = LS(MSG_TYPE_LATE_ASSIGN); break;
                case DLT_NONBINDING: tstr = LS(MSG_TYPE_NONBINDING); break;
                default:             tstr = LS(MSG_TYPE_ASSIGN); break;
            }

            strncpy(entries[count].name, nameBuf, NAME_MAX_LEN - 1);
            entries[count].name[NAME_MAX_LEN - 1] = '\0';
            strncpy(entries[count].typeStr, tstr, sizeof(entries[count].typeStr) - 1);
            entries[count].typeStr[sizeof(entries[count].typeStr) - 1] = '\0';
            strncpy(entries[count].sizeStr, "-", sizeof(entries[count].sizeStr) - 1);
            entries[count].sizeStr[sizeof(entries[count].sizeStr) - 1] = '\0';
            strncpy(entries[count].dateStr, "-", sizeof(entries[count].dateStr) - 1);
            entries[count].dateStr[sizeof(entries[count].dateStr) - 1] = '\0';
            entries[count].isDir = TRUE;
            entries[count].hasInfo = FALSE;
            entries[count].fileSize = 0;
            entries[count].comment[0] = '\0';
            memset(&entries[count].dateStamp, 0, sizeof(entries[count].dateStamp));
            entries[count].typeRank = (dl->dol_Type == DLT_VOLUME) ? 0 : (dl->dol_Type == DLT_DEVICE ? 1 : 2);
            count++;
        }
        IDOS->UnLockDosList(flags);
    }
    else
    {
        InfoName *infoNames = GetInfoScratch();
        LONG nInfo = 0;

        netVolume = IsNetworkDrawer(drawer);
        context = IDOS->ObtainDirContextTags(EX_StringNameInput, (ULONG)drawer,
                                             EX_DataFields, EXF_NAME | EXF_SIZE | EXF_DATE | EXF_TYPE | EXF_COMMENT,
                                             TAG_END);
        if (context != NULL)
        {
            while (count < MAX_ENTRIES && (ed = IDOS->ExamineDir(context)) != NULL)
            {
                BOOL isInfo;

                isInfo = PathIsInfo(ed->Name);
                /* ricorda il nome di ogni .info (anche quelli non mostrati):
                   dopo serve a sapere quali voci hanno un'icona */
                if (isInfo && infoNames && nInfo < MAX_ENTRIES)
                {
                    ULONG n = strlen(ed->Name) - 5;
                    if (n >= NAME_MAX_LEN) n = NAME_MAX_LEN - 1;
                    memcpy(infoNames[nInfo], ed->Name, n);
                    infoNames[nInfo][n] = '\0';
                    nInfo++;
                }
                /* i .info si mostrano, in entrambe le viste, solo se
                   l'utente ha attivato "Mostra file .info" */
                if (isInfo && !gShowInfoFiles)
                    continue;

                if (!EntryMatchesFilter(ed->Name)) continue;
                /* nomi non raggiungibili da AmigaDOS (es. "Thumbs.db:encryptable"
                   su una share Linux): aprirli chiederebbe il volume "Thumbs.db:" */
                if (strpbrk(ed->Name, ":/")) continue;

                strncpy(entries[count].name, ed->Name, NAME_MAX_LEN - 1);
                entries[count].name[NAME_MAX_LEN - 1] = '\0';
                strncpy(entries[count].typeStr, TypeStringEx(ed), sizeof(entries[count].typeStr) - 1);
                entries[count].typeStr[sizeof(entries[count].typeStr) - 1] = '\0';
                SizeStringEx(ed, entries[count].sizeStr, sizeof(entries[count].sizeStr));
                DateStringEx(ed, entries[count].dateStr, sizeof(entries[count].dateStr));
                if (ed->Comment && ed->Comment[0])
                {
                    strncpy(entries[count].comment, ed->Comment, COMMENT_MAX_LEN - 1);
                    entries[count].comment[COMMENT_MAX_LEN - 1] = '\0';
                }
                else
                    entries[count].comment[0] = '\0';
                entries[count].isDir = EXD_IS_DIRECTORY(ed) ? TRUE : FALSE;
                entries[count].hasInfo = FALSE;
                entries[count].fileSize = ed->FileSize;
                entries[count].dateStamp = ed->Date;
                entries[count].typeRank = TypeRankEx(ed);
                count++;
            }
            IDOS->ReleaseDirContext(context);
        }

        /* Quali voci hanno un'icona: dai nomi dei .info gia' letti, senza
           un accesso al disco per ogni file (prezioso sui dischi di rete). */
        if (infoNames && nInfo > 1)
            qsort(infoNames, nInfo, sizeof(InfoName), CompareInfoNames);
        {
            LONG keep = 0;
            for (i = 0; i < count; i++)
            {
                BOOL isInfo = PathIsInfo(entries[i].name);
                BOOL hasInfo;
                if (infoNames)
                    hasInfo = (nInfo > 0 && bsearch(entries[i].name, infoNames, nInfo,
                                                    sizeof(InfoName), CompareInfoNames)) ? TRUE : FALSE;
                else
                {
                    char fullPath[PATH_MAX_LEN];
                    strncpy(fullPath, drawer, sizeof(fullPath) - 1);
                    fullPath[sizeof(fullPath) - 1] = '\0';
                    hasInfo = IDOS->AddPart(fullPath, entries[i].name, sizeof(fullPath))
                              ? HasInfoFile(fullPath) : FALSE;
                }
                /* filtro "per icone": mostra solo le voci (file O cassetti)
                   che hanno un'icona associata (<nome>.info).  Il caso
                   "nessuna icona nella cartella" e' gestito a monte. */
                if (gViewFilter == VIEW_FILTER_ICONS_ONLY && !hasInfo && !isInfo)
                    continue;
                if (keep != i) entries[keep] = entries[i];
                entries[keep].hasInfo = hasInfo;
                keep++;
            }
            count = keep;
        }
    }

    if (count > 1) qsort(entries, count, sizeof(struct DirEntryInfo), CompareEntries);

    for (i = 0; i < count; i++)
    {
        char itemPath[PATH_MAX_LEN];
        struct Node *node;

        if (IsRootPath(drawer))
        {
            strncpy(itemPath, entries[i].name, sizeof(itemPath)-1);
            itemPath[sizeof(itemPath)-1] = '\0';
        }
        else
        {
            strncpy(itemPath, drawer, sizeof(itemPath) - 1);
            itemPath[sizeof(itemPath) - 1] = '\0';
            if (!IDOS->AddPart(itemPath, entries[i].name, sizeof(itemPath))) continue;
        }

        {
            /* Per un file .info mostrato in elenco carica l'icona dal file
               stesso: GetIconTags("x") apre "x.info". */
            if (!entries[i].isDir && PathIsInfo(itemPath))
                itemPath[strlen(itemPath) - 5] = '\0';
        }

        /* Carica l'icona; se il file .info e' appena stato riscritto (es. dopo
           aver modificato i tooltype nella finestra Informazioni) puo' essere
           temporaneamente non disponibile: riprova un paio di volte. */
        if (netVolume && !entries[i].hasInfo && !PathIsInfo(entries[i].name))
        {
            /* volume di rete: icona dal nome, DefIcons leggerebbe il file */
            gIcons[gEntryCount] = NetDefaultIcon(entries[i].name, entries[i].isDir);
        }
        else
        {
            int tries;
            gIcons[gEntryCount] = NULL;
            for (tries = 0; tries < 3; tries++)
            {
                gIcons[gEntryCount] = IIcon->GetIconTags(itemPath, ICONGETA_FailIfUnavailable, FALSE, TAG_DONE);
                if (gIcons[gEntryCount]) break;
                if (!entries[i].hasInfo) break;   /* nessuna icona prevista */
                IDOS->Delay(1);
            }
        }
        gIsDir[gEntryCount] = entries[i].isDir;
        gFileSize[gEntryCount] = entries[i].fileSize;
        gDateStamp[gEntryCount] = entries[i].dateStamp;
        gTypeRank[gEntryCount] = entries[i].typeRank;
        strncpy(gComment[gEntryCount], entries[i].comment, COMMENT_MAX_LEN - 1);
        gComment[gEntryCount][COMMENT_MAX_LEN - 1] = '\0';
        strncpy(gNames[gEntryCount], entries[i].name, NAME_MAX_LEN - 1);
        gNames[gEntryCount][NAME_MAX_LEN - 1] = '\0';

        node = IListBrowser->AllocListBrowserNode(NUM_COLS,
            LBNA_UserData, gEntryCount,
            LBNA_Column, COL_ICON, LBNCA_RenderHook, (ULONG)&gIconRenderHooks[gActivePane],
            LBNA_Column, COL_NAME, LBNCA_CopyText, TRUE, LBNCA_Text, (ULONG)entries[i].name,
            LBNA_Column, COL_TYPE, LBNCA_CopyText, TRUE, LBNCA_Text, (ULONG)entries[i].typeStr,
            LBNA_Column, COL_SIZE, LBNCA_CopyText, TRUE, LBNCA_Text, (ULONG)entries[i].sizeStr, LBNCA_Justification, LCJ_RIGHT,
            LBNA_Column, COL_DATE, LBNCA_CopyText, TRUE, LBNCA_Text, (ULONG)entries[i].dateStr,
            LBNA_Column, COL_COMMENT, LBNCA_CopyText, TRUE, LBNCA_Text, (ULONG)entries[i].comment,
            TAG_DONE);

        if (!node)
        {
            if (gIcons[gEntryCount]) { IIcon->FreeDiskObject(gIcons[gEntryCount]); gIcons[gEntryCount] = NULL; }
            gIsDir[gEntryCount] = FALSE; gNames[gEntryCount][0] = '\0';
            break;
        }
        IExec->AddTail(list, node);
        gEntryCount++;
    }

    /* i buffer di lettura (oltre 700 KB) servono solo qui */
    FreeDirectoryScratch();
    return gEntryCount;
}

/* ===== Notifiche del filesystem ===== */

void SetupNotify(CONST_STRPTR path)
{
    if (gNotifyActive)
    {
        IDOS->EndNotify(&gNotify);
        gNotifyActive = FALSE;
    }
    memset(&gNotify, 0, sizeof(gNotify));
    if (!path || path[0] == '\0') return;   /* root view: nothing to watch */
    if (!gNotifyPort) return;
    /* DOS keeps the nr_Name pointer until EndNotify: copy into a persistent
       buffer, since callers often pass a stack-local path. */
    strncpy(gNotifyPath, path, sizeof(gNotifyPath) - 1);
    gNotifyPath[sizeof(gNotifyPath) - 1] = '\0';
    gNotify.nr_Name = gNotifyPath;
    gNotify.nr_Flags = NRF_SEND_MESSAGE;
    gNotify.nr_stuff.nr_Msg.nr_Port = gNotifyPort;
    if (IDOS->StartNotify(&gNotify) == DOSTRUE)
        gNotifyActive = TRUE;
}

void UpdateWindowTitle(struct Window *win, CONST_STRPTR path)
{
    CONST_STRPTR p, name;
    if (!win) return;
    if (!path || path[0] == '\0')
    {
        snprintf(gWinTitle, sizeof(gWinTitle), "%s", LS(MSG_APP_TITLE));
    }
    else
    {
        /* last component after the last '/' or ':' */
        name = path;
        for (p = path; *p; p++)
        {
            if (*p == '/' || *p == ':') name = p + 1;
        }
        if (name[0] == '\0') name = path;  /* volume root like "RAM Disk:" */
        snprintf(gWinTitle, sizeof(gWinTitle), "%s", name);
    }
    /* lascia invariato il titolo della schermata (barra titolo del Workbench) */
    IIntuition->SetWindowTitles(win, gWinTitle, (STRPTR)~0);
}

void SetPathGadget(Object *pathGad, struct Window *win, CONST_STRPTR path)
{
    CONST_STRPTR display;
    if (!path) path = "";
    strncpy(gPathBuffer, path, sizeof(gPathBuffer) - 1);
    gPathBuffer[sizeof(gPathBuffer) - 1] = '\0';
    /* barra del percorso nascosta: il percorso del pannello va comunque
       aggiornato, solo non c'e' niente da mostrare */
    if (!pathGad) return;
    display = (gPathBuffer[0] == '\0') ? LS(MSG_ROOT_ASSIGNS) : gPathBuffer;
    if (win)
        IIntuition->RefreshSetGadgetAttrs((struct Gadget *)pathGad, win, NULL,
            STRINGA_TextVal, (ULONG)display, STRINGA_BufferPos, strlen(display), TAG_DONE);
    else
        IIntuition->SetAttrs(pathGad, STRINGA_TextVal, (ULONG)display, STRINGA_BufferPos, strlen(display), TAG_DONE);
}

static void UpdateGadgetDisabled(Object *gad, struct Window *win, BOOL disabled)
{
    if (!gad) return;
    if (win)
        IIntuition->RefreshSetGadgetAttrs((struct Gadget *)gad, win, NULL,
            GA_Disabled, disabled ? TRUE : FALSE, TAG_DONE);
    else
        IIntuition->SetAttrs(gad, GA_Disabled, disabled ? TRUE : FALSE, TAG_DONE);
}

/* ===== Titolo, percorso e barra di stato ===== */

/* Aggiorna la barra di stato del pannello attivo (numero di voci,
   selezione e dimensione totale). */
void UpdateStatus(Object *listGad, Object *statusGad, struct Window *win)
{
    ULONG numSel = 0;
    char body[96];
    static char statusBuf[2][104];
    char *buf;
    int pane = 0;

    if (gPanes[1].listGad && listGad == gPanes[1].listGad) pane = 1;
    buf = statusBuf[pane];

    if (listGad) IIntuition->GetAttr(LISTBROWSER_NumSelected, listGad, &numSel);
    snprintf(body, sizeof(body), LS(MSG_STATUS_FORMAT),
             (long)gPanes[pane].entryCount, (unsigned long)numSel);
    snprintf(buf, sizeof(statusBuf[pane]), "%s", body);
    if (statusGad)
    {
        if (win) IIntuition->RefreshSetGadgetAttrs((struct Gadget *)statusGad, win, NULL, GA_Text, (ULONG)buf, TAG_DONE);
        else IIntuition->SetAttrs(statusGad, GA_Text, (ULONG)buf, TAG_DONE);
    }

    /* Ghost dei pulsanti che agiscono sui file, in base alla selezione
       e al contenuto degli appunti. */
    {
        struct Pane *pn = &gPanes[pane];
        BOOL hasSel = (numSel > 0);
        BOOL hasClip;

        /* Il clipboard condiviso e' gia' in memoria: il file viene riletto
           dal loop principale (attivazione finestra e ogni ~1 s) e da
           DoPaste.  Evitiamo I/O DOS a ogni aggiornamento della barra di
           stato (era la chiamata piu' frequente e piu' costosa). */
        hasClip = (gClipboardCount > 0 && gClipboardMode != CLIP_NONE);

        UpdateGadgetDisabled(pn->btnRename,    win, !hasSel);
        UpdateGadgetDisabled(pn->btnDelete,    win, !hasSel);
        UpdateGadgetDisabled(pn->btnDuplicate, win, !hasSel);
        UpdateGadgetDisabled(pn->btnCopy,      win, !hasSel);
        UpdateGadgetDisabled(pn->btnCut,       win, !hasSel);
        UpdateGadgetDisabled(pn->btnInfo,      win, !hasSel);
        UpdateGadgetDisabled(pn->btnPaste,     win, !hasClip);
        UpdateGadgetDisabled(pn->sizeGad,      win, !hasSel);   /* file e cassetti */
    }
}

/* ===== Navigazione ===== */

/* Cambia la directory del pannello attivo: aggiorna percorso, titolo,
   contenuto, barra di stato e notifiche. */
void LoadPath(CONST_STRPTR path, Object *listGad, Object *pathGad, Object *statusGad, struct Window *win, struct List *list)
{
    char pathCopy[PATH_MAX_LEN];
    CONST_STRPTR usePath;
    if (!path || !listGad || !list) return;
    /* path may point to the gadget buffer, which SetPathGadget rewrites:
       work on a copy */
    strncpy(pathCopy, path, sizeof(pathCopy) - 1);
    pathCopy[sizeof(pathCopy) - 1] = '\0';
    usePath = IsRootPath(pathCopy) ? "" : pathCopy;

    /* Se stiamo navigando verso un altro percorso:
       - se ha impostazioni salvate, hanno la precedenza;
       - altrimenti si applicano i default (icone: solo file con icona se
         nella cartella esiste almeno un .info, altrimenti tutti; lista: tutti). */
    if (IUtility->Stricmp(usePath, gPathBuffer) != 0)
    {
        if (!ApplyPathPrefs(gActivePane, usePath))
        {
            if (DirHasOnlyInfoFiles(usePath))
                gShowInfoFiles = TRUE;
            if (gViewMode == FBVM_ICONS)
                gViewFilter = DirHasInfoFiles(usePath) ? VIEW_FILTER_ICONS_ONLY
                                                       : VIEW_FILTER_ALL_FILES;
            else
                gViewFilter = VIEW_FILTER_ALL_FILES;
        }
    }

    /* Emulazione WB: sempre a icone, come il Workbench, anche se per questo
       cassetto era ricordata la vista a elenco (che resta memorizzata). */
    if (gPrefs.wbEmulation && gViewMode != FBVM_ICONS)
    {
        gViewMode = FBVM_ICONS;
        gViewFilter = DirHasInfoFiles(usePath) ? VIEW_FILTER_ICONS_ONLY
                                               : VIEW_FILTER_ALL_FILES;
    }

    /* la modalità icone/lista è un attributo del gadget, non basta
       cambiare gViewMode */
    if (listGad)
        SetViewMode(gViewMode, listGad, gPanes[gActivePane].toggleGad, win);

    if (win) IIntuition->SetGadgetAttrs((struct Gadget *)listGad, win, NULL, LISTBROWSER_Labels, ~0, TAG_DONE);
    else IIntuition->SetAttrs(listGad, LISTBROWSER_Labels, ~0, TAG_DONE);
    ReadDirectory(usePath, list);
    SetPathGadget(pathGad, win, usePath);
    RememberPathPrefs(usePath, gViewMode, gViewFilter, gSortMode, gShowInfoFiles, gIconSize);
    UpdateWindowTitle(win, usePath);
    SetupNotify(usePath);
    if (win) IIntuition->RefreshSetGadgetAttrs((struct Gadget *)listGad, win, NULL, LISTBROWSER_Labels, (ULONG)list, TAG_DONE);
    else IIntuition->SetAttrs(listGad, LISTBROWSER_Labels, (ULONG)list, TAG_DONE);
    UpdateStatus(listGad, statusGad, win);
}

void NavigateTo(CONST_STRPTR path, Object *listGad, Object *pathGad, Object *statusGad, struct Window *win, struct List *list)
{
    gForwardCount = 0;
    LoadPath(path, listGad, pathGad, statusGad, win, list);
}

void GoUp(Object *listGad, Object *pathGad, Object *statusGad, struct Window *win, struct List *list)
{
    char parent[PATH_MAX_LEN];
    if (GetParentPath(gPathBuffer, parent, sizeof(parent)))
    {
        if (gForwardCount < MAX_HISTORY)
        {
            strncpy(gForwardStack[gForwardCount], gPathBuffer, PATH_MAX_LEN - 1);
            gForwardStack[gForwardCount][PATH_MAX_LEN - 1] = '\0';
            gForwardCount++;
        }
        LoadPath(parent, listGad, pathGad, statusGad, win, list);
    }
}

void GoForward(Object *listGad, Object *pathGad, Object *statusGad, struct Window *win, struct List *list)
{
    if (gForwardCount > 0)
    {
        gForwardCount--;
        LoadPath(gForwardStack[gForwardCount], listGad, pathGad, statusGad, win, list);
    }
}

/* Avvia un file come il doppio click del Workbench: VFM lo sostituisce,
   quindi programmi e progetti passano da C:WBRun.  OpenWorkbenchObject(),
   chiamato da VFM, avvia il programma (o il programma predefinito di un
   progetto) come "Background CLI" con lo stack predefinito invece che
   con quello dell'icona e senza i suoi ToolType (SwampDefense, stack
   1000000, andava in crash).  Senza WBRun si torna a OpenWorkbenchObject(). */
void LaunchFile(CONST_STRPTR path)
{
    if (!path || !path[0]) return;
    if (!strchr(path, '"'))
    {
        BPTR l = IDOS->Lock("C:WBRun", SHARED_LOCK);
        if (l)
        {
            char cmd[PATH_MAX_LEN + 32];
            BPTR in, out;
            LONG rc = -1;

            IDOS->UnLock(l);
            snprintf(cmd, sizeof(cmd), "C:WBRun \"%s\"", path);
            in = IDOS->Open("NIL:", MODE_OLDFILE);
            out = IDOS->Open("NIL:", MODE_NEWFILE);
            if (in && out)
                rc = IDOS->SystemTags(cmd, SYS_Asynch, TRUE, SYS_Input, in,
                                      SYS_Output, out, TAG_DONE);
            DBG("launch '%s' via WBRun rc=%ld", path, (long)rc);
            if (rc != -1) return;
            /* SystemTags fallita: con SYS_Asynch i canali restano nostri */
            if (in) IDOS->Close(in);
            if (out) IDOS->Close(out);
        }
    }
    if (WorkbenchBase && IWorkbench)
    {
        DBG("launch '%s' via Workbench", path);
        IWorkbench->OpenWorkbenchObjectA((STRPTR)path, NULL);
    }
    else
        LOGERR("cannot launch '%s': workbench.library not available", path);
}

/* TRUE se il Workbench sa aprire il file: un programma (anche senza
   icona: DefIcons gli da' def_tool) o un progetto con programma
   predefinito, dalla sua icona o da quella del suo tipo (DefIcons). */
static BOOL WorkbenchCanOpen(CONST_STRPTR path)
{
    struct DiskObject *dob;
    BOOL ok = TRUE;

    if (!IIcon) return TRUE;
    dob = IIcon->GetIconTags(path, ICONGETA_FailIfUnavailable, FALSE, TAG_DONE);
    if (!dob) return TRUE;      /* nel dubbio decide il Workbench */
    if (dob->do_Type == WBPROJECT &&
        (!dob->do_DefaultTool || !dob->do_DefaultTool[0]))
        ok = FALSE;
    IIcon->FreeDiskObject(dob);
    return ok;
}

/* Apre la voce selezionata.  Con newInstance TRUE un cassetto (o un
   volume nella vista radice) viene aperto in una nuova istanza di VFM;
   con FALSE si naviga nella finestra corrente.  I file vengono sempre
   aperti tramite Workbench. */
BOOL TryOpenSelected(Object *listGad, Object *pathGad, Object *statusGad, struct Window *win, struct List *list, BOOL newInstance)
{
    struct Node *node = NULL;
    ULONG index = MAX_ENTRIES;
    STRPTR name = NULL;
    char newPath[PATH_MAX_LEN];

    /* In icon mode LISTBROWSER_SelectedNode puo' essere obsoleto dopo una
       selezione fatta via menu: usa il primo nodo selezionato. */
    node = GetFirstSelectedNode(list);
    if (!node) return FALSE;
    IListBrowser->GetListBrowserNodeAttrs(node, LBNA_UserData, &index, LBNA_Column, COL_NAME, LBNCA_Text, &name, TAG_DONE);
    if (!name || index >= (ULONG)gEntryCount) return FALSE;

    if (gPathBuffer[0] == '\0')
    {
        /* Root view: entries are device/assign names like SYS: */
        strncpy(newPath, name, sizeof(newPath)-1);
        newPath[sizeof(newPath)-1] = '\0';
    }
    else
    {
        if (!BuildChildPath(gPathBuffer, name, newPath, sizeof(newPath))) return FALSE;
    }

    if (!gIsDir[index])
    {
        /* file che il Workbench non sa aprire (nessun programma per il suo
           tipo): si chiede con "Apri con" invece del suo errore */
        if (!WorkbenchCanOpen(newPath))
        {
            DBG("'%s': no default tool, Open with", newPath);
            DoOpenWith(win, list);
            return TRUE;
        }
        /* file: launch it exactly like Workbench (via its default tool) */
        LaunchFile(newPath);
        return TRUE;
    }

    if (newInstance)
    {
        DBG("open drawer '%s' in a new instance", newPath);
        LaunchInstance(newPath, TRUE);
        return TRUE;
    }

    NavigateTo(newPath, listGad, pathGad, statusGad, win, list);
    return TRUE;
}

/* Oltre questo numero di file, Enter chiede conferma prima di lanciarli. */
#define OPEN_MANY_CONFIRM_LIMIT 10

/* Apre la selezione.
   newWindows FALSE (Enter): con una sola voce si comporta come il doppio
   click; con piu' voci lancia tutti i file selezionati via Workbench e
   ignora i cassetti.
   newWindows TRUE (Apri del menu contestuale): ogni cassetto selezionato
   si apre in una nuova finestra (istanza) e i file vengono lanciati.
   Oltre OPEN_MANY_CONFIRM_LIMIT oggetti da aprire chiede conferma. */
BOOL OpenSelectedEntries(Object *listGad, Object *pathGad, Object *statusGad, struct Window *win, struct List *list, BOOL newWindows)
{
    struct Node *n;
    LONG selCount, openCount = 0;
    char newPath[PATH_MAX_LEN];

    selCount = CountSelectedEntries(list);
    if (selCount <= 0) return FALSE;
    if (selCount == 1)
        return TryOpenSelected(listGad, pathGad, statusGad, win, list, newWindows);

    /* prima passata: conta cio' che verra' aperto */
    for (n = list->lh_Head; n->ln_Succ; n = n->ln_Succ)
    {
        ULONG sel = FALSE, index = MAX_ENTRIES;
        IListBrowser->GetListBrowserNodeAttrs(n, LBNA_Selected, &sel, LBNA_UserData, &index, TAG_DONE);
        if (sel && index < (ULONG)gEntryCount && (newWindows || !gIsDir[index])) openCount++;
    }
    if (openCount == 0) return FALSE;

    if (openCount > OPEN_MANY_CONFIRM_LIMIT)
    {
        char msg[128];
        snprintf(msg, sizeof(msg), LS(MSG_OPEN_MANY_CONFIRM), (long)openCount);
        if (!ConfirmRequest(LS(MSG_BTN_OPEN), msg)) return FALSE;
    }

    /* seconda passata: apre */
    for (n = list->lh_Head; n->ln_Succ; n = n->ln_Succ)
    {
        ULONG sel = FALSE, index = MAX_ENTRIES;
        STRPTR name = NULL;

        IListBrowser->GetListBrowserNodeAttrs(n, LBNA_Selected, &sel, LBNA_UserData, &index,
                                              LBNA_Column, COL_NAME, LBNCA_Text, &name, TAG_DONE);
        if (!sel || !name || index >= (ULONG)gEntryCount) continue;
        if (gIsDir[index] && !newWindows) continue;

        if (gPathBuffer[0] == '\0')
        {
            /* vista radice: i nomi sono volumi/assign come SYS: */
            strncpy(newPath, name, sizeof(newPath) - 1);
            newPath[sizeof(newPath) - 1] = '\0';
        }
        else if (!BuildChildPath(gPathBuffer, name, newPath, sizeof(newPath)))
            continue;

        if (gIsDir[index])
        {
            DBG("open drawer '%s' in a new instance", newPath);
            LaunchInstance(newPath, TRUE);
        }
        else
            LaunchFile(newPath);
    }
    return TRUE;
}

/* ===== Selezione ===== */

LONG CountSelectedEntries(struct List *list)
{
    struct Node *n; LONG count = 0;
    if (!list) return 0;
    for (n = list->lh_Head; n->ln_Succ; n = n->ln_Succ)
    {
        ULONG sel = FALSE;
        IListBrowser->GetListBrowserNodeAttrs(n, LBNA_Selected, &sel, TAG_DONE);
        if (sel) count++;
    }
    return count;
}

void SelectAllEntries(struct List *list)
{
    struct Node *n;
    if (!list) return;
    for (n = list->lh_Head; n->ln_Succ; n = n->ln_Succ)
        IListBrowser->SetListBrowserNodeAttrs(n, LBNA_Selected, TRUE, TAG_DONE);
}

void DeselectAllEntries(struct List *list)
{
    struct Node *n;
    if (!list) return;
    for (n = list->lh_Head; n->ln_Succ; n = n->ln_Succ)
        IListBrowser->SetListBrowserNodeAttrs(n, LBNA_Selected, FALSE, TAG_DONE);
}

void InvertSelectionEntries(struct List *list)
{
    struct Node *n;
    if (!list) return;
    for (n = list->lh_Head; n->ln_Succ; n = n->ln_Succ)
    {
        ULONG sel = FALSE;
        IListBrowser->GetListBrowserNodeAttrs(n, LBNA_Selected, &sel, TAG_DONE);
        IListBrowser->SetListBrowserNodeAttrs(n, LBNA_Selected, sel ? FALSE : TRUE, TAG_DONE);
    }
}

CONST_STRPTR FilePart(CONST_STRPTR path)
{
    CONST_STRPTR p = path;
    CONST_STRPTR last = path;
    if (!path) return path;
    while (*p)
    {
        if (*p == '/' || *p == ':') last = p + 1;
        p++;
    }
    return last;
}

struct Node *GetFirstSelectedNode(struct List *list)
{
    struct Node *n;
    if (!list) return NULL;
    for (n = list->lh_Head; n->ln_Succ; n = n->ln_Succ)
    {
        ULONG sel = FALSE;
        IListBrowser->GetListBrowserNodeAttrs(n, LBNA_Selected, &sel, TAG_DONE);
        if (sel) return n;
    }
    return NULL;
}
