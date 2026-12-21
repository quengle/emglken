// quengle: level 9's v2 games (erik the viking, emerald isle, red moon). level 9 published no interpreter for these:
// written for quengle from how the one inside the spectrum releases works. the instructions are v3's (int.c); what's
// different is the header, the text, the dictionary, and an input that gives the game three words, matched already.
//
// the data: 15 little-endian words, then a checksum byte (0x1e: the sum from 0x20 to the end)
//   0 messages, 1 fragments, 2 exits, 3-12 lists 0-9 (3 is the dictionary; 0x8000 and up: in the lists' memory),
//   13 a-code, 14 the end

#include <ctype.h>
#include <string.h>

#include "gint.h"
#include "int2.h"

#define DEEPEST 32

v2_state_t v2_state;
extern uint8_t textmode;

static uint8_t *data;
static size_t datalength;
static bool counted; // messages start with their length; else each ends with a 1
static uint32_t pc;
static uint8_t op;
static bool running;

static uint16_t word(uint32_t at)
{
  return at + 1 < datalength ? (uint16_t)(data[at] | data[at + 1] << 8) : 0;
}

static uint8_t byte(uint32_t at)
{
  return at < datalength ? data[at] : 0;
}

// ---- text

// a message's length, its own byte included: 0 bytes add 255. at is left on the last of them
static uint32_t countat(uint32_t *at)
{
  uint32_t n = 0;
  while (*at < datalength && !data[*at]) {
    n += 255;
    ++*at;
  }
  return n + byte(*at);
}

// whether the messages, walked by their lengths, end exactly where the fragments start
static bool countedtext(void)
{
  uint32_t at = word(0), end = word(2) - 1;
  while (at < end) {
    uint32_t n = countat(&at);
    at += n;
  }
  return at == end;
}

static void v2_char(char c)
{
  if (c == '%' || c == '\r') {
    if (!v2_state.column) return;
    v2_state.column = 0;
    v2_print('\r');
    return;
  }
  v2_state.column = 1;
  v2_print(c == '_' ? ' ' : c);
}

// the number'th text from at, its fragments (0x5e and up) filled in
static void text(uint32_t at, uint16_t number, int depth)
{
  uint32_t end = (uint32_t)datalength;
  if (depth > DEEPEST) return;
  if (counted) {
    for (;;) {
      uint32_t n = countat(&at);
      if (at >= datalength) return;
      if (!number--) {
        end = at + n;
        at++;
        break;
      }
      at += n;
    }
  } else {
    for (; number; number--) {
      while (at < datalength && data[at] != 1) at++;
      at++;
    }
  }
  for (; at < end && at < datalength && data[at] >= 3; at++) {
    if (data[at] < 0x5e) v2_char((char)(data[at] + 0x1d));
    else text(word(2) - (counted ? 1 : 0), data[at] - 0x5e, depth + 1);
  }
}

static void message(uint16_t number)
{
  if (!counted) text(word(0), number, 0);
  else if (number) text(word(0), number - 1, 0);
}

static void number(uint16_t n)
{
  char digits[6];
  int i = 0;
  do digits[i++] = (char)('0' + n % 10); while (n /= 10);
  while (i) v2_char(digits[--i]);
}

// ---- operands

static uint8_t nextbyte(void)
{
  return byte(pc++);
}

static uint8_t *variable(void)
{
  return v2_state.memory + (uint8_t)(nextbyte() - 1) * 2;
}

static uint16_t get(const uint8_t *var)
{
  return (uint16_t)(var[0] | var[1] << 8);
}

static void set(uint8_t *var, uint16_t value)
{
  var[0] = (uint8_t)value;
  var[1] = (uint8_t)(value >> 8);
}

static uint16_t constant(void)
{
  uint16_t value = nextbyte();
  if (!(op & 0x40)) value |= (uint16_t)(nextbyte() << 8);
  return value;
}

static uint32_t address(void)
{
  uint32_t at = pc;
  if (op & 0x20) return at + (uint32_t)(int32_t)(int8_t)nextbyte();
  uint16_t offset = nextbyte();
  offset |= (uint16_t)(nextbyte() << 8);
  return word(26) + offset;
}

// ---- lists

// an entry of a list, or NULL outside the memory. the ones in the game's data are there to be read
static uint8_t *listentry(uint8_t list, uint16_t index)
{
  uint32_t at = word(6 + 2 * (list & 0x1f));
  if (at >= 0x8000 && at < 0x9000) {
    at = at - 0x8000 + V2_LISTS + index;
    return at < V2_MEMORY ? v2_state.memory + at : NULL;
  }
  at += index;
  return at < datalength ? data + at : NULL;
}

static void listinstruction(void)
{
  uint8_t kind = op >> 5 & 3;
  // 0: list(constant) = var, 1: var = list(var), 2: var = list(constant), 3: list(var) = var
  uint16_t index = kind & 1 ? get(variable()) : nextbyte();
  uint8_t *var = variable(), *entry = listentry(op, index);
  if (kind == 1 || kind == 2) set(var, entry ? *entry : 0);
  else if (entry && entry >= v2_state.memory && entry < v2_state.memory + V2_MEMORY) *entry = (uint8_t)get(var);
}

// ---- exits: two bytes each (flags and direction, the room it leads to), a room's last with bit 7 set

static void findexit(void)
{
  static const uint8_t opposite[16] = { 0, 4, 6, 7, 1, 8, 2, 3, 5, 10, 9, 12, 11, 0xff, 0xff, 15 };
  uint8_t room = (uint8_t)get(variable()), direction = (uint8_t)get(variable());
  uint8_t *flags = variable(), *to = variable();
  uint8_t entry = 0, found = 0, back = 1;
  uint32_t at = word(4);
  for (uint8_t left = (uint8_t)(room - 1); left && at < datalength; at += 2)
    if (data[at] & 0x80) left--;
  for (;; at += 2) {
    entry = byte(at);
    if ((entry & 0x0f) == direction) {
      found = byte(at + 1);
      break;
    }
    if (entry & 0x80 || at >= datalength) {
      // none from here: one that leads here from the other side, if it goes both ways (bit 4)
      entry = 0;
      for (at = word(4); byte(at); at += 2) {
        if (data[at] & 0x10 && (data[at] & 0x0f) == opposite[direction & 0x0f] && byte(at + 1) == room) {
          entry = data[at];
          found = back;
          break;
        }
        if (data[at] & 0x80) back++;
      }
      break;
    }
  }
  set(flags, entry >> 4 & 7);
  set(to, found);
}

// ---- input

// the code of the word in the dictionary that starts with the input's, or -1. (words in capitals, the last letter with
// bit 7 set, then the code; a 0 ends them.) level 9's own search: after a word that differs in its last letter only,
// it misses the next one, and after one that the input goes on from, the next one's first letter
static int search(const char *input, size_t length)
{
  uint32_t at = word(6);
  size_t i = 0;
  while (i < length) {
    uint8_t c = byte(at);
    if (!c) return -1;
    if ((c & 0x7f) != toupper((unsigned char)input[i])) {
      do if (!byte(++at)) return -1; while (byte(at) < 0x7f);
      at += 2;
      i = 0;
      continue;
    }
    at++;
    i++;
    if (c & 0x80) {
      if (i == length) return byte(at);
      at += 2;
      i = 0;
    }
  }
  while (byte(at) && byte(at) < 0x7f) at++;
  return byte(at + 1);
}

// the original's answer, but a word that's in the dictionary in full is always understood: its search missed some of
// them (shut in snowball, yeah in colossal adventure) or took them for another
static int lookup(const char *input, size_t length)
{
  int found = search(input, length), whole = -1;
  uint32_t at = word(6);
  while (byte(at)) {
    size_t i = 0;
    bool same = true;
    for (; at < datalength; i++, at++) {
      // a 0 ends the dictionary, as the original search has it: what follows isn't words (emerald isle's "5")
      if (!byte(at)) return whole >= 0 ? whole : found;
      if (i < length && (byte(at) & 0x7f) != toupper((unsigned char)input[i])) same = false;
      if (byte(at) & 0x80) break;
    }
    if (same && i + 1 >= length) {
      int code = byte(at + 1);
      if (code == found) return found;
      if (i + 1 == length && whole < 0) whole = code;
    }
    at += 2;
  }
  return whole >= 0 ? whole : found;
}

static void input(void)
{
  char line[256] = "";
  uint8_t codes[3] = { 0 }, words = 0;
  int count = 0;
  v2_input(line, sizeof line);
  v2_state.column = 0;
  for (char *p = line; *p;) {
    size_t length;
    while (*p == ' ') p++;
    length = strcspn(p, " ");
    if (!length) break;
    words++;
    // words it doesn't know are left out
    int code = lookup(p, length);
    if (code >= 0 && count < 3) codes[count++] = (uint8_t)code;
    p += length;
  }
  for (int i = 0; i < 3; i++) set(variable(), codes[i]);
  set(variable(), words);
}

// ---- the instructions

static void function(void)
{
  switch (nextbyte()) {
  case 1: // the end: the original restarts the machine
    running = false;
    break;
  case 2:
    v2_state.seed = (uint16_t)((((v2_state.seed << 8 | 10) - v2_state.seed) << 2) + v2_state.seed + 1);
    set(variable(), v2_state.seed & 0xff);
    break;
  case 3:
    v2_save();
    break;
  case 4:
    v2_restore();
    break;
  case 5: // all variables but the last
    memset(v2_state.memory, 0, 254);
    break;
  case 6:
    v2_state.depth = 0;
    break;
  default:
    running = false;
  }
}

static void compare(uint16_t a, uint16_t b)
{
  static const uint8_t wanted[4] = { 2, 5, 1, 4 }; // equal, not equal, less, greater: bits for a < b, =, >
  uint8_t is = a < b ? 1 : a == b ? 2 : 4;
  uint32_t to = address();
  if (wanted[op & 3] & is) pc = to;
}

static void instruction(void)
{
  uint8_t *var, *to;
  uint32_t at;
  uint16_t value;
  op = nextbyte();
  if (op & 0x80) {
    listinstruction();
    return;
  }
  switch (op & 0x1f) {
  case 0:
    pc = address();
    break;
  case 1:
    at = address();
    if (v2_state.depth < V2_STACK) v2_state.stack[v2_state.depth++] = pc;
    pc = at;
    break;
  case 2:
    if (v2_state.depth) pc = v2_state.stack[--v2_state.depth];
    else running = false;
    break;
  case 3:
    number(get(variable()));
    break;
  case 4:
    message(get(variable()));
    break;
  case 5:
    message(constant());
    break;
  case 6:
    function();
    break;
  case 7:
    input();
    break;
  case 8:
    value = constant();
    set(variable(), value);
    break;
  case 9:
    var = variable();
    set(variable(), get(var));
    break;
  case 10:
    var = variable();
    to = variable();
    set(to, (uint16_t)(get(to) + get(var)));
    break;
  case 11:
    var = variable();
    to = variable();
    set(to, (uint16_t)(get(to) - get(var)));
    break;
  case 14:
    at = word(26) + word(pc);
    pc += 2;
    at += 2u * get(variable());
    pc = word(26) + word(at);
    break;
  case 15:
    findexit();
    break;
  case 16: case 17: case 18: case 19:
    var = variable();
    value = get(variable());
    compare(get(var), value);
    break;
  case 20:
    textmode = nextbyte();
    if (textmode) {
      pc++;
      gint_clearg();
    } else {
      v2_textmode();
    }
    break;
  case 21:
    if (nextbyte() && textmode) gint_clearg();
    break;
  case 22:
    value = get(variable());
    if (textmode) gint_picture(value);
    break;
  case 24: case 25: case 26: case 27:
    var = variable();
    value = constant();
    compare(get(var), value);
    break;
  default: // not in v2
    running = false;
  }
}

bool v2_load(uint8_t *start, size_t length)
{
  uint8_t sum = 0;
  data = start;
  datalength = length;
  if (length < 0x20 || word(4) != 0x20 || word(28) >= length || word(28) < 0x1000
      || word(0) >= word(2) || word(2) >= word(26) || word(26) >= word(28)) return false;
  for (uint32_t at = 0x20; at <= word(28); at++) sum += data[at];
  if (sum != data[0x1e]) return false;
  counted = countedtext();
  gint_v2 = true;
  gint_setpictures(data + word(28) + 1, data + length);
  return true;
}

void v2_run(bool from_state)
{
  running = true;
  if (from_state) {
    pc = word(26) + v2_state.pc;
  } else {
    textmode = 1;
    pc = word(26);
    v2_state.depth = 0;
    gint_clearg();
  }
  while (running) {
    // where an input is: the instruction itself, to ask again
    v2_state.pc = pc - word(26);
    instruction();
  }
}
