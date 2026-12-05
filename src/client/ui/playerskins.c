// Player skin browser: every skin of every player model as a grid of its
// icons, a page at a time, with the chosen one turning beside it, as in
// Quake III Arena. With hundreds of models the spin controls of Player
// Setup need hundreds of presses to get through them.
//
// Opened with "pushmenu playerskins", or from Player Setup. Click or move
// to a skin to look at it; double-click, Enter or Space to take it and go
// back. Page Up and Page Down or the mouse wheel turn the pages; a letter
// or digit jumps to the next model starting with it. Dragging over the
// model turns it (see ModelSpin_Key).

#include "ui.h"

#define ICON_SIZE       48
#define ICON_PADDING    6
#define CELL_SIZE       (ICON_SIZE + ICON_PADDING * 2)

typedef struct {
    unsigned short  model;
    unsigned short  skin;
} skinEntry_t;

typedef struct {
    menuFrameWork_t menu;

    skinEntry_t     *entries;
    int             numEntries;
    int             selected;
    int             hovered;
    unsigned        clickTime;

    // the grid, in the menu's scaled units
    int             x, y, cols, rows;

    refdef_t        refdef;
    entity_t        entities[2];
    unsigned        time, oldTime;
    modelSpin_t     spin;
} m_skins_t;

static m_skins_t    m_skins;

static const vec3_t model_origin = { 64.0f, 0.0f, 0.0f };
static const vec3_t model_angles = { 0.0f, 200.0f, 0.0f };

static int PerPage(void)
{
    return max(m_skins.cols * m_skins.rows, 1);
}

static const char *ModelName(int i)
{
    return uis.pmi[m_skins.entries[i].model].directory;
}

static const char *SkinName(int i)
{
    const playerModelInfo_t *pmi = &uis.pmi[m_skins.entries[i].model];
    return pmi->skindisplaynames[m_skins.entries[i].skin];
}

static void ReloadMedia(void)
{
    char scratch[MAX_QPATH];

    m_skins.refdef.num_entities = 0;
    if (m_skins.selected < 0 || m_skins.selected >= m_skins.numEntries)
        return;

    Q_concat(scratch, sizeof(scratch), "players/", ModelName(m_skins.selected),
             "/tris.md2");
    m_skins.entities[0].model = R_RegisterModel(scratch);
    if (!m_skins.entities[0].model)
        return;
    m_skins.refdef.num_entities++;

    Q_concat(scratch, sizeof(scratch), "players/", ModelName(m_skins.selected),
             "/", SkinName(m_skins.selected), ".pcx");
    m_skins.entities[0].skin = R_RegisterSkin(scratch);

    if (!uis.weaponModel[0])
        return;
    Q_concat(scratch, sizeof(scratch), "players/", ModelName(m_skins.selected),
             "/", uis.weaponModel);
    m_skins.entities[1].model = R_RegisterModel(scratch);
    if (m_skins.entities[1].model)
        m_skins.refdef.num_entities++;
}

static void Select(int i)
{
    i = Q_clip(i, 0, m_skins.numEntries - 1);
    if (i == m_skins.selected)
        return;
    m_skins.selected = i;
    ReloadMedia();
}

// takes the selected skin and goes back
static menuSound_t Accept(void)
{
    char scratch[MAX_QPATH];

    if (m_skins.selected < 0 || m_skins.selected >= m_skins.numEntries)
        return QMS_BEEP;

    Q_concat(scratch, sizeof(scratch), ModelName(m_skins.selected), "/",
             SkinName(m_skins.selected));
    Cvar_SetEx("skin", scratch, FROM_CONSOLE);
    UI_PopMenu();
    return QMS_OUT;
}

// the entry under the mouse, or -1
static int HitTest(void)
{
    int x = uis.mouseCoords[0] - m_skins.x;
    int y = uis.mouseCoords[1] - m_skins.y;

    if (x < 0 || y < 0)
        return -1;
    x /= CELL_SIZE;
    y /= CELL_SIZE;
    if (x >= m_skins.cols || y >= m_skins.rows)
        return -1;

    int i = m_skins.selected / PerPage() * PerPage() + y * m_skins.cols + x;
    return i < m_skins.numEntries ? i : -1;
}

// the first skin of the next model whose name starts with c
static int FindModel(int c)
{
    for (int k = 1; k <= m_skins.numEntries; k++) {
        int i = (m_skins.selected + k) % m_skins.numEntries;
        if (m_skins.entries[i].skin == 0 &&
            Q_tolower(*ModelName(i)) == c)
            return i;
    }
    return -1;
}

static menuSound_t Keydown(menuFrameWork_t *self, int key)
{
    int i;

    if (!m_skins.numEntries)
        return QMS_NOTHANDLED;

    menuSound_t sound = ModelSpin_Key(&m_skins.spin, &m_skins.refdef, key);
    if (sound != QMS_NOTHANDLED)
        return sound;

    switch (key) {
    case K_LEFTARROW:
    case K_KP_LEFTARROW:
        Select(m_skins.selected - 1);
        return QMS_MOVE;
    case K_RIGHTARROW:
    case K_KP_RIGHTARROW:
        Select(m_skins.selected + 1);
        return QMS_MOVE;
    case K_UPARROW:
    case K_KP_UPARROW:
        Select(m_skins.selected - m_skins.cols);
        return QMS_MOVE;
    case K_DOWNARROW:
    case K_KP_DOWNARROW:
        Select(m_skins.selected + m_skins.cols);
        return QMS_MOVE;
    case K_PGUP:
    case K_KP_PGUP:
    case K_MWHEELUP:
        Select(m_skins.selected - PerPage());
        return QMS_MOVE;
    case K_PGDN:
    case K_KP_PGDN:
    case K_MWHEELDOWN:
        Select(m_skins.selected + PerPage());
        return QMS_MOVE;
    case K_HOME:
    case K_KP_HOME:
        Select(0);
        return QMS_MOVE;
    case K_END:
    case K_KP_END:
        Select(m_skins.numEntries - 1);
        return QMS_MOVE;
    case K_ENTER:
    case K_KP_ENTER:
    case K_SPACE:
        return Accept();
    case K_MOUSE1:
        i = HitTest();
        if (i < 0)
            return QMS_NOTHANDLED;
        if (i == m_skins.selected &&
            uis.realtime - m_skins.clickTime < DOUBLE_CLICK_DELAY)
            return Accept();
        m_skins.clickTime = uis.realtime;
        Select(i);
        return QMS_MOVE;
    default:
        if (Q_isalnum(key)) {
            i = FindModel(Q_tolower(key));
            if (i < 0)
                return QMS_BEEP;
            Select(i);
            return QMS_MOVE;
        }
        return QMS_NOTHANDLED;
    }
}

static void RunFrame(void)
{
    if (m_skins.time >= uis.realtime)
        return;

    m_skins.oldTime = m_skins.time;
    m_skins.time += 120;
    if (m_skins.time < uis.realtime)
        m_skins.time = uis.realtime;

    int frame = (m_skins.time / 120) % 40;
    for (int i = 0; i < 2; i++) {
        m_skins.entities[i].oldframe = m_skins.entities[i].frame;
        m_skins.entities[i].frame = frame;
    }
}

static void DrawGrid(void)
{
    char scratch[MAX_QPATH];
    int perpage = PerPage();
    int first = m_skins.selected / perpage * perpage;
    int last = min(first + perpage, m_skins.numEntries);

    m_skins.hovered = HitTest();

    for (int i = first; i < last; i++) {
        int n = i - first;
        int x = m_skins.x + (n % m_skins.cols) * CELL_SIZE;
        int y = m_skins.y + (n / m_skins.cols) * CELL_SIZE;

        if (i == m_skins.selected)
            R_DrawFill32(x, y, CELL_SIZE, CELL_SIZE,
                         uis.color.selection.u32);
        else if (i == m_skins.hovered)
            R_DrawFill32(x, y, CELL_SIZE, CELL_SIZE,
                         MakeColor(255, 255, 255, 40));

        // only the icons of this page are registered, as temporary
        // pictures: there may be thousands
        Q_concat(scratch, sizeof(scratch), "/players/", ModelName(i), "/",
                 SkinName(i), "_i.pcx");
        qhandle_t pic = R_RegisterTempPic(scratch);
        if (pic)
            R_DrawKeepAspectPic(x + ICON_PADDING, y + ICON_PADDING,
                                ICON_SIZE, ICON_SIZE, pic);
    }

    int pages = (m_skins.numEntries + perpage - 1) / perpage;
    int shown = m_skins.hovered >= 0 ? m_skins.hovered : m_skins.selected;
    int bottom = m_skins.y + m_skins.rows * CELL_SIZE + CONCHAR_HEIGHT;
    int chars = max(m_skins.cols * CELL_SIZE / CONCHAR_WIDTH, 1);

    // two lines under the grid, cut to its width: a narrow grid has no
    // room for both on one
    Q_snprintf(scratch, sizeof(scratch), "%s / %s", ModelName(shown),
               SkinName(shown));
    scratch[min(chars, sizeof(scratch) - 1)] = 0;
    UI_DrawString(m_skins.x, bottom, UI_LEFT | UI_ALTCOLOR, scratch);
    Q_snprintf(scratch, sizeof(scratch), "page %d of %d, %d skins",
               first / perpage + 1, pages, m_skins.numEntries);
    scratch[min(chars, sizeof(scratch) - 1)] = 0;
    UI_DrawString(m_skins.x, bottom + CONCHAR_HEIGHT, UI_LEFT, scratch);

    // the help on one line if the screen is wide enough, else on two
    static const char help1[] = "Enter: take  PgUp/PgDn: page";
    static const char help2[] = "letter: model  drag model: turn";
    int y = uis.height - CONCHAR_HEIGHT * 2;
    if ((int)(sizeof(help1) + sizeof(help2)) * CONCHAR_WIDTH <= uis.width) {
        Q_concat(scratch, sizeof(scratch), help1, "  ", help2);
        UI_DrawString(uis.width / 2, y, UI_CENTER, scratch);
    } else {
        UI_DrawString(uis.width / 2, y - CONCHAR_HEIGHT, UI_CENTER, help1);
        UI_DrawString(uis.width / 2, y, UI_CENTER, help2);
    }
}

static void Draw(menuFrameWork_t *self)
{
    float backlerp;

    Menu_Draw(self);

    if (!m_skins.numEntries) {
        UI_DrawString(uis.width / 2, uis.height / 2, UI_CENTER,
                      "No player models found.");
        return;
    }

    DrawGrid();

    m_skins.refdef.time = uis.realtime * 0.001f;
    RunFrame();
    if (m_skins.time == m_skins.oldTime)
        backlerp = 0;
    else
        backlerp = 1 - (float)(uis.realtime - m_skins.oldTime) /
                   (float)(m_skins.time - m_skins.oldTime);
    for (int i = 0; i < m_skins.refdef.num_entities; i++)
        m_skins.entities[i].backlerp = backlerp;
    ModelSpin_Apply(&m_skins.spin, m_skins.entities, 2, model_angles);

    R_RenderFrame(&m_skins.refdef);
    R_SetScale(uis.scale);
}

static void Size(menuFrameWork_t *self)
{
    // the grid takes the left two thirds, the model the rest
    int grid_w = uis.width * 2 / 3 - CONCHAR_WIDTH * 2;
    int top = CONCHAR_HEIGHT * 4;
    // room below for the two lines about the selection and two of help
    int grid_h = uis.height - top - CONCHAR_HEIGHT * 7;

    m_skins.cols = max(grid_w / CELL_SIZE, 1);
    m_skins.rows = max(grid_h / CELL_SIZE, 1);
    m_skins.x = CONCHAR_WIDTH * 2 +
        (grid_w - m_skins.cols * CELL_SIZE) / 2;
    m_skins.y = top;

    // the model's view is in pixels, not the menu's scaled units
    int w = uis.width / uis.scale;
    int h = uis.height / uis.scale;
    m_skins.refdef.x = w * 2 / 3;
    m_skins.refdef.y = h / 10;
    m_skins.refdef.width = w / 3;
    m_skins.refdef.height = h - h / 5;
    m_skins.refdef.fov_x = 60;
    m_skins.refdef.fov_y = V_CalcFov(m_skins.refdef.fov_x,
                                     m_skins.refdef.width,
                                     m_skins.refdef.height);
}

static bool Push(menuFrameWork_t *self)
{
    char current[MAX_QPATH];
    char *skin;
    int count = 0;

    if (!uis.numPlayerModels)
        PlayerModel_Load();

    for (int i = 0; i < uis.numPlayerModels; i++)
        count += uis.pmi[i].nskins;

    m_skins.entries = count ? UI_Malloc(sizeof(*m_skins.entries) * count) :
        NULL;
    m_skins.numEntries = 0;
    for (int i = 0; i < uis.numPlayerModels; i++) {
        for (int j = 0; j < uis.pmi[i].nskins; j++) {
            m_skins.entries[m_skins.numEntries++] = (skinEntry_t){ i, j };
        }
    }

    // start at the skin in use
    m_skins.selected = 0;
    Cvar_VariableStringBuffer("skin", current, sizeof(current));
    if ((skin = strchr(current, '/')) || (skin = strchr(current, '\\'))) {
        *skin++ = 0;
        for (int i = 0; i < m_skins.numEntries; i++) {
            if (!Q_stricmp(ModelName(i), current) &&
                !Q_stricmp(SkinName(i), skin)) {
                m_skins.selected = i;
                break;
            }
        }
    }
    m_skins.hovered = -1;

    ReloadMedia();
    m_skins.time = uis.realtime - 120;
    m_skins.oldTime = m_skins.time;
    RunFrame();
    return true;
}

static void Pop(menuFrameWork_t *self)
{
    Z_Freep(&m_skins.entries);
    m_skins.numEntries = 0;
}

static void Free(menuFrameWork_t *self)
{
    Z_Free(m_skins.entries);
    Z_Free(m_skins.menu.items);
    memset(&m_skins, 0, sizeof(m_skins));
}

void M_Menu_PlayerSkins(void)
{
    m_skins.menu.name = "playerskins";
    m_skins.menu.title = "Player Skins";
    m_skins.menu.push = Push;
    m_skins.menu.pop = Pop;
    m_skins.menu.size = Size;
    m_skins.menu.draw = Draw;
    m_skins.menu.free = Free;
    m_skins.menu.keydown = Keydown;
    m_skins.menu.image = uis.backgroundHandle;
    m_skins.menu.color.u32 = uis.color.background.u32;
    m_skins.menu.transparent = uis.transparent;

    for (int i = 0; i < 2; i++) {
        m_skins.entities[i].flags = RF_FULLBRIGHT;
        VectorCopy(model_angles, m_skins.entities[i].angles);
        VectorCopy(model_origin, m_skins.entities[i].origin);
        VectorCopy(model_origin, m_skins.entities[i].oldorigin);
    }

    m_skins.refdef.entities = m_skins.entities;
    m_skins.refdef.rdflags = RDF_NOWORLDMODEL;

    List_Append(&ui_menus, &m_skins.menu.entry);
}
