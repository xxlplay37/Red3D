/*
 * Red3D Pass : processus de fond (région mémoire BASE) lancé par Red3D, qui reste actif après sa fermeture
 * et pendant les jeux, jusqu'au redémarrage de la console. Toutes les quelques minutes, il cherche d'autres
 * consoles Red3D en sans-fil local pendant ~15 s (même protocole que l'écran Social, source/social.c) et
 * échange la carte de profil et la liste de 5 posts. Ce qu'il reçoit va dans
 * sdmc:/3ds/reddit3ds/pass_inbox.txt, que Red3D importe à son prochain lancement.
 *
 * Pas d'écran, pas d'APT ni de HID : seuls srv, fs (carte SD), nwm::UDS, mcu::HWC (LED) et ptm:u sont utilisés.
 * Pendant que Red3D est ouvert (fichier pass.lock récent), il ne fait rien : Red3D a besoin d'Internet.
 * Pendant une recherche, la console n'a plus Internet (limite du matériel, comme le jeu local).
 *
 * Veille : le système coupe en principe le sans-fil local (seul le StreetPass de Nintendo, géré par le
 * module wifi lui-même, fonctionne). Rien ne le documente pour un processus homebrew : Red3D Pass essaie
 * quand même et note dans pass.log si la recherche a pu démarrer console fermée (ptm:u, état du couvercle).
 */
#include <3ds.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "social.h"
#include "miistudio.h"

#define DIR        "sdmc:/3ds/reddit3ds"
#define CONFIG     DIR "/config.ini"
#define SOCIAL     DIR "/social.txt"
#define INBOX      DIR "/pass_inbox.txt"
#define LOCK       DIR "/pass.lock"
#define LOG        DIR "/pass.log"
#define GUARD      DIR "/pass.starting" /* posé par Red3D avant le lancement : effacé = démarrage réussi */
#define MS         1000000LL
#define WINDOW_MS  15000

/* Petits tas : la région BASE est partagée avec le système (sinon : plantage au lancement) */
u32 __ctru_heap_size = 0x60000;
u32 __ctru_linear_heap_size = 0x8000;

/*
 * Remplace celui de libctru, qui appelle svcBreak (= écran de crash Luma, console figée) quand la mémoire
 * libre ne suffit pas. Ici : on prend ce qui est disponible (tas réduit de moitié jusqu'à 64 Ko), et s'il
 * n'y a vraiment rien, le processus se termine sans bruit. Pas de tas linéaire (rien ne s'en sert ici).
 */
extern u32 __ctru_heap, __ctru_linear_heap;
extern char *fake_heap_start, *fake_heap_end;
static u32 s_heap_got;

void __system_allocateHeaps(void)
{
    u32 tmp = 0, want = __ctru_heap_size;
    while (want >= 0x10000 &&
           R_FAILED(svcControlMemory(&tmp, OS_HEAP_AREA_BEGIN, 0, want, MEMOP_ALLOC, MEMPERM_READ | MEMPERM_WRITE)))
        want /= 2;
    if (want < 0x10000) svcExitProcess(); /* pas de mémoire : on renonce, sans planter */
    s_heap_got = want;
    __ctru_heap = OS_HEAP_AREA_BEGIN;
    __ctru_heap_size = want;
    __ctru_linear_heap = 0;
    __ctru_linear_heap_size = 0;
    mappableInit(OS_MAP_AREA_BEGIN, OS_MAP_AREA_END);
    fake_heap_start = (char *)__ctru_heap;
    fake_heap_end = fake_heap_start + __ctru_heap_size;
}

/* Processus de fond : pas d'APT (pas une application), pas de HID */
void __appInit(void)
{
    srvInit();
    fsInit();
    archiveMountSdmc();
}

void __appExit(void)
{
    archiveUnmountAll();
    fsExit();
    srvExit();
}

static bool s_ptm;

/* Couvercle fermé (veille, sauf si l'appli au premier plan la refuse) */
static bool lid_closed(void)
{
    u8 open = 1;
    return s_ptm && R_SUCCEEDED(PTMU_GetShellState(&open)) && open == 0;
}

static void plog(const char *msg)
{
    FILE *f = fopen(LOG, "a");
    if (!f) return;
    fprintf(f, "[%llu] %s\n", (unsigned long long)(osGetTime() / 1000), msg);
    fclose(f);
}

/* ------------------------------------------------------------------ */
/* Réglages lus dans config.ini à chaque cycle (modifiables depuis Red3D) */

typedef struct {
    bool on;
    int interval_min, led;
    ProfileCard card;
} PassCfg;

static void read_cfg(PassCfg *c)
{
    memset(c, 0, sizeof(*c));
    c->on = true;
    c->interval_min = 5;
    c->led = 1;
    snprintf(c->card.name, sizeof(c->card.name), "Red3D");
    FILE *f = fopen(CONFIG, "r");
    if (!f) return;
    char line[300];
    while (fgets(line, sizeof(line), f)) {
        line[strcspn(line, "\r\n")] = '\0';
        char *eq = strchr(line, '=');
        if (!eq || line[0] == '#') continue;
        *eq = '\0';
        const char *k = line, *v = eq + 1;
        if (!strcmp(k, "pass")) c->on = !strcmp(v, "on");
        else if (!strcmp(k, "pass_interval")) c->interval_min = atoi(v) > 0 ? atoi(v) : 5;
        else if (!strcmp(k, "social_led")) {
            static const char *L[] = { "off", "blue", "green", "pink", "white", "orange" };
            for (int i = 0; i < 6; i++) if (!strcmp(v, L[i])) c->led = i;
        }
        else if (!strcmp(k, "profile_name") && *v) snprintf(c->card.name, sizeof(c->card.name), "%s", v);
        else if (!strcmp(k, "profile_bio")) snprintf(c->card.bio, sizeof(c->card.bio), "%s", v);
        else if (!strcmp(k, "profile_subs")) snprintf(c->card.subs, sizeof(c->card.subs), "%s", v);
        else if (!strcmp(k, "profile_mii")) {
            const char *bar = strchr(v, '|');
            unsigned a = 0, b = 0, d = 0;
            if (bar && sscanf(bar + 1, "%u,%u,%u", &a, &b, &d) == 3) {
                snprintf(c->card.mii, sizeof(c->card.mii), "%.*s", (int)(bar - v) < 23 ? (int)(bar - v) : 23, v);
                c->card.color = (u8)a;
                c->card.skin = (u8)b;
                c->card.hair = (u8)d;
                c->card.has_mii = true;
                const char *bar2 = strchr(bar + 1, '|'); /* visage (Mii Studio) */
                if (bar2 && mii_studio_valid(bar2 + 1)) snprintf(c->card.face, sizeof(c->card.face), "%s", bar2 + 1);
            }
        }
    }
    fclose(f);
}

/* Ma liste d'échange (lignes « L » de social.txt) */
static int read_list(ShareItem *out, int max)
{
    FILE *f = fopen(SOCIAL, "r");
    if (!f) return 0;
    char line[400];
    int n = 0;
    while (n < max && fgets(line, sizeof(line), f)) {
        line[strcspn(line, "\r\n")] = '\0';
        if (line[0] != 'L' || line[1] != '\t') continue;
        char *fld[6];
        int k = 0;
        fld[k++] = line;
        for (char *p = line; *p && k < 6; p++)
            if (*p == '\t') { *p = '\0'; fld[k++] = p + 1; }
        if (k < 6) continue;
        ShareItem *it = &out[n];
        memset(it, 0, sizeof(*it));
        it->kind = fld[1][0];
        snprintf(it->sub, sizeof(it->sub), "%s", fld[2]);
        if (strcmp(fld[3], "-")) snprintf(it->id, sizeof(it->id), "%s", fld[3]);
        snprintf(it->title, sizeof(it->title), "%s", fld[5]);
        n++;
    }
    fclose(f);
    return n;
}

/* Red3D ouvert : il réécrit pass.lock chaque minute avec l'heure (secondes) */
static bool red3d_running(void)
{
    FILE *f = fopen(LOCK, "r");
    if (!f) return false;
    long long t = 0;
    bool ok = fscanf(f, "%lld", &t) == 1;
    fclose(f);
    return ok && llabs((long long)time(NULL) - t) < 180;
}

/* ------------------------------------------------------------------ */
/* LED de notification                                               */

static bool s_led;

static void led(int color, bool on)
{
    if (!s_led) return;
    static const u8 RGB[6][3] = { { 0, 0, 0 }, { 0x00, 0x60, 0xFF }, { 0x00, 0xFF, 0x30 },
                                  { 0xFF, 0x30, 0xA0 }, { 0xFF, 0xFF, 0xFF }, { 0xFF, 0x70, 0x00 } };
    InfoLedPattern p;
    memset(&p, 0, sizeof(p));
    p.delay = 0x04;
    p.smoothing = 0x30;
    p.loopDelay = 0x00;
    if (on && color > 0 && color < 6)
        for (int i = 0; i < 32; i++) {
            bool lit = (i / 4) % 2 == 0;
            p.redPattern[i] = lit ? RGB[color][0] : 0;
            p.greenPattern[i] = lit ? RGB[color][1] : 0;
            p.bluePattern[i] = lit ? RGB[color][2] : 0;
        }
    MCUHWC_SetInfoLedPattern(&p);
}

/* ------------------------------------------------------------------ */

static void save_received(const ShareItem *items, int n, const ProfileCard *cards, int nc)
{
    FILE *f = fopen(INBOX, "a");
    if (!f) return;
    for (int i = 0; i < nc; i++) {
        const ProfileCard *c = &cards[i];
        fprintf(f, "M\t%s\t%s\t%u,%u,%u,%u\t%s\t%s\t%s\t%s\n", c->name, c->mii, c->color, c->skin, c->hair,
                c->has_mii ? 1u : 0u, c->subs[0] ? c->subs : "-", c->bio[0] ? c->bio : "-", c->console[0] ? c->console : "-",
                mii_studio_valid(c->face) ? c->face : "-");
    }
    for (int i = 0; i < n; i++) {
        const ShareItem *s = &items[i];
        fprintf(f, "R\t%c\t%s\t%s\t%s\t%s\n", s->kind, s->sub, s->id[0] ? s->id : "-", s->from[0] ? s->from : "-", s->title);
    }
    fclose(f);
}

/* Une recherche : ~15 s de sans-fil local, puis retour à la normale */
static int exchange_window(const PassCfg *cfg)
{
    ShareItem list[SHARE_LIST_MAX];
    int nl = read_list(list, SHARE_LIST_MAX);
    social_set_list(list, nl);
    social_set_card(&cfg->card);
    social_set_auto(true);
    bool asleep = lid_closed();
    if (!social_start()) {
        char m[160];
        snprintf(m, sizeof(m), "%s%s", asleep ? "veille : " : "", social_error());
        plog(m);
        return 0;
    }
    if (asleep) plog("veille : recherche lancee console fermee");
    ShareItem in[32];
    ProfileCard cards[8];
    int n = 0, nc = 0;
    u64 end = osGetTime() + WINDOW_MS;
    while (osGetTime() < end) {
        svcSleepThread(250 * MS);
        n += social_take_received(in + n, 32 - n);
        nc += social_take_cards(cards + nc, 8 - nc);
        /* rencontre : on laisse quelques secondes de plus pour finir l'échange */
        if (social_state() == SOC_CONNECTED && end - osGetTime() < 5000) end = osGetTime() + 5000;
        if (end - osGetTime() > 60000) break;
    }
    n += social_take_received(in + n, 32 - n);
    nc += social_take_cards(cards + nc, 8 - nc);
    social_stop();
    if (n || nc) save_received(in, n, cards, nc);
    return n + nc;
}

int main(void)
{
    s_led = R_SUCCEEDED(mcuHwcInit());
    s_ptm = R_SUCCEEDED(ptmuInit());
    remove(GUARD);
    {
        char m[64];
        snprintf(m, sizeof(m), "tas %lu Ko, ptm %d, led %d", (unsigned long)(s_heap_got / 1024), s_ptm, s_led);
        plog(m);
    }
    /* laisse Red3D (qui vient de nous lancer) démarrer et poser pass.lock avant la première recherche */
    svcSleepThread(30000 * MS);
    plog("Red3D Pass demarre");
    bool notified = false;
    u64 led_until = 0;
    for (;;) {
        PassCfg cfg;
        read_cfg(&cfg);
        if (!cfg.on) break; /* désactivé depuis Red3D */
        if (!red3d_running()) {
            int got = exchange_window(&cfg);
            if (got > 0) {
                char m[64];
                snprintf(m, sizeof(m), "%srencontre : %d element(s) recu(s)", lid_closed() ? "veille : " : "", got);
                plog(m);
                led(cfg.led, true);
                led_until = osGetTime() + 8000;
                notified = true;
            }
        }
        /* attente jusqu'au prochain cycle (la LED s'éteint après 8 s) */
        u64 next = osGetTime() + (u64)cfg.interval_min * 60000;
        while (osGetTime() < next) {
            if (notified && osGetTime() > led_until) { led(0, false); notified = false; }
            svcSleepThread(1000 * MS);
        }
    }
    led(0, false);
    if (s_led) mcuHwcExit();
    if (s_ptm) ptmuExit();
    plog("Red3D Pass arrete");
    return 0;
}
