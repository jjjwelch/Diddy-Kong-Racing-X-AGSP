/* testgame.c -- the game's side of the test build (see testsdl.c): where the menus lead. */
#include <stdio.h>
#include <stdlib.h>
#include "dkr_settings.h"
extern int gTestSwaps;
extern int menu_loop(void*, void*, void*, void*, int);
extern int gGameNumPlayers;
static int env(const char* n, int def) { const char* p = getenv(n); return p ? (int) strtol(p, 0, 0) : def; }
int T_menu_loop(void* a, void* b, void* c, void* d, int r) {
    static int gone, set;
    if (!set) { const char* p = getenv("SB_SET"); set = 1; while (p && *p) { int k, v, n = 0; if (sscanf(p, "%d=%d%n", &k, &v, &n) != 2) break; dkr_setting_set(k, v); p += n; if (*p == ',') p++; } }
    int k = menu_loop(a, b, c, d, r);
    if (!gone && getenv("SB_LEVEL") && gTestSwaps >= env("SB_LEVELAT", 30)) { gone = 1; gGameNumPlayers = env("SB_PLAYERS", 1) - 1; return 0x200 | env("SB_LEVEL", 0); }
    return k;
}
