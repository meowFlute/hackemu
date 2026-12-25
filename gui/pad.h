/* pad.h -- game controllers as one Hack "character" (see hackpad.h). */
#ifndef PAD_H
#define PAD_H

#include <SDL.h>
#include <stdbool.h>
#include <stdint.h>

/* in the order of the bits */
typedef enum { B_B, B_Y, B_SELECT, B_START, B_UP, B_DOWN, B_LEFT, B_RIGHT, B_A, B_X, B_L, B_R, B_COUNT } PadButton;
extern const char *const pad_button_name[B_COUNT];

void        pad_init(const char *settings);     /* file with learned buttons; may be NULL */
void        pad_quit(void);
void        pad_event(const SDL_Event *e);
uint16_t    pad_buttons(void);                  /* all controllers together */
int         pad_count(void);
const char *pad_name(void);                     /* the one used last, or NULL */
/* Learning: the next button or axis that moves becomes this one. */
void        pad_learn(int button);              /* -1: stop */
int         pad_learning(void);

static inline uint16_t pad_character(uint16_t buttons)
{
    return buttons ? (uint16_t)(0x8000 | buttons) : 0;
}

#endif
