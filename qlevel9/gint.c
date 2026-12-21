// quengle: level 9's picture interpreter, GINT.S (68000, "Copyright (C) 1986 Level 9 Computing", M.J.Austin, from
// the level 9 archive, apache 2.0) in c: the line drawings of the v3 / v4 releases. a picture is a numbered
// subroutine of byte codes in the picture data (somewhere after the game data in an 8-bit release); its draws,
// fills and colour changes go to the driver (quengle_gint_line … in the front end), in GINT's own coordinates.
// subroutine 0 runs before each picture. kept close to the original, its quirks included (the 6502-style
// multiplication), so the pictures come out as they did

#include "gint.h"

#define maxstack 512

static const uint8_t *pictureaddress, *pictureend;
static const uint8_t *gintpc;
static int32_t currentx, currenty;
static uint8_t gintcolour, option, reflectflag, scale;
// the gosub stack: return addresses, and the scales on their own, as in the v2 spectrum releases, where they can come
// apart: duplicate puts one more scale on (GINT.S has it as not implemented), and size 0 takes them all off, so that
// the returns after it leave the scale as it is
bool gint_v2 = false;
static const uint8_t *gintstack[maxstack / 6];
static uint8_t scalestack[maxstack / 6 + 256];
static int gintsp, scalesp;

// where the picture data starting at start ends, or NULL if it isn't picture data: subroutines, each number once,
// one after another by their lengths, up to a byte with bit 7 set
static const uint8_t *chainend(const uint8_t *start, const uint8_t *end, int least)
{
  bool seen[0x800] = { false };
  int count = 0;
  const uint8_t *p = start;
  if (end - p < 3) return NULL;
  while (end - p >= 3 && !(*p & 0x80)) {
    uint16_t number = (uint16_t)(p[0] << 4 | p[1] >> 4), length = (uint16_t)((p[1] & 0x0f) << 8 | p[2]);
    if (length < 3 || length >= end - p || seen[number]) return NULL;
    seen[number] = true;
    count++;
    p += length;
  }
  return count >= least && *p & 0x80 ? p + 1 : NULL;
}

static bool find(const uint8_t *start, const uint8_t *end)
{
  pictureaddress = pictureend = NULL;
  // most often right at start; elsewhere in memory in some snapshots (price of magik, return to eden)
  for (; end - start >= 3; start++) {
    // number 0 comes first; chance bytes make short chains, the games have a hundred and more
    pictureend = start[0] || start[1] >> 4 ? NULL : chainend(start, end, 41);
    if (pictureend) {
      pictureaddress = start;
      return true;
    }
  }
  return false;
}

bool gint_setpictures(const uint8_t *start, const uint8_t *end)
{
  if (find(start, end)) return true;
  // a file has them from its first byte, in any order
  if (!quengle_gint_file(&start, &end) || !(pictureend = chainend(start, end, 1))) return false;
  pictureaddress = start;
  return true;
}

static uint8_t nextbyte(void)
{
  return gintpc < pictureend ? *gintpc++ : (gintpc++, 0xff);
}

static void sizereset(void)
{
  scale = 128;
  if (gint_v2) scalesp = 0;
}

static void gintinit(void)
{
  // called at the start of every picture
  gintcolour = 3;
  option = 0x80;
  reflectflag = 0;
  currentx = 5120;
  currenty = 5120;
  sizereset();
  gintsp = scalesp = 0;
}

void gint_clearg(void)
{
  quengle_gint_clg();
  gintinit();
}

// given the picture number: 0 when found, with gintpc at the start of its code. (the search moves gintpc either way)
static int findsub(uint16_t number)
{
  uint8_t d1 = (uint8_t)(number << 4), d2 = (uint8_t)((uint16_t)(number << 4) >> 8);
  gintpc = pictureaddress;
  if (!gintpc) return 1;
  for (;;) {
    if (gintpc + 3 > pictureend) return 1;
    uint8_t d3 = *gintpc++;
    if (d3 & 0x80) return 1;
    if (d3 == d2) {
      d3 = *gintpc++;
      if ((d3 & 0xf0) == d1) {
        gintpc++; // the start of the picture's code
        return 0;
      }
      gintpc--;
    }
    uint16_t length = (uint16_t)((*gintpc++ & 0x0f) << 8);
    uint8_t low = *gintpc;
    if (!length && !low) return 1;
    length |= low;
    gintpc -= 2;
    gintpc += length;
  }
}

// d0.w := d1.w x d2.b, as the 6502 did it (shifts, stopping early when a step comes out zero)
static uint16_t mult2(uint16_t d1, uint8_t d2)
{
  uint16_t d0 = 0;
  for (uint8_t d3 = 8; d3; d3--) {
    bool carry = d2 & 1;
    d2 = (uint8_t)((int8_t)d2 >> 1);
    bool zero;
    if (carry) {
      d0 += d1;
      zero = d0 == 0;
    } else {
      zero = d2 == 0;
    }
    if (zero) break;
    d1 <<= 1;
  }
  return d0;
}

// unsigned d1.b x d2.b
static uint16_t mult(uint8_t d1, uint8_t d2)
{
  return mult2(d1, d2);
}

// signed d1.b x d2.b
static uint16_t smult(int8_t d1, uint8_t d2)
{
  return mult2((uint16_t)(int16_t)d1, d2);
}

// an instruction's offset at the current scale, in internal coordinates
static int16_t offset(int8_t d1)
{
  return (int16_t)(smult(d1, scale) & 0xfff8);
}

static int8_t reflectx(int8_t x)
{
  return reflectflag & 2 ? (int8_t)-x : x;
}

static int8_t reflecty(int8_t y)
{
  return reflectflag & 1 ? (int8_t)-y : y;
}

// the short form: x in bits 5-3, y in bits 2-0 (times 4)
static void getxy1(uint8_t d7, int8_t *x, int8_t *y)
{
  *x = reflectx((int8_t)(uint8_t)(d7 << 2) >> 5);
  *y = reflecty((int8_t)(uint8_t)(d7 << 5) >> 3);
}

// the long form: x 6 bits (opcode bits 2-0, then the next byte's 7-5), y 5 bits (times 4)
static void getxy2(uint8_t d7, int8_t *x, int8_t *y)
{
  uint8_t d4 = nextbyte();
  uint16_t d5 = (uint16_t)((uint16_t)d7 << 8 | d4);
  d5 = (uint16_t)((int16_t)d5 >> 3);
  *x = reflectx((int8_t)(uint8_t)d5 >> 2);
  *y = reflecty((int8_t)(uint8_t)(d4 << 3) >> 1);
}

static void newxy(int8_t x, int8_t y)
{
  currentx = (int16_t)(currentx + offset(x));
  currenty = (int16_t)(currenty + offset(y));
}

static void gintline(int8_t x, int8_t y)
{
  int16_t x1 = (int16_t)currentx, y1 = (int16_t)currenty;
  newxy(x, y);
  quengle_gint_line(gintcolour, option, x1, y1, (int16_t)currentx, (int16_t)currenty);
}

static void gosubd0(uint16_t number)
{
  const uint8_t *ret = gintpc;
  if (findsub(number)) {
    gintpc = ret; // not found. (the original carried on where the search stopped, in whatever came after the pictures)
    return;
  }
  if (gintsp >= (int)(sizeof gintstack / sizeof *gintstack)) return;
  gintstack[gintsp++] = ret;
  if (scalesp < (int)sizeof scalestack) scalestack[scalesp++] = scale;
}

// runs the subroutine to its final return (one with an empty stack)
static void absrunsub(uint16_t number)
{
  if (findsub(number)) return;
  for (int guard = 0; guard < 1000000; guard++) {
    uint8_t d7 = nextbyte();
    int8_t x, y;
    if ((d7 & 0xc0) != 0xc0) {
      switch (d7 >> 6) {
      case 0: getxy1(d7, &x, &y); gintline(x, y); break; // sdraw
      case 1: getxy1(d7, &x, &y); newxy(x, y); break; // smove
      default: gosubd0(d7 & 0x3f); break; // sgosub
      }
    } else if ((d7 & 0x38) != 0x38) {
      switch ((d7 & 0x38) >> 3) {
      case 0: getxy2(d7, &x, &y); gintline(x, y); break; // draw
      case 1: getxy2(d7, &x, &y); newxy(x, y); break; // move
      case 2: gintcolour = d7 & 3; break; // colour
      case 3: { // size
        uint8_t change = d7 & 7;
        if (!change) {
          sizereset();
        } else {
          static const uint8_t sizetable[7] = { 2, 4, 6, 7, 9, 12, 16 };
          int16_t d0 = (int16_t)mult(scale, sizetable[change - 1]) >> 3;
          scale = (uint16_t)d0 >= 0x100 ? 255 : (uint8_t)d0;
        }
        break;
      }
      case 4: // fill
        quengle_gint_fill((d7 & 7) ? (d7 & 3) : gintcolour, option, (int16_t)currentx, (int16_t)currenty);
        break;
      case 5: gosubd0((uint16_t)((d7 & 7) << 8 | nextbyte())); break; // gosub
      default: // reflect
        if (d7 & 4) d7 = (d7 & 3) ^ reflectflag;
        reflectflag = d7;
        break;
      }
    } else {
      switch (d7 & 7) {
      case 0: // duplicate
        if (scalesp && scalesp < (int)sizeof scalestack) {
          scalestack[scalesp] = scalestack[scalesp - 1];
          scalesp++;
        }
        break;
      case 1: { // change colour
        uint8_t b = nextbyte();
        quengle_gint_chgcol(b >> 3, b & 7);
        break;
      }
      case 3: { // absolute move
        uint8_t bx = nextbyte(), by = nextbyte();
        currentx = mult(bx, 0x40);
        currenty = mult(by, 0x40);
        break;
      }
      case 4: { // option
        uint8_t b = nextbyte();
        option = b ? (uint8_t)((b & 3) | 0x80) : 0;
        break;
      }
      case 5: // restore scale
        if (scalesp) scale = scalestack[scalesp - 1];
        break;
      case 7: // return
        if (!gintsp) return;
        if (scalesp) scale = scalestack[--scalesp];
        gintpc = gintstack[--gintsp];
        break;
      default: // not implemented
        break;
      }
    }
  }
}

void gint_picture(uint16_t number)
{
  gintinit();
  if (findsub(number)) return; // no such picture
  absrunsub(0);
  absrunsub(number);
  quengle_gint_finish();
}
