// Turns a Hyprland socket2 "activelayout" line into the short label shown in the banner.
#pragma once
#include <ctype.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

static bool parse_layout_event(const char *line, char *label, size_t size) {
    static const char prefix[] = "activelayout>>";
    // Languages whose code is not the first two letters of their name.
    static const char *const codes[][2] = {
        {"German", "DE"}, {"Spanish", "ES"}, {"Swedish", "SV"}, {"Polish", "PL"},
        {"Portuguese", "PT"}, {"Japanese", "JA"}, {"Chinese", "ZH"}, {"Ukrainian", "UK"},
    };

    if (strncmp(line, prefix, sizeof prefix - 1))
        return false;
    const char *keyboard = line + sizeof prefix - 1;
    const char *comma    = strchr(keyboard, ',');
    if (!comma || !comma[1])
        return false;
    // Keyboards created by launchers and shells to inject text carry their own layout.
    if (!strncmp(keyboard, "hl-virtual-keyboard", 19) || !strncmp(keyboard, "vicinae", 7))
        return false;

    const char *layout = comma + 1;
    for (size_t i = 0; i < sizeof codes / sizeof *codes; i++)
        if (!strncmp(layout, codes[i][0], strlen(codes[i][0]))) {
            snprintf(label, size, "%s", codes[i][1]);
            return true;
        }
    snprintf(label, size, "%c%c", toupper((unsigned char)layout[0]), toupper((unsigned char)layout[1]));
    return true;
}
