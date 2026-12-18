/*
 * Partage entre consoles en sans-fil local (UDS).
 *
 * Rôles : on cherche un réseau Red3D quelques secondes ; sinon on en crée un pendant une durée au hasard,
 * puis on recommence à chercher (deux consoles finissent ainsi par se trouver).
 * Paquets texte : "R3D1\t<type>\t<kind>\t<sub>\t<id>\t<from>\t<title>"
 *   type D = envoi direct, L = élément de la liste d'échange (renvoyée toutes les 3 s).
 */
#include "social.h"
#include "miistudio.h"

#include <3ds.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MS          1000000LL
#define WLANCOMMID  0x52334433u     /* "R3D3" : identifiant propre à Red3D */
#define CHANNEL     1
#define PASSPHRASE  "Red3D partage v1"
#define MAX_RX      48
#define MAX_OUT     8

static Thread s_thread;
static volatile bool s_stop;
static volatile int s_state = SOC_OFF, s_peers;
static char s_err[96];
static LightLock s_lock;
static bool s_lock_ok;

static ShareItem s_list[SHARE_LIST_MAX];
static int s_nlist;
static ShareItem s_out[MAX_OUT];
static int s_nout;
static ShareItem s_rx[MAX_RX];
static int s_nrx;
static char s_name[32] = "3DS";
static ProfileCard s_card, s_rxcards[8];
static bool s_has_card;
static int s_nrxcards;
static volatile bool s_auto = true; /* liste envoyée automatiquement pendant la connexion */

void social_set_auto(bool on) { s_auto = on; }

int social_state(void) { return s_state; }
int social_peers(void) { return s_peers; }
const char *social_error(void) { return s_err; }

static void lock(void) { if (s_lock_ok) LightLock_Lock(&s_lock); }
static void unlock(void) { if (s_lock_ok) LightLock_Unlock(&s_lock); }

void social_set_list(const ShareItem *items, int n)
{
    lock();
    s_nlist = n < 0 ? 0 : n > SHARE_LIST_MAX ? SHARE_LIST_MAX : n;
    memcpy(s_list, items, (size_t)s_nlist * sizeof(ShareItem));
    unlock();
}

void social_set_card(const ProfileCard *c)
{
    lock();
    s_card = *c;
    s_has_card = true;
    unlock();
}

int social_take_cards(ProfileCard *out, int max)
{
    lock();
    int n = s_nrxcards < max ? s_nrxcards : max;
    memcpy(out, s_rxcards, (size_t)n * sizeof(ProfileCard));
    memmove(s_rxcards, s_rxcards + n, (size_t)(s_nrxcards - n) * sizeof(ProfileCard));
    s_nrxcards -= n;
    unlock();
    return n;
}

bool social_send(const ShareItem *it)
{
    if (s_state != SOC_CONNECTED) return false;
    lock();
    bool ok = s_nout < MAX_OUT;
    if (ok) s_out[s_nout++] = *it;
    unlock();
    return ok;
}

int social_take_received(ShareItem *out, int max)
{
    lock();
    int n = s_nrx < max ? s_nrx : max;
    memcpy(out, s_rx, (size_t)n * sizeof(ShareItem));
    memmove(s_rx, s_rx + n, (size_t)(s_nrx - n) * sizeof(ShareItem));
    s_nrx -= n;
    unlock();
    return n;
}

/* ------------------------------------------------------------------ */
/* Paquets                                                            */

static void clean_field(char *dst, size_t n, const char *src)
{
    size_t k = 0;
    for (; src && *src && k + 1 < n; src++) dst[k++] = (*src == '\t' || *src == '\n' || *src == '\r') ? ' ' : *src;
    dst[k] = '\0';
}

static size_t pack(char *buf, size_t n, char type, const ShareItem *it)
{
    char sub[64], id[16], from[32], title[120];
    clean_field(sub, sizeof(sub), it->sub);
    clean_field(id, sizeof(id), it->id);
    clean_field(from, sizeof(from), s_name);
    clean_field(title, sizeof(title), it->title);
    int l = snprintf(buf, n, "R3D1\t%c\t%c\t%s\t%s\t%s\t%s", type, it->kind, sub, id, from, title);
    return l > 0 ? (size_t)l + 1 : 0;
}

static bool unpack(char *buf, size_t len, ShareItem *it)
{
    if (len < 8) return false;
    buf[len - 1] = '\0';
    char *f[8];
    int k = 0;
    f[k++] = buf;
    for (char *p = buf; *p && k < 8; p++)
        if (*p == '\t') { *p = '\0'; f[k++] = p + 1; }
    if (k < 7 || strcmp(f[0], "R3D1") || (f[2][0] != 'P' && f[2][0] != 'S')) return false;
    memset(it, 0, sizeof(*it));
    it->direct = f[1][0] == 'D';
    it->kind = f[2][0];
    snprintf(it->sub, sizeof(it->sub), "%s", f[3]);
    snprintf(it->id, sizeof(it->id), "%s", f[4]);
    snprintf(it->from, sizeof(it->from), "%s", f[5]);
    snprintf(it->title, sizeof(it->title), "%s", f[6]);
    return it->sub[0] != '\0';
}

/* Carte : "R3D1\tC\t<pseudo>\t<mii>\t<couleur,peau,cheveux,a_un_mii>\t<subs>\t<bio>" */
static void send_card(const ProfileCard *c)
{
    char buf[UDS_DATAFRAME_MAXSIZE], name[32], mii[24], subs[120], bio[96];
    clean_field(name, sizeof(name), c->name);
    clean_field(mii, sizeof(mii), c->mii);
    clean_field(subs, sizeof(subs), c->subs);
    clean_field(bio, sizeof(bio), c->bio);
    /* 8e champ : visage du Mii (ignoré par les anciennes versions, qui le laissent collé à la bio) */
    int l = snprintf(buf, sizeof(buf), "R3D1\tC\t%s\t%s\t%u,%u,%u,%u\t%s\t%s\t%s", name, mii, c->color, c->skin, c->hair,
                     c->has_mii ? 1u : 0u, subs, bio, mii_studio_valid(c->face) ? c->face : "-");
    if (l > 0) udsSendTo(UDS_BROADCAST_NETWORKNODEID, CHANNEL, UDS_SENDFLAG_Default, buf, (size_t)l + 1);
}

static bool unpack_card(char *buf, size_t len, ProfileCard *c)
{
    if (len < 10 || strncmp(buf, "R3D1\tC\t", 7)) return false;
    buf[len - 1] = '\0';
    char *f[7];
    int k = 0;
    f[k++] = buf;
    for (char *p = buf; *p && k < 7; p++)
        if (*p == '\t') { *p = '\0'; f[k++] = p + 1; }
    if (k < 7) return false;
    memset(c, 0, sizeof(*c));
    snprintf(c->name, sizeof(c->name), "%s", f[2]);
    snprintf(c->mii, sizeof(c->mii), "%s", f[3]);
    unsigned a = 0, b = 0, d = 0, m = 0;
    sscanf(f[4], "%u,%u,%u,%u", &a, &b, &d, &m);
    c->color = (u8)(a < 12 ? a : 0);
    c->skin = (u8)(b < 7 ? b : 0);
    c->hair = (u8)(d < 8 ? d : 0);
    c->has_mii = m != 0;
    snprintf(c->subs, sizeof(c->subs), "%s", f[5]);
    snprintf(c->bio, sizeof(c->bio), "%s", f[6]);
    if (k > 7 && mii_studio_valid(f[7])) snprintf(c->face, sizeof(c->face), "%s", f[7]);
    c->met = osGetTime();
    return c->name[0] || c->mii[0];
}

static void send_item(char type, const ShareItem *it)
{
    char buf[UDS_DATAFRAME_MAXSIZE];
    size_t n = pack(buf, sizeof(buf), type, it);
    if (n) udsSendTo(UDS_BROADCAST_NETWORKNODEID, CHANNEL, UDS_SENDFLAG_Default, buf, n);
}

/* Connexion établie : échanges jusqu'à ce que l'autre console parte (ou arrêt) */
static void session(udsBindContext *bind)
{
    s_state = SOC_CONNECTED;
    u64 last_list = 0, alone_since = 0;
    char buf[UDS_DATAFRAME_MAXSIZE];
    while (!s_stop) {
        /* réception */
        size_t got = 0;
        u16 src = 0;
        while (R_SUCCEEDED(udsPullPacket(bind, buf, sizeof(buf), &got, &src)) && got > 0) {
            ProfileCard pc;
            ShareItem it;
            if (got > 7 && !strncmp(buf, "R3D1\tC\t", 7)) {
                if (unpack_card(buf, got, &pc)) {
                    lock();
                    if (s_nrxcards < 8) s_rxcards[s_nrxcards++] = pc;
                    unlock();
                }
            } else if (unpack(buf, got, &it)) {
                lock();
                if (s_nrx < MAX_RX) s_rx[s_nrx++] = it;
                unlock();
            }
            got = 0;
        }
        /* envois directs en attente */
        lock();
        ShareItem out[MAX_OUT];
        int nout = s_nout;
        memcpy(out, s_out, (size_t)nout * sizeof(ShareItem));
        s_nout = 0;
        ShareItem list[SHARE_LIST_MAX];
        int nlist = s_nlist;
        memcpy(list, s_list, (size_t)nlist * sizeof(ShareItem));
        ProfileCard card = s_card;
        bool has_card = s_has_card;
        unlock();
        if (nout > 0 && has_card) send_card(&card); /* envoi manuel : la carte part aussi */
        for (int i = 0; i < nout; i++) send_item('D', &out[i]);
        /* liste d'échange, renvoyée régulièrement (une nouvelle console peut arriver) */
        u64 now = osGetTime();
        if (s_auto && now - last_list > 3000) {
            last_list = now;
            if (has_card) send_card(&card); /* la carte de profil d'abord */
            for (int i = 0; i < nlist; i++) send_item('L', &list[i]);
        }
        /* plus personne en face pendant 5 s : fin de la session */
        udsConnectionStatus st;
        if (R_SUCCEEDED(udsGetConnectionStatus(&st))) {
            s_peers = st.total_nodes > 0 ? st.total_nodes - 1 : 0;
            if (s_peers == 0) {
                if (!alone_since) alone_since = now;
                else if (now - alone_since > 5000) break;
            } else {
                alone_since = 0;
            }
        }
        svcSleepThread(50 * MS);
    }
    s_peers = 0;
}

static void social_thread(void *arg)
{
    (void)arg;
    static u8 scanbuf[0x4000];
    while (!s_stop) {
        /* 1. chercher un réseau Red3D */
        s_state = SOC_SEARCHING;
        bool joined = false;
        for (int tries = 0; tries < 3 && !s_stop && !joined; tries++) {
            udsNetworkScanInfo *nets = NULL;
            size_t total = 0;
            memset(scanbuf, 0, sizeof(scanbuf));
            if (R_SUCCEEDED(udsScanBeacons(scanbuf, sizeof(scanbuf), &nets, &total, WLANCOMMID, 0, NULL, false)) &&
                total > 0) {
                udsBindContext bind;
                if (R_SUCCEEDED(udsConnectNetwork(&nets[0].network, PASSPHRASE, strlen(PASSPHRASE) + 1, &bind,
                                                  UDS_BROADCAST_NETWORKNODEID, UDSCONTYPE_Client, CHANNEL,
                                                  UDS_DEFAULT_RECVBUFSIZE))) {
                    joined = true;
                    session(&bind);
                    udsDisconnectNetwork();
                    udsUnbind(&bind);
                }
            }
            free(nets);
            if (!joined) svcSleepThread(300 * MS);
        }
        if (s_stop) break;
        if (joined) continue;

        /* 2. personne : on crée le réseau pendant 3 à 7 s */
        udsNetworkStruct net;
        udsBindContext bind;
        udsGenerateDefaultNetworkStruct(&net, WLANCOMMID, 0, 4);
        if (R_FAILED(udsCreateNetwork(&net, PASSPHRASE, strlen(PASSPHRASE) + 1, &bind, CHANNEL,
                                      UDS_DEFAULT_RECVBUFSIZE))) {
            svcSleepThread(1000 * MS);
            continue;
        }
        s_state = SOC_HOSTING;
        u64 until = osGetTime() + 3000 + (u64)(rand() % 4000);
        bool met = false;
        while (!s_stop && osGetTime() < until) {
            udsConnectionStatus st;
            if (R_SUCCEEDED(udsGetConnectionStatus(&st)) && st.total_nodes > 1) { met = true; break; }
            svcSleepThread(100 * MS);
        }
        if (met) session(&bind);
        udsDestroyNetwork();
        udsUnbind(&bind);
    }
}

bool social_start(void)
{
    if (s_thread) return true;
    if (!s_lock_ok) { LightLock_Init(&s_lock); s_lock_ok = true; }
    s_err[0] = '\0';
    s_nrx = s_nout = 0;
    s_peers = 0;
    s_state = SOC_STARTING;
    Result r = udsInit(0x3000, NULL);
    if (R_FAILED(r)) {
        snprintf(s_err, sizeof(s_err), "udsInit 0x%08lX", (unsigned long)r);
        s_state = SOC_ERROR;
        return false;
    }
    /* nom de la console (affiché chez les autres) */
    udsNodeInfo ni;
    char name[256];
    if (R_SUCCEEDED(udsGenerateNodeInfo(&ni, NULL)) && R_SUCCEEDED(udsGetNodeInfoUsername(&ni, name)))
        snprintf(s_name, sizeof(s_name), "%.31s", name);
    s_stop = false;
    s32 prio = 0x30;
    svcGetThreadPriority(&prio, CUR_THREAD_HANDLE);
    s_thread = threadCreate(social_thread, NULL, 32 * 1024, prio + 1, -2, false);
    if (!s_thread) {
        udsExit();
        snprintf(s_err, sizeof(s_err), "thread");
        s_state = SOC_ERROR;
        return false;
    }
    return true;
}

void social_stop(void)
{
    if (!s_thread) return;
    s_stop = true;
    threadJoin(s_thread, U64_MAX);
    threadFree(s_thread);
    s_thread = NULL;
    udsExit(); /* la console se reconnecte ensuite à Internet (quelques secondes) */
    s_state = SOC_OFF;
    s_peers = 0;
}
