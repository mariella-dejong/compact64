// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// See vic.h.

#include "vic.h"

#include <stdio.h>
#include <string.h>

#include "rp2350/rp2350.h"

void Vic::reset(unsigned l, unsigned c) {
    lines = l;
    cpl = c;
    memset(reg, 0, sizeof(reg));
    memset(spr, 0, sizeof(spr));
    memset(codes, 0, sizeof(codes));
    memset(colours, 0, sizeof(colours));
    memset(vm, 0, sizeof(vm));
    memset(cm, 0, sizeof(cm));
    memset(gfx, 0, sizeof(gfx));
    line = 0;
    cycle = 0;
    frames = 0;
    irq_flags = coll_sprite = coll_back = 0;
    vc = vcbase = rc = vmli = 0;
    display = text = bad = den_seen = false;
    refresh = 0xFF;
}

// The sprite whose pointer (half 0) or later data (half 1) cycle c holds, or
// -1. Sprites 0 to 2 at the end of a line, 3 to 7 at the start of the next.
int Vic::slot(int c, int &half) const {
    const int from = (int)cpl - 5;  // cycle 58 of 63
    int k = c - from;
    if (k < 0) {
        k = c + 5;  // cycle 1 is slot 6
    }
    if (k < 0 || k > 15) {
        return -1;
    }
    half = k & 1;
    return k >> 1;
}

bool Vic::phi2_in(int c) const {
    if (c > (int)cpl) {
        c -= (int)cpl;
    } else if (bad && c >= 15 && c <= 54) {
        return true;
    }
    int half;
    const int s = slot(c, half);
    return s >= 0 && spr[s].dma;
}

bool Vic::takes_phi2() const { return phi2_in((int)cycle); }

// Low from three cycles before the VIC-II takes phase 2, until it is done.
bool Vic::ba() const {
    for (int i = 0; i <= 3; i++) {
        if (phi2_in((int)cycle + i)) {
            return false;
        }
    }
    return true;
}

void Vic::next() {
    if (++cycle > cpl) {
        draw_line();
        cycle = 1;
        if (++line >= lines) {
            line = 0;
            vcbase = 0;
            refresh = 0xFF;
            den_seen = false;
            frames++;
            picture = drawing;
            memcpy(codes, new_codes, sizeof(codes));
            memcpy(colours, new_colours, sizeof(colours));
        }
        if (line == (((reg[0x11] & 0x80u) << 1) | reg[0x12])) {
            irq_flags |= 1;
        }
    }
    if (line == 0x30 && (reg[0x11] & 0x10)) {
        den_seen = true;
    }
    bad = den_seen && line >= 0x30 && line <= 0xF7 && (line & 7u) == (reg[0x11] & 7u);
    if (bad) {
        display = true;
    }
    if (cycle == 14) {
        vc = vcbase;
        vmli = 0;
        if (bad) {
            rc = 0;
        }
    } else if (cycle == 11) {
        for (unsigned i = 3; i < 8; i++) {
            spr[i].show = spr[i].on;
            memcpy(spr[i].shown, spr[i].data, 3);
        }
    } else if (cycle == 16) {
        text = display;
        for (auto &s : spr) {
            if (s.dma) {
                s.mcbase = (uint8_t)(s.mcbase + 3);
                if (s.mcbase >= 63) {
                    s.dma = s.on = false;
                }
            }
        }
    } else if (cycle == cpl - 8) {  // 55
        for (unsigned i = 0; i < 8; i++) {
            if ((reg[0x15] & (1u << i)) && reg[1 + 2 * i] == (line & 0xFFu) && !spr[i].dma) {
                spr[i].dma = true;
                spr[i].mcbase = 0;
            }
        }
    } else if (cycle == cpl - 5) {  // 58
        for (unsigned i = 0; i < 8; i++) {
            spr[i].mc = spr[i].mcbase;
            if (spr[i].dma && reg[1 + 2 * i] == (line & 0xFFu)) {
                spr[i].on = true;
            }
        }
        if (rc == 7) {
            vcbase = vc;
            display = bad;
        }
        if (display) {
            rc = (rc + 1) & 7u;
        }
    }
}

Vic::Fetch Vic::phi1() {
    int half;
    const int s = slot((int)cycle, half);
    if (s >= 0) {
        if (!half) {
            return {(uint16_t)(((reg[0x18] & 0xF0u) << 6) | 0x3F8u | (unsigned)s), Fetch::POINTER, (uint8_t)s};
        }
        if (spr[s].dma) {
            return {(uint16_t)((spr[s].ptr << 6) | spr[s].mc), Fetch::SPRITE, (uint8_t)s};
        }
        return {0x3FFF, Fetch::IDLE, 0};
    }
    if (cycle >= 11 && cycle <= 15) {
        return {(uint16_t)(0x3F00u | refresh--), Fetch::REFRESH, 0};
    }
    if (cycle >= 16 && cycle <= 55) {
        const uint8_t n = (uint8_t)(cycle - 16);
        if (!display) {
            return {0x3FFF, Fetch::CHAR, n};
        }
        if ((reg[0x11] & 0x60) || (reg[0x16] & 0x10)) {
            rp::die("the program selects a VIC-II mode that is not modelled ($D011 %02x, $D016 %02x)", reg[0x11],
                    reg[0x16]);
        }
        const uint16_t a = (uint16_t)(((reg[0x18] & 0x0Eu) << 10) | (vm[vmli] << 3) | rc);
        vc = (vc + 1) & 0x3FFu;
        vmli = (vmli + 1) & 63u;
        return {a, Fetch::CHAR, n};
    }
    return {0x3FFF, Fetch::IDLE, 0};
}

Vic::Fetch Vic::phi2() {
    int half;
    const int s = slot((int)cycle, half);
    if (s >= 0) {
        return {(uint16_t)((spr[s].ptr << 6) | spr[s].mc), Fetch::SPRITE, (uint8_t)s};
    }
    const unsigned n = cycle - 15;
    return {(uint16_t)(((reg[0x18] & 0xF0u) << 6) | ((vcbase + n) & 0x3FFu)), Fetch::SCREEN, (uint8_t)n};
}

void Vic::got(const Fetch &f, uint8_t d, uint8_t colour) {
    switch (f.kind) {
    case Fetch::CHAR:
        gfx[f.n] = d;
        break;
    case Fetch::SCREEN:
        vm[f.n] = d;
        cm[f.n] = colour & 0x0F;
        if (vcbase + f.n < 1000) {
            new_codes[vcbase + f.n] = d;
            new_colours[vcbase + f.n] = colour & 0x0F;
        }
        break;
    case Fetch::POINTER:
        spr[f.n].ptr = d;
        break;
    case Fetch::SPRITE: {
        auto &s = spr[f.n];
        s.data[s.mc % 3] = d;
        s.mc = (s.mc + 1) & 63u;
        break;
    }
    default:
        break;
    }
}

// The line as the bytes of its cycles make it. Sprites 0 to 2 were fetched at
// the end of the line before, 3 to 7 at the start of this one.
void Vic::draw_line() {
    const int y = (int)line - Y0;
    uint8_t px[W];
    bool back[W];
    const bool open = (reg[0x11] & 0x10) && line >= ((reg[0x11] & 8) ? 51u : 55u) &&
                      line <= ((reg[0x11] & 8) ? 250u : 246u);
    const int left = (reg[0x16] & 8) ? 24 : 31, right = (reg[0x16] & 8) ? 343 : 334;
    for (int i = 0; i < W; i++) {
        const int x = i + X0;
        px[i] = reg[0x21] & 15;
        back[i] = false;
        const int gx = x - 24 - (reg[0x16] & 7);
        if (gx >= 0 && gx < 320 && (gfx[gx >> 3] & (0x80 >> (gx & 7)))) {
            px[i] = text ? cm[gx >> 3] : 0;
            back[i] = open;
        }
    }
    uint8_t who[W];
    memset(who, 0, sizeof(who));
    for (int n = 7; n >= 0; n--) {
        auto &s = spr[n];
        const uint8_t *const d = s.shown;
        if (s.show) {
            if (((reg[0x17] | reg[0x1D] | reg[0x1C]) >> n) & 1) {
                rp::die("an expanded or multicolour sprite is not modelled");
            }
            const int sx = reg[2 * n] | (((reg[0x10] >> n) & 1) << 8);
            for (int b = 0; b < 24; b++) {
                const int i = sx + b - X0;
                if (!(d[b >> 3] & (0x80 >> (b & 7))) || i < 0 || i >= W) {
                    continue;
                }
                if (who[i]) {
                    if (!coll_sprite) {
                        irq_flags |= 4;
                    }
                    coll_sprite |= who[i] | (uint8_t)(1u << n);
                }
                who[i] |= (uint8_t)(1u << n);
                if (back[i]) {
                    if (!coll_back) {
                        irq_flags |= 2;
                    }
                    coll_back |= (uint8_t)(1u << n);
                }
                if (!(back[i] && ((reg[0x1B] >> n) & 1))) {
                    px[i] = reg[0x27 + n] & 15;
                }
            }
        }
    }
    for (int n = 0; n < 3; n++) {
        spr[n].show = spr[n].on;
        memcpy(spr[n].shown, spr[n].data, 3);
    }
    if (y < 0 || y >= H) {
        return;
    }
    for (int i = 0; i < W; i++) {
        const int x = i + X0;
        drawing[(size_t)(y * W + i)] = open && x >= left && x <= right ? px[i] : reg[0x20] & 15;
    }
}

uint8_t Vic::peek(unsigned r) const {
    r &= 0x3F;
    switch (r) {
    case 0x11: return (uint8_t)((reg[0x11] & 0x7F) | ((line >> 8) << 7));
    case 0x12: return (uint8_t)line;
    case 0x16: return reg[r] | 0xC0;
    case 0x18: return reg[r] | 0x01;
    case 0x19: return (uint8_t)(0x70 | irq_flags | (irq() ? 0x80 : 0));
    case 0x1A: return reg[r] | 0xF0;
    case 0x1E: return coll_sprite;
    case 0x1F: return coll_back;
    default: break;
    }
    return r >= 0x2F ? 0xFF : r >= 0x20 ? reg[r] | 0xF0 : reg[r];
}

void Vic::read_effects(unsigned r) {
    r &= 0x3F;
    if (r == 0x1E) {
        coll_sprite = 0;
    } else if (r == 0x1F) {
        coll_back = 0;
    }
}

void Vic::write(unsigned r, uint8_t v) {
    r &= 0x3F;
    if (r == 0x19) {
        irq_flags &= (uint8_t)~v;
    } else if (r != 0x1E && r != 0x1F) {
        reg[r] = v;
    }
}

std::string Vic::row(unsigned r) const {
    std::string s;
    for (unsigned c = 0; c < 40; c++) {
        const uint8_t v = codes[r * 40 + c] & 0x7F;
        s += v >= 0x20 && v < 0x7F ? (char)v : '?';
    }
    while (!s.empty() && s.back() == ' ') {
        s.pop_back();
    }
    return s;
}

bool Vic::has(const char *text) const {
    for (unsigned r = 0; r < 25; r++) {
        if (row(r).find(text) != std::string::npos) {
            return true;
        }
    }
    return false;
}

std::string Vic::row_from_pixels(unsigned r, const uint8_t *font) const {
    std::string s;
    for (unsigned c = 0; c < 40; c++) {
        char found = '?';
        for (unsigned ch = 0x20; ch < 0x7F && found == '?'; ch++) {
            bool same = true;
            for (unsigned l = 0; l < 8 && same; l++) {
                for (unsigned b = 0; b < 8 && same; b++) {
                    const uint8_t p = picture[(51 + r * 8 + l - Y0) * W + 24 + c * 8 + b - X0];
                    same = (p != (reg[0x21] & 15)) == ((font[ch * 8 + l] >> (7 - b)) & 1);
                }
            }
            if (same) {
                found = (char)ch;
            }
        }
        s += found;
    }
    while (!s.empty() && s.back() == ' ') {
        s.pop_back();
    }
    return s;
}

void Vic::save_ppm(const char *path) const {
    // Plain colours of our own choice, for looking at.
    static const uint8_t rgb[16][3] = {{0, 0, 0},       {255, 255, 255}, {136, 40, 40},   {110, 200, 200},
                                       {140, 60, 150},  {90, 170, 80},   {50, 50, 150},   {210, 210, 110},
                                       {140, 90, 40},   {90, 65, 10},    {190, 110, 110}, {80, 80, 80},
                                       {120, 120, 120}, {155, 225, 145}, {120, 110, 210}, {170, 170, 170}};
    FILE *const f = fopen(path, "wb");
    if (!f) {
        return;
    }
    fprintf(f, "P6\n%d %d\n255\n", (int)W, (int)H);
    for (const uint8_t p : picture) {
        fwrite(rgb[p & 15], 1, 3, f);
    }
    fclose(f);
}
