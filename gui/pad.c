#include "pad.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

const char *const pad_button_name[B_COUNT] = {
    "B", "Y", "SELECT", "START", "UP", "DOWN", "LEFT", "RIGHT", "A", "X", "L", "R"
};

/* what makes a SNES button: 'b'utton n, 'a'xis n in direction dir, or 'h'at n with mask dir */
typedef struct { char kind; int index, dir; } Input;
typedef struct { char guid[33]; Input input[B_COUNT]; } Mapping;

enum { MAX_PADS = 8, MAX_MAPPINGS = 32, THRESHOLD = 16384 };
typedef struct {
    SDL_Joystick       *joy;
    SDL_GameController *ctl;            /* if SDL knows the layout */
    Mapping             map;            /* else this one           */
    int                 rest[8];        /* position of the axes when plugged in */
} Pad;

static Pad     pads[MAX_PADS];
static int     npads, used, learning = -1;
static Mapping learned[MAX_MAPPINGS];
static int     nlearned;
static char    settings_path[1024];

/* The cheap SNES pads with a DragonRise or similar chip: the direction pad is
 * two axes, and the buttons are numbered X A B Y L R - - Select Start. */
static const Mapping generic = { "", {
    [B_X] = {'b', 0, 0}, [B_A] = {'b', 1, 0}, [B_B] = {'b', 2, 0}, [B_Y] = {'b', 3, 0},
    [B_L] = {'b', 4, 0}, [B_R] = {'b', 5, 0}, [B_SELECT] = {'b', 8, 0}, [B_START] = {'b', 9, 0},
    [B_LEFT] = {'a', 0, -1}, [B_RIGHT] = {'a', 0, 1}, [B_UP] = {'a', 1, -1}, [B_DOWN] = {'a', 1, 1},
} };

static void load_settings(void)
{
    nlearned = 0;
    FILE *f = *settings_path ? fopen(settings_path, "r") : NULL;
    Mapping m;
    while (f && nlearned < MAX_MAPPINGS && fscanf(f, "%32s", m.guid) == 1) {
        int i = 0;
        while (i < B_COUNT && fscanf(f, " %c:%d:%d", &m.input[i].kind, &m.input[i].index, &m.input[i].dir) == 3) i++;
        if (i < B_COUNT) break;
        learned[nlearned++] = m;
    }
    if (f) fclose(f);
}

static void save_settings(void)
{
    FILE *f = *settings_path ? fopen(settings_path, "w") : NULL;
    if (!f) return;
    for (int i = 0; i < nlearned; i++) {
        fputs(learned[i].guid, f);
        for (int b = 0; b < B_COUNT; b++) {
            const Input *in = &learned[i].input[b];
            fprintf(f, " %c:%d:%d", in->kind, in->index, in->dir);
        }
        fputc('\n', f);
    }
    fclose(f);
}

static Mapping *learned_for(const char *guid)
{
    for (int i = 0; i < nlearned; i++) if (!strcmp(learned[i].guid, guid)) return &learned[i];
    return NULL;
}

/* SDL names buttons by position on an Xbox pad: its A is where SNES has B. */
static const SDL_GameControllerButton position[B_COUNT] = {
    [B_B] = SDL_CONTROLLER_BUTTON_A, [B_A] = SDL_CONTROLLER_BUTTON_B,
    [B_Y] = SDL_CONTROLLER_BUTTON_X, [B_X] = SDL_CONTROLLER_BUTTON_Y,
    [B_SELECT] = SDL_CONTROLLER_BUTTON_BACK, [B_START] = SDL_CONTROLLER_BUTTON_START,
    [B_L] = SDL_CONTROLLER_BUTTON_LEFTSHOULDER, [B_R] = SDL_CONTROLLER_BUTTON_RIGHTSHOULDER,
    [B_UP] = SDL_CONTROLLER_BUTTON_DPAD_UP, [B_DOWN] = SDL_CONTROLLER_BUTTON_DPAD_DOWN,
    [B_LEFT] = SDL_CONTROLLER_BUTTON_DPAD_LEFT, [B_RIGHT] = SDL_CONTROLLER_BUTTON_DPAD_RIGHT,
};

static void plug(int device)
{
    if (npads == MAX_PADS) return;
    Pad p = { .map = generic };
    p.joy = SDL_JoystickOpen(device);
    if (!p.joy) return;
    char guid[33];
    SDL_JoystickGetGUIDString(SDL_JoystickGetGUID(p.joy), guid, sizeof guid);
    const Mapping *m = learned_for(guid);
    if (m) p.map = *m;
    else if (SDL_IsGameController(device)) p.ctl = SDL_GameControllerOpen(device);
    strcpy(p.map.guid, guid);
    SDL_JoystickUpdate();
    for (int i = 0; i < 8 && i < SDL_JoystickNumAxes(p.joy); i++) p.rest[i] = SDL_JoystickGetAxis(p.joy, i);
    used = npads;
    pads[npads++] = p;
}

static void unplug(SDL_JoystickID id)
{
    for (int i = 0; i < npads; i++)
        if (SDL_JoystickInstanceID(pads[i].joy) == id) {
            if (pads[i].ctl) SDL_GameControllerClose(pads[i].ctl);
            SDL_JoystickClose(pads[i].joy);
            pads[i] = pads[--npads];
            used = 0;
            return;
        }
}

void pad_init(const char *settings)
{
    if (settings) snprintf(settings_path, sizeof settings_path, "%s", settings);
    load_settings();
    SDL_JoystickEventState(SDL_ENABLE);
}

void pad_quit(void)
{
    while (npads) unplug(SDL_JoystickInstanceID(pads[0].joy));
}

static void learn(Pad *p, Input in)
{
    if (p->ctl) {
        /* start from what SDL says, so the other buttons keep working */
        for (int b = 0; b < B_COUNT; b++) {
            SDL_GameControllerButtonBind bind = SDL_GameControllerGetBindForButton(p->ctl, position[b]);
            Input *to = &p->map.input[b];
            if (bind.bindType == SDL_CONTROLLER_BINDTYPE_BUTTON) *to = (Input){'b', bind.value.button, 0};
            else if (bind.bindType == SDL_CONTROLLER_BINDTYPE_HAT)
                *to = (Input){'h', bind.value.hat.hat, bind.value.hat.hat_mask};
        }
        SDL_GameControllerClose(p->ctl);
        p->ctl = NULL;
    }
    p->map.input[learning] = in;
    learning = -1;
    Mapping *m = learned_for(p->map.guid);
    if (!m && nlearned < MAX_MAPPINGS) m = &learned[nlearned++];
    if (m) *m = p->map;
    save_settings();
}

void pad_event(const SDL_Event *e)
{
    SDL_JoystickID id;
    Input in = {0};
    switch (e->type) {
    case SDL_JOYDEVICEADDED: plug(e->jdevice.which); return;
    case SDL_JOYDEVICEREMOVED: unplug(e->jdevice.which); return;
    case SDL_JOYBUTTONDOWN:
        id = e->jbutton.which;
        in = (Input){'b', e->jbutton.button, 0};
        break;
    case SDL_JOYHATMOTION:
        id = e->jhat.which;
        if (e->jhat.value) in = (Input){'h', e->jhat.hat, e->jhat.value & -e->jhat.value};
        break;
    case SDL_JOYAXISMOTION:
        id = e->jaxis.which;
        break;
    default: return;
    }
    for (int i = 0; i < npads; i++) {
        if (SDL_JoystickInstanceID(pads[i].joy) != id) continue;
        if (e->type == SDL_JOYAXISMOTION && e->jaxis.axis < 8) {
            int moved = e->jaxis.value - pads[i].rest[e->jaxis.axis];
            if (abs(moved) > THRESHOLD) in = (Input){'a', e->jaxis.axis, moved < 0 ? -1 : 1};
        }
        if (!in.kind) return;
        used = i;
        if (learning >= 0) learn(&pads[i], in);
        return;
    }
}

static bool active(const Pad *p, const Input *in)
{
    switch (in->kind) {
    case 'b': return SDL_JoystickGetButton(p->joy, in->index);
    case 'h': return SDL_JoystickGetHat(p->joy, in->index) & in->dir;
    case 'a': return in->index < 8 && in->index >= 0 && in->index < SDL_JoystickNumAxes(p->joy) &&
                     (SDL_JoystickGetAxis(p->joy, in->index) - p->rest[in->index]) * in->dir > THRESHOLD;
    }
    return false;
}

uint16_t pad_buttons(void)
{
    uint16_t down = 0;
    if (learning >= 0) return 0;
    for (int i = 0; i < npads; i++) {
        const Pad *p = &pads[i];
        for (int b = 0; b < B_COUNT; b++)
            if (p->ctl ? SDL_GameControllerGetButton(p->ctl, position[b]) : active(p, &p->map.input[b]))
                down |= (uint16_t)(1 << b);
        if (p->ctl) {                           /* pads with a stick */
            int x = SDL_GameControllerGetAxis(p->ctl, SDL_CONTROLLER_AXIS_LEFTX);
            int y = SDL_GameControllerGetAxis(p->ctl, SDL_CONTROLLER_AXIS_LEFTY);
            if (x < -THRESHOLD) down |= 1 << B_LEFT;
            if (x > THRESHOLD)  down |= 1 << B_RIGHT;
            if (y < -THRESHOLD) down |= 1 << B_UP;
            if (y > THRESHOLD)  down |= 1 << B_DOWN;
        }
    }
    return down;
}

int  pad_count(void) { return npads; }
const char *pad_name(void) { return npads ? SDL_JoystickName(pads[used].joy) : NULL; }
void pad_learn(int button) { learning = button; }
int  pad_learning(void) { return learning; }
