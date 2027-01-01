// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Programs from the SD card (#306): the launcher service of the supervisor
// loads them through the I2C link and U1401 into the C64's RAM, the launcher
// lists them, and the Datasette plays them into CIA 1's FLAG. The C64 runs
// programs/os.s, a small stand-in for the KERNAL and BASIC.

#include <stdio.h>
#include <string.h>

#include "chips.h"
#include "eeprom.h"
#include "media.h"
#include "media_images.h"
#include "scenarios.h"
#include "sv_hw.h"

extern Machine *board;

extern "C" {
void media_hw_wait_ns(uint64_t ns) { board->wait_ns(ns); }
uint64_t media_hw_ns(void) { return board->ns; }
int media_hw_i2c(uint8_t addr, const uint8_t *w, size_t wn, uint8_t *r, size_t rn) { return board->i2c(addr, w, wn, r, rn); }
bool media_hw_motor_on(void) { return !board->cfg.f.cass_motor_open && board->motor_on(); }
void media_hw_log(const char *line) { sv_hw_log(line); }
void chips_hw_wait_ns(uint64_t ns) { board->wait_ns(ns); }
uint32_t chips_hw_ms(void) { return board->now_ms(); }
void chips_hw_stopped(unsigned unit) { board->stop_firmware(unit); }
const char *chips_hw_unsafe(void) {
    const bool *const out = board->sv.out;
    return !out[SV_OUT_RESET_HOLD] ? "SWD with ~RESET high" : out[SV_OUT_PLA_ENABLE] ? "SWD with PLA_ENABLE high" : nullptr;
}
}

enum { RESULT = 0x0344, TAPEST = 0x02A7 };  // loaded.s, os.s
// Keys, as bit 8 * column + row of the matrix.
enum { KEY_RETURN = 1, KEY_DOWN = 7, KEY_HOME = 51, KEY_LEFT_ARROW = 57 };

namespace {

struct Media {
    Machine m;

    explicit Media(Config c, const std::vector<media_file_t> &more = {}) : m(with_os(c)) {
        m.print_log = verbose;
        static const uint8_t text[] = "NOT A PROGRAM";
        std::vector<media_file_t> files = {{"/GAMES/TEST.PRG", image_basic_prg, sizeof(image_basic_prg)},
                                           {"/README.TXT", text, sizeof(text)}};
        if (m.cfg.drive) {
            files.push_back({"/DISKS/TEST.D64", image_card_d64, sizeof(image_card_d64)});
        }
        files.insert(files.end(), more.begin(), more.end());
        media_init(&m.sv, files.data(), files.size(), image_tape_prg, sizeof(image_tape_prg));
        m.supervisor_loop = [this] {
            media_loop(m.now_ms());
            if (m.cfg.drive) {
                fw_drive.poll();
            }
        };
        m.each_cycle = [this] {
            const bool low = media_cass_rd_low();
            m.flag1 = !low || m.cfg.f.cass_rd_open;
            m.sense_low = media_sense_low();
        };
    }
    static Config with_os(Config c) {
        if (c.drive) {
            fw_drive.set_mounter(media_drive_mount);
            const media_drive_t d = {fw_drive.swap,       fw_drive.insert_disk,  fw_drive.change_disk,  fw_drive.mode_link,
                                     fw_drive.rom_buffer, fw_drive.changes_disk, fw_drive.disk_answered};
            media_set_drive(&d);
            fw_drive.set_1541(media_drive_disk_1541());
        }
        if (c.u1401 == &fw_u1401) {
            c.u1401 = c.drive ? &fw_u1401_cd : &fw_u1401_os;
        }
        return c;
    }

    bool until(unsigned ms, const std::function<bool()> &done) {
        for (const uint64_t end = m.ns + ms * 1000000ull; m.ns < end;) {
            if (done()) {
                return true;
            }
            m.run_ms(1);
        }
        return done();
    }
    bool started() { return m.ram(RESULT) != 0; }
    // A row of the screen memory, from its screen codes.
    std::string row(unsigned r) {
        std::string s;
        for (unsigned i = 0; i < 40; i++) {
            const uint8_t c = m.ram((uint16_t)(0x0400 + 40 * r + i)) & 0x7Fu;
            s += (char)(c < 0x20 ? c + 0x40 : c);
        }
        s.erase(s.find_last_not_of(' ') + 1);
        return s;
    }
    bool on_screen(const char *text) {
        for (unsigned r = 0; r < 25; r++) {
            if (row(r).find(text) != std::string::npos) {
                return true;
            }
        }
        return false;
    }
    void screen() {
        for (unsigned r = 0; r < 25; r++) {
            printf("  |%s\n", row(r).c_str());
        }
    }
    void press(unsigned key) {
        const auto set = [&](uint64_t keys) {
            m.keys = keys;
            if (m.cfg.cias == CiaKind::FIRMWARE) {
                fw_cia1.set_keys(keys);
            }
            m.run_ms(50);
        };
        set(1ull << key);
        set(0);
    }

    bool boot() {
        const bool up = m.boot(4000);
        check(up, "start-up: state %s, error %d", sv_state_name(m.sv.state), m.sv.error);
        const bool ready = up && until(500, [&] { return on_screen("READY."); });
        check(ready, "READY. on the screen");
        return ready;
    }
    void loaded(const uint8_t *prg, size_t len) {
        const unsigned at = prg[0] | prg[1] << 8;
        unsigned differ = 0;
        for (size_t i = 2; i < len; i++) {
            differ += m.ram((uint16_t)(at + i - 2)) != prg[i];
        }
        check(differ == 0, "%u bytes of the program are wrong in RAM", differ);
        check(m.ram(RESULT) == 0x5A, "the program ran and found itself whole (%02x)", m.ram(RESULT));
        m.run_cycles(2 * 312 * 65);
        const std::string text = m.vic.row_from_pixels(0, image_os_font);
        check(text.compare(0, 18, "LOADED AND RUNNING") == 0, "its text in the picture: '%s'", text.c_str());
    }
    void end(const char *name) {
        const media_stats_t s = media_stats();
        printf("  C64 time %.2f s; U1401's core 0 wrote %llu bytes of RAM; launcher requests %u, runs %u, failures %u '%s'\n",
               (double)m.ns / 1e9, (unsigned long long)m.core0_writes, s.requests, s.runs, s.failures, media_error());
        check(s.card_violations == 0, "%u mistakes against the SD card's protocol", s.card_violations);
        print_coverage(m);
        check_scoreboard(m);
        save_picture(m, name);
        if (verbose) {
            screen();
        }
    }
};

void prg(const char *name, Config c) {
    Media t(c);
    if (!t.boot()) {
        return;
    }
    check(media_run("/GAMES/TEST.PRG", false), "run: %s", media_error());
    check(t.until(6000, [&] { return t.started(); }), "the program starts (%s, '%s')", media_state(), media_error());
    t.loaded(image_basic_prg, sizeof(image_basic_prg));
    t.end(name);
}

void launcher(const char *name, Config c) {
    Media t(c);
    if (!t.boot()) {
        return;
    }
    t.m.button = true;
    t.m.run_ms(2200);
    t.m.button = false;
    check(t.until(8000, [&] { return t.on_screen("GAMES"); }), "the launcher shows the card (%s, '%s')", media_state(), media_error());
    const media_stats_t s = media_stats();
    unsigned differ = 0;
    for (uint32_t i = 0; i < s.launcher_len; i++) {
        differ += t.m.ram((uint16_t)(0xC000 + i)) != s.launcher[i];
    }
    check(differ < 64, "%u bytes of the launcher differ (its variables may)", differ);
    t.m.run_ms(50);
    if (verbose) {
        t.screen();
    }
    std::string picture;
    for (unsigned r = 0; r < 25; r++) {
        picture += t.m.vic.row_from_pixels(r, image_os_font) + "\n";
    }
    check(picture.find("TAPES  ") != std::string::npos && picture.find("ENTRIES 1-2 OF 2") != std::string::npos,
          "the list in the picture:\n%s", picture.c_str());
    save_picture(t.m, (std::string(name) + "_list").c_str());
    // Down into the folder TAPES, back, then into GAMES.
    t.press(KEY_DOWN);
    t.press(KEY_RETURN);
    check(t.until(1000, [&] { return t.on_screen("TEST") && t.on_screen("TAP"); }), "the folder TAPES");
    t.press(KEY_LEFT_ARROW);
    const bool root = t.until(1000, [&] { return t.on_screen("GAMES"); });
    check(root, "back to the root");
    if (!root) {
        return;
    }
    t.press(KEY_HOME);
    t.press(KEY_RETURN);
    check(t.until(1000, [&] { return t.on_screen("TEST") && t.on_screen("PRG"); }), "the folder GAMES");
    if (verbose) {
        t.screen();
    }
    t.press(KEY_RETURN);
    check(t.until(6000, [&] { return t.started(); }), "the program starts (%s, '%s')", media_state(), media_error());
    t.loaded(image_basic_prg, sizeof(image_basic_prg));
    t.end(name);
}

void tape(const char *name, Config c, bool good) {
    Media t(c);
    if (!t.boot()) {
        return;
    }
    check(media_run("/TAPES/TEST.TAP", false), "run: %s", media_error());
    t.until(good ? 40000 : 12000, [&] { return t.m.ram(TAPEST) != 0; });
    const media_stats_t s = media_stats();
    printf("  tape: result %02x, %u edges on CASS_RD, %u underruns\n", t.m.ram(TAPEST), s.tape_edges, s.tape_underruns);
    if (!good) {
        check(t.m.ram(TAPEST) != 0xA5, "the tape loads in spite of the fault");
        // For the right reason: without the motor signal nothing plays; with
        // CASS_RD open it does, and the C64 does not hear it.
        check(c.f.cass_motor_open ? s.tape_edges == 0 : s.tape_edges > 1000, "%u edges with this fault", s.tape_edges);
        return;
    }
    check(t.m.ram(TAPEST) == 0xA5, "the tape loads without an error");
    // The tape buffer lies over RESULT, so any value but the program's own is
    // from the header.
    check(t.until(1000, [&] { return t.m.ram(RESULT) == 0x5A || t.m.ram(RESULT) == 0xBD; }), "the program starts");
    check(s.tape_underruns == 0, "the deck kept its ring filled");
    t.loaded(image_tape_prg, sizeof(image_tape_prg));
    t.end(name);
}

// CD: on the drive's command channel, then a LOAD from the new disk.
void drive_cd(const char *name, Config c, bool card = true) {
    c.drive = &fw_drive;
    Media t(c);
    if (!card) {
        media_card_out();
    }
    check(t.m.boot(4000), "start-up: state %s, error %d", sv_state_name(t.m.sv.state), t.m.sv.error);
    // Without a disk the drive sends nothing after TALK, and programs/serial.s
    // has no timeout for that.
    t.until(card ? 9000 : 1500, [&] { return t.started() || (t.m.ram(0x0340) && t.m.ram(0x0340) != 0xA5); });
    t.m.run_cycles(2 * 312 * 65);
    const auto text = [&](unsigned at) {
        std::string s;
        for (unsigned i = 0; i < 31 && t.m.ram((uint16_t)(at + i)) >= 0x20; i++) {
            s += (char)t.m.ram((uint16_t)(at + i));
        }
        return s;
    };
    printf("  result %02x, CD: '%s', LOAD: '%s'\n", t.m.ram(0x0340), text(0x0370).c_str(), text(0x0350).c_str());
    if (!card) {
        check(text(0x0370).compare(0, 3, "74,") == 0, "CD: without a card reports 74, DRIVE NOT READY");
        check(t.m.ram(0x0340) != 0xA5 && !t.started(), "a program loads without a card");
        return;
    }
    check(text(0x0370).compare(0, 3, "00,") == 0, "the drive takes the disk");
    check(t.m.ram(0x0340) == 0xA5 && text(0x0350).compare(0, 3, "00,") == 0, "the load ends well");
    check(t.m.ram(RESULT) == 0x5A, "the program ran and found itself whole");
    check(fw_drive.errors() == 0, "the drive counts %u errors", fw_drive.errors());
    t.end(name);
}

// LOAD"$/DISKS",8: the folders and images on the card as a BASIC program.
void drive_list() {
    Config c;
    c.drive = &fw_drive;
    c.u1401 = &fw_u1401_list;
    static const uint8_t text[] = "x";
    Media t(c, {{"/DISKS/Side B of the game.d64", image_card_d64, sizeof(image_card_d64)},
                {"/DISKS/More/x.txt", text, 1}, {"/DISKS/notes.txt", text, 1}});
    check(t.m.boot(4000), "start-up: state %s, error %d", sv_state_name(t.m.sv.state), t.m.sv.error);
    t.until(9000, [&] { return t.m.ram(0x0340) && t.m.ram(0x0340) != 0; });
    check(t.m.ram(0x0340) == 0xA5 && t.m.ram(0x0350) == '0' && t.m.ram(0x0351) == '0', "the listing loads: %02x, %c%c",
          t.m.ram(0x0340), t.m.ram(0x0350), t.m.ram(0x0351));
    static const char *const want[] = {"0 \x12\"DISKS           \" SD 2A", "689  \"TEST.D64\"         PRG ",
                                       "689  \"SIDE B OF THE GAME.D64\" PRG ", "0    \"MORE\"             DIR ",
                                       "0 BLOCKS FREE."};
    uint16_t a = 0x0801;
    for (const char *w : want) {
        std::string line = std::to_string(t.m.ram(a + 2) | t.m.ram(a + 3) << 8) + " ";
        check(t.m.ram(a) == 1 && t.m.ram(a + 1) == 1, "a line at %04x", a);
        for (a += 4; t.m.ram(a) && line.size() < 80; a++) {
            line += (char)t.m.ram(a);
        }
        a++;
        printf("  %s\n", line.c_str());
        check(line == w, "'%s', not '%s'", line.c_str(), w);
    }
    check(!t.m.ram(a) && !t.m.ram(a + 1) && (t.m.ram(0x0342) | t.m.ram(0x0343) << 8) == a + 2, "the end of the program");
    check(fw_drive.errors() == 0, "the drive counts %u errors", fw_drive.errors());
    t.end("media_drive_list");
}

// A game on two disks: it loads from the first one, asks for the second one,
// and the user presses the swap key. `event`: the key as CIA 1's firmware
// reports it over the link, otherwise `drive swap` on the serial console.
// `early`: in the middle of the first LOAD, which has to come to its end.
void drive_swap_disks(const char *name, Config c, bool event, bool early) {
    c.drive = &fw_drive;
    c.u1401 = &fw_u1401_swap;
    enum { STEP = 0x0341, TRIES = 0x0346 };
    Media t(c, {{"/DISKS/Game1.d64", image_card_d64, sizeof(image_card_d64)},
                {"/DISKS/Game2.d64", image_disk2_d64, sizeof(image_disk2_d64)}});
    const auto press = [&] {
        if (event) {
            fw_cia1.set_event(0x02);
        } else {
            check(fw_drive.swap(), "the drive takes the swap");
        }
    };
    check(t.m.boot(4000), "start-up: state %s, error %d", sv_state_name(t.m.sv.state), t.m.sv.error);
    if (early) {
        check(t.until(4000, [&] { return !strcmp(media_drive_disk(), "/DISKS/GAME1.D64"); }), "disk 1: %s", media_drive_disk());
        t.m.run_ms(300);
        check(!strcmp(fw_drive.mode(), "talking") && fw_drive.file_open() && !t.m.ram(STEP), "in the LOAD: %s", fw_drive.mode());
        press();
    }
    check(t.until(9000, [&] { return t.m.ram(STEP) != 0 || t.m.ram(0x0340); }) && t.m.ram(STEP) == 1,
          "the first part is loaded: %02x", t.m.ram(0x0340));
    const unsigned at = image_part[0] | image_part[1] << 8;
    unsigned wrong = 0;
    for (unsigned i = 2; i < sizeof(image_part); i++) {
        wrong += t.m.ram((uint16_t)(at + i - 2)) != image_part[i];
    }
    check(!wrong, "%u wrong bytes in the first part", wrong);
    if (!early) {
        check(t.until(4000, [&] { return t.m.ram(TRIES) >= 3; }), "the game asks for disk 2");
        check(t.m.ram(0x0350) == '6' && !strcmp(media_drive_disk(), "/DISKS/GAME1.D64"), "it is not in yet");
        press();
    }
    check(t.until(9000, [&] { return t.started() || (t.m.ram(0x0340) && t.m.ram(0x0340) != 0xA5); }), "the second part starts");
    t.m.run_cycles(2 * 312 * 65);
    printf("  %u tries, disk %s, result %02x\n", t.m.ram(TRIES), media_drive_disk(), t.m.ram(0x0340));
    check(!strcmp(media_drive_disk(), "/DISKS/Game2.d64"), "disk 2 is in the drive");
    check(t.m.ram(0x0340) == 0xA5 && t.m.ram(RESULT) == 0x5A, "the second part is loaded whole (%02x, %02x)", t.m.ram(0x0340),
          t.m.ram(RESULT));
    check(fw_drive.errors() == 0, "the drive counts %u errors", fw_drive.errors());
    t.end(name);
}

// The same game, started with the launcher out of the image of disk 1: nobody
// sends CD:, and the game loads the rest from the device that it came from.
// `card`: false if the card is taken out as soon as the program has been read.
void launch_from_disk(const char *name, Config c, bool event, bool card) {
    c.drive = &fw_drive;
    c.u1401 = &fw_u1401_os;
    enum { RESULT_GAME = 0x0340, STEP = 0x0341, TRIES = 0x0346, BEGAN = 0x0347, FA = 0xBA };
    Media t(c, {{"/DISKS/Game1.d64", image_disk1_d64, sizeof(image_disk1_d64)},
                {"/DISKS/Game2.d64", image_disk2_d64, sizeof(image_disk2_d64)}});
    if (!t.boot()) {
        return;
    }
    t.m.button = true;
    t.m.run_ms(2200);
    t.m.button = false;
    check(t.until(8000, [&] { return t.on_screen("DISKS"); }), "the launcher shows the card (%s, '%s')", media_state(),
          media_error());
    t.m.run_ms(50);
    t.press(KEY_RETURN);
    check(t.until(1000, [&] { return t.on_screen("GAME1.D64"); }), "the folder DISKS");
    t.press(KEY_RETURN);
    check(t.until(1000, [&] { return t.on_screen("GAME ") && t.on_screen("TEST"); }), "the files of disk 1");
    if (verbose) {
        t.screen();
    }
    check(!*media_drive_disk(), "a disk in the drive already: %s", media_drive_disk());
    t.press(KEY_RETURN);
    if (!card) {
        check(t.until(1000, [&] { return !strcmp(media_state(), "reset") || !strcmp(media_state(), "sent"); }),
              "the program is on its way: %s", media_state());
        media_card_out();
    }
    check(t.until(6000, [&] { return t.m.ram(BEGAN) == 0xA5; }), "the game starts (%s, '%s')", media_state(), media_error());
    unsigned wrong = 0;
    for (unsigned i = 2; i < sizeof(image_game); i++) {
        wrong += t.m.ram((uint16_t)(0x0801 + i - 2)) != image_game[i];
    }
    check(!wrong && t.m.ram(FA) == 8, "%u wrong bytes in it, and it was loaded from device %u", wrong, t.m.ram(FA));
    if (!card) {
        t.m.run_ms(300);
        check(t.m.log.find("drive insert status=74") != std::string::npos, "an event line says that the disk is not in");
        check(!*media_drive_disk() && !t.m.ram(STEP), "no disk, and no first part: '%s'", media_drive_disk());
        check_scoreboard(t.m);
        return;
    }
    check(t.until(9000, [&] { return t.m.ram(STEP) != 0 || t.m.ram(RESULT_GAME); }) && t.m.ram(STEP) == 1,
          "the first part is loaded: %02x", t.m.ram(RESULT_GAME));
    check(!strcmp(media_drive_disk(), "/DISKS/Game1.d64"), "disk 1 is in the drive: '%s'", media_drive_disk());
    const unsigned at = image_part[0] | image_part[1] << 8;
    for (unsigned i = 2; i < sizeof(image_part); i++) {
        wrong += t.m.ram((uint16_t)(at + i - 2)) != image_part[i];
    }
    check(!wrong, "%u wrong bytes in the first part", wrong);
    check(t.until(4000, [&] { return t.m.ram(TRIES) >= 3; }), "the game asks for disk 2");
    if (event) {
        fw_cia1.set_event(0x02);
    } else {
        check(fw_drive.swap(), "the drive takes the swap");
    }
    check(t.until(9000, [&] { return t.started() || (t.m.ram(RESULT_GAME) && t.m.ram(RESULT_GAME) != 0xA5); }),
          "the second part starts");
    t.m.run_cycles(2 * 312 * 65);
    printf("  %u tries, disk %s, result %02x\n", t.m.ram(TRIES), media_drive_disk(), t.m.ram(RESULT_GAME));
    check(!strcmp(media_drive_disk(), "/DISKS/Game2.d64"), "disk 2 is in the drive");
    check(t.m.ram(RESULT_GAME) == 0xA5 && t.m.ram(RESULT) == 0x5A, "the second part is loaded whole (%02x, %02x)",
          t.m.ram(RESULT_GAME), t.m.ram(RESULT));
    check(fw_drive.errors() == 0, "the drive counts %u errors", fw_drive.errors());
    t.end(name);
}

// The reset button for 5 s: RAM has to come back as after power-on.
void cold_reset() {
    Media t(Config{});
    if (!t.boot()) {
        return;
    }
    check(media_run("/GAMES/TEST.PRG", false), "run: %s", media_error());
    check(t.until(6000, [&] { return t.started(); }), "the program starts");
    t.m.button = true;
    t.m.run_ms(5200);
    t.m.button = false;
    check(t.until(6000, [&] { return t.m.sv.state == SV_RUNNING && t.on_screen("READY."); }), "READY. again (%s)", sv_state_name(t.m.sv.state));
    unsigned left = 0;
    for (size_t i = 16; i < sizeof(image_basic_prg); i++) {
        left += t.m.ram((uint16_t)(0x0801 + i - 2)) != 0;
    }
    check(left == 0 && t.m.ram(RESULT) == 0, "%u bytes of the program are left after the cold reset", left);
    t.end("media_cold_reset");
}

// ~RESET pulled low from outside, for example by a button on the user port,
// while a program or a tape is being started (#336): the C64 that starts again
// is left alone. 50 ms are shorter than the start-up of the C64.
void external_reset() {
    Media t(Config{});
    if (!t.boot()) {
        return;
    }
    const auto pull = [&](const char *path, const char *state, unsigned ms) {
        printf("  %s, %u ms in '%s'\n", path, ms, state);
        const uint32_t resets = t.m.sv.ext_resets, failures = media_stats().failures;
        check(media_run(path, false), "run: %s", media_error());
        check(t.until(6000, [&] { return !strcmp(media_state(), state); }), "state %s, not %s", media_state(), state);
        t.m.ext_reset = true;
        t.m.run_ms(ms);
        t.m.ext_reset = false;
        const uint64_t written = t.m.core0_writes;
        bool play = false;
        t.until(3000, [&] { return (play = play || media_sense_low()); });
        check(!play, "PLAY is pressed at the C64 that has started again");
        check(t.m.core0_writes == written, "U1401 wrote %llu bytes into it",
              (unsigned long long)(t.m.core0_writes - written));
        check(!t.started() && t.on_screen("READY.") && !t.on_screen("LOAD"), "it is not at an empty READY.");
        check(t.m.sv.state == SV_RUNNING && t.m.sv.ext_resets == resets + 1, "state %s, %u external resets",
              sv_state_name(t.m.sv.state), (unsigned)(t.m.sv.ext_resets - resets));
        check(!strcmp(media_state(), "idle") && media_stats().failures == failures + 1 &&
                  !strcmp(media_error(), "RESET BEFORE LOAD"),
              "the run is given up (%s, '%s')", media_state(), media_error());
    };
    pull("/GAMES/TEST.PRG", "commit", 50);
    pull("/TAPES/TEST.TAP", "commit", 50);
    pull("/TAPES/TEST.TAP", "tape", 50);
    // And the next run works.
    check(media_run("/GAMES/TEST.PRG", false), "run: %s", media_error());
    check(t.until(6000, [&] { return t.started(); }), "the program starts (%s, '%s')", media_state(), media_error());
    t.loaded(image_basic_prg, sizeof(image_basic_prg));
    t.end("media_external_reset");
}

// A short press of the reset button while a program or a tape is being started
// (#405): the C64 stays at READY.
void button_cancels() {
    Media t(Config{});
    if (!t.boot()) {
        return;
    }
    const auto press = [&](const char *path, const char *state) {
        printf("  %s, in '%s'\n", path, state);
        const uint32_t resets = t.m.sv.soft_resets, failures = media_stats().failures;
        check(media_run(path, false), "run: %s", media_error());
        check(t.until(6000, [&] { return !strcmp(media_state(), state); }), "state %s, not %s", media_state(), state);
        t.m.button = true;
        t.m.run_ms(100);
        t.m.button = false;
        t.m.run_ms(600);
        const uint64_t written = t.m.core0_writes;
        bool play = false;
        t.until(3000, [&] { return (play = play || media_sense_low()); });
        check(!play, "PLAY is pressed");
        check(t.m.core0_writes == written, "U1401 wrote %llu bytes after the reset",
              (unsigned long long)(t.m.core0_writes - written));
        check(!t.started() && t.on_screen("READY.") && !t.on_screen("LOAD"), "it is not at an empty READY.");
        check(t.m.sv.state == SV_RUNNING && t.m.sv.soft_resets > resets, "state %s", sv_state_name(t.m.sv.state));
        check(!strcmp(media_state(), "idle") && media_stats().failures == failures + 1 &&
                  !strcmp(media_error(), "RESET BEFORE LOAD"),
              "the run is given up (%s, '%s')", media_state(), media_error());
    };
    press("/GAMES/TEST.PRG", "reset");  // within the run's own reset
    press("/GAMES/TEST.PRG", "commit");
    // Not in "tape": the C64 may take the keys within the button's 20 ms.
    press("/TAPES/TEST.TAP", "commit");
    check(media_run("/GAMES/TEST.PRG", false), "run: %s", media_error());
    check(t.until(6000, [&] { return t.started(); }), "the program starts (%s, '%s')", media_state(), media_error());
    t.loaded(image_basic_prg, sizeof(image_basic_prg));
    t.end("media_button_cancels");
}

// The same with pulses that begin and end between two looks of the supervisor
// at the line (#373): 20 us, some 20 cycles of the 6510.
void short_reset() {
    const uint64_t length = 20000;
    Media t(Config{});
    if (!t.boot()) {
        return;
    }
    uint32_t resets = 0, failures = 0;
    const auto unseen = [&](const char *when) {
        check(!t.m.pulse() && t.m.pulse_looks == 0, "%s: %u looks at the line during the pulse", when, t.m.pulse_looks);
        check(t.m.sv.state == SV_RUNNING && t.m.sv.ext_resets == resets + 1, "%s: state %s, %u external resets", when,
              sv_state_name(t.m.sv.state), (unsigned)(t.m.sv.ext_resets - resets));
    };
    const auto pulse_in = [&](const char *path, const char *state) {
        printf("  %s, in '%s'\n", path, state);
        resets = t.m.sv.ext_resets;
        failures = media_stats().failures;
        check(media_run(path, false), "run: %s", media_error());
        check(t.until(6000, [&] { return !strcmp(media_state(), state); }), "state %s, not %s", media_state(), state);
        t.m.pulse_reset(700000, length);  // the supervisor's passes begin 1 ms apart
        t.m.run_ms(1);
        const uint64_t written = t.m.core0_writes;
        bool play = false;
        t.until(3000, [&] { return (play = play || media_sense_low()); });
        unseen(path);
        check(!play, "PLAY is pressed at the C64 that has started again");
        check(t.m.core0_writes == written, "U1401 wrote %llu bytes into it",
              (unsigned long long)(t.m.core0_writes - written));
        check(!t.started() && t.on_screen("READY.") && !t.on_screen("LOAD"), "it is not at an empty READY.");
        check(!strcmp(media_state(), "idle") && media_stats().failures == failures + 1 &&
                  !strcmp(media_error(), "RESET BEFORE LOAD"),
              "the run is given up (%s, '%s')", media_state(), media_error());
    };
    pulse_in("/GAMES/TEST.PRG", "commit");
    pulse_in("/TAPES/TEST.TAP", "commit");
    pulse_in("/TAPES/TEST.TAP", "tape");

    // The launcher asks for a folder; the pulse comes 5 ms later, while the
    // page is on its way over the I2C link.
    printf("  an answer to the launcher\n");
    t.m.button = true;
    t.m.run_ms(2200);
    t.m.button = false;
    check(t.until(8000, [&] { return t.on_screen("GAMES"); }), "the launcher shows the card (%s, '%s')", media_state(),
          media_error());
    t.m.run_ms(100);
    resets = t.m.sv.ext_resets;
    const uint32_t requests = media_stats().requests;
    const uint8_t seq = t.m.ram(0xCC00);  // RSP_SEQ (firmware/launcher/README.md)
    uint64_t at = 0;
    bool pulsed = false;
    const std::function<void()> cycle = t.m.each_cycle;
    t.m.each_cycle = [&] {
        cycle();
        if (!at && media_stats().requests != requests) {
            at = t.m.ns + 5000000u;
        }
        if (at && !pulsed && t.m.ns >= at) {
            pulsed = true;
            t.m.pulse_reset(0, length);
        }
    };
    t.press(KEY_RETURN);
    t.m.run_ms(500);
    t.m.each_cycle = cycle;
    check(pulsed, "the launcher asked for the folder");
    unseen("launcher");
    check(t.m.ram(0xCC00) == seq, "the answer is completed: RSP_SEQ %02x", t.m.ram(0xCC00));
    check(!strcmp(media_state(), "idle"), "the launcher's service has ended: %s", media_state());

    // And the next run works.
    check(media_run("/GAMES/TEST.PRG", false), "run: %s", media_error());
    check(t.until(6000, [&] { return t.started(); }), "the program starts (%s, '%s')", media_state(), media_error());
    t.loaded(image_basic_prg, sizeof(image_basic_prg));
    t.end("media_short_reset");
}

// The same in a CD: on the virtual drive (#99), while core 0 starts the card
// or copies the image, and while core 1 is away from its loop. The C64 that has
// started again sends the same CD:, mostly before core 0 is done with the first.
void drive_reset() {
    Config c;
    c.drive = &fw_drive;
    Media t(c);
    check(t.m.boot(4000), "start-up: state %s, error %d", sv_state_name(t.m.sv.state), t.m.sv.error);
    // In each cycle: a step of core 0, as the card's start, lasts longer than
    // the 1 ms between two looks of until().
    const unsigned waits[] = {0, 2, 20, 60};  // ms from the C64's TALK for the status
    const unsigned count = sizeof(waits) / sizeof(waits[0]);
    unsigned n = 0, looks = 0, resets[count + 1] = {fw_drive.resets()};
    uint64_t talk = 0, after = 0;
    const std::function<void()> cycle = t.m.each_cycle;
    t.m.each_cycle = [&] {
        cycle();
        if (after && t.m.ns >= after) {
            after = talk = 0;
            looks += t.m.drive_looks;
            resets[++n] = fw_drive.resets();
        }
        const bool pending = !strcmp(fw_drive.mode(), "talking") && !fw_drive.file_open();
        talk = !pending ? 0 : talk ? talk : t.m.ns;
        if (n < count && !after && talk && t.m.ns >= talk + waits[n] * 1000000ull) {
            t.m.drive_looks = 0;
            t.m.drive_away(60000);
            t.m.pulse_reset(20000, 20000);
            after = t.m.ns + 70000;
        }
    };
    check(t.until(9000, [&] { return t.started() || (t.m.ram(0x0340) && t.m.ram(0x0340) != 0xA5); }), "the C64 loads");
    t.m.each_cycle = cycle;
    t.m.run_cycles(2 * 312 * 65);
    check(n == count && looks == 0, "%u pulses, and core 1 saw ~RESET low %u times", n, looks);
    for (unsigned i = 0; i < count; i++) {
        check(resets[i + 1] == resets[i] + 1, "pulse %u: the drive has reset %u times", i, resets[i + 1] - resets[i]);
    }
    check(fw_drive.resets() == resets[count], "%u more resets of the drive", fw_drive.resets() - resets[count]);
    check(t.m.sv.ext_resets == count, "core 0 has counted %u resets", (unsigned)t.m.sv.ext_resets);
    check(t.m.ram(0x0370) == '0' && t.m.ram(0x0371) == '0', "the drive takes the disk: %c%c", t.m.ram(0x0370),
          t.m.ram(0x0371));
    check(t.m.ram(0x0340) == 0xA5 && t.m.ram(RESULT) == 0x5A, "the program is loaded whole (%02x, %02x)", t.m.ram(0x0340),
          t.m.ram(RESULT));
    check(fw_drive.errors() == 0, "the drive counts %u errors", fw_drive.errors());
    t.end("media_drive_reset");
}

// SAVE"MINE",8 of a program of our own to an image on the card, and a LOAD of it
// (programs/serial.s, -D SAVING). Then what is on the card is read there.
enum class SaveWith { NOTHING, RESET_AFTER, RESET_IN_CLOSE, CARD_OUT_IN_SAVE, CARD_OUT_IN_CLOSE };

void drive_save(const char *name, Config c, SaveWith event) {
    c.drive = &fw_drive;
    c.u1401 = &fw_u1401_save;
    enum { OUTCOME = 0x0340, SAVED = 0x0348, AT = 0x3000, LEN = 0x0600 };
    Media t(c);
    const bool out = event == SaveWith::CARD_OUT_IN_SAVE || event == SaveWith::CARD_OUT_IN_CLOSE;
    const auto text = [&](unsigned at) {
        std::string s;
        for (unsigned i = 0; i < 31 && t.m.ram((uint16_t)(at + i)) >= 0x20; i++) {
            s += (char)t.m.ram((uint16_t)(at + i));
        }
        return s;
    };
    std::vector<uint8_t> want = {AT & 0xFF, AT >> 8};
    uint8_t x = 1;
    for (unsigned i = 0; i < LEN; i++, x = (uint8_t)(5 * x + 1)) {
        want.push_back(x ^ (uint8_t)((AT + i) >> 8));
    }
    const auto in_ram = [&] {
        unsigned wrong = 0;
        for (unsigned i = 0; i < LEN; i++) {
            wrong += t.m.ram((uint16_t)(AT + i)) != want[i + 2];
        }
        return wrong == 0;
    };
    check(t.m.boot(4000), "start-up: state %s, error %d", sv_state_name(t.m.sv.state), t.m.sv.error);
    check(t.until(4000, [&] { return !strcmp(media_drive_disk(), "/DISKS/TEST.D64") && fw_drive.file_open(); }), "the SAVE begins");
    t.m.run_ms(300);
    check(media_card_written() == 0 && fw_drive.file_open() && t.m.ram(SAVED) != 0xA5, "in the SAVE, with nothing on the card yet");
    const unsigned resets = fw_drive.resets();
    if (event == SaveWith::CARD_OUT_IN_SAVE) {
        media_card_out();
    } else if (event == SaveWith::CARD_OUT_IN_CLOSE) {
        media_card_out_after(2);
    } else if (event == SaveWith::RESET_IN_CLOSE) {
        const std::function<void()> cycle = t.m.each_cycle;
        bool done = false;
        t.m.each_cycle = [&] {
            cycle();
            if (!done && media_card_written() >= 2) {
                done = true;
                t.m.pulse_reset(20000, 20000);
            }
        };
        check(t.until(9000, [&] { return done; }) && t.m.ram(SAVED) != 0xA5, "a reset while core 0 writes");
        t.m.each_cycle = cycle;
    }
    const auto over = [&] { return t.m.ram(OUTCOME) != 0; };
    check(t.until(12000, over), "the C64 comes to its end");
    printf("  result %02x, SAVE: '%s', LOAD: '%s', %u blocks written\n", t.m.ram(OUTCOME), text(0x0390).c_str(), text(0x0350).c_str(),
           media_card_written());
    if (out) {
        const std::string s = text(0x0390);
        check(s.compare(0, 3, "74,") == 0 || s.compare(0, 3, "25,") == 0, "the C64 hears that the SAVE has failed");
        check(t.m.ram(OUTCOME) == 0xF1 && text(0x0350).compare(0, 3, "62,") == 0, "the file is not in the directory");
    } else {
        // After a reset in the CLOSE the C64 saves again, and the file is there.
        check(text(0x0390).compare(0, 3, event == SaveWith::RESET_IN_CLOSE ? "63," : "00,") == 0, "the status of the SAVE");
        check(t.m.ram(OUTCOME) == 0xA5 && text(0x0350).compare(0, 3, "00,") == 0 && in_ram(), "the same bytes come back");
    }
    if (event == SaveWith::RESET_AFTER) {
        t.m.pulse_reset(20000, 20000);
        check(t.until(1000, [&] { return !over(); }) && t.until(9000, over), "once more after a reset");
        check(t.m.ram(OUTCOME) == 0xA5 && in_ram(), "the same bytes come back after a reset");
    }
    check(fw_drive.resets() == resets + (event == SaveWith::RESET_AFTER || event == SaveWith::RESET_IN_CLOSE), "%u resets",
          fw_drive.resets() - resets);
    check(fw_drive.errors() == 0, "the drive counts %u errors", fw_drive.errors());
    t.end(name);

    // The image on the card: TEST as it was, and MINE whole or not there.
    std::vector<uint8_t> d(200000);
    check(media_card_read("/DISKS/TEST.D64", d.data(), (uint32_t)d.size()) == sizeof(image_card_d64), "the image's size");
    const unsigned dir = 256 * (17 * 21 + 1);
    check(!memcmp(&d[dir + 2], &image_card_d64[dir + 2], 30), "the entry of TEST");
    std::vector<uint8_t> file;
    unsigned blocks = 0;
    if (!memcmp(&d[dir + 32 + 5], "MINE\xA0", 5) && d[dir + 32 + 2] == 0x82) {
        for (unsigned track = d[dir + 32 + 3], sector = d[dir + 32 + 4]; track >= 1 && track <= 17 && blocks < 20; blocks++) {
            const uint8_t *b = &d[256 * ((track - 1) * 21 + sector)];
            file.insert(file.end(), b + 2, b + (b[0] ? 256 : b[1] + 1));
            check(!(d[dir - 256 + 4 * track + 1 + sector / 8] >> (sector % 8) & 1), "%u/%u is free in the BAM", track, sector);
            track = b[0];
            sector = b[1];
        }
    }
    if (out) {
        check(blocks == 0 && !memcmp(&d[dir - 256], &image_card_d64[dir - 256], 512), "the directory and the BAM have changed");
    } else {
        check(file == want && d[dir + 32 + 30] == blocks, "MINE on the card: %u bytes, %u blocks", (unsigned)file.size(), blocks);
    }
}

// The emulated 1541 (#408) with a fast loader of our own: programs/fast.s on the
// C64 and tools/drive1541/test/rom.s in the drive, both with transfers that count
// cycles. It loads a file, writes a sector, and loads from another disk.
enum class FastWith { NOTHING, RESET, AWAY, LAUNCH, HOLD };

void fast_loader(const char *name, Config c, FastWith event) {
    c.drive = &fw_drive;
    c.u1401 = &fw_u1401_fast;
    enum { OUTCOME = 0x0340, STEP = 0x0341, MOVES = 0x0342, TRIES = 0x0343, SENDING = 0x0345, AT = 0xC000, FIRE = 1 << 4, UP = 1 << 0 };
    Media t(c, {{"/roms/1541.bin", image_rom_1541, sizeof(image_rom_1541)},
                {"/DISKS/PART2.D64", image_disk2_d64, sizeof(image_disk2_d64)}});
    const auto step = [&](unsigned n) { return t.m.ram(STEP) >= n || t.m.ram(OUTCOME); };
    const auto in_ram = [&] {
        unsigned differ = 0;
        for (size_t i = 2; i < sizeof(image_part); i++) {
            differ += t.m.ram((uint16_t)(AT + i - 2)) != image_part[i];
        }
        return differ == 0;
    };
    const auto disk_in = [&](const char *path) {
        return t.until(3000, [&] { return !strcmp(media_drive_disk(), path); });
    };
    check(t.m.boot(4000), "start-up: state %s, error %d", sv_state_name(t.m.sv.state), t.m.sv.error);
    t.m.run_ms(5);
    // `drive mode 1541`, then the disk.
    media_drive_mode(true);
    check(t.until(200, fw_drive.runs_1541), "the emulated 1541 runs (%s)", media_drive_waits());
    t.m.run_ms(5);
    const d41_status_t begin = fw_drive.status_1541();
    check(!begin.jam && !begin.motor && begin.half / 2 == 18, "the ROM has started");
    media_drive_image("/DISKS/TEST.D64");
    if (event == FastWith::LAUNCH) {
        // As the launcher: a reset of the C64, which begins at once, and its disk. The
        // drive holds the lines until the disk is there.
        t.m.pulse_reset(20000, 20000);
        t.m.run_ms(1);
        fw_drive.insert_disk();
        t.m.run_ms(2);
        check(!t.m.serial_clk && !t.m.serial_data && !*media_drive_disk(), "the drive waits in reset");
    } else {
        fw_drive.change_disk();
    }
    check(disk_in("/DISKS/TEST.D64"), "the disk: '%s'", media_drive_disk());
    t.m.run_ms(250);
    t.m.joy2 = FIRE;
    const unsigned resets = fw_drive.resets();
    if (event == FastWith::RESET || event == FastWith::HOLD) {
        // In the middle of the second sector of the file.
        check(t.until(6000, [&] { return t.m.ram(AT + 300) == image_part[302]; }), "the LOAD is under way");
        if (event == FastWith::RESET) {
            t.m.drive_looks = 0;
            t.m.drive_away(60000);
            t.m.pulse_reset(20000, 20000);
            t.m.run_ms(1);
            check(fw_drive.resets() == resets + 1 && t.m.ram(OUTCOME) == 0 && t.m.ram(STEP) == 0, "both have reset: %u",
                  fw_drive.resets() - resets);
        } else {
            // `drive mode dos` in the middle of the transfer: it has to wait.
            media_drive_mode(false);
            check(t.until(9000, [&] { return step(1); }) && in_ram(), "the transfer is not cut");
            check(fw_drive.runs_1541() && *media_drive_waits(), "the change waits");
            media_drive_mode(true);
            t.m.run_ms(1);
            check(fw_drive.runs_1541() && !*media_drive_waits(), "and is called off");
        }
    }
    unsigned aways = 0;
    const std::function<void()> cycle = t.m.each_cycle;
    if (event == FastWith::AWAY) {
        // Core 1 falls behind for 20 to 150 us, again and again, while the C64 sends bits that
        // wait for nobody, and moves ATN. The samples have it all, so every bit has to be right.
        // (While the drive sends, it would be too late for the C64, as any drive.)
        t.m.each_cycle = [&, next = uint64_t(0)]() mutable {
            cycle();
            if (t.m.cycles >= next && t.m.ram(SENDING)) {
                const unsigned us = 20 + aways++ * 37 % 131;
                t.m.drive_away(us * 1000);
                next = t.m.cycles + us + 200 + aways * 53 % 400;
            }
        };
    }
    check(t.until(9000, [&] { return step(1); }) && in_ram(), "the file is loaded whole (step %u)", t.m.ram(STEP));
    const unsigned written = media_card_written();
    check(written == 0, "%u blocks written", written);
    check(t.until(9000, [&] { return step(2); }), "the sector is written and comes back (%02x)", t.m.ram(OUTCOME));
    check(t.until(500, [&] { return media_drive_unsaved() == 0; }) && media_card_written() == 1, "it is on the card: %u",
          media_card_written());
    if (event == FastWith::HOLD) {
        // A flash write: nothing of the drive moves, and it goes on afterwards.
        check(t.until(2000, [&] { return step(3); }), "the C64 waits");
        const uint32_t late = fw_drive.status_1541().late;
        fw_drive.hold(true);
        t.m.run_ms(2);
        check(fw_drive.held(), "core 1 stands still");
        const uint32_t at = fw_drive.status_1541().cycles;
        t.m.run_ms(300);
        check(fw_drive.status_1541().cycles == at, "no cycle meanwhile");
        fw_drive.hold(false);
        t.m.run_ms(10);
        const d41_status_t s = fw_drive.status_1541();
        check(!fw_drive.held() && s.cycles - at > 9000 && s.cycles - at < 12000, "%u cycles in 10 ms", s.cycles - at);
        check(s.late == late && s.lost == 0, "it does not run after the lost time");
    }
    check(t.until(2000, [&] { return step(3); }), "the C64 waits for the other disk");
    media_drive_image("/DISKS/PART2.D64");
    fw_drive.change_disk();
    check(disk_in("/DISKS/PART2.D64"), "the other disk: '%s'", media_drive_disk());
    t.m.run_ms(250);
    t.m.joy2 = UP;
    check(t.until(9000, [&] { return t.started(); }), "the program from the other disk (step %u, %02x)", t.m.ram(STEP),
          t.m.ram(OUTCOME));
    t.m.each_cycle = cycle;
    const d41_status_t s = fw_drive.status_1541();
    printf("  %u cycles of the drive, behind %u us at most, %u times late, outputs %u us, %u lost; %u sectors read again, "
           "%u changes of the light barrier\n",
           s.cycles, s.worst, s.late, s.worst_out, s.lost, t.m.ram(TRIES), t.m.ram(MOVES));
    check(in_ram() && t.m.ram(OUTCOME) == 0xA5 && t.m.ram(RESULT) == 0x5A, "it is whole (%02x, %02x)", t.m.ram(OUTCOME),
          t.m.ram(RESULT));
    // After a reset in between, only the second disk's.
    check(t.m.ram(MOVES) == (event == FastWith::RESET || event == FastWith::LAUNCH ? 4 : 8) && !s.jam, "the ROM saw the light barrier change %u times",
          t.m.ram(MOVES));
    if (event == FastWith::RESET) {
        check(s.late == 1 && s.worst < 70 && s.worst_out == 0 && s.lost == 0, "late only by the 60 us away at the reset");
    } else if (event == FastWith::AWAY) {
        check(aways > 200 && s.late > 200 && s.worst >= 140 && s.worst < 160 && s.worst_out >= 20 && s.lost == 0 && t.m.ram(TRIES) == 0,
              "%u times away", aways);
    } else {
        check(t.m.ram(TRIES) == 0 && s.worst <= 4 && s.late == 0 && s.worst_out == 0 && s.lost == 0, "the drive keeps up");
    }
    if (event == FastWith::RESET) {
        // `drive mode dos`: the motor runs, so it waits, until the C64 is reset.
        media_drive_mode(false);
        t.m.run_ms(700);
        check(fw_drive.runs_1541() && strstr(media_drive_waits(), "motor"), "waits: '%s'", media_drive_waits());
        t.m.pulse_reset(20000, 20000);
        t.m.run_ms(2);
        check(!fw_drive.runs_1541() && !*media_drive_waits(), "the DOS runs: '%s'", media_drive_waits());
        check(t.until(1000, [&] { return !fw_drive.changes_disk() && fw_drive.disk_answered(); }) &&
                  !strcmp(media_drive_disk(), "/DISKS/PART2.D64"),
              "with the disk: '%s'", media_drive_disk());
    }
    t.end(name);

    std::vector<uint8_t> want(image_card_d64, image_card_d64 + sizeof(image_card_d64)), d(200000);
    uint8_t x = 1;
    for (unsigned i = 0; i < 256; i++, x = (uint8_t)(5 * x + 1)) {
        want[i] = x;
    }
    d.resize(media_card_read("/DISKS/TEST.D64", d.data(), (uint32_t)d.size()));
    check(d == want, "the image on the card has the sector, and nothing else has changed");
}

// A ~RESET from outside that lasts longer than the soft reset of a program
// start (#368). The C64 stays on. A short one only delays the program; after a
// long one the C64 is at READY and nothing starts by itself.
void reset_held() {
    Media t(Config{});
    if (!t.boot()) {
        return;
    }
    const auto run = [&](const char *path) {
        t.m.ext_reset = true;
        check(media_run(path, false), "run: %s", media_error());
        check(t.until(2000, [&] { return sv_reset_held(&t.m.sv); }), "%s: state %s, error %d", path,
              sv_state_name(t.m.sv.state), t.m.sv.error);
    };
    for (const char *path : {"/GAMES/TEST.PRG", "/TAPES/TEST.TAP"}) {
        run(path);
        check(t.until(3000, [&] { return !strcmp(media_state(), "idle"); }) && !strcmp(media_error(), "RESET HELD LOW"),
              "%s: the run ends (%s, '%s')", path, media_state(), media_error());
        const uint64_t written = t.m.core0_writes;
        t.m.run_ms(300);
        check(sv_reset_held(&t.m.sv) && t.m.sv.out[SV_OUT_POWER_ON], "%s: still on: %s", path, sv_state_name(t.m.sv.state));
        t.m.ext_reset = false;
        bool play = false;
        t.until(3000, [&] { return (play = play || media_sense_low()); });
        check(!play && t.m.core0_writes == written && !t.started(), "%s: something starts by itself", path);
        check(t.m.sv.state == SV_RUNNING && t.on_screen("READY.") && !t.on_screen("LOAD"), "%s: it is at an empty READY.",
              path);
    }
    run("/GAMES/TEST.PRG");
    t.m.run_ms(1000);
    t.m.ext_reset = false;
    check(t.until(6000, [&] { return t.started(); }), "after 1 s the program starts (%s, '%s')", media_state(),
          media_error());
    t.loaded(image_basic_prg, sizeof(image_basic_prg));
    t.end("media_reset_held");
}

// `roms write` on a board that has no ROM images yet: neither in U1401's
// firmware nor in its EEPROM.
const std::vector<media_file_t> rom_files = {{"/ROMS/BASIC.BIN", image_rom_basic, sizeof(image_rom_basic)},
                                             {"/ROMS/KERNAL.BIN", image_rom_kernal, sizeof(image_rom_kernal)},
                                             {"/ROMS/CHAR.BIN", image_rom_char, sizeof(image_rom_char)}};

struct RomsBoard {
    Eeprom eeprom;
    Media t;

    explicit RomsBoard(Config c) : t(with_eeprom(c, this), rom_files) {}
    static Config with_eeprom(Config c, RomsBoard *b) {
        board_eeprom = &b->eeprom;
        c.u1401 = &fw_u1401_stubs;
        return c;
    }
    void refused() {
        t.until(4000, [&] { return t.m.sv.state == SV_FAULT; });
        check(t.m.sv.state == SV_FAULT && t.m.sv.error == SV_ERR_ROM_BASIC, "without images: state %s, error %d",
              sv_state_name(t.m.sv.state), t.m.sv.error);
        check(!t.m.sv.out[SV_OUT_POWER_ON], "and the board is off");
    }
    // The command to its end: the time it took in ms, 0 without an end.
    unsigned write() {
        const uint64_t from = t.m.ns;
        check(media_roms_write(), "roms write: %s", media_roms_result());
        const bool done = t.until(20000, [] { return !strcmp(media_roms_state(), "idle"); });
        const unsigned ms = (unsigned)((t.m.ns - from) / 1000000u);
        printf("  roms write: '%s' after %u ms, %u pages\n", media_roms_result(), ms, eeprom.page_writes);
        return done ? ms : 0;
    }
    void runs(const char *name) {
        check(t.until(6000, [&] { return t.m.sv.state == SV_RUNNING && t.on_screen("READY."); }),
              "READY. on the screen: state %s, error %d", sv_state_name(t.m.sv.state), t.m.sv.error);
        const uint8_t *const rom = t.m.cfg.u1401->rom;
        check(!memcmp(rom, image_rom_basic, 0x2000) && !memcmp(rom + 0x2000, image_rom_kernal, 0x2000) &&
                  !memcmp(rom + 0x4000, image_rom_char, 0x1000), "U1401 serves the images of the card");
        check(media_run("/GAMES/TEST.PRG", false), "run: %s", media_error());
        check(t.until(6000, [&] { return t.started(); }), "a program starts (%s, '%s')", media_state(), media_error());
        t.loaded(image_basic_prg, sizeof(image_basic_prg));
        t.end(name);
    }
};

void roms_write(const char *name, Config c) {
    static RomsBoard b(c);
    b.refused();
    check(b.write() && !strcmp(media_roms_result(), "done, written and read back"), "%s", media_roms_result());
    b.runs(name);
    // The same images again: the EEPROM is spared.
    const unsigned pages = b.eeprom.page_writes;
    check(b.write() && !strcmp(media_roms_result(), "done, the EEPROM already had these images"), "%s", media_roms_result());
    check(b.eeprom.page_writes == pages, "%u more pages written", b.eeprom.page_writes - pages);
    check(b.t.until(6000, [&] { return b.t.m.sv.state == SV_RUNNING; }), "and it starts again");
}

// The board is switched off in the middle of the write.
void roms_write_cut() {
    static RomsBoard b((Config()));
    b.refused();
    check(media_roms_write(), "roms write: %s", media_roms_result());
    check(b.t.until(10000, [&] { return b.eeprom.page_writes == 100; }), "100 pages: '%s'", media_roms_result());
    sv_request_restart(&b.t.m.sv);
    check(b.t.until(100, [] { return !strcmp(media_roms_state(), "idle"); }), "the command ends");
    printf("  roms write: '%s'\n", media_roms_result());
    check(!strncmp(media_roms_result(), "stopped", 7), "and says that it was stopped");
    b.t.m.run_ms(100);
    b.refused();
    check(b.write() && !strcmp(media_roms_result(), "done, written and read back"), "%s", media_roms_result());
    b.runs("roms_write_cut");
}

// No EEPROM on the board: reported, and the C64 stays off.
void roms_write_no_eeprom() {
    static RomsBoard b((Config()));
    board_eeprom = nullptr;
    b.refused();
    check(b.write() && !strcmp(media_roms_result(), "failed: the EEPROM does not answer"), "%s", media_roms_result());
    b.t.m.run_ms(100);
    b.refused();
}

// `firmware write` (#343): a controller's firmware from the SD card, over SWD.
// `chips.c` has their flash.
struct FirmwareBoard {
    struct Files {
        Files() { chips_init(); }
        std::vector<media_file_t> list() const {
            return {{"/FIRMWARE/U1401.BIN", chips_image(0), CHIPS_IMAGE_SIZE},
                    {"/FIRMWARE/CIA1.BIN", chips_image(1), CHIPS_IMAGE_SIZE},
                    {"/FIRMWARE/CIA2.BIN", chips_image(2), CHIPS_IMAGE_SIZE}};
        }
    } files;
    Media t;
    unsigned unit;

    FirmwareBoard(unsigned n, Config c) : t(c, files.list()), unit(n) {
        media_firmware_init(c.f.swd_swap_cias);
        t.m.on_run = [](unsigned u, bool level) { return chips_run(u, level); };
    }
    void refused() {
        t.until(6000, [&] { return t.m.sv.state == SV_FAULT; });
        check(t.m.sv.state == SV_FAULT && t.m.sv.error == (int)(SV_ERR_U1401_READY + unit), "without firmware: state %s, error %d",
              sv_state_name(t.m.sv.state), t.m.sv.error);
        check(!t.m.sv.out[SV_OUT_POWER_ON], "and the board is off");
    }
    void begin() { check(media_firmware_write(unit), "firmware write: %s", media_firmware_result()); }
    void write(const char *want) {
        const uint64_t from = t.m.ns;
        begin();
        check(t.until(30000, [] { return !strcmp(media_firmware_state(), "idle"); }), "the command ends");
        const chips_stats_t s = chips_stats();
        printf("  firmware write: '%s' after %u ms, %u sectors erased, %u rescue resets so far\n", media_firmware_result(),
               (unsigned)((t.m.ns - from) / 1000000u), s.sectors, s.rescues);
        check(!strcmp(media_firmware_result(), want), "%s", media_firmware_result());
    }
    void written() {
        write("done, 85004 bytes written and compared");
        check(chips_good(unit), "the image is in the flash");
    }
    void running() {
        check(t.until(6000, [&] { return t.m.sv.state == SV_RUNNING && t.on_screen("READY."); }),
              "READY. on the screen: state %s, error %d", sv_state_name(t.m.sv.state), t.m.sv.error);
    }
    void program() {
        check(media_run("/GAMES/TEST.PRG", false), "run: %s", media_error());
        check(t.until(6000, [&] { return t.started(); }), "a program starts (%s, '%s')", media_state(), media_error());
        t.loaded(image_basic_prg, sizeof(image_basic_prg));
    }
    void end(const char *name) {
        const chips_stats_t s = chips_stats();
        check(s.violations == 0, "%u violations on SWD, first: %s", s.violations, s.first_violation);
        check(!s.driven, "the supervisor still drives SWDIO");
        for (unsigned u = 0; u < CHIPS; u++) {
            check(u == unit || chips_good(u), "the flash of controller %u has changed", u);
        }
        t.end(name);
    }
};

// A blank controller, and then one whose firmware works.
void firmware_write(const char *name, unsigned unit, Config c) {
    static FirmwareBoard b(unit, c);
    chips_erase(unit);
    b.refused();
    b.written();
    b.running();
    b.written();
    b.running();
    b.program();
    b.end(name);
}

// The board is switched off in the middle of the write.
void firmware_write_cut() {
    static FirmwareBoard b(0, Config());
    b.running();
    b.begin();
    check(b.t.until(10000, [] { return media_firmware_written() >= 10u * 4096u; }), "10 sectors: '%s'", media_firmware_result());
    sv_request_restart(&b.t.m.sv);
    check(b.t.until(200, [] { return !strcmp(media_firmware_state(), "idle"); }), "the command ends");
    printf("  firmware write: '%s'\n", media_firmware_result());
    check(!strncmp(media_firmware_result(), "stopped", 7), "and says that it was stopped");
    check(chips_blank(0), "nothing in the flash that would start");
    b.t.m.run_ms(100);
    b.refused();
    b.written();
    b.running();
    b.program();
    b.end("firmware_write_cut");
}

// The SWD lines of the CIA controllers crossed: the other one is in reset, so
// nobody answers, and neither loses its firmware.
void firmware_write_crossed(Config c) {
    c.f.swd_swap_cias = true;
    static FirmwareBoard b(1, c);
    b.running();
    b.write("failed: SWD error (no answer), nothing written");
    check(chips_good(1), "CIA 1's flash is as it was");
    b.running();
    b.end("");
}

// No answer of U1401 on the I2C bus: the C64 must stay in reset.
void no_sda() {
    Config c;
    c.f.sda_open_u1401 = true;
    Media t(c);
    check(!t.m.boot(4000), "the start-up passes without U1401's answer");
    printf("  state %s, error %d\n", sv_state_name(t.m.sv.state), t.m.sv.error);
    check(t.m.cpu_cycles == 0, "the 6510 does not run");
}

// Wrong bits on the link: sent again, or reported, but no wrong byte runs.
void noise(unsigned every, bool starts) {
    Config c;
    c.f.i2c_noise = every;
    Media t(c);
    if (!t.boot()) {
        return;
    }
    check(media_run("/GAMES/TEST.PRG", false), "run: %s", media_error());
    t.until(6000, [&] { return t.started() || media_stats().failures; });
    const media_stats_t s = media_stats();
    printf("  %u bits turned over; failures %u '%s'\n", t.m.i2c_flipped, s.failures, media_error());
    const size_t sent = t.m.log.find("launch sent");
    const bool again = sent != std::string::npos && t.m.log.compare(t.m.log.find("resends=", sent), 9, "resends=0") != 0;
    check(again || s.failures, "the supervisor noticed a wrong bit in the file");
    check(t.started() == starts && s.failures == !starts, "%s", starts ? "it starts all the same" : "it is given up and reported");
    if (t.started()) {
        t.loaded(image_basic_prg, sizeof(image_basic_prg));
    }
    check_scoreboard(t.m);
}

}  // namespace

void media_scenarios(std::vector<Scenario> &s) {
    Config firmware;
    firmware.cias = CiaKind::FIRMWARE;
    s.push_back({"media_prg", "a .prg from the SD card into RAM", [] { prg("media_prg", Config()); }});
    s.push_back({"media_prg_firmware", "the same with the CIA controllers' firmware and their link",
                 [=] { prg("media_prg_firmware", firmware); }});
    s.push_back({"media_launcher", "the launcher: button, folders, a program", [] { launcher("media_launcher", Config()); }});
    s.push_back({"media_launcher_firmware", "the same with the CIA controllers' firmware",
                 [=] { launcher("media_launcher_firmware", firmware); }});
    s.push_back({"media_tape", "a .tap through the Datasette port", [] { tape("media_tape", Config(), true); }});
    s.push_back({"media_tape_firmware", "the same with the CIA controllers' firmware",
                 [=] { tape("media_tape_firmware", firmware, true); }});
    s.push_back({"media_cold_reset", "the button for 5 s: RAM as after power-on", cold_reset});
    s.push_back({"media_button_cancels", "a short press of the button while a program or a tape starts", button_cancels});
    s.push_back({"media_external_reset", "~RESET pulled from outside while a program or a tape starts", external_reset});
    s.push_back({"media_short_reset", "the same, 20 us long, also during an answer to the launcher", short_reset});
    s.push_back({"media_reset_held", "~RESET held from outside for longer than the reset of a program start", reset_held});
    s.push_back({"roms_write", "a board without ROM images gets them from the SD card, by `roms write`",
                 [] { roms_write("roms_write", Config()); }});
    s.push_back({"roms_write_firmware", "the same with the CIA controllers' firmware",
                 [=] { roms_write("roms_write_firmware", firmware); }});
    s.push_back({"roms_write_cut", "switched off in the middle of the write, then written again", roms_write_cut});
    s.push_back({"fault_roms_no_eeprom", "`roms write` without an EEPROM on the board", roms_write_no_eeprom});
    s.push_back({"firmware_write_u1401", "a blank U1401 gets its firmware from the SD card, by `firmware write`; then once more",
                 [] { firmware_write("firmware_write_u1401", 0, Config()); }});
    s.push_back({"firmware_write_cia1", "the same for CIA 1", [=] { firmware_write("firmware_write_cia1", 1, firmware); }});
    s.push_back({"firmware_write_cia2", "the same for CIA 2", [=] { firmware_write("firmware_write_cia2", 2, firmware); }});
    s.push_back({"firmware_write_cut", "switched off in the middle of the write, then written again", firmware_write_cut});
    s.push_back({"fault_swd_swap", "SWCLK and SWDIO of the two CIA controllers crossed", [=] { firmware_write_crossed(firmware); }});
    s.push_back({"media_drive", "CD: to a .d64 on the SD card, and a LOAD from it", [] { drive_cd("media_drive", Config()); }});
    s.push_back({"media_drive_firmware", "the same with the CIA controllers' firmware",
                 [=] { drive_cd("media_drive_firmware", firmware); }});
    s.push_back({"media_drive_list", "LOAD\"$/DISKS\",8: the folders and images on the SD card", drive_list});
    s.push_back({"media_drive_swap", "a game on two disks, and `drive swap` when it asks for the second one",
                 [] { drive_swap_disks("media_drive_swap", Config(), false, false); }});
    s.push_back({"media_drive_swap_early", "the same in the middle of the LOAD from the first one",
                 [] { drive_swap_disks("media_drive_swap_early", Config(), false, true); }});
    s.push_back({"media_drive_swap_firmware", "with the CIA controllers' firmware, and the swap key from CIA 1",
                 [=] { drive_swap_disks("media_drive_swap_firmware", firmware, true, false); }});
    s.push_back({"media_launch_disk", "a game on two disks from the launcher: its disk is in the drive, then a swap",
                 [] { launch_from_disk("media_launch_disk", Config(), false, true); }});
    s.push_back({"media_launch_disk_firmware", "the same with the CIA controllers' firmware and the swap key",
                 [=] { launch_from_disk("media_launch_disk_firmware", firmware, true, true); }});
    s.push_back({"media_launch_disk_no_card", "the card is pulled out as the game starts: it runs, without the disk",
                 [] { launch_from_disk("media_launch_disk_no_card", Config(), false, false); }});
    s.push_back({"media_drive_reset", "~RESET low for 20 us while the drive is busy with a CD:", drive_reset});
    s.push_back({"media_drive_save", "SAVE to a .d64 on the SD card, LOAD of the file, and again after a reset",
                 [] { drive_save("media_drive_save", Config(), SaveWith::RESET_AFTER); }});
    s.push_back({"media_drive_save_firmware", "SAVE and LOAD with the CIA controllers' firmware",
                 [=] { drive_save("media_drive_save_firmware", firmware, SaveWith::NOTHING); }});
    s.push_back({"media_drive_save_reset", "~RESET low for 20 us while the file goes to the card: it is saved",
                 [] { drive_save("media_drive_save_reset", Config(), SaveWith::RESET_IN_CLOSE); }});
    s.push_back({"media_drive_save_no_card", "the card is pulled out in the middle of the SAVE",
                 [] { drive_save("media_drive_save_no_card", Config(), SaveWith::CARD_OUT_IN_SAVE); }});
    s.push_back({"media_drive_save_card_out", "... and while the file goes to the card",
                 [] { drive_save("media_drive_save_card_out", Config(), SaveWith::CARD_OUT_IN_CLOSE); }});
    s.push_back({"media_drive_1541", "the emulated 1541 with a fast loader: LOAD, a sector written, another disk",
                 [] { fast_loader("media_drive_1541", Config(), FastWith::NOTHING); }});
    s.push_back({"media_drive_1541_firmware", "the same with the CIA controllers' firmware",
                 [=] { fast_loader("media_drive_1541_firmware", firmware, FastWith::NOTHING); }});
    s.push_back({"media_drive_1541_reset", "~RESET low for 20 us in the middle of a fast transfer, and `drive mode dos`",
                 [] { fast_loader("media_drive_1541_reset", Config(), FastWith::RESET); }});
    s.push_back({"media_drive_1541_launch", "its disk from the launcher: the drive waits for it in reset",
                 [] { fast_loader("media_drive_1541_launch", Config(), FastWith::LAUNCH); }});
    s.push_back({"media_drive_1541_hold", "core 1 stands still for a flash write of 300 ms, and `drive mode` during the transfer",
                 [] { fast_loader("media_drive_1541_hold", Config(), FastWith::HOLD); }});
    s.push_back({"media_drive_1541_late", "core 1 falls behind for 20 to 150 us while the C64 sends",
                 [] { fast_loader("media_drive_1541_late", Config(), FastWith::AWAY); }});
    s.push_back({"fault_no_card", "CD: without a card in the slot", [] { drive_cd("", Config(), false); }});
    s.push_back({"fault_sda_open", "SDA not connected at U1401", no_sda});
    s.push_back({"fault_i2c_noise", "a wrong bit in every 700th byte on the I2C bus: sent again", [] { noise(700, true); }});
    s.push_back({"fault_i2c_noise_more", "... in every 200th byte: given up and reported", [] { noise(200, false); }});
    s.push_back({"fault_cass_rd_open", "CASS_RD not connected at CIA 1", [] {
                     Config c;
                     c.f.cass_rd_open = true;
                     tape("", c, false);
                 }});
    s.push_back({"fault_cass_motor_open", "CASS_MOTOR not connected at the supervisor", [] {
                     Config c;
                     c.f.cass_motor_open = true;
                     tape("", c, false);
                 }});
}
