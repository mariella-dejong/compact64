// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Programs from the SD card (#306): the launcher service of the supervisor
// loads them through the I2C link and U1401 into the C64's RAM, the launcher
// lists them, and the Datasette plays them into CIA 1's FLAG. The C64 runs
// programs/os.s, a small stand-in for the KERNAL and BASIC.

#include <stdio.h>
#include <string.h>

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
}

enum { RESULT = 0x0344, TAPEST = 0x02A7 };  // loaded.s, os.s
// Keys, as bit 8 * column + row of the matrix.
enum { KEY_RETURN = 1, KEY_DOWN = 7, KEY_HOME = 51, KEY_LEFT_ARROW = 57 };

namespace {

struct Media {
    Machine m;

    explicit Media(Config c) : m(with_os(c)) {
        m.print_log = verbose;
        static const uint8_t text[] = "NOT A PROGRAM";
        const media_file_t files[] = {{"/GAMES/TEST.PRG", image_basic_prg, sizeof(image_basic_prg)},
                                      {"/README.TXT", text, sizeof(text)},
                                      {"/DISKS/TEST.D64", image_card_d64, sizeof(image_card_d64)}};
        media_init(&m.sv, files, m.cfg.drive ? 3 : 2, image_tape_prg, sizeof(image_tape_prg));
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
        }
        c.u1401 = c.drive ? &fw_u1401_cd : &fw_u1401_os;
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
#if __has_include("drive_card.h")
    s.push_back({"media_drive", "CD: to a .d64 on the SD card, and a LOAD from it", [] { drive_cd("media_drive", Config()); }});
    s.push_back({"media_drive_firmware", "the same with the CIA controllers' firmware",
                 [=] { drive_cd("media_drive_firmware", firmware); }});
    s.push_back({"fault_no_card", "CD: without a card in the slot", [] { drive_cd("", Config(), false); }});
#endif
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
