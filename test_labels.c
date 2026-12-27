#include <assert.h>
#include <stdio.h>
#include "labels.h"

int main(void) {
    char label[8];

    assert(parse_layout_event("activelayout>>at-keyboard,English (US)", label, sizeof label));
    assert(!strcmp(label, "EN"));
    assert(parse_layout_event("activelayout>>xwaykeyz-(virtual)-keyboard,Hebrew", label, sizeof label));
    assert(!strcmp(label, "HE"));
    assert(parse_layout_event("activelayout>>k,German (no dead keys)", label, sizeof label));
    assert(!strcmp(label, "DE"));
    assert(parse_layout_event("activelayout>>k,Thai", label, sizeof label));
    assert(!strcmp(label, "TH"));

    /* other events, malformed lines and injected virtual keyboards are ignored */
    assert(!parse_layout_event("workspace>>2", label, sizeof label));
    assert(!parse_layout_event("activelayout>>nocomma", label, sizeof label));
    assert(!parse_layout_event("activelayout>>k,", label, sizeof label));
    assert(!parse_layout_event("activelayout>>hl-virtual-keyboard-noctalia,English (US)", label, sizeof label));
    assert(!parse_layout_event("activelayout>>vicinae-snippet-virtual-keyboard,English (US)", label, sizeof label));

    puts("labels: ok");
    return 0;
}
