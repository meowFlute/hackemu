/* The whole program without a display: events go in, the machine and the picture
 * are checked.  Used by test_gui.py. */
#define main hackgui_main
#include "../main.c"
#undef main

static int failures;
#define CHECK(x) do { if (!(x)) { printf("%s:%d: %s\n", __FILE__, __LINE__, #x); failures++; } } while (0)

static void pump(void)
{
    SDL_Event e;
    while (SDL_PollEvent(&e)) handle(&e);
    update_input();
}

static void press(SDL_Keycode k, SDL_Scancode s, uint16_t mod, bool down)
{
    SDL_KeyboardEvent e = { .type = down ? SDL_KEYDOWN : SDL_KEYUP };
    e.keysym.sym = k; e.keysym.scancode = s; e.keysym.mod = mod;
    key(&e);
    update_input();
}

static void click(HitKind kind, int arg)
{
    draw();
    for (int i = 0; i < nhits; i++)
        if (hits[i].kind == kind && hits[i].arg == arg) {
            SDL_Event e = { .type = SDL_MOUSEBUTTONDOWN };
            e.button.x = hits[i].x + 3; e.button.y = hits[i].y + 3;
            handle(&e);
            return;
        }
    CHECK(!"part to click on");
}

int main(int argc, char **argv)
{
    if (argc < 4) return 2;
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMECONTROLLER)) { printf("%s\n", SDL_GetError()); return 2; }
    remove(argv[2]);
    pad_init(argv[2]);
    ui.cpu = hack_new(NULL);

    /* drop a program */
    SDL_Event drop = { .type = SDL_DROPFILE };
    drop.drop.file = SDL_strdup(argv[1]);
    handle(&drop);
    CHECK(running && ui.cpu->rom_len > 0 && ui.map);
    frame(.05);
    CHECK(ui.cpu->cycles > 0);
    drop.drop.file = SDL_strdup("/nonexistent.hex");
    handle(&drop);
    CHECK(*message && !running);

    /* buttons and shortcuts */
    command(CMD_RESET);
    click(HIT_COMMAND, CMD_STEP);
    CHECK(ui.cpu->cycles == 1 && ui.chips.value[SIG_PC] == ui.cpu->pc);
    press(SDLK_n, SDL_SCANCODE_N, KMOD_LCTRL, true);
    CHECK(ui.cpu->cycles == 2);
    press(SDLK_SPACE, SDL_SCANCODE_SPACE, 0, true);
    CHECK(ui.cpu->cycles == 3 && ui.cpu->ram[HACK_KBD] == 0);
    press(SDLK_2, SDL_SCANCODE_2, KMOD_LCTRL, true);
    CHECK(ui.view == VIEW_ALU);
    click(HIT_VIEW, VIEW_ADDER);
    click(HIT_ADDER_BIT, 9);
    CHECK(ui.view == VIEW_ADDER && ui.adder_bit == 9);
    for (int v = 0; v < VIEW_COUNT; v++) { ui.view = (View)v; draw(); }

    /* slow clocks run the right number of instructions */
    command(CMD_RESET);
    running = true;
    speed = 2;                          /* 10 Hz */
    for (int i = 0; i < 120; i++) frame(1. / 60);
    CHECK(ui.cpu->cycles >= 19 && ui.cpu->cycles <= 21);

    /* keys */
    press(SDLK_LEFT, SDL_SCANCODE_LEFT, 0, true);
    CHECK(ui.cpu->ram[HACK_KBD] == 130);
    press(SDLK_LEFT, SDL_SCANCODE_LEFT, 0, false);
    CHECK(ui.cpu->ram[HACK_KBD] == 0);
    press(SDLK_F12, SDL_SCANCODE_F12, 0, true);
    CHECK(ui.cpu->ram[HACK_KBD] == 152);
    press(SDLK_F12, SDL_SCANCODE_F12, 0, false);
    command(CMD_KEYS_ARE_PAD);
    press(SDLK_UP, SDL_SCANCODE_UP, 0, true);
    press(SDLK_x, SDL_SCANCODE_X, 0, true);
    CHECK(ui.cpu->ram[HACK_KBD] == (0x8000 | 1 << B_UP | 1 << B_A));
    press(SDLK_UP, SDL_SCANCODE_UP, 0, false);
    CHECK(ui.cpu->ram[HACK_KBD] == (0x8000 | 1 << B_A));
    press(SDLK_x, SDL_SCANCODE_X, 0, false);
    command(CMD_KEYS_ARE_PAD);

    /* an unknown pad: two axes and ten buttons, as cheap SNES pads have */
    pump();
    int real = pad_count();             /* pads that are plugged in */
    int device = SDL_JoystickAttachVirtual(SDL_JOYSTICK_TYPE_UNKNOWN, 2, 10, 0);
    CHECK(device >= 0);
    pump();
    CHECK(pad_count() == real + 1);
    SDL_Joystick *joy = SDL_JoystickFromInstanceID(SDL_JoystickGetDeviceInstanceID(device));
    static const int number[B_COUNT] = { 2, 3, 8, 9, -1, -1, -1, -1, 1, 0, 4, 5 };
    for (int combination = 0; combination < 4096; combination++) {
        for (int b = 0; b < B_COUNT; b++)
            if (number[b] >= 0) SDL_JoystickSetVirtualButton(joy, number[b], combination >> b & 1);
        int ud = combination >> B_UP & 3, lr = combination >> B_LEFT & 3;
        if (ud == 3 || lr == 3) continue;       /* a direction pad cannot */
        SDL_JoystickSetVirtualAxis(joy, 1, (Sint16)(ud == 1 ? -32768 : ud == 2 ? 32767 : 0));
        SDL_JoystickSetVirtualAxis(joy, 0, (Sint16)(lr == 1 ? -32768 : lr == 2 ? 32767 : 0));
        SDL_JoystickUpdate();
        pump();
        uint16_t want = combination ? (uint16_t)(0x8000 | combination) : 0;
        if (ui.cpu->ram[HACK_KBD] != want) { printf("buttons %03x give %04x\n", combination, ui.cpu->ram[HACK_KBD]); failures++; break; }
    }
    for (int i = 0; i < 10; i++) SDL_JoystickSetVirtualButton(joy, i, 0);
    SDL_JoystickSetVirtualAxis(joy, 0, 0); SDL_JoystickSetVirtualAxis(joy, 1, 0);
    SDL_JoystickUpdate(); pump();

    /* learn: button 7 becomes SELECT, and stays so after plugging in again */
    ui.view = VIEW_PAD;
    click(HIT_PAD_BUTTON, B_SELECT);
    CHECK(pad_learning() == B_SELECT);
    for (int round = 0; round < 2; round++) {
        SDL_JoystickSetVirtualButton(joy, 7, 1);
        SDL_JoystickUpdate(); pump();
        CHECK(pad_learning() == -1 && ui.cpu->ram[HACK_KBD] == (0x8000 | 1 << B_SELECT));
        SDL_JoystickSetVirtualButton(joy, 7, 0);
        SDL_JoystickUpdate(); pump();
        CHECK(ui.cpu->ram[HACK_KBD] == 0);
        if (round) break;
        SDL_JoystickDetachVirtual(device);
        pump();
        CHECK(pad_count() == real);
        pad_init(argv[2]);              /* read the file again */
        device = SDL_JoystickAttachVirtual(SDL_JOYSTICK_TYPE_UNKNOWN, 2, 10, 0);
        pump();
        joy = SDL_JoystickFromInstanceID(SDL_JoystickGetDeviceInstanceID(device));
    }
    SDL_JoystickDetachVirtual(device);
    pump();

    /* a pad that SDL knows: buttons go by position */
    device = SDL_JoystickAttachVirtual(SDL_JOYSTICK_TYPE_GAMECONTROLLER, SDL_CONTROLLER_AXIS_MAX, SDL_CONTROLLER_BUTTON_MAX, 0);
    pump();
    joy = SDL_JoystickFromInstanceID(SDL_JoystickGetDeviceInstanceID(device));
    SDL_JoystickSetVirtualButton(joy, SDL_CONTROLLER_BUTTON_A, 1);
    SDL_JoystickSetVirtualButton(joy, SDL_CONTROLLER_BUTTON_DPAD_LEFT, 1);
    SDL_JoystickUpdate(); pump();
    CHECK(ui.cpu->ram[HACK_KBD] == (0x8000 | 1 << B_B | 1 << B_LEFT));

    /* speed without limit */
    load(argv[3]);
    speed = NSPEEDS - 1;
    uint64_t start = SDL_GetPerformanceCounter(), n = 0;
    for (int i = 0; i < 30; i++) { if (!running) command(CMD_RUN); uint64_t c = ui.cpu->cycles; frame(1. / 60); draw(); if (ui.cpu->cycles > c) n += ui.cpu->cycles - c; }
    double t = (double)(SDL_GetPerformanceCounter() - start) / (double)SDL_GetPerformanceFrequency();
    printf("%.0f million instructions per second, %.1f ms per picture\n", (double)n / t / 1e6, t / 30 * 1000);
    remove(argv[2]);
    return failures != 0;
}
