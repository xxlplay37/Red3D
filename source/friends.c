#include "friends.h"
#include "json.h"
#include "miistudio.h"
#include "net.h"

#include <3ds.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define FRIENDS_FILE  "sdmc:/3ds/reddit3ds/amis.txt" /* dernier message lu (pour ne pas le relire) */
#define DEFAULT_RELAY "https://ntfy.sh"
#define POLL_MS       45000
#define MAX_OUT       8
#define MAX_IN        16
#define MAX_EV        8

static Friend s_list[FRIENDS_MAX];
static int s_n;
static u32 s_my_pid;
static char s_err[96];
static char s_relay[128] = DEFAULT_RELAY;

static LightLock s_lock;
static Thread s_thread;
static volatile bool s_quit, s_online, s_started;
static LightEvent s_wake;

typedef struct { u32 pid; char name[32]; char body[400]; } OutMsg;
static OutMsg s_out[MAX_OUT];
static int s_nout;
static ShareItem s_in[MAX_IN];
static u32 s_in_pid[MAX_IN];
static int s_nin;
static FriendEvent s_ev[MAX_EV];
static int s_nev;
static char s_since[32] = "12h"; /* premier lancement : messages des 12 dernières heures */

/* ------------------------------------------------------------------ */

/* Boîte d'un ami : sujet ntfy dérivé de son identifiant (FNV-1a 64 bits) */
static void topic_of(u32 pid, char *out, size_t n)
{
    char seed[48];
    snprintf(seed, sizeof(seed), "Red3D-amis-v1:%lu", (unsigned long)pid);
    u64 h = 0xcbf29ce484222325ULL;
    for (const char *p = seed; *p; p++) { h ^= (u8)*p; h *= 0x100000001b3ULL; }
    snprintf(out, n, "red3d-%016llx", (unsigned long long)h);
}

static void push_event(int type, const char *name, const char *detail)
{
    LightLock_Lock(&s_lock);
    if (s_nev < MAX_EV) {
        FriendEvent *e = &s_ev[s_nev++];
        e->type = type;
        snprintf(e->name, sizeof(e->name), "%s", name ? name : "");
        snprintf(e->detail, sizeof(e->detail), "%s", detail ? detail : "");
    }
    LightLock_Unlock(&s_lock);
}

static void clean_field(char *dst, size_t n, const char *src)
{
    snprintf(dst, n, "%s", src);
    for (char *p = dst; *p; p++)
        if (*p == '\t' || *p == '\n' || *p == '\r') *p = ' ';
}

static void save_since(void)
{
    FILE *f = fopen(FRIENDS_FILE, "w");
    if (!f) return;
    fprintf(f, "# Red3D : dernier message lu sur le relais (partage entre amis 3DS)\nsince=%s\n", s_since);
    fclose(f);
}

static void load_since(void)
{
    FILE *f = fopen(FRIENDS_FILE, "r");
    if (!f) return;
    char line[96];
    while (fgets(line, sizeof(line), f)) {
        line[strcspn(line, "\r\n")] = '\0';
        if (!strncmp(line, "since=", 6) && line[6]) snprintf(s_since, sizeof(s_since), "%.31s", line + 6);
    }
    fclose(f);
}

/* ------------------------------------------------------------------ */
/* Liste d'amis (service frd)                                         */

static void utf16_name(const u16 *in, char *out, size_t n)
{
    u8 tmp[64] = { 0 };
    ssize_t l = utf16_to_utf8(tmp, in, sizeof(tmp) - 1);
    if (l < 0) l = 0;
    tmp[l] = 0;
    clean_field(out, n, (const char *)tmp);
}

static void load_list(void)
{
    static FriendKey keys[FRIENDS_MAX];
    static MiiScreenName names[FRIENDS_MAX];
    static FriendMii miis[FRIENDS_MAX];
    Friend tmp[FRIENDS_MAX];
    int n = 0;
    char err[96] = "";
    u32 my = 0;
    Result r = frdInit(true);
    if (R_FAILED(r)) {
        snprintf(err, sizeof(err), "frd 0x%08lX", (unsigned long)r);
    } else {
        FriendKey me;
        if (R_SUCCEEDED(FRD_GetMyFriendKey(&me))) my = me.principalId;
        u32 num = 0;
        r = FRD_GetFriendKeyList(keys, &num, 0, FRIENDS_MAX);
        if (R_FAILED(r)) {
            snprintf(err, sizeof(err), "liste 0x%08lX", (unsigned long)r);
        } else if (num > 0) {
            if (num > FRIENDS_MAX) num = FRIENDS_MAX;
            memset(names, 0, sizeof(names));
            bool have_names = R_SUCCEEDED(FRD_GetMiiScreenName(names, num, NULL, 0, keys, num, false, false));
            bool have_miis = R_SUCCEEDED(FRD_GetFriendMii(miis, keys, num));
            for (u32 i = 0; i < num; i++) {
                if (!keys[i].principalId) continue;
                Friend *f = &tmp[n++];
                memset(f, 0, sizeof(*f));
                f->pid = keys[i].principalId;
                if (have_names) utf16_name(names[i], f->name, sizeof(f->name));
                if (!f->name[0]) snprintf(f->name, sizeof(f->name), "%lu", (unsigned long)f->pid);
                if (have_miis) mii_studio_from_3ds((const u8 *)&miis[i].miiData, f->face);
            }
        }
        frdExit();
    }
    LightLock_Lock(&s_lock);
    memcpy(s_list, tmp, sizeof(Friend) * (size_t)n);
    s_n = n;
    s_my_pid = my;
    snprintf(s_err, sizeof(s_err), "%s", err);
    if (!err[0] && !my) snprintf(s_err, sizeof(s_err), "%s", "no friend account");
    LightLock_Unlock(&s_lock);
}

/* ------------------------------------------------------------------ */
/* Messages : "R3F1\t<pid de l'expéditeur>\t<pseudo>\t<P|S>\t<sub>\t<id ou ->\t<titre>"                  */

static bool parse_msg(char *m, ShareItem *it, u32 *from_pid, char *from_name, size_t fn)
{
    char *f[7];
    int k = 0;
    f[k++] = m;
    for (char *p = m; *p && k < 7; p++)
        if (*p == '\t') { *p = '\0'; f[k++] = p + 1; }
    if (k < 7 || strcmp(f[0], "R3F1") || (f[3][0] != 'P' && f[3][0] != 'S' && f[3][0] != 'T') || !f[4][0]) return false;
    memset(it, 0, sizeof(*it));
    *from_pid = (u32)strtoul(f[1], NULL, 10);
    snprintf(from_name, fn, "%s", f[2]);
    it->kind = f[3][0];
    snprintf(it->sub, sizeof(it->sub), "%s", f[4]);
    if (strcmp(f[5], "-")) snprintf(it->id, sizeof(it->id), "%s", f[5]);
    snprintf(it->title, sizeof(it->title), "%s", f[6]);
    it->direct = true;
    return true;
}

/* Lecture de ma boîte : une ligne JSON par message (champ "message") */
static void poll_inbox(NetConn *c)
{
    LightLock_Lock(&s_lock);
    u32 my = s_my_pid;
    LightLock_Unlock(&s_lock);
    if (!my) return;
    char topic[40], url[256];
    topic_of(my, topic, sizeof(topic));
    snprintf(url, sizeof(url), "%s/%s/json?poll=1&since=%s", s_relay, topic, s_since);
    Buf b = { 0 };
    long status = 0;
    char err[96] = "";
    if (http_request(c, url, NULL, NULL, NULL, "application/x-ndjson", 256 * 1024, &b, &status, err, sizeof(err)) != 0 ||
        status != 200) {
        if (!err[0]) snprintf(err, sizeof(err), "HTTP %ld", status);
        push_event(FEV_POLL_FAILED, NULL, err);
        buf_free(&b);
        return;
    }
    char *data = b.data;
    bool moved = false;
    for (char *line = data; line && *line;) {
        char *nl = strchr(line, '\n');
        if (nl) *nl = '\0';
        JVal *v = json_parse(line);
        if (v) {
            const char *ev = json_str(v, "event", ""), *id = json_str(v, "id", "");
            if (!strcmp(ev, "message")) {
                char msg[600];
                snprintf(msg, sizeof(msg), "%s", json_str(v, "message", ""));
                ShareItem it;
                u32 from = 0;
                char from_name[32];
                if (parse_msg(msg, &it, &from, from_name, sizeof(from_name))) {
                    /* seulement d'un ami de ma liste ; son pseudo vient de ma liste */
                    LightLock_Lock(&s_lock);
                    int fi = -1;
                    for (int i = 0; i < s_n; i++)
                        if (s_list[i].pid == from) { fi = i; break; }
                    if (fi >= 0 && s_nin < MAX_IN) {
                        snprintf(it.from, sizeof(it.from), "%s", s_list[fi].name);
                        s_in_pid[s_nin] = from;
                        s_in[s_nin++] = it;
                    }
                    LightLock_Unlock(&s_lock);
                }
            }
            if (id[0]) { snprintf(s_since, sizeof(s_since), "%.31s", id); moved = true; }
            json_free(v);
        }
        line = nl ? nl + 1 : NULL;
    }
    buf_free(&b);
    if (moved) save_since();
}

static void send_one(NetConn *c, const OutMsg *m)
{
    char topic[40], url[256], err[96] = "";
    topic_of(m->pid, topic, sizeof(topic));
    snprintf(url, sizeof(url), "%s/%s", s_relay, topic);
    Buf b = { 0 };
    long status = 0;
    int rc = http_request(c, url, NULL, NULL, m->body, NULL, 16 * 1024, &b, &status, err, sizeof(err));
    buf_free(&b);
    if (rc == 0 && status == 200) push_event(FEV_SENT, m->name, NULL);
    else {
        if (!err[0]) snprintf(err, sizeof(err), "HTTP %ld", status);
        push_event(FEV_SEND_FAILED, m->name, err);
    }
}

static void worker(void *arg)
{
    (void)arg;
    NetConn *c = net_conn_new(&s_quit);
    u64 next_poll = 0;
    while (!s_quit) {
        if (s_online && c) {
            for (;;) { /* envois en attente */
                OutMsg m;
                LightLock_Lock(&s_lock);
                bool have = s_nout > 0;
                if (have) {
                    m = s_out[0];
                    memmove(s_out, s_out + 1, sizeof(OutMsg) * (size_t)(s_nout - 1));
                    s_nout--;
                }
                LightLock_Unlock(&s_lock);
                if (!have || s_quit) break;
                send_one(c, &m);
            }
            if (!s_quit && osGetTime() >= next_poll) {
                poll_inbox(c);
                next_poll = osGetTime() + POLL_MS;
            }
        }
        LightEvent_WaitTimeout(&s_wake, 1000000000LL); /* 1 s, ou plus tôt si un envoi arrive */
    }
    if (c) net_conn_free(c);
}

/* ------------------------------------------------------------------ */

void friends_init(const char *relay)
{
    if (s_started) return;
    LightLock_Init(&s_lock);
    LightEvent_Init(&s_wake, RESET_ONESHOT);
    if (relay && !strncmp(relay, "http", 4)) {
        snprintf(s_relay, sizeof(s_relay), "%s", relay);
        size_t l = strlen(s_relay);
        while (l && s_relay[l - 1] == '/') s_relay[--l] = '\0';
    }
    load_since();
    load_list();
    s_quit = false;
    s32 prio = 0x30;
    svcGetThreadPriority(&prio, CUR_THREAD_HANDLE);
    s_thread = threadCreate(worker, NULL, 32 * 1024, prio + 2, -2, false);
    s_started = s_thread != NULL;
}

void friends_exit(void)
{
    if (!s_started) return;
    s_quit = true;
    LightEvent_Signal(&s_wake);
    threadJoin(s_thread, U64_MAX);
    threadFree(s_thread);
    s_thread = NULL;
    s_started = false;
}

void friends_reload(void)
{
    if (s_started) load_list();
}

void friends_set_online(bool on)
{
    if (on && !s_online && s_started) LightEvent_Signal(&s_wake);
    s_online = on;
}

/* ------------------------------------------------------------------ */
/* Discussions                                                        */

#define CHAT_FILE "sdmc:/3ds/reddit3ds/amis_chat.txt"
static ChatMsg s_chat[CHAT_MAX];
static int s_nchat;
static bool s_chat_loaded;

static void chat_save(void)
{
    FILE *f = fopen(CHAT_FILE, "w");
    if (!f) return;
    fprintf(f, "# Red3D : discussions avec les amis 3DS (ami, moi, non lu, heure, type, sub, id, texte)\n");
    for (int i = 0; i < s_nchat; i++) {
        const ChatMsg *m = &s_chat[i];
        fprintf(f, "M\t%lu\t%d\t%d\t%lu\t%c\t%s\t%s\t%s\n", (unsigned long)m->pid, m->mine, m->unread,
                (unsigned long)m->time, m->kind, m->sub[0] ? m->sub : "-", m->id[0] ? m->id : "-", m->text);
    }
    fclose(f);
}

static void chat_load(void)
{
    s_chat_loaded = true;
    FILE *f = fopen(CHAT_FILE, "r");
    if (!f) return;
    char line[400];
    while (s_nchat < CHAT_MAX && fgets(line, sizeof(line), f)) {
        line[strcspn(line, "\r\n")] = '\0';
        char *fl[9];
        int k = 0;
        fl[k++] = line;
        for (char *p = line; *p && k < 9; p++)
            if (*p == '\t') { *p = '\0'; fl[k++] = p + 1; }
        if (k < 9 || strcmp(fl[0], "M")) continue;
        ChatMsg *m = &s_chat[s_nchat++];
        memset(m, 0, sizeof(*m));
        m->pid = (u32)strtoul(fl[1], NULL, 10);
        m->mine = atoi(fl[2]) != 0;
        m->unread = atoi(fl[3]) != 0;
        m->time = (u32)strtoul(fl[4], NULL, 10);
        m->kind = fl[5][0];
        if (strcmp(fl[6], "-")) snprintf(m->sub, sizeof(m->sub), "%s", fl[6]);
        if (strcmp(fl[7], "-")) snprintf(m->id, sizeof(m->id), "%s", fl[7]);
        snprintf(m->text, sizeof(m->text), "%s", fl[8]);
    }
    fclose(f);
}

static void chat_add(u32 pid, bool mine, const ShareItem *it)
{
    if (!s_chat_loaded) chat_load();
    if (s_nchat == CHAT_MAX) { memmove(s_chat, s_chat + 1, sizeof(ChatMsg) * (CHAT_MAX - 1)); s_nchat--; }
    ChatMsg *m = &s_chat[s_nchat++];
    memset(m, 0, sizeof(*m));
    m->pid = pid;
    m->mine = mine;
    m->unread = !mine;
    m->time = (u32)time(NULL);
    m->kind = it->kind;
    if (it->kind != 'T') {
        snprintf(m->sub, sizeof(m->sub), "%s", it->sub);
        snprintf(m->id, sizeof(m->id), "%s", it->id);
    }
    clean_field(m->text, sizeof(m->text), it->title);
    chat_save();
}

int chat_count(void)
{
    if (!s_chat_loaded) chat_load();
    return s_nchat;
}

const ChatMsg *chat_at(int i) { return (i >= 0 && i < s_nchat) ? &s_chat[i] : NULL; }

int chat_unread(u32 pid)
{
    if (!s_chat_loaded) chat_load();
    int n = 0;
    for (int i = 0; i < s_nchat; i++)
        if (s_chat[i].unread && (!pid || s_chat[i].pid == pid)) n++;
    return n;
}

void chat_mark_read(u32 pid)
{
    bool changed = false;
    for (int i = 0; i < s_nchat; i++)
        if (s_chat[i].unread && s_chat[i].pid == pid) { s_chat[i].unread = false; changed = true; }
    if (changed) chat_save();
}

int friends_find(u32 pid)
{
    for (int i = 0; i < s_n; i++)
        if (s_list[i].pid == pid) return i;
    return -1;
}

int friends_count(void) { return s_n; }

const Friend *friends_get(int i) { return (i >= 0 && i < s_n) ? &s_list[i] : NULL; }
const char *friends_error(void) { return s_err; }

bool friends_send(int i, const ShareItem *it, const char *from_name)
{
    if (!s_started || i < 0 || i >= s_n || !s_my_pid) return false;
    char name[32], sub[64], title[120];
    clean_field(name, sizeof(name), from_name && *from_name ? from_name : "Red3D");
    clean_field(sub, sizeof(sub), it->sub);
    clean_field(title, sizeof(title), it->title);
    LightLock_Lock(&s_lock);
    bool ok = s_nout < MAX_OUT;
    if (ok) {
        OutMsg *m = &s_out[s_nout++];
        m->pid = s_list[i].pid;
        snprintf(m->name, sizeof(m->name), "%s", s_list[i].name);
        char kind = it->kind == 'S' || it->kind == 'T' ? it->kind : 'P';
        snprintf(m->body, sizeof(m->body), "R3F1\t%lu\t%s\t%c\t%s\t%s\t%s", (unsigned long)s_my_pid, name, kind,
                 kind == 'T' || !sub[0] ? "-" : sub, it->id[0] ? it->id : "-", title);
    }
    u32 pid = s_list[i].pid;
    LightLock_Unlock(&s_lock);
    if (ok) {
        LightEvent_Signal(&s_wake);
        chat_add(pid, true, it);
    }
    return ok;
}

bool friends_send_text(int i, const char *text, const char *from_name)
{
    if (!text || !*text) return false;
    ShareItem it;
    memset(&it, 0, sizeof(it));
    it.kind = 'T';
    snprintf(it.title, sizeof(it.title), "%s", text);
    return friends_send(i, &it, from_name);
}

int friends_take_received(ShareItem *out, u32 *pids, int max)
{
    if (!s_started) return 0;
    LightLock_Lock(&s_lock);
    int n = s_nin < max ? s_nin : max;
    memcpy(out, s_in, sizeof(ShareItem) * (size_t)n);
    memcpy(pids, s_in_pid, sizeof(u32) * (size_t)n);
    memmove(s_in, s_in + n, sizeof(ShareItem) * (size_t)(s_nin - n));
    memmove(s_in_pid, s_in_pid + n, sizeof(u32) * (size_t)(s_nin - n));
    s_nin -= n;
    LightLock_Unlock(&s_lock);
    for (int k = 0; k < n; k++) chat_add(pids[k], false, &out[k]); /* thread principal */
    return n;
}

int friends_take_events(FriendEvent *out, int max)
{
    if (!s_started) return 0;
    LightLock_Lock(&s_lock);
    int n = s_nev < max ? s_nev : max;
    memcpy(out, s_ev, sizeof(FriendEvent) * (size_t)n);
    memmove(s_ev, s_ev + n, sizeof(FriendEvent) * (size_t)(s_nev - n));
    s_nev -= n;
    LightLock_Unlock(&s_lock);
    return n;
}
