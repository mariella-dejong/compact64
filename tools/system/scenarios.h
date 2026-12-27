// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// What main.cpp gives to files with more scenarios (#306).

#ifndef SYSTEM_SCENARIOS_H
#define SYSTEM_SCENARIOS_H

#include <functional>
#include <string>
#include <vector>

#include "machine.h"

struct Scenario {
    std::string name, what;
    std::function<void()> run;
};

extern bool verbose;
void check(bool ok, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
void save_picture(const Machine &m, const char *name);
void print_coverage(const Machine &m);
void check_scoreboard(const Machine &m);

// media_scenarios.cpp, with firmware sources that have the launcher.
void media_scenarios(std::vector<Scenario> &s);

#endif
