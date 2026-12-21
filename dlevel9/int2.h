// quengle: level 9's v2 games (int2.c), and what the front end does for them

#ifndef QUENGLE_INT2_H
#define QUENGLE_INT2_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// the variables, then the lists' memory, as they follow one another in the original (a variable past the 128th is
// in the lists)
#define V2_LISTS 0x100
#define V2_MEMORY (V2_LISTS + 0x1000)
#define V2_STACK 256

// all there is to a place in a game
typedef struct {
  uint8_t memory[V2_MEMORY];
  uint32_t pc; // from the a-code's start
  uint32_t stack[V2_STACK];
  uint16_t depth;
  uint16_t seed;
  uint8_t column; // whether anything is on the line: a newline at a line's start isn't printed
} v2_state_t;

extern v2_state_t v2_state;

// whether data is a v2 game (its checksum too). it's kept, not copied
bool v2_load(uint8_t *data, size_t length);
// runs it, from the start or from v2_state as it was at an input
void v2_run(bool from_state);

// the front end's: a line of input (v2_state is the place, to continue at the same input), in capitals or not
void v2_input(char *line, size_t size);
void v2_print(char c);
void v2_save(void);
// false: the state is as it was
bool v2_restore(void);
void v2_textmode(void);

#endif
