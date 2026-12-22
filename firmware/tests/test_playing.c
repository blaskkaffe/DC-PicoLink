/* which game runs, from openMenu's LASTDISC.TXT (playing_model.h) */
#include <stdio.h>
#include "../playing_model.h"
static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)
int main(void) {
    char s[16], t[12]; int sl;
    CHECK(play_parse("HDR-0000-2\r\n", 12, s, &sl) && !strcmp(s, "HDR-0000") && sl == 2);
    CHECK(play_parse("T-1234N", 7, s, &sl) && !strcmp(s, "T-1234N") && sl == 1);
    CHECK(!play_parse("", 0, s, &sl) && !play_parse("../X-1", 6, s, &sl) && !play_parse("A\"B", 3, s, &sl) && !play_parse("0123456789ABCDEFG", 17, s, &sl));
    play_t p = { 0 };
    CHECK(play_file(&p, "MK-51000-1", 10, 5) && !strcmp(p.serial, "MK-51000"));   /* the box restarted during a game */
    CHECK(!play_file(&p, "", 0, 7) && !p.serial[0]);                              /* back in openMenu: removed */
    CHECK(play_file(&p, "MK-51000-1", 10, 9));
    play_off(&p, 9); play_off(&p, 9);
    CHECK(!p.serial[0] && !play_file(&p, "MK-51000-1", 10, 9));                   /* switched off: the file stays, the game does not */
    CHECK(play_file(&p, "MK-51000-1", 10, 12) && play_file(&p, "MK-51000-1", 10, 12));   /* the same game started again */
    CHECK(play_is_slot("SLOT1.VMU") && play_is_slot("slot5.vmu") && !play_is_slot("SLOT6.VMU") && !play_is_slot("SLOT1.VMUX") && !play_is_slot("TITLE.TXT"));
    play_title(t, sizeof t, "A \"B\"\\ game name\n", 17); CHECK(!strcmp(t, "A  B   game"));
    play_title(t, sizeof t, "X  \r\nY", 6); CHECK(!strcmp(t, "X"));
    if (!fails) printf("playing: all ok (serial and slot, over when the console was off, the same game again)\n");
    return fails != 0;
}
