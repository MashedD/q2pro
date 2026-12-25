/*
Copyright (C) 2003-2008 Andrey Nazarov

This program is free software; you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation; either version 2 of the License, or
(at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License along
with this program; if not, write to the Free Software Foundation, Inc.,
51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA.
*/

#include "ui.h"


/*
=============================================================================

PLAYER CONFIG MENU

=============================================================================
*/

#define ID_MODEL 103
#define ID_SKIN    104

typedef struct {
    menuFrameWork_t     menu;
    menuField_t         name;
    menuSpinControl_t   model;
    menuSpinControl_t   skin;
    menuAction_t        browse;
    menuSpinControl_t   hand;

    refdef_t    refdef;
    entity_t    entities[2];

    unsigned    time;
    unsigned    oldTime;
    modelSpin_t spin;

    // "skin" as last shown here, to notice when the skin browser sets it
    char shownskin[MAX_QPATH];

    // what the controls showed at first, to write only what was changed.
    // they can't show every value: long names, skins that aren't installed.
    char    shownname[MAX_CLIENT_NAME];
    int     shownhand;
    bool    skinchanged;

    char *pmnames[MAX_PLAYERMODELS + 1];
} m_player_t;

static m_player_t    m_player;

static const vec3_t model_origin = { 40.0f, 0.0f, 0.0f };
static const vec3_t model_angles = { 0.0f, 260.0f, 0.0f };

static const char *const handedness[] = {
    "right",
    "left",
    "center",
    NULL
};

static void ReloadMedia(void)
{
    char scratch[MAX_QPATH];
    char *model = uis.pmi[m_player.model.curvalue].directory;
    char *skin = uis.pmi[m_player.model.curvalue].skindisplaynames[m_player.skin.curvalue];

    m_player.refdef.num_entities = 0;

    Q_concat(scratch, sizeof(scratch), "players/", model, "/tris.md2");
    m_player.entities[0].model = R_RegisterModel(scratch);
    if (!m_player.entities[0].model)
        return;

    m_player.refdef.num_entities++;

    Q_concat(scratch, sizeof(scratch), "players/", model, "/", skin, ".pcx");
    m_player.entities[0].skin = R_RegisterSkin(scratch);

    if (!uis.weaponModel[0])
        return;

    Q_concat(scratch, sizeof(scratch), "players/", model, "/", uis.weaponModel);
    m_player.entities[1].model = R_RegisterModel(scratch);
    if (!m_player.entities[1].model)
        return;

    m_player.refdef.num_entities++;
}

static void RunFrame(void)
{
    int frame;
    int i;

    if (m_player.time < uis.realtime) {
        m_player.oldTime = m_player.time;

        m_player.time += 120;
        if (m_player.time < uis.realtime) {
            m_player.time = uis.realtime;
        }

        frame = (m_player.time / 120) % 40;

        for (i = 0; i < m_player.refdef.num_entities; i++) {
            m_player.entities[i].oldframe = m_player.entities[i].frame;
            m_player.entities[i].frame = frame;
        }
    }
}

static void Expose(menuFrameWork_t *self);

static void Draw(menuFrameWork_t *self)
{
    float backlerp;
    int i;

    // A menu is not told when the one above it closes. The skin browser
    // opened from here sets "skin" and closes: show its choice, or
    // leaving this menu would write the old one back.
    if (strcmp(Cvar_VariableString("skin"), m_player.shownskin))
        Expose(self);

    m_player.refdef.time = uis.realtime * 0.001f;

    RunFrame();

    if (m_player.time == m_player.oldTime) {
        backlerp = 0;
    } else {
        backlerp = 1 - (float)(uis.realtime - m_player.oldTime) /
                   (float)(m_player.time - m_player.oldTime);
    }

    for (i = 0; i < m_player.refdef.num_entities; i++) {
        m_player.entities[i].backlerp = backlerp;
    }
    ModelSpin_Apply(&m_player.spin, m_player.entities, 2, model_angles);

    Menu_Draw(self);

    R_RenderFrame(&m_player.refdef);

    R_SetScale(uis.scale);
}

static void Size(menuFrameWork_t *self)
{
    int w = uis.width / uis.scale;
    int h = uis.height / uis.scale;
    int x = uis.width / 2;
    int y = uis.height / 2 - MENU_SPACING * 5 / 2;

    m_player.refdef.x = w / 2;
    m_player.refdef.y = h / 10;
    m_player.refdef.width = w / 2;
    m_player.refdef.height = h - h / 5;

    m_player.refdef.fov_x = 90;
    m_player.refdef.fov_y = V_CalcFov(m_player.refdef.fov_x,
                                      m_player.refdef.width, m_player.refdef.height);

    if (uis.width < 800 && uis.width >= 640) {
        x -= CONCHAR_WIDTH * 10;
    }

    if (m_player.menu.banner) {
        h = GENERIC_SPACING(m_player.menu.banner_rc.height);
        m_player.menu.banner_rc.x = x - m_player.menu.banner_rc.width / 2;
        m_player.menu.banner_rc.y = y - h / 2;
        y += h / 2;
    }

    if (uis.width < 640) {
        x -= CONCHAR_WIDTH * 10;
        m_player.hand.generic.name = "hand";
    } else {
        m_player.hand.generic.name = "handedness";
    }

    m_player.name.generic.x     = x;
    m_player.name.generic.y     = y;
    y += MENU_SPACING * 2;

    m_player.model.generic.x    = x;
    m_player.model.generic.y    = y;
    y += MENU_SPACING;

    m_player.skin.generic.x     = x;
    m_player.skin.generic.y     = y;
    y += MENU_SPACING;

    m_player.browse.generic.x   = x;
    m_player.browse.generic.y   = y;
    y += MENU_SPACING;

    m_player.hand.generic.x     = x;
    m_player.hand.generic.y     = y;
}

static menuSound_t Change(menuCommon_t *self)
{
    switch (self->id) {
    case ID_MODEL:
        m_player.skin.itemnames =
            uis.pmi[m_player.model.curvalue].skindisplaynames;
        m_player.skin.curvalue = 0;
        SpinControl_Init(&m_player.skin);
        // fall through
    case ID_SKIN:
        m_player.skinchanged = true;
        ReloadMedia();
        break;
    default:
        break;
    }
    return QMS_MOVE;
}

static void Pop(menuFrameWork_t *self)
{
    char scratch[MAX_QPATH];

    if (strcmp(m_player.name.field.text, m_player.shownname))
        Cvar_SetEx("name", m_player.name.field.text, FROM_CONSOLE);

    if (m_player.skinchanged) {
        Q_concat(scratch, sizeof(scratch),
                 uis.pmi[m_player.model.curvalue].directory, "/",
                 uis.pmi[m_player.model.curvalue].skindisplaynames[m_player.skin.curvalue]);

        Cvar_SetEx("skin", scratch, FROM_CONSOLE);
    }

    if (m_player.hand.curvalue != m_player.shownhand)
        Cvar_SetEx("hand", va("%d", m_player.hand.curvalue), FROM_CONSOLE);
}

// Sets the model and skin controls to the "skin" cvar.
static void SyncSkin(void)
{
    char currentdirectory[MAX_QPATH];
    char currentskin[MAX_QPATH];
    int i, j;
    int currentdirectoryindex = 0;
    int currentskinindex = 0;
    char *p;

    Cvar_VariableStringBuffer("skin", currentdirectory, sizeof(currentdirectory));
    Q_strlcpy(m_player.shownskin, currentdirectory, sizeof(m_player.shownskin));

    if ((p = strchr(currentdirectory, '/')) || (p = strchr(currentdirectory, '\\'))) {
        *p++ = 0;
        Q_strlcpy(currentskin, p, sizeof(currentskin));
    } else {
        strcpy(currentdirectory, "male");
        strcpy(currentskin, "grunt");
    }

    for (i = 0; i < uis.numPlayerModels; i++) {
        m_player.pmnames[i] = uis.pmi[i].directory;
        if (Q_stricmp(uis.pmi[i].directory, currentdirectory) == 0) {
            currentdirectoryindex = i;

            for (j = 0; j < uis.pmi[i].nskins; j++) {
                if (Q_stricmp(uis.pmi[i].skindisplaynames[j], currentskin) == 0) {
                    currentskinindex = j;
                    break;
                }
            }
        }
    }

    m_player.model.curvalue = currentdirectoryindex;
    m_player.model.itemnames = m_player.pmnames;

    m_player.skin.curvalue = currentskinindex;
    m_player.skin.itemnames = uis.pmi[currentdirectoryindex].skindisplaynames;
    m_player.skinchanged = false;
}

// back from the skin browser, which may have changed the skin
static void Expose(menuFrameWork_t *self)
{
    SyncSkin();
    SpinControl_Init(&m_player.skin);
    ReloadMedia();
}

static menuSound_t Browse(menuCommon_t *self)
{
    menuFrameWork_t *menu = UI_FindMenu("playerskins");

    if (!menu)
        return QMS_BEEP;
    // the browser starts at the skin chosen here
    Pop(&m_player.menu);
    UI_PushMenu(menu);
    return QMS_IN;
}

static bool Push(menuFrameWork_t *self)
{
    // find and register all player models
    if (!uis.numPlayerModels) {
        PlayerModel_Load();
        if (!uis.numPlayerModels) {
            Com_Printf("No player models found.\n");
            return false;
        }
    }

    SyncSkin();

    IF_Init(&m_player.name.field, m_player.name.width, m_player.name.width);
    IF_Replace(&m_player.name.field, Cvar_VariableString("name"));
    Q_strlcpy(m_player.shownname, m_player.name.field.text, sizeof(m_player.shownname));

    m_player.hand.curvalue = Cvar_VariableInteger("hand");
    if (m_player.hand.curvalue < 0 || m_player.hand.curvalue > 2)
        m_player.hand.curvalue = 0;
    m_player.shownhand = m_player.hand.curvalue;

    m_player.menu.banner = R_RegisterPic("m_banner_plauer_setup");
    if (m_player.menu.banner) {
        R_GetPicSize(&m_player.menu.banner_rc.width,
                     &m_player.menu.banner_rc.height, m_player.menu.banner);
        m_player.menu.title = NULL;
    } else {
        m_player.menu.title = "Player Setup";
    }

    ReloadMedia();

    // set up oldframe correctly
    m_player.time = uis.realtime - 120;
    m_player.oldTime = m_player.time;
    RunFrame();

    return true;
}

// dragging over the model turns it
static menuSound_t Keydown(menuFrameWork_t *self, int key)
{
    // "," and "." would go into the name field
    if (key == ',' || key == '.')
        return QMS_NOTHANDLED;
    return ModelSpin_Key(&m_player.spin, &m_player.refdef, key);
}

static void Free(menuFrameWork_t *self)
{
    Z_Free(m_player.menu.items);
    memset(&m_player, 0, sizeof(m_player));
}

void M_Menu_PlayerConfig(void)
{
    m_player.menu.name = "players";
    m_player.menu.push = Push;
    m_player.menu.pop = Pop;
    m_player.menu.size = Size;
    m_player.menu.expose = Expose;
    m_player.menu.keydown = Keydown;
    m_player.menu.draw = Draw;
    m_player.menu.free = Free;
    m_player.menu.image = uis.backgroundHandle;
    m_player.menu.color.u32 = uis.color.background.u32;
    m_player.menu.transparent = uis.transparent;

    m_player.entities[0].flags = RF_FULLBRIGHT;
    VectorCopy(model_angles, m_player.entities[0].angles);
    VectorCopy(model_origin, m_player.entities[0].origin);
    VectorCopy(model_origin, m_player.entities[0].oldorigin);

    m_player.entities[1].flags = RF_FULLBRIGHT;
    VectorCopy(model_angles, m_player.entities[1].angles);
    VectorCopy(model_origin, m_player.entities[1].origin);
    VectorCopy(model_origin, m_player.entities[1].oldorigin);

    m_player.refdef.num_entities = 0;
    m_player.refdef.entities = m_player.entities;
    m_player.refdef.rdflags = RDF_NOWORLDMODEL;

    m_player.name.generic.type = MTYPE_FIELD;
    m_player.name.generic.flags = QMF_HASFOCUS;
    m_player.name.generic.name = "name";
    m_player.name.width = MAX_CLIENT_NAME - 1;

    m_player.model.generic.type = MTYPE_SPINCONTROL;
    m_player.model.generic.id = ID_MODEL;
    m_player.model.generic.name = "model";
    m_player.model.generic.change = Change;

    m_player.skin.generic.type = MTYPE_SPINCONTROL;
    m_player.skin.generic.id = ID_SKIN;
    m_player.skin.generic.name = "skin";
    m_player.skin.generic.change = Change;

    m_player.browse.generic.type = MTYPE_ACTION;
    m_player.browse.generic.name = "browse skins...";
    m_player.browse.generic.status = "All skins of all models as pictures, a page at a time";
    m_player.browse.generic.activate = Browse;

    m_player.hand.generic.type = MTYPE_SPINCONTROL;
    m_player.hand.generic.name = "handedness";
    m_player.hand.itemnames = (char **)handedness;

    Menu_AddItem(&m_player.menu, &m_player.name);
    Menu_AddItem(&m_player.menu, &m_player.model);
    Menu_AddItem(&m_player.menu, &m_player.skin);
    Menu_AddItem(&m_player.menu, &m_player.browse);
    Menu_AddItem(&m_player.menu, &m_player.hand);

    List_Append(&ui_menus, &m_player.menu.entry);
}
