// SPDX-License-Identifier: GPL-3.0-or-later
// The parser rule `expr => name` read the name through a pointer into a string
// that was already destroyed. Only AddressSanitizer sees that read, so this
// test is built with it, together with the parser.
#include <libintl.h>
#include <unistd.h>
#include "config.h"
#include "gen.h"
#include "plot.h"
#include "rpn.h"
#include "usual.h"

#include <cstdio>
#include <string>

int main() {
    giac::context ctx;
    unsigned failures = 0;
    // A short name lives inside the string object, a long one on the heap.
    struct Case { const char* text; const giac::unary_function_ptr* result; };
    for (const Case& c : {Case{"1000=>_m", giac::at_convert}, Case{"3=>_km", giac::at_convert},
                          Case{"2=>a_name_longer_than_a_short_string", giac::at_sto},
                          Case{"4=>x", giac::at_sto}}) {
        const giac::gen parsed(std::string(c.text), &ctx);
        const bool right = parsed.is_symb_of_sommet(c.result);
        std::printf("%s|%s\n", right ? "OK" : "FAIL", c.text);
        failures += !right;
    }
    return failures ? 1 : 0;
}
