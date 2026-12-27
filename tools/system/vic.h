// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Model of the VIC-II (8565, 8562) for the system simulation (#306), as far
// as the bus sees it: which address it puts out in each half cycle, when it
// takes the bus from the 6510 (BA, AEC), its registers, and the picture it
// makes of the bytes that come back. It has no other way to memory.
//
// The order of the accesses follows Christian Bauer's description of the
// 6567/6569 (1996). Not modelled: bitmap, multicolour and extended colour
// mode for characters (an error if a program selects them), expanded sprites,
// and changes of a register in the middle of a line.

#ifndef SYSTEM_VIC_H
#define SYSTEM_VIC_H

#include <stdint.h>

#include <string>
#include <vector>

struct Vic {
    enum { W = 384, H = 272, X0 = -8, Y0 = 15 };  // the picture: sprite coordinates of its corner

    unsigned lines = 312, cpl = 63;
    uint8_t reg[64];
    unsigned line, cycle;  // cycle: 1 to cpl
    uint64_t frames;
    uint8_t irq_flags;

    struct Fetch {
        uint16_t addr;  // 14 bits
        enum Kind : uint8_t { IDLE, REFRESH, CHAR, SCREEN, POINTER, SPRITE } kind;
        uint8_t n;
    };

    void reset(unsigned lines, unsigned cycles_per_line);
    // One cycle: next(), then phi1() and got(), and in a cycle that
    // takes phase 2 as well (takes_phi2()), phi2() and got() again.
    void next();
    Fetch phi1();
    bool takes_phi2() const;
    Fetch phi2();
    void got(const Fetch &f, uint8_t d, uint8_t colour);
    bool ba() const;  // the level

    uint8_t peek(unsigned r) const;
    void read_effects(unsigned r);
    void write(unsigned r, uint8_t v);
    bool irq() const { return (irq_flags & reg[0x1A] & 0x0F) != 0; }

    // The last whole frame: the picture, the character codes and colours of
    // the 25 rows as fetched.
    std::vector<uint8_t> picture = std::vector<uint8_t>(W * H);
    uint8_t codes[1000], colours[1000];
    std::string row(unsigned r) const;
    bool has(const char *text) const;
    // The text of row r read from the pixels, by comparing each cell with the
    // character ROM `font`; '?' where nothing fits.
    std::string row_from_pixels(unsigned r, const uint8_t *font) const;
    void save_ppm(const char *path) const;

  private:
    std::vector<uint8_t> drawing = std::vector<uint8_t>(W * H);
    uint8_t new_codes[1000], new_colours[1000];
    unsigned vc, vcbase, rc, vmli;
    bool display, text, bad, den_seen;  // text: display in this line's g-accesses
    uint8_t vm[40], cm[40], gfx[40];
    uint8_t refresh;
    uint8_t coll_sprite, coll_back;
    struct {
        bool dma, on;
        uint8_t mc, mcbase, ptr, data[3];
        bool show;         // on the line being drawn, with these bytes
        uint8_t shown[3];
    } spr[8];

    int slot(int c, int &half) const;  // sprite whose accesses are in cycle c
    bool phi2_in(int c) const;
    void draw_line();
};

#endif
