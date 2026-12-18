/*
 * Reddit3DS — client Reddit en lecture seule pour Nintendo 3DS.
 *
 * Écrans :
 *   Fil        haut : cartes des posts (miniatures)     bas : aperçu + barre d'actions
 *   Post       haut : titre, image, texte                bas : commentaires (tactile)
 *   Image      haut : visionneuse zoomable               bas : commandes
 *   Recherche  haut : subreddits trouvés                 bas : détails
 *   Paramètres haut : liste des réglages                 bas : description + boutons
 *
 * Le réseau tourne dans des threads (job.c, image.c) : l'interface reste animée.
 */
#include <3ds.h>
#include <citro2d.h>

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

#include "audio.h"
#include "qrcodegen.h"
#include "social.h"
#include "miistudio.h"
#include "friends.h"
#include "image.h"
#include "job.h"
#include "net.h"
#include "reddit.h"
#include "settings.h"
#include "ui.h"
#include "video.h"

u32 __stacksize__ = 0x40000;

#define APP_VERSION "2.1"
#ifndef BUILD_STAMP
#define BUILD_STAMP "dev"
#endif

#define TOP_W   400.0f
#define BOT_W   320.0f
#define SCR_H   240.0f
#define HEAD_H  26.0f
#define TOOL_H  36.0f
#define TOOL_Y  (SCR_H - TOOL_H)

#define CARD_X  6.0f
#define CARD_W  388.0f
#define PAD     8.0f
/* Disposition du fil (paramètres « Disposition » et « Miniatures ») : voir apply_layout() */
static float g_thumb = 64.0f, g_title_sc = 0.5f;
static int   g_title_lines = 4;
#define THUMB g_thumb
#define BODY_IMG_H 168.0f
#define ZOOM_MAX    8.0f   /* zoom maximal (images et vidéos) */
#define SLIDER_SNAP 0.06f  /* curseur 3D : le curseur n'atteint presque jamais exactement 0 ou 1 */

typedef enum { SCR_FEED, SCR_POST, SCR_IMAGE, SCR_SEARCH, SCR_SETTINGS, SCR_VIDEO, SCR_SERVERS, SCR_QR, SCR_MENU,
               SCR_SOCIAL, SCR_LINKS, SCR_FRIENDS, SCR_CHAT } Screen;

typedef enum {
    ACT_NONE, ACT_SEARCH, ACT_SORT_NEXT, ACT_SORT_PREV, ACT_REFRESH, ACT_OPEN, ACT_BACK,
    ACT_VIEW, ACT_ZOOM_IN, ACT_ZOOM_OUT, ACT_ZOOM_RESET, ACT_SETTINGS,
    ACT_SET_PREV, ACT_SET_NEXT, ACT_SET_ACTIVATE, ACT_TRANSLATE, ACT_VIDEO_PLAY, ACT_VOL_UP, ACT_VOL_DOWN,
    ACT_SEEK_BACK, ACT_SEEK_FWD, ACT_SRV_TEST, ACT_SRV_USE, ACT_SRV_AUTO, ACT_SUBSCRIBE, ACT_BROWSER, ACT_MENU, ACT_SOC_SEND, ACT_SOC_CLEAR, ACT_APP, ACT_CHAT_WRITE,
} Action;

static const char *SORTS[] = { "hot", "new", "top", "rising" };
#define NSORTS 4

static const char *sort_label(int s)
{
    switch (s) {
    case 0:  return TR("Populaires", "Hot");
    case 1:  return TR("Nouveaux", "New");
    case 2:  return TR("Top 24 h", "Top 24 h");
    default: return TR("En hausse", "Rising");
    }
}

static C3D_RenderTarget *g_top, *g_bot;
static bool g_new3ds; /* New 3DS : C-Stick, ZL / ZR */
static C3D_RenderTarget *g_top_l, *g_top_r; /* écran du haut : œil gauche / droit (relief) */
static float g_d_bar, g_d_media;          /* plans du relief pour l'image en cours (0 = à plat) */
static Screen g_screen = SCR_FEED;
static Action g_act = ACT_NONE;
static bool   g_online;

static char g_sub[200]; /* "" = fil d'accueil ; sinon un subreddit, « user:NOM » ou « search:tri|période|sub|requête » */
static int  g_sort;
static char g_source[96];

/* Requêtes */
static Job  g_pending, g_running;
static bool g_has_pending;

/* Fil */
typedef struct { Doc title; float y, h; } Card;
static Feed  g_feed;
static Card *g_cards;
static int   g_ncards;
static float g_feed_h, g_scroll, g_scroll_to;
static int   g_sel, g_sel_stable;
static Doc   g_info, g_status_doc;
static int   g_info_for = -2;
static char  g_status[256];
static u32   g_more_retry; /* frame avant laquelle on ne relance pas « charger plus » */

/* Accueil : rangée « abonnements + suggestions » au-dessus des posts (g_sel == -1 quand elle est sélectionnée) */
#define STRIP_H 30.0f
static char  g_chips[MAX_SUBS + NSUGGEST][64];
static int   g_nchips, g_nchip_subs, g_chip_sel;
static float g_chip_scroll, g_chip_to;

/* Post */
static int   g_post;
static char  g_post_id[16];
static char  g_reveal_id[16]; /* post NSFW dont l'image a été dévoilée */
static Comments g_comments;
static char  g_com_err[256];
static Doc   g_body, g_com;
static float g_body_img_y = -1, g_body_scroll, g_body_to;
static float g_com_scroll, g_com_to, g_com_vel;
static int   g_com_sel;
static int   g_com_shown; /* commentaires affichés (chargement progressif) */
static int   g_vid_tab;   /* écran vidéo, bas : 0 contrôles, 1 commentaires */
#define VTAB_H 24.0f      /* hauteur de la barre d'onglets (écran vidéo) */
static int  *g_com_depth;
static float *g_com_media_y;  /* position (dans g_com) de la vignette du commentaire i, < 0 si aucune */
#define CM_MEDIA_H 96.0f
#define CM_MEDIA_W 170.0f
/* Zones touchables de la liste des commentaires (relevées au dessin de l'image précédente) */
enum { HIT_MEDIA, HIT_LINK, HIT_MORE };
typedef struct { float x, y, w, h; int idx, what; } Hit;
static Hit g_hits[48];
static int g_nhits;

/* Image */
static char  g_view_url[600];
static float g_zoom = 1, g_pan_x, g_pan_y;
static Screen g_view_back = SCR_POST;
static Screen g_video_back = SCR_POST;
/* Recherche (onglet Subs) */
enum { SC_GOTO, SC_RESULT, SC_SUB, SC_RECENT, SC_SUGGEST, SC_POSTQ, SC_USERQ };
/* Onglet Subs : mode de recherche et filtres des posts */
enum { SM_SUBS, SM_POSTS, SM_USER, SM_COUNT };
static int  g_smode, g_ssort, g_stime;
static bool g_sin_sub;            /* posts : seulement dans le subreddit ouvert */
static char g_ssub_ctx[64];       /* subreddit ouvert quand l'onglet a été ouvert */
static const char *SSORT_KEYS[] = { "relevance", "new", "top", "comments" };
static const char *STIME_KEYS[] = { "all", "year", "month", "week", "day" };
static void search_open_target(void);
static void social_notify(const char *msg);
static void pocket_setup(void);
static void services_release(void);
static void pass_apply(void);
static void friends_send_current(void);
static void chat_open_current(void);
static void chat_write(void);
static void open_friends(const ShareItem *it);
static Screen g_fr_back; /* écran Amis 3DS : retour */
typedef struct { Doc desc; float y, h; int kind, idx; const char *section; } SubCard;
static char   g_query[96];
static char   g_last_q[96];   /* dernière requête envoyée */
static bool   g_q_dirty;      /* saisie modifiée, recherche automatique en attente */
static u32    g_q_changed;
static SubList g_subs;
static SubCard *g_scards;
static int    g_nscards;
static float  g_s_scroll, g_s_to, g_s_h;
static int    g_s_sel;
static char   g_s_err[256];
static char   g_recent[10][64];
static int    g_nrecent;

/* Paramètres */
enum { SET_UI_LANG, SET_CONTENT, SET_HOME, SET_SUGGEST, SET_SORT, SET_START, SET_NSFW, SET_IMAGES, SET_IMGQ, SET_TEXT, SET_THEME, SET_DENSITY, SET_THUMBS, SET_BUTTONS, SET_LR, SET_SLIDER, SET_SFX, SET_SFXPACK, SET_MUSIC, SET_MUSICVOL, SET_STEREO, SET_STEREO_PARTS, SET_STEREO_DEPTH, SET_STEREO_SLIDER, SET_CVD, SET_CONTRAST, SET_MOTION, SET_HDIMG, SET_POSTSCROLL, SET_LINKS, SET_SOCAUTO, SET_LED, SET_NOTIF, SET_PROF_MII, SET_PROF_NAME, SET_PROF_BIO, SET_PROF_SUBS, SET_PASS,
       SET_PASS_INT, SET_PASS_SLEEP, SET_FONT, SET_THEME_EXPORT, SET_FRIENDS, SET_TRANSLATE,
       SET_VIDEO, SET_VMODE, SET_COMBATCH, SET_SOURCE, SET_SERVER, SET_STATUS, SET_CLEAR, SET_COUNT };
#define SET_ROW_H 36.0f
static int    g_set_sel;
static float  g_set_scroll, g_set_to;
static Screen g_set_back = SCR_FEED;
static bool   g_set_dirty, g_set_reload;
static Doc    g_set_help;
static int    g_set_help_for = -2;

/* Serveurs Redlib (écran de statut) */
#define SRV_ROW_H 34.0f
static InstStatus g_srv[REDDIT_MAX_INSTANCES];
static int    g_nsrv, g_srv_sel;
static float  g_srv_scroll, g_srv_to;
static Screen g_srv_back = SCR_SETTINGS;

/* Vidéo : barre de progression tactile (position mémorisée au dessin) */
static float  g_vbar_x, g_vbar_y = -100, g_vbar_w;
static bool   g_scrubbing;
static float  g_scrub_k;
static float  g_vrow_y = -100; /* rangée de boutons volume / zoom (un toucher n'y met pas en pause) */

/* ------------------------------------------------------------------ */
/* Formatage                                                          */

static void fmt_num(char *o, size_t n, int v)
{
    int a = abs(v);
    if (a >= 1000000)    snprintf(o, n, "%.1fM", v / 1e6);
    else if (a >= 10000) snprintf(o, n, "%dk", v / 1000);
    else if (a >= 1000)  snprintf(o, n, "%.1fk", v / 1000.0);
    else                 snprintf(o, n, "%d", v);
}

/* Votes négatifs estimés (score + ratio) : faux si le ratio du post est inconnu */
static bool post_downvotes(const Post *p, int *downs, int *pct)
{
    int up, down;
    if (!p || !reddit_estimate_votes(p->score, p->ratio, &up, &down)) return false;
    if (downs) *downs = down;
    if (pct) *pct = (int)(p->ratio * 100 + 0.5f);
    return true;
}

/* " · ▼ 412 (98 % positifs)" sous forme de texte, "" si inconnu */
static void fmt_votes_line(const Post *p, char *o, size_t n)
{
    int down, pct;
    o[0] = '\0';
    if (!post_downvotes(p, &down, &pct)) return;
    char d[16];
    fmt_num(d, sizeof(d), down);
    snprintf(o, n, TR("~%s votes négatifs · %d %% positifs", "~%s downvotes · %d %% upvoted"), d, pct);
}

static void fmt_age(char *o, size_t n, double created)
{
    long d = (long)((double)time(NULL) - created);
    if (created <= 0) { snprintf(o, n, "?"); return; }
    if (d < 0) d = 0;
    bool en = g_cfg.ui_lang == LANG_EN;
    if (d < 3600)              snprintf(o, n, "%ld min", d / 60);
    else if (d < 86400)        snprintf(o, n, "%ld h", d / 3600);
    else if (d < 86400L * 30)  snprintf(o, n, en ? "%ld d" : "%ld j", d / 86400);
    else if (d < 86400L * 365) snprintf(o, n, en ? "%ld mo" : "%ld mois", d / (86400L * 30));
    else                       snprintf(o, n, en ? "%ld y" : "%ld an%s", d / (86400L * 365),
                                        d >= 86400L * 730 ? "s" : "");
}

static void fmt_members(char *o, size_t n, int v)
{
    const char *m = TR("membres", "members");
    if (v >= 1000000)   snprintf(o, n, "%.1f M %s", v / 1e6, m);
    else if (v >= 1000) snprintf(o, n, "%.1f k %s", v / 1e3, m);
    else                snprintf(o, n, "%d %s", v, m);
}

static u32 depth_color(int depth)
{
    return ui_depth_color(depth, g_cfg.colorblind); /* palette adaptée au daltonisme si besoin */
}

static void sanitize_sub(char *s)
{
    char *src = s;
    while (*src == ' ') src++;
    if (!strncasecmp(src, "/r/", 3)) src += 3;
    else if (!strncasecmp(src, "r/", 2)) src += 2;
    char *o = s;
    for (; *src; src++)
        if (isalnum((unsigned char)*src) || *src == '_' || *src == '+') *o++ = *src;
    *o = '\0';
}

static void smooth(float *v, float to)
{
    float d = to - *v;
    *v = (fabsf(d) < 0.5f || g_cfg.reduce_motion) ? to : *v + d * 0.35f; /* animations réduites : instantané */
}

static void clamp_scroll(float *s, float content_h, float view_h)
{
    float max = content_h - view_h;
    if (max < 0) max = 0;
    if (*s > max) *s = max;
    if (*s < 0) *s = 0;
}

static void draw_scrollbar(float x, float top, float vh, float total, float scroll)
{
    ui_layer(0); /* fin d'une liste : retour au plan de l'écran */
    if (total <= vh + 1) return;
    float h = vh * vh / total;
    if (h < 14) h = 14;
    float y = top + (vh - h) * (scroll / (total - vh));
    ui_rrect(x, y, 3, h, 1.5f, COL_LINE);
}

/* Fil réellement demandé : subreddit choisi, ou fil d'accueil de la langue du contenu */
static const char *feed_target(void)
{
    return g_sub[0] ? g_sub : settings_home_feed();
}

static void feed_title(char *o, size_t n)
{
    if (!strncmp(g_sub, "user:", 5)) {
        snprintf(o, n, "u/%.90s", g_sub + 5);
    } else if (!strncmp(g_sub, "search:", 7)) {
        const char *q = strrchr(g_sub, '|');
        snprintf(o, n, TR("Recherche : %s", "Search: %s"), q ? q + 1 : g_sub + 7);
    } else if (g_sub[0]) {
        snprintf(o, n, "r/%.90s", g_sub);
    } else if (g_cfg.home_mode == HOME_SUBS && g_cfg.subs[0]) {
        snprintf(o, n, "%s", TR("Abonnements", "Subscriptions"));
    } else if (g_cfg.sug_theme > SUG_LANG && g_cfg.sug_theme < SUG_OFF && !(g_cfg.home_mode == HOME_SUBS && g_cfg.subs[0])) {
        snprintf(o, n, "%s · %s", TR("Accueil", "Home"), settings_sug_name(g_cfg.sug_theme));
    } else {
        const char *code = settings_content_lang_code(g_cfg.content_lang);
        snprintf(o, n, "%s%s%s", TR("Accueil", "Home"), code[0] ? " · " : "", code);
    }
}

/* ------------------------------------------------------------------ */
/* Posts et images                                                    */

static Post *cur_post(void)
{
    return (g_post >= 0 && g_post < g_feed.n) ? &g_feed.items[g_post] : NULL;
}

static bool has_media(const Post *p)
{
    return p->thumb[0] || p->image[0];
}

static const char *post_media(const Post *p)
{
    return p->image[0] ? p->image : p->thumb;
}

/* Image masquée (NSFW flouté et pas encore dévoilé) ? */
static bool media_hidden(const Post *p)
{
    return p->nsfw && g_cfg.nsfw == NSFW_BLUR && strcmp(g_reveal_id, p->id);
}

/* Miniature à afficher dans la carte du fil (NULL = icône) */
static const char *card_thumb(const Post *p)
{
    if (g_cfg.images == IMAGES_NONE) return NULL;
    if (p->thumb[0]) return p->thumb;
    if (g_cfg.images == IMAGES_ALL) return p->image[0] ? p->image : NULL;
    return NULL;
}

/* ------------------------------------------------------------------ */
/* Requêtes asynchrones                                               */

static void submit(const Job *j)
{
    if (g_has_pending) job_free_inputs(&g_pending); /* demande remplacée avant d'avoir démarré */
    if (job_busy()) job_cancel(); /* la nouvelle demande remplace l'ancienne */
    g_pending = *j;
    g_has_pending = true;
}

/* Abandonne la demande en attente (sans la lancer) */
static void drop_pending(void)
{
    if (g_has_pending) job_free_inputs(&g_pending);
    g_has_pending = false;
}

static bool loading(JobType t, int more)
{
    if (g_has_pending && g_pending.type == t && (more < 0 || g_pending.more == more)) return true;
    return job_busy() && g_running.type == t && (more < 0 || g_running.more == more);
}

static void request_feed(bool more)
{
    Job j;
    memset(&j, 0, sizeof(j));
    j.type = JOB_FEED;
    snprintf(j.sub, sizeof(j.sub), "%s", feed_target());
    snprintf(j.sort, sizeof(j.sort), "%s", SORTS[g_sort]);
    j.more = more;
    if (more) {
        snprintf(j.after, sizeof(j.after), "%s", g_feed.after);
        j.last_created = g_feed.n ? g_feed.items[g_feed.n - 1].created : 0;
    }
    submit(&j);
}

static void request_comments(void)
{
    Post *p = cur_post();
    if (!p) return;
    Job j;
    memset(&j, 0, sizeof(j));
    j.type = JOB_COMMENTS;
    snprintf(j.post_id, sizeof(j.post_id), "%s", p->id);
    snprintf(j.post_sub, sizeof(j.post_sub), "%s", p->sub);
    snprintf(j.post_author, sizeof(j.post_author), "%s", p->author);
    submit(&j);
}

/* « + N réponses non chargées » : charge le fil du commentaire parent */
static void request_more(int idx)
{
    if (idx < 0 || idx >= g_comments.n || !g_comments.items[idx].more || !g_comments.items[idx].link) return;
    if (loading(JOB_MORE, -1)) return;
    Job j;
    memset(&j, 0, sizeof(j));
    j.type = JOB_MORE;
    snprintf(j.post_id, sizeof(j.post_id), "%s", g_post_id);
    snprintf(j.path, sizeof(j.path), "%s", g_comments.items[idx].link);
    submit(&j);
    ui_toast(TR("Chargement des réponses...", "Loading replies..."));
}

static void request_search(void)
{
    Job j;
    memset(&j, 0, sizeof(j));
    j.type = JOB_SEARCH;
    snprintf(j.query, sizeof(j.query), "%s", g_query);
    submit(&j);
}

/* ------------------------------------------------------------------ */
/* Fil : mise en page                                                 */

static void free_cards(void)
{
    for (int i = 0; i < g_ncards; i++) doc_free(&g_cards[i].title);
    free(g_cards);
    g_cards = NULL;
    g_ncards = 0;
}

static bool home_strip(void)
{
    return !g_sub[0] && g_nchips > 0;
}

/* Abonnements puis suggestions du thème choisi (sans doublon) */
static void build_chips(void)
{
    g_nchips = g_nchip_subs = 0;
    if (g_sub[0]) return;
    char subs[MAX_SUBS][64];
    int ns = settings_subs(subs, MAX_SUBS);
    for (int i = 0; i < ns; i++) snprintf(g_chips[g_nchips++], 64, "%.63s", subs[i]);
    g_nchip_subs = g_nchips;
    const char *sg[NSUGGEST];
    int n = settings_suggestions(sg, NSUGGEST);
    for (int i = 0; i < n && g_nchips < MAX_SUBS + NSUGGEST; i++) {
        bool dup = false;
        for (int k = 0; k < g_nchip_subs; k++)
            if (!strcasecmp(g_chips[k], sg[i])) dup = true;
        if (!dup) snprintf(g_chips[g_nchips++], 64, "%.63s", sg[i]);
    }
    if (g_chip_sel >= g_nchips) g_chip_sel = 0;
}

static void build_cards(void)
{
    free_cards();
    build_chips();
    g_cards = calloc(g_feed.n ? g_feed.n : 1, sizeof(Card));
    if (!g_cards) return;
    g_ncards = g_feed.n;
    float y = HEAD_H + 6;
    if (home_strip()) y += STRIP_H + 6;
    for (int i = 0; i < g_feed.n; i++) {
        const Post *p = &g_feed.items[i];
        Card *c = &g_cards[i];
        bool media = has_media(p);
        float tw = CARD_W - 2 * PAD - (media ? THUMB + PAD : 0);
        doc_text(&c->title, p->title, g_title_sc, 0, tw, p->stickied ? COL_GREEN : COL_TEXT, 0);
        doc_truncate(&c->title, g_title_lines);
        float h = PAD + ui_line_height(0.4f) + 3 + c->title.h + 5 + ui_line_height(0.42f) + PAD;
        if (media && h < THUMB + 2 * PAD) h = THUMB + 2 * PAD;
        c->y = y;
        c->h = h;
        y += h + 6;
    }
    g_feed_h = y + (g_feed.after[0] ? 34 : 0) + 4;

    doc_free(&g_status_doc);
    if (g_status[0]) doc_text(&g_status_doc, g_status, 0.48f, 0, CARD_W - 2 * PAD, COL_TEXT, 0);
    g_info_for = -2;
}

static int feed_items(void)
{
    return g_feed.n + (g_feed.after[0] ? 1 : 0);
}

static void feed_ensure_visible(void)
{
    float top, bot;
    if (g_sel < 0) {
        top = HEAD_H + 6;
        bot = top + STRIP_H;
    } else if (g_sel < g_ncards) {
        top = g_cards[g_sel].y;
        bot = top + g_cards[g_sel].h;
    } else {
        top = g_feed_h - 38;
        bot = g_feed_h - 4;
    }
    if (top - 6 < g_scroll_to + HEAD_H) g_scroll_to = top - 6 - HEAD_H;
    if (bot + 6 > g_scroll_to + SCR_H) {
        float s = bot + 6 - SCR_H;
        g_scroll_to = (top - 6 - HEAD_H < s) ? top - 6 - HEAD_H : s; /* carte trop haute : on montre le haut */
    }
    clamp_scroll(&g_scroll_to, g_feed_h, SCR_H);
}

static void feed_move(int d)
{
    int n = feed_items();
    if (n == 0) return;
    int s = g_sel + d;
    int lo = home_strip() ? -1 : 0; /* -1 : rangée des suggestions */
    if (s < lo) s = lo;
    if (s >= n) s = n - 1;
    if (s != g_sel) {
        g_sel = s;
        g_sel_stable = 0;
        sfx_play(SFX_NAV);
    }
    feed_ensure_visible();
}

static void build_info_doc(void)
{
    if (g_info_for == g_sel) return;
    g_info_for = g_sel;
    doc_free(&g_info);
    if (g_sel < 0 || g_sel >= g_feed.n) return;

    const Post *p = &g_feed.items[g_sel];
    const float x = 0, w = BOT_W - 32;
    char line[200], age[24], score[16];
    fmt_age(age, sizeof(age), p->created);
    fmt_num(score, sizeof(score), p->score);

    doc_text(&g_info, p->title, 0.52f, x, w, COL_WHITE, 0);
    doc_truncate(&g_info, has_media(p) ? 2 : 4);
    doc_space(&g_info, 3);
    snprintf(line, sizeof(line), "u/%s · r/%s · %s", p->author, p->sub, age);
    doc_text(&g_info, line, 0.4f, x, w, COL_DIM, 0);
    snprintf(line, sizeof(line), TR("%s points · %d commentaires", "%s points · %d comments"),
             score, p->ncomments);
    doc_text(&g_info, line, 0.4f, x, w, COL_ACCENT2, 0);
    fmt_votes_line(p, line, sizeof(line));
    if (line[0]) doc_text(&g_info, line, 0.4f, x, w, COL_LINK, 0);
    if (!has_media(p)) {
        if (!p->is_self && p->url[0]) {
            doc_space(&g_info, 4);
            doc_text(&g_info, p->url, 0.4f, x, w, COL_LINK, 0);
        }
        if (p->selftext[0]) {
            doc_space(&g_info, 5);
            doc_text(&g_info, p->selftext, 0.44f, x, w, COL_TEXT, 0);
        }
    }
}

/* ------------------------------------------------------------------ */
/* Traduction                                                         */

/* Textes traduits du post affiché : [0] titre, [1] texte, [2+i] commentaire i */
static char **g_tr;
static int    g_tr_n, g_tr_got;   /* taille, nombre de résultats déjà récupérés */
static bool   g_tr_show;          /* afficher la traduction (sinon l'original) */
static char   g_tr_post[16];

static void clear_translation(void)
{
    for (int i = 0; i < g_tr_n; i++) free(g_tr[i]);
    free(g_tr);
    g_tr = NULL;
    g_tr_n = g_tr_got = 0;
    g_tr_show = false;
    g_tr_post[0] = '\0';
}

/* Texte à afficher : traduction si disponible et activée */
static const char *tr_text(int i, const char *orig)
{
    return (g_tr_show && i < g_tr_n && g_tr[i]) ? g_tr[i] : orig;
}

/* ------------------------------------------------------------------ */
/* Post : mise en page                                                */

static void build_body(bool keep)
{
    const Post *p = cur_post();
    doc_free(&g_body);
    if (!keep) g_body_scroll = g_body_to = 0;
    g_body_img_y = -1;
    if (!p) return;

    const float x = 10, w = TOP_W - 24;
    char line[200], age[24], score[16];
    fmt_age(age, sizeof(age), p->created);
    fmt_num(score, sizeof(score), p->score);

    doc_space(&g_body, 8);
    snprintf(line, sizeof(line), TR("u/%s · il y a %s", "u/%s · %s ago"), p->author, age);
    doc_text(&g_body, line, 0.42f, x, w, COL_DIM, 0);
    doc_space(&g_body, 2);
    doc_text(&g_body, tr_text(0, p->title), 0.62f, x, w, COL_WHITE, 0);
    doc_space(&g_body, 3);
    snprintf(line, sizeof(line), TR("%s points · %d commentaires%s%s%s", "%s points · %d comments%s%s%s"),
             score, p->ncomments, p->flair[0] ? " · " : "", p->flair, p->nsfw ? " · NSFW" : "");
    doc_text(&g_body, line, 0.42f, x, w, COL_ACCENT2, 0);
    fmt_votes_line(p, line, sizeof(line));
    if (line[0]) doc_text(&g_body, line, 0.42f, x, w, COL_LINK, 0);
    doc_space(&g_body, 8);

    if (has_media(p) || p->video_id[0]) {
        g_body_img_y = g_body.h;
        doc_space(&g_body, BODY_IMG_H + 8);
    }
    if (p->is_video) {
        doc_text(&g_body, p->video_id[0] ? TR("Vidéo : " BTN_A " pour la lire avec le son.", "Video: press " BTN_A " to play it with sound.")
                                         : TR("Vidéo externe : lecture impossible sur 3DS.", "External video: can't be played on 3DS."),
                 0.42f, x, w, COL_DIM, 0);
        doc_space(&g_body, 6);
    } else if (p->is_gallery) {
        doc_text(&g_body, TR("Galerie : seule la première image est affichée.",
                             "Gallery: only the first image is shown."), 0.42f, x, w, COL_DIM, 0);
        doc_space(&g_body, 6);
    }
    if (!p->is_self && p->url[0] && !(has_media(p) && !strcmp(p->url, p->image))) {
        doc_text(&g_body, p->url, 0.42f, x, w, COL_LINK, 0);
        doc_space(&g_body, 8);
    }
    if (p->selftext[0]) doc_text(&g_body, tr_text(1, p->selftext), 0.5f, x, w, COL_TEXT, 0);
    if (p->links && p->links[0]) { /* liens du texte : ouverts depuis A ou le menu « … » */
        int nl = 1;
        for (const char *c = p->links; *c; c++) nl += *c == '\n';
        char ln[96];
        snprintf(ln, sizeof(ln), TR("%d lien(s) dans le texte : " BTN_A " ou « … » > Liens du post", "%d link(s) in the text: " BTN_A " or \"…\" > Post links"), nl);
        doc_space(&g_body, 6);
        doc_text(&g_body, ln, 0.42f, x, w, COL_LINK, 0);
    }
    doc_space(&g_body, 14);
    if (keep) clamp_scroll(&g_body_to, g_body.h, SCR_H - HEAD_H);
}

/* Hauteur visible de la liste de commentaires (l'écran vidéo a une barre d'onglets au-dessus) */
static float com_view_h(void)
{
    return g_screen == SCR_VIDEO ? TOOL_Y - VTAB_H : TOOL_Y;
}

static void build_comments(bool keep)
{
    doc_free(&g_com);
    free(g_com_depth);
    g_com_depth = calloc(g_comments.n + 1, sizeof(int));
    free(g_com_media_y);
    g_com_media_y = malloc((g_comments.n + 1) * sizeof(float));
    for (int i = 0; g_com_media_y && i <= g_comments.n; i++) g_com_media_y[i] = -1;
    if (!keep) {
        g_com_sel = 0;
        g_com_scroll = g_com_to = g_com_vel = 0;
    }

    doc_space(&g_com, 6);
    if (g_com_err[0]) {
        doc_text(&g_com, g_com_err, 0.45f, 14, BOT_W - 28, COL_RED, 0);
        return;
    }
    if (g_comments.n == 0 && !loading(JOB_COMMENTS, -1)) {
        doc_text(&g_com, TR("Aucun commentaire pour l'instant.", "No comments yet."), 0.45f, 14,
                 BOT_W - 28, COL_DIM, 0);
        return;
    }
    float head = ui_line_height(0.4f) + 6;
    int nshow = (g_com_shown > 0 && g_com_shown < g_comments.n) ? g_com_shown : g_comments.n;
    for (int i = 0; i < nshow; i++) {
        const Comment *c = &g_comments.items[i];
        int d = c->depth > 6 ? 6 : c->depth;
        float cx = 6 + d * 7;
        float tx = cx + 9;
        float w = BOT_W - 6 - tx - 8;
        if (g_com_depth) g_com_depth[i] = d;

        doc_item_begin(&g_com);
        if (c->more) {
            doc_space(&g_com, 2);
            doc_text(&g_com, c->body, 0.4f, tx, w, COL_DIM, 0);
            doc_space(&g_com, 2);
        } else {
            doc_space(&g_com, head);
            doc_text(&g_com, tr_text(2 + i, c->body), 0.45f, tx, w, COL_TEXT, 0);
            doc_space(&g_com, 3);
            if (c->media && g_com_media_y) { /* place réservée pour la vignette (image, GIF) */
                doc_space(&g_com, 2);
                g_com_media_y[i] = g_com.h;
                doc_space(&g_com, CM_MEDIA_H + 4);
            }
        }
        doc_item_end(&g_com);
        doc_space(&g_com, 4);
    }
    if (nshow < g_comments.n) { /* la suite se charge en arrivant en bas */
        char msg[96];
        snprintf(msg, sizeof(msg), TR("%d autres commentaires · continue à défiler", "%d more comments · keep scrolling"),
                 g_comments.n - nshow);
        doc_text(&g_com, msg, 0.4f, 14, BOT_W - 28, COL_DIM, 0);
        doc_space(&g_com, 12);
    }
    if (keep) {
        if (g_com_sel >= g_com.nitems) g_com_sel = g_com.nitems ? g_com.nitems - 1 : 0;
        clamp_scroll(&g_com_to, g_com.h, com_view_h());
    }
}

/* Chargement progressif des commentaires */
static int com_batch_size(void)
{
    int b = settings_comment_batch();
    return b > 0 ? b : (1 << 30);
}

static bool com_has_more(void)
{
    return g_com_shown > 0 && g_com_shown < g_comments.n;
}

static void com_show_more(void)
{
    if (!com_has_more()) return;
    long n = (long)g_com_shown + com_batch_size();
    g_com_shown = n > g_comments.n ? g_comments.n : (int)n;
    build_comments(true);
}

/* ------------------------------------------------------------------ */
/* Recherche : mise en page                                           */

#define SBAR_Y  (HEAD_H + 6)
#define SBAR_H  30.0f
#define TABS_Y  (SBAR_Y + SBAR_H + 4)  /* onglets Subreddits / Posts / Utilisateur */
#define LIST_Y  (SBAR_Y + SBAR_H + 30)
/* Abonnements et suggestions (thème choisi dans les paramètres), affichés quand la barre est vide */
static char        g_mysubs[MAX_SUBS][64];
static int         g_nmysubs;
static const char *g_sugg[NSUGGEST];
static int         g_nsugg;

static void free_scards(void)
{
    for (int i = 0; i < g_nscards; i++) doc_free(&g_scards[i].desc);
    free(g_scards);
    g_scards = NULL;
    g_nscards = 0;
}

static const char *query_as_sub(void)
{
    static char q[96];
    snprintf(q, sizeof(q), "%s", g_query);
    sanitize_sub(q);
    return q;
}

static const char *scard_name(const SubCard *c)
{
    switch (c->kind) {
    case SC_GOTO:   return query_as_sub();
    case SC_RESULT: return g_subs.items[c->idx].name;
    case SC_SUB:    return g_mysubs[c->idx];
    case SC_RECENT: return g_recent[c->idx];
    case SC_POSTQ:
    case SC_USERQ:  return g_query;
    default:        return g_sugg[c->idx];
    }
}

static void add_scard(float *y, int kind, int idx, const char *section)
{
    SubCard *c = &g_scards[g_nscards++];
    c->kind = kind;
    c->idx = idx;
    c->section = section;
    if (section) *y += 18;
    c->y = *y;
    if (kind == SC_RESULT) {
        doc_text(&c->desc, g_subs.items[idx].desc, 0.42f, 0, CARD_W - 2 * PAD - 48 - PAD, COL_DIM, 0);
        doc_truncate(&c->desc, 2);
        float h = PAD + ui_line_height(0.55f) + ui_line_height(0.4f) + 2 + c->desc.h + PAD;
        c->h = h < 48 + 2 * PAD ? 48 + 2 * PAD : h;
    } else {
        c->h = 34;
    }
    *y += c->h + 6;
}

static void build_search_cards(void)
{
    free_scards();
    g_nrecent = settings_recent(g_recent, 10);
    g_nmysubs = settings_subs(g_mysubs, MAX_SUBS);
    g_nsugg = settings_suggestions(g_sugg, NSUGGEST);
    g_scards = calloc(g_nmysubs + g_nrecent + g_nsugg + g_subs.n + 2, sizeof(SubCard));
    if (!g_scards) return;
    float y = LIST_Y;
    if (!g_query[0]) {
        for (int i = 0; i < g_nmysubs; i++)
            add_scard(&y, SC_SUB, i, i == 0 ? TR("Abonnements", "Subscriptions") : NULL);
        for (int i = 0; i < g_nrecent; i++)
            add_scard(&y, SC_RECENT, i, i == 0 ? TR("Récents", "Recent") : NULL);
        for (int i = 0; i < g_nsugg; i++)
            add_scard(&y, SC_SUGGEST, i, i == 0 ? TR("Suggestions", "Suggestions") : NULL);
    } else {
        if (g_smode == SM_POSTS) { add_scard(&y, SC_POSTQ, 0, NULL); g_s_h = y + 30; return; }
        if (g_smode == SM_USER) { if (query_as_sub()[0]) add_scard(&y, SC_USERQ, 0, NULL); g_s_h = y + 30; return; }
        if (query_as_sub()[0]) add_scard(&y, SC_GOTO, 0, NULL);
        for (int i = 0; i < g_subs.n; i++)
            add_scard(&y, SC_RESULT, i, i == 0 ? TR("Résultats", "Results") : NULL);
    }
    g_s_h = y + 30;
    if (g_s_sel >= g_nscards) g_s_sel = g_nscards ? g_nscards - 1 : 0;
}

static void search_ensure_visible(void)
{
    if (g_s_sel < 0 || g_s_sel >= g_nscards) return;
    const SubCard *c = &g_scards[g_s_sel];
    float top = c->y - (c->section ? 18 : 0) - 4, bot = c->y + c->h + 6;
    if (top - g_s_to < LIST_Y) g_s_to = top - LIST_Y;
    if (bot - g_s_to > SCR_H) g_s_to = bot - SCR_H;
    clamp_scroll(&g_s_to, g_s_h, SCR_H);
}

/* Lance la recherche pour le texte saisi */
static void search_now(void)
{
    g_q_dirty = false;
    if (g_smode != SM_SUBS) return; /* posts / utilisateur : pas de recherche de subreddits */
    if (strlen(g_query) < 2 || !strcmp(g_query, g_last_q)) return;
    snprintf(g_last_q, sizeof(g_last_q), "%s", g_query);
    sublist_clear(&g_subs);
    g_s_err[0] = '\0';
    g_s_sel = 0;
    g_s_scroll = g_s_to = 0;
    build_search_cards();
    request_search();
}

/* Le texte a changé (clavier) */
static void query_changed(void)
{
    g_q_dirty = true;
    g_q_changed = g_ui_frame;
    if (!g_query[0]) {
        if (loading(JOB_SEARCH, -1)) { job_cancel(); drop_pending(); }
        sublist_clear(&g_subs);
        g_last_q[0] = '\0';
        g_s_err[0] = '\0';
        g_q_dirty = false;
    }
    g_s_sel = 0;
    g_s_scroll = g_s_to = 0;
    build_search_cards();
}

/* ------------------------------------------------------------------ */
/* Clavier tactile (écran du bas)                                     */

#define KB_Y     58.0f
#define KB_ROW   36.0f
#define KB_KEYH  32.0f
#define KB_PITCH ((BOT_W - 8) / 10.0f)
enum { K_BS = 1, K_OK = 2 };

typedef struct { float x, y, w, h; int code; char label[16]; } Key;

static int kb_layout(Key *keys)
{
    const char *rows_fr[] = { "1234567890", "azertyuiop", "qsdfghjklm", "wxcvbn_" };
    const char *rows_en[] = { "1234567890", "qwertyuiop", "asdfghjkl_", "zxcvbnm" };
    const char **rows = g_cfg.ui_lang == LANG_EN ? rows_en : rows_fr;
    int n = 0;
    for (int r = 0; r < 4; r++) {
        int len = (int)strlen(rows[r]);
        float units = len + (r == 3 ? 2 : 0);
        float x = 4 + (10 - units) * KB_PITCH / 2;
        float y = KB_Y + r * KB_ROW;
        for (int i = 0; i < len; i++) {
            Key *k = &keys[n++];
            k->x = x + i * KB_PITCH; k->y = y; k->w = KB_PITCH - 3; k->h = KB_KEYH;
            k->code = rows[r][i];
            k->label[0] = rows[r][i];
            k->label[1] = '\0';
        }
        if (r == 3) {
            Key *k = &keys[n++];
            k->x = x + len * KB_PITCH; k->y = y; k->w = 2 * KB_PITCH - 3; k->h = KB_KEYH;
            k->code = K_BS;
            snprintf(k->label, sizeof(k->label), "%s", TR("Effacer", "Delete"));
        }
    }
    float y = KB_Y + 4 * KB_ROW;
    Key *sp = &keys[n++];
    sp->x = 4; sp->y = y; sp->w = 6 * KB_PITCH - 3; sp->h = KB_KEYH;
    sp->code = ' ';
    snprintf(sp->label, sizeof(sp->label), "%s", TR("espace", "space"));
    Key *ok = &keys[n++];
    ok->x = 4 + 6 * KB_PITCH; ok->y = y; ok->w = 4 * KB_PITCH - 3; ok->h = KB_KEYH;
    ok->code = K_OK;
    snprintf(ok->label, sizeof(ok->label), "%s", TR(BTN_Y " Chercher", BTN_Y " Search"));
    return n;
}

static void kb_type(int code)
{
    sfx_play(SFX_KEY);
    size_t len = strlen(g_query);
    if (code == K_BS) {
        if (len > 0) g_query[len - 1] = '\0';
        query_changed();
    } else if (code == K_OK) {
        if (g_smode != SM_SUBS) { search_open_target(); return; } /* posts / utilisateur : ouverture directe */
        g_last_q[0] = '\0'; /* force une nouvelle recherche */
        search_now();
    } else if (len < 48 && !(code == ' ' && (len == 0 || g_query[len - 1] == ' '))) {
        g_query[len] = (char)code;
        g_query[len + 1] = '\0';
        query_changed();
    }
}

/* Recalcule toutes les mises en page (langue ou taille du texte changée) */
static void rebuild_all(void)
{
    int sel = g_sel;
    float sc = g_scroll, st = g_scroll_to;
    build_cards();
    g_sel = (sel < feed_items() && (sel >= 0 || home_strip())) ? sel : 0;
    g_scroll = sc;
    g_scroll_to = st;
    feed_ensure_visible();
    if (cur_post()) {
        build_body(true);
        build_comments(true);
    }
    if (g_nscards) build_search_cards();
    g_info_for = g_set_help_for = -2;
}

/* ------------------------------------------------------------------ */
/* Paramètres                                                         */

static const float TEXT_SCALES[TEXT_SIZES] = { 0.9f, 1.0f, 1.12f };

/* Taille du texte : réglage × curseur 3D (si le curseur règle la taille) */
static float g_slider_text = 1.0f;

static void apply_text_scale(void)
{
    ui_set_text_scale(TEXT_SCALES[g_cfg.text_size] * (g_cfg.slider == S3D_TEXT ? g_slider_text : 1.0f));
}

/* Thème, disposition et commandes : appliqués au démarrage et à chaque changement */
static void apply_look(void)
{
    ui_set_theme(g_cfg.theme);
    /* police : la sienne, sinon celle du thème ; fichier illisible : police du système */
    if (!ui_set_font(strcmp(g_cfg.font, "auto") ? g_cfg.font : ui_theme_font()))
        ui_toast(TR("Police illisible : police du système", "Unreadable font: system font"));
    ui_apply_a11y(g_cfg.colorblind, g_cfg.high_contrast, g_cfg.reduce_motion);
    img_set_full_cap(g_cfg.hd_images == 1 ? 1280 * 720 : 2048 * 1536); /* 720p : plus rapide, moins de mémoire */
    ui_set_glyph_swap(g_cfg.buttons != BTN_STD, g_cfg.buttons == BTN_SWAP_ABXY);
    switch (g_cfg.density) {
    case DENS_COMPACT: g_thumb = 44; g_title_sc = 0.46f; g_title_lines = 2; break;
    case DENS_LARGE:   g_thumb = 88; g_title_sc = 0.56f; g_title_lines = 5; break;
    default:           g_thumb = 64; g_title_sc = 0.5f;  g_title_lines = 4; break;
    }
}

static const char *set_label(int i)
{
    switch (i) {
    case SET_UI_LANG: return TR("Langue de l'interface", "Interface language");
    case SET_CONTENT: return TR("Langue du contenu", "Content language");
    case SET_HOME:    return TR("Fil d'accueil", "Home feed");
    case SET_SUGGEST: return TR("Suggestions", "Suggestions");
    case SET_SORT:    return TR("Tri par défaut", "Default sort");
    case SET_START:   return TR("Au démarrage", "On startup");
    case SET_NSFW:    return TR("Contenu NSFW", "NSFW content");
    case SET_IMAGES:  return TR("Images", "Images");
    case SET_IMGQ:    return TR("Qualité des images", "Image quality");
    case SET_TEXT:    return TR("Taille du texte", "Text size");
    case SET_THEME:   return TR("Thème", "Theme");
    case SET_FONT:    return TR("Police", "Font");
    case SET_THEME_EXPORT: return TR("Créer un thème modifiable", "Create an editable theme");
    case SET_DENSITY: return TR("Disposition du fil", "Feed layout");
    case SET_THUMBS:  return TR("Miniatures", "Thumbnails");
    case SET_BUTTONS: return TR("Boutons", "Buttons");
    case SET_LR:      return TR("L / R dans le fil", "L / R in the feed");
    case SET_SLIDER:  return TR("Curseur 3D", "3D slider");
    case SET_HDIMG:         return TR("Images HD des posts (expérimental)", "HD post images (experimental)");
    case SET_SOCAUTO:       return TR("Échange automatique", "Automatic exchange");
    case SET_FRIENDS:       return TR("Partage avec mes amis 3DS", "Share with my 3DS friends");
    case SET_PASS:          return TR("Mode passage (arrière-plan)", "Pass mode (background)");
    case SET_PASS_INT:      return TR("Recherche toutes les", "Search every");
    case SET_PASS_SLEEP:    return TR("Console fermée", "Console closed");
    case SET_PROF_MII:      return "Mii";
    case SET_PROF_NAME:     return TR("Pseudo", "Nickname");
    case SET_PROF_BIO:      return TR("Bio", "Bio");
    case SET_PROF_SUBS:     return TR("Subreddits préférés", "Favourite subreddits");
    case SET_LED:           return TR("LED à la réception", "LED on receive");
    case SET_NOTIF:         return TR("Durée de la notification", "Notification time");
    case SET_POSTSCROLL:    return TR("Défilement du post", "Post scrolling");
    case SET_LINKS:         return TR("Liens externes", "External links");
    case SET_CVD:           return TR("Daltonisme", "Colour blindness");
    case SET_CONTRAST:      return TR("Contraste élevé", "High contrast");
    case SET_MOTION:        return TR("Réduire les animations", "Reduce motion");
    case SET_STEREO:        return TR("Relief 3D", "Stereoscopic 3D");
    case SET_STEREO_PARTS:  return TR("En relief", "In 3D");
    case SET_STEREO_DEPTH:  return TR("Profondeur", "Depth");
    case SET_STEREO_SLIDER: return TR("Curseur 3D en relief", "3D slider in 3D mode");
    case SET_SFX:      return TR("Sons de l'interface", "Interface sounds");
    case SET_SFXPACK:  return TR("Pack de sons", "Sound pack");
    case SET_MUSIC:    return TR("Musique de fond", "Background music");
    case SET_MUSICVOL: return TR("Volume de la musique", "Music volume");
    case SET_TRANSLATE: return TR("Traduire vers", "Translate to");
    case SET_VIDEO: return TR("Qualité vidéo max", "Max video quality");
    case SET_VMODE: return TR("Lecture vidéo", "Video playback");
    case SET_COMBATCH: return TR("Commentaires par lot", "Comments per batch");
    case SET_SOURCE:  return TR("Source des données", "Data source");
    case SET_SERVER:  return TR("Serveur Redlib", "Redlib server");
    case SET_STATUS:  return TR("Statut des serveurs", "Server status");
    case SET_CLEAR:   return TR("Vider le cache d'images", "Clear image cache");
    }
    return "";
}

static void set_value(int i, char *o, size_t n)
{
    switch (i) {
    case SET_UI_LANG: snprintf(o, n, "%s", g_cfg.ui_lang == LANG_EN ? "English" : "Français"); break;
    case SET_CONTENT: snprintf(o, n, "%s", settings_content_lang_name(g_cfg.content_lang)); break;
    case SET_HOME: {
        char subs[MAX_SUBS][64];
        int ns = settings_subs(subs, MAX_SUBS);
        if (g_cfg.home_mode == HOME_SUGGEST) snprintf(o, n, "%s", settings_home_mode_name(g_cfg.home_mode));
        else snprintf(o, n, "%s (%d)", settings_home_mode_name(g_cfg.home_mode), ns);
        break;
    }
    case SET_SUGGEST: snprintf(o, n, "%s", settings_sug_name(g_cfg.sug_theme)); break;
    case SET_SORT:    snprintf(o, n, "%s", sort_label(g_cfg.default_sort)); break;
    case SET_START:
        if (g_cfg.start_sub[0]) snprintf(o, n, "r/%s", g_cfg.start_sub);
        else snprintf(o, n, "%s", TR("Fil d'accueil", "Home feed"));
        break;
    case SET_NSFW: {
        const char *v[] = { TR("Masquer", "Hide"), TR("Flouter", "Blur"), TR("Afficher", "Show") };
        snprintf(o, n, "%s", v[g_cfg.nsfw]);
        break;
    }
    case SET_IMAGES: {
        const char *v[] = { TR("Toutes", "All"), TR("Légères", "Light"), TR("Aucune", "None") };
        snprintf(o, n, "%s", v[g_cfg.images]);
        break;
    }
    case SET_IMGQ: {
        const char *v[] = { TR("Normale", "Normal"), TR("Haute", "High"), TR("Très haute", "Very high") };
        snprintf(o, n, "%s", v[g_cfg.img_quality]);
        break;
    }
    case SET_COMBATCH:
        if (settings_comment_batch() > 0) snprintf(o, n, "%d", settings_comment_batch());
        else snprintf(o, n, "%s", TR("Tous", "All"));
        break;
    case SET_THEME: snprintf(o, n, "%s", ui_theme_name(g_cfg.theme, g_cfg.ui_lang != LANG_EN)); break;
    case SET_FONT: {
        int fi = ui_font_find(g_cfg.font);
        if (!strcmp(g_cfg.font, "auto") || fi < 0) snprintf(o, n, "%s", TR("Celle du thème", "Theme's font"));
        else snprintf(o, n, "%s", fi == 0 ? TR("Système", "System") : ui_font_name(fi));
        break;
    }
    case SET_THEME_EXPORT: snprintf(o, n, "%s", TR(BTN_A " Créer", BTN_A " Create")); break;
    case SET_DENSITY: {
        const char *v[] = { TR("Normale", "Normal"), TR("Compacte", "Compact"), TR("Grande", "Large") };
        snprintf(o, n, "%s", v[g_cfg.density]);
        break;
    }
    case SET_THUMBS: snprintf(o, n, "%s", g_cfg.thumb_left ? TR("À gauche", "Left") : TR("À droite", "Right")); break;
    case SET_BUTTONS: {
        const char *v[] = { "Standard", TR("A / B inversés", "A / B swapped"), TR("A/B et X/Y inversés", "A/B and X/Y swapped") };
        snprintf(o, n, "%s", v[g_cfg.buttons]);
        break;
    }
    case SET_LR: snprintf(o, n, "%s", g_cfg.lr_mode == LR_PAGE ? TR("Défiler", "Scroll") : TR("Changer le tri", "Change sort")); break;
    case SET_PASS: snprintf(o, n, "%s", TR("En développement", "In development")); break;
    case SET_PASS_SLEEP: snprintf(o, n, "%s", g_cfg.pass_sleep ? TR("Écrans éteints, échanges", "Screens off, swapping") : TR("Veille normale", "Normal sleep")); break;
    case SET_PASS_INT: snprintf(o, n, "%d min", g_cfg.pass_interval == 2 ? 15 : g_cfg.pass_interval == 1 ? 5 : 2); break;
    case SET_PROF_MII: snprintf(o, n, "%s", g_cfg.mii_set ? g_cfg.mii_name : TR("Aucun (" BTN_A " choisir)", "None (" BTN_A " choose)")); break;
    case SET_PROF_NAME: snprintf(o, n, "%s", g_cfg.prof_name[0] ? g_cfg.prof_name : TR("(" BTN_A " écrire)", "(" BTN_A " type)")); break;
    case SET_PROF_BIO: snprintf(o, n, "%.24s%s", g_cfg.prof_bio[0] ? g_cfg.prof_bio : TR("(" BTN_A " écrire)", "(" BTN_A " type)"), strlen(g_cfg.prof_bio) > 24 ? "..." : ""); break;
    case SET_PROF_SUBS: snprintf(o, n, "%.28s", g_cfg.prof_subs[0] ? g_cfg.prof_subs : TR("Mes abonnements", "My subscriptions")); break;
    case SET_SOCAUTO: snprintf(o, n, "%s", g_cfg.social_auto ? TR("Activé", "On") : TR("Désactivé", "Off")); break;
    case SET_FRIENDS: snprintf(o, n, "%s", g_cfg.friends_on ? TR("Activé", "On") : TR("Désactivé", "Off")); break;
    case SET_LED: {
        const char *v[] = { TR("Éteinte", "Off"), TR("Bleue", "Blue"), TR("Verte", "Green"), TR("Rose", "Pink"),
                            TR("Blanche", "White"), "Orange" };
        snprintf(o, n, "%s", v[g_cfg.led_color]);
        break;
    }
    case SET_NOTIF: {
        const char *v[] = { TR("Courte (2 s)", "Short (2 s)"), TR("Normale (4 s)", "Normal (4 s)"), TR("Longue (8 s)", "Long (8 s)") };
        snprintf(o, n, "%s", v[g_cfg.notif_time]);
        break;
    }
    case SET_HDIMG: {
        const char *v[] = { TR("Désactivé", "Off"), "720p", "Max (2048 px)" };
        snprintf(o, n, "%s", v[g_cfg.hd_images]);
        break;
    }
    case SET_POSTSCROLL: {
        const char *v[] = { TR("Stick (croix : comm.)", "Circle Pad (D-pad: comm.)"), TR("C-Stick (New 3DS)", "C-Stick (New 3DS)"),
                            TR("Croix (stick : comm.)", "D-pad (stick: comm.)") };
        snprintf(o, n, "%s", v[g_cfg.post_scroll]);
        break;
    }
    case SET_LINKS: {
        const char *v[] = { TR("Demander (QR ou navigateur)", "Ask (QR or browser)"), TR("QR code", "QR code"), TR("Navigateur 3DS", "3DS browser") };
        snprintf(o, n, "%s", v[g_cfg.link_mode]);
        break;
    }
    case SET_CVD: {
        const char *v[] = { TR("Aucun", "None"), TR("Protanopie (rouge)", "Protanopia (red)"), TR("Deutéranopie (vert)", "Deuteranopia (green)"),
                            TR("Tritanopie (bleu)", "Tritanopia (blue)"), TR("Niveaux de gris", "Grayscale") };
        snprintf(o, n, "%s", v[g_cfg.colorblind]);
        break;
    }
    case SET_CONTRAST: snprintf(o, n, "%s", g_cfg.high_contrast ? TR("Activé", "On") : TR("Désactivé", "Off")); break;
    case SET_MOTION: snprintf(o, n, "%s", g_cfg.reduce_motion ? TR("Activé", "On") : TR("Désactivé", "Off")); break;
    case SET_STEREO: snprintf(o, n, "%s", g_cfg.stereo ? TR("Activé", "On") : TR("Désactivé", "Off")); break;
    case SET_STEREO_PARTS: {
        const char *v[] = { TR("Barres + sélection", "Bars + selection"), TR("Barres seulement", "Bars only"),
                            TR("Sélection seulement", "Selection only"), TR("Tout (+ images, notifs)", "All (+ images, toasts)") };
        snprintf(o, n, "%s", v[g_cfg.stereo_parts]);
        break;
    }
    case SET_STEREO_DEPTH: {
        const char *v[] = { TR("Faible", "Low"), TR("Moyenne", "Medium"), TR("Forte", "High") };
        snprintf(o, n, "%s", v[g_cfg.stereo_depth]);
        break;
    }
    case SET_STEREO_SLIDER:
        snprintf(o, n, "%s", g_cfg.stereo_slider == S3S_MEDIA ? TR("Profondeur + zoom/volume", "Depth + zoom/volume")
                                                              : TR("Profondeur seulement", "Depth only"));
        break;
    case SET_SFX:
        if (!audio_ok()) snprintf(o, n, "%s", TR("dspfirm.cdc manquant", "dspfirm.cdc missing"));
        else snprintf(o, n, "%s", g_cfg.sfx ? TR("Activés", "On") : TR("Désactivés", "Off"));
        break;
    case SET_SFXPACK: snprintf(o, n, "%s", g_cfg.sfx_pack[0] ? g_cfg.sfx_pack : TR("Par défaut", "Default")); break;
    case SET_MUSIC:
        if (!strcmp(g_cfg.music, "off")) snprintf(o, n, "%s", TR("Désactivée", "Off"));
        else if (!g_cfg.music[0]) snprintf(o, n, "%s", TR("Par défaut (calme)", "Default (calm)"));
        else if (!strcmp(g_cfg.music, "*")) snprintf(o, n, "%s", TR("Au hasard", "Shuffle"));
        else snprintf(o, n, "%s", g_cfg.music);
        break;
    case SET_MUSICVOL: snprintf(o, n, "%d %%", (g_cfg.music_vol + 1) * 25); break;
    case SET_SLIDER: {
        const char *v[] = { TR("Désactivé", "Off"), TR("Zoom", "Zoom"), TR("Volume vidéo", "Video volume"), TR("Taille du texte", "Text size") };
        snprintf(o, n, "%s", v[g_cfg.slider]);
        break;
    }
    case SET_TEXT: {
        const char *v[] = { TR("Petit", "Small"), TR("Normal", "Normal"), TR("Grand", "Large") };
        snprintf(o, n, "%s", v[g_cfg.text_size]);
        break;
    }
    case SET_TRANSLATE: snprintf(o, n, "%s", settings_tr_name(g_cfg.tr_lang)); break;
    case SET_VIDEO:
        if (g_cfg.video_q == VQ_AUTO) snprintf(o, n, TR("Auto (%dp)", "Auto (%dp)"), settings_video_maxp());
        else snprintf(o, n, "%dp", settings_video_maxp());
        break;
    case SET_VMODE:
        snprintf(o, n, "%s", g_cfg.video_mode == VM_PRELOAD ? TR("Préchargement", "Preload") : TR("Direct", "Direct"));
        break;
    case SET_SOURCE: {
        const char *v[] = { "Auto", "Redlib", TR("Archive", "Archive") };
        snprintf(o, n, "%s", v[g_cfg.source]);
        break;
    }
    case SET_SERVER:
        snprintf(o, n, "%s", g_cfg.redlib_server[0] ? g_cfg.redlib_server : TR("Automatique", "Automatic"));
        break;
    case SET_STATUS: snprintf(o, n, "%s", BTN_A); break;
    case SET_CLEAR: snprintf(o, n, "%s", BTN_A); break;
    default: o[0] = '\0';
    }
}

static const char *set_help(int i)
{
    switch (i) {
    case SET_UI_LANG:
        return TR("Langue des menus et des messages de l'application.",
                  "Language of the menus and messages.");
    case SET_CONTENT:
        return TR("Le fil d'accueil rassemble les principaux subreddits de cette langue. "
                  "« Tout » affiche r/popular (surtout en anglais). Reddit ne propose pas de "
                  "traduction : les posts restent dans leur langue d'origine.",
                  "The home feed gathers the main subreddits in this language. "
                  "\"Everything\" shows r/popular (mostly English). Reddit offers no "
                  "translation: posts stay in their original language.");
    case SET_HOME:
        return TR("Ce que montre l'accueil. Suggestions : les subreddits du thème choisi juste en dessous (ou les "
                  "grands subreddits de ta langue). Abonnements : uniquement les subreddits auxquels tu es abonné "
                  "(bouton « + Abo. » en bas d'un subreddit ; ils restent sur la console, sans compte). Les deux : "
                  "abonnements et suggestions mélangés. Sans abonnement, les suggestions sont utilisées.",
                  "What the home feed shows. Suggestions: the subreddits of the theme chosen just below (or the "
                  "main subreddits of your language). Subscriptions: only the subreddits you joined (\"+ Join\" "
                  "button at the bottom of a subreddit; stored on the console, no account). Both: subscriptions "
                  "and suggestions mixed. Without subscriptions, suggestions are used.");
    case SET_SUGGEST:
        return TR("Thème des suggestions affichées en haut de l'accueil et dans l'onglet Subs : selon la langue "
                  "du contenu, jeux vidéo, Nintendo / 3DS, tech, science, actualités, humour, ou désactivées. "
                  "Tes abonnements apparaissent toujours en premier.",
                  "Theme of the suggestions shown at the top of the home feed and in the Subs tab: by content "
                  "language, video games, Nintendo / 3DS, tech, science, news, humour, or off. "
                  "Your subscriptions always come first.");
    case SET_SORT:
        return TR("Tri utilisé au lancement et à l'ouverture d'un subreddit. "
                  "Change-le à tout moment avec L / R.",
                  "Sort used at launch and when opening a subreddit. Change it any time with L / R.");
    case SET_START:
        return TR("Ce qui s'affiche au lancement : le fil d'accueil, ou le subreddit ouvert en ce moment. "
                  "Ouvre d'abord le subreddit voulu, puis reviens ici et appuie sur " BTN_A ".",
                  "What opens at launch: the home feed, or the subreddit currently open. "
                  "Open the subreddit you want first, then come back here and press " BTN_A ".");
    case SET_NSFW:
        return TR("Masquer : les posts NSFW sont retirés du fil. Flouter : leurs images sont "
                  "cachées jusqu'à ce que tu appuies sur " BTN_A ". Afficher : aucun filtre.",
                  "Hide: NSFW posts are removed from the feed. Blur: their images stay hidden "
                  "until you press " BTN_A ". Show: no filter.");
    case SET_IMAGES:
        return TR("Toutes : miniatures partout (plus de données). Légères : seulement les petits "
                  "aperçus fournis par Reddit. Aucune : rien n'est téléchargé, sauf en plein écran.",
                  "All: thumbnails everywhere (more data). Light: only the small previews provided "
                  "by Reddit. None: nothing is downloaded except in full screen.");
    case SET_IMGQ:
        return TR("Normale : rapide. Haute : décodage JPEG plus précis (couleurs plus nettes, moins de blocs) "
                  "et aperçus plus grands. Très haute : aperçus encore plus grands (plus de mémoire). "
                  "Un peu plus lent à charger ; le cache d'images est vidé quand tu changes ce réglage.",
                  "Normal: fast. High: more accurate JPEG decoding (sharper colours, fewer blocks) and "
                  "larger previews. Very high: even larger previews (more memory). Slightly slower to "
                  "load; the image cache is cleared when you change this setting.");
    case SET_COMBATCH:
        return TR("Nombre de commentaires affichés à la fois. La suite se charge automatiquement quand tu "
                  "arrives en bas de la liste. Moins = affichage et traduction plus rapides.",
                  "Number of comments shown at a time. More load automatically when you reach the bottom "
                  "of the list. Fewer = faster display and translation.");
    case SET_TEXT:
        return TR("Taille des textes dans toute l'application.", "Size of text throughout the app.");
    case SET_FONT:
        return TR("Police du texte. Celle du thème : police système, ou celle choisie par le thème (Pixel pour les "
                  "thèmes rétro). Atkinson Hyperlegible : conçue pour la malvoyance. Dys : lettres lestées, pour la "
                  "dyslexie. Pixel : rétro. Tes polices : fichiers .bcfnt dans sdmc:/3ds/reddit3ds/polices (convertis "
                  "avec mkbcfnt de devkitPro). Caractères absents d'une police : police du système.",
                  "Text font. Theme's font: system font, or the one the theme picks (Pixel for retro themes). Atkinson "
                  "Hyperlegible: designed for low vision. Dys: weighted letters, for dyslexia. Pixel: retro. Your own "
                  "fonts: .bcfnt files in sdmc:/3ds/reddit3ds/polices (made with devkitPro's mkbcfnt). Characters a "
                  "font lacks use the system font.");
    case SET_THEME_EXPORT:
        return TR("Copie le thème choisi dans sdmc:/3ds/reddit3ds/themes/mon_theme.ini et le sélectionne. Modifie ce "
                  "fichier sur PC ou avec un éditeur 3DS : couleurs, police, taille du texte, arrondis, contours, "
                  "ombres, style des barres, du fond et de la sélection. Tous les .ini de ce dossier apparaissent dans "
                  "la liste des thèmes.",
                  "Copies the current theme to sdmc:/3ds/reddit3ds/themes/mon_theme.ini and selects it. Edit that file "
                  "on a PC or a 3DS editor: colours, font, text size, corners, borders, shadows, bar, background and "
                  "selection styles. Every .ini in that folder shows up in the theme list.");
    case SET_THEME:
        return TR("Couleurs de l'application. « 3DS » reprend le style du menu HOME (fond gris rayé, panneaux "
                  "blancs, bleu ou rouge comme les consoles). Clair, Sombre, Noir (écrans très sombres) et Nuit bleue.",
                  "App colours. \"3DS\" follows the HOME Menu style (striped grey background, white panels, blue or "
                  "red like the consoles). Light, Dark, Black (very dark screens) and Midnight blue.");
    case SET_DENSITY:
        return TR("Taille des cartes du fil. Compacte : petites miniatures, titres sur 2 lignes, plus de posts à "
                  "l'écran. Grande : grandes miniatures et titres plus gros.",
                  "Size of the feed cards. Compact: small thumbnails, 2-line titles, more posts on screen. "
                  "Large: big thumbnails and larger titles.");
    case SET_THUMBS:
        return TR("Côté où s'affiche la miniature dans les cartes du fil.",
                  "Side of the feed cards where the thumbnail is shown.");
    case SET_BUTTONS:
        return TR("Inverse les boutons dans toute l'application (les icônes affichées suivent). « A / B inversés » : "
                  "B valide et A revient en arrière. « A/B et X/Y inversés » : disposition façon manette Xbox.",
                  "Swaps the buttons everywhere in the app (the icons shown follow). \"A / B swapped\": B confirms "
                  "and A goes back. \"A/B and X/Y swapped\": Xbox-style layout.");
    case SET_LR:
        return TR("Changer le tri : L / R passent de Populaires à Nouveaux, Top, En hausse. Défiler : L / R "
                  "sautent de 4 posts, et la croix gauche / droite change le tri.",
                  "Change sort: L / R switch between Hot, New, Top and Rising. Scroll: L / R jump 4 posts, and "
                  "D-pad left / right changes the sort.");
    case SET_PASS:
        return TR("En développement : échanges en arrière-plan même Red3D fermé (comme StreetPass). Pas encore "
                  "disponible : le lancement du processus de fond fait planter le système. En attendant, l'écran Social "
                  "et l'option « Console fermée » permettent les échanges pendant que Red3D est ouvert.",
                  "In development: background swaps even with Red3D closed (like StreetPass). Not available yet: "
                  "starting the background process crashes the system. Meanwhile, the Social screen and the "
                  "\"Console closed\" option swap while Red3D is open.");
    case SET_FRIENDS:
        return TR("Envoie des posts et subreddits à tes amis 3DS, même loin (bouton « ... » d'un post ou d'un "
                  "subreddit). Amis : ceux de la liste d'amis de la console. Les messages passent par un relais public "
                  "(ntfy.sh), qui les garde 12 h, et ne sont pas chiffrés : seulement des liens Reddit et ton pseudo. "
                  "Red3D vérifie ta boîte toutes les 45 s quand il est ouvert.",
                  "Send posts and subreddits to your 3DS friends, even far away (the \"...\" button of a post or a "
                  "subreddit). Friends: the console's friend list. Messages go through a public relay (ntfy.sh), "
                  "which keeps them 12 h, and aren't encrypted: only Reddit links and your nickname. Red3D checks your "
                  "inbox every 45 s while it's open.");
    case SET_PASS_SLEEP:
        return TR("Quand tu fermes la console pendant que Red3D est ouvert : au lieu de la veille, les écrans "
                  "s'éteignent et Red3D continue de chercher d'autres consoles (comme StreetPass en veille). La LED "
                  "clignote à chaque rencontre ; rouvre la console pour la voir. Consomme plus de batterie que la veille. "
                  "En vraie veille, la console coupe sans doute le sans-fil local : Red3D Pass essaie quand même et note "
                  "le résultat dans pass.log.",
                  "When you close the console while Red3D is open: instead of sleeping, the screens turn off and Red3D "
                  "keeps looking for other consoles (like StreetPass in sleep mode). The LED blinks on each encounter; "
                  "open the console to see it. Uses more battery than sleep mode. In real sleep mode the console most "
                  "likely turns local wireless off: Red3D Pass still tries and writes the result to pass.log.");
    case SET_PASS_INT:
        return TR("Temps entre deux recherches du mode passage. Plus court = plus de rencontres, plus de batterie.",
                  "Time between two pass-mode searches. Shorter = more encounters, more battery.");
    case SET_PROF_MII:
    case SET_PROF_NAME:
    case SET_PROF_BIO:
    case SET_PROF_SUBS:
        return TR("Ta carte de rencontre (aperçu ci-dessous), envoyée aux consoles croisées. Subreddits préférés : "
                  "séparés par des virgules ; vide = tes 3 premiers abonnements.",
                  "Your encounter card (preview below), sent to consoles you meet. Favourite subreddits: comma-separated; "
                  "empty = your first 3 subscriptions.");
    case SET_SOCAUTO:
        return TR("Quand une autre console a aussi l'écran Social ouvert, ta liste d'échange (5 posts) part toute seule. "
                  "Désactivé : seulement quand tu appuies sur " BTN_Y ". Le StreetPass en veille n'est pas accessible aux "
                  "homebrews.",
                  "When another console also has the Social screen open, your exchange list (5 posts) is sent on its "
                  "own. Off: only when you press " BTN_Y ". Sleep-mode StreetPass is not available to homebrew.");
    case SET_LED:
        return TR("Couleur de la LED de notification (en haut à droite) qui clignote quand un échange arrive, "
                  "pendant la durée de la notification.",
                  "Colour of the notification LED (top right) that blinks when an exchange arrives, for the "
                  "notification time.");
    case SET_NOTIF:
        return TR("Temps d'affichage du message (et de la LED) quand un échange arrive.",
                  "How long the message (and the LED) stays when an exchange arrives.");
    case SET_HDIMG:
        return TR("Charge l'image d'un post en haute définition dès son ouverture, pour qu'elle soit nette tout de suite "
                  "dans la visionneuse quand tu zoomes. 720p : plus rapide et moins de mémoire ; Max : jusqu'à 2048 px. "
                  "Plus de données et un peu plus lent à apparaître.",
                  "Loads a post's image in high definition as soon as it opens, so it is sharp right away in the viewer "
                  "when you zoom. 720p: faster, less memory; Max: up to 2048 px. More data, a bit slower to appear.");
    case SET_POSTSCROLL:
        return TR("Ce qui fait défiler le texte du post (écran du haut), séparément des commentaires. Stick : la croix "
                  "parcourt les commentaires. C-Stick (New 3DS) : la croix et le stick restent aux commentaires. Croix : "
                  "le stick fait défiler les commentaires. L / R font toujours défiler le post.",
                  "What scrolls the post text (top screen), separately from comments. Circle Pad: the D-pad browses "
                  "comments. C-Stick (New 3DS): D-pad and Circle Pad stay on comments. D-pad: the Circle Pad scrolls "
                  "comments. L / R always scroll the post.");
    case SET_LINKS:
        return TR("Ce que fait un lien vers un autre site. QR code : à scanner avec ton téléphone. Navigateur 3DS : "
                  "ouvert directement (il ne gère que TLS 1.1, beaucoup de sites récents échouent). Demander : le QR code "
                  "avec le choix du navigateur. Les liens Reddit, images, vidéos et GIF s'ouvrent toujours dans Red3D.",
                  "What a link to another site does. QR code: scan it with your phone. 3DS browser: opened directly (TLS "
                  "1.1 only, many recent sites fail). Ask: the QR code with the browser as an option. Reddit links, "
                  "images, videos and GIFs always open in Red3D.");
    case SET_CVD:
        return TR("Adapte les couleurs : protanopie / deutéranopie (rouge et vert confondus) : le vert devient bleu et le "
                  "rouge orange ; tritanopie (bleu et jaune) : liens pourpres ; niveaux de gris. Les fils de commentaires "
                  "prennent une palette lisible par tous. Les états restent aussi indiqués par du texte et des formes.",
                  "Adapts colours: protanopia / deuteranopia (red and green confused): green becomes blue and red orange; "
                  "tritanopia (blue and yellow): purple links; grayscale. Comment threads use a palette readable by "
                  "everyone. States are also shown with text and shapes.");
    case SET_CONTRAST:
        return TR("Textes secondaires aussi foncés que le texte, contours bien marqués, sélection plus visible, fond uni.",
                  "Secondary text as strong as body text, clear borders, more visible selection, plain background.");
    case SET_MOTION:
        return TR("Défilement instantané, aucun clignotement, notifications sans glissement, GIF des commentaires lus "
                  "seulement quand tu les touches.",
                  "Instant scrolling, no blinking, toasts without sliding, comment GIFs only play when you tap them.");
    case SET_STEREO:
        return TR("Fait ressortir l'interface de l'écran du haut avec le curseur 3D (en bas = à plat). Les vidéos "
                  "restent toujours à plat. Sans effet sur 2DS.",
                  "Makes the top screen interface pop out with the 3D slider (bottom = flat). Videos always stay "
                  "flat. No effect on 2DS.");
    case SET_STEREO_PARTS:
        return TR("Barres : en-têtes et notifications en avant, fond en retrait. Sélection : la carte sélectionnée "
                  "sort de l'écran. Tout : en plus, l'image plein écran s'enfonce derrière l'écran.",
                  "Bars: headers and toasts in front, background behind. Selection: the selected card pops out. "
                  "All: the full-screen image also sinks behind the screen.");
    case SET_STEREO_DEPTH:
        return TR("Écart maximal entre les deux yeux, curseur 3D en haut. Fort peut fatiguer les yeux.",
                  "Maximum gap between both eyes with the slider at the top. High can tire your eyes.");
    case SET_STEREO_SLIDER:
        return TR("Le curseur 3D ne peut pas régler deux choses à la fois. Profondeur seulement : sa fonction (zoom, "
                  "volume, texte) est coupée tant que le relief est actif. Profondeur + zoom/volume : dans les images "
                  "et les vidéos, affichées à plat, il garde sa fonction (sans sauter au zoom en y entrant).",
                  "The 3D slider can't do two things at once. Depth only: its function (zoom, volume, text) is off while "
                  "3D is on. Depth + zoom/volume: in images and videos, shown flat, it keeps its function (without "
                  "jumping to a zoom when you open them).");
    case SET_SFX:
        return TR("Petits sons quand tu navigues, valides, reviens en arrière, changes un réglage, tapes au clavier... "
                  "Nécessite sdmc:/3ds/dspfirm.cdc (outil DSP1), comme le son des vidéos.",
                  "Short sounds when you browse, confirm, go back, change a setting, type... Needs "
                  "sdmc:/3ds/dspfirm.cdc (DSP1 tool), like video sound.");
    case SET_SFXPACK:
        return TR("Par défaut : sons de Kenney (domaine public). Tes packs : sdmc:/3ds/reddit3ds/sons/<pack>/ avec un "
                  "dossier par son (navigation, valider, retour, ouvrir, changer, onglet, erreur, notification, touche). "
                  "Copie le dossier _modele ; mode d'emploi dans sons/LISEZMOI.txt.",
                  "Default: Kenney sounds (public domain). Your packs: sdmc:/3ds/reddit3ds/sons/<pack>/ with one "
                  "folder per sound (navigation, valider, retour, ouvrir, changer, onglet, erreur, notification, touche). "
                  "Copy the _modele folder; instructions in sons/LISEZMOI.txt.");
    case SET_MUSIC:
        return TR("Musique en boucle, en pause pendant les vidéos. Par défaut : « Heavenly Loop » (isaiah658, domaine "
                  "public), calme. Tes musiques (.ogg, .mp3, .wav, .m4a) : sdmc:/3ds/reddit3ds/musique/, un morceau "
                  "précis ou « Au hasard ».",
                  "Looping music, paused during videos. Default: \"Heavenly Loop\" (isaiah658, public domain), calm. "
                  "Your music (.ogg, .mp3, .wav, .m4a): sdmc:/3ds/reddit3ds/musique/, one track or \"Shuffle\".");
    case SET_MUSICVOL:
        return TR("Volume de la musique de fond (les sons de l'interface gardent leur volume).",
                  "Background music volume (interface sounds keep their own volume).");
    case SET_SLIDER:
        return TR("Fonction du curseur 3D (la 3D reste désactivée). Zoom : zoome dans les images et les vidéos. "
                  "Volume vidéo : règle le son des vidéos. Taille du texte : en bas = taille réglée, en haut = "
                  "jusqu'à 50 % plus grand. Sans effet sur 2DS (pas de curseur).",
                  "What the 3D slider does (3D stays off). Zoom: zooms into images and videos. Video volume: sets "
                  "the video sound. Text size: bottom = your size, top = up to 50 % larger. No effect on 2DS "
                  "(no slider).");
    case SET_TRANSLATE:
        return TR("Langue utilisée par le bouton " BTN_Y " Traduire d'un post (titre, texte et commentaires). "
                  "La traduction passe par Google Traduction (sans compte), ou MyMemory en secours.",
                  "Language used by a post's " BTN_Y " Translate button (title, text and comments). "
                  "Translation goes through Google Translate (no account), with MyMemory as a fallback.");
    case SET_VIDEO:
        return TR("Qualité maximale des vidéos Reddit (avec le son). Auto : 360p sur New 3DS, 270p sur "
                  "Old 3DS (décodage plus lent). Le son nécessite sdmc:/3ds/dspfirm.cdc (outil DSP1).",
                  "Maximum quality for Reddit videos (with sound). Auto: 360p on New 3DS, 270p on Old 3DS "
                  "(slower decoding). Sound needs sdmc:/3ds/dspfirm.cdc (DSP1 tool).");
    case SET_VMODE:
        return TR("Direct : la vidéo démarre dès que possible et se charge pendant la lecture. "
                  "Préchargement : la vidéo (et le son) est d'abord entièrement téléchargée sur la carte SD, "
                  "puis lue sans aucune coupure. Le chargement prend plus de temps avant de démarrer.",
                  "Direct: the video starts as soon as possible and loads while playing. "
                  "Preload: the video (and sound) is first fully downloaded to the SD card, "
                  "then played without any interruption. It takes longer before it starts.");
    case SET_SOURCE:
        return TR("Auto : Redlib (en direct), puis l'archive Arctic Shift si Redlib ne répond pas. "
                  "Le serveur Redlib se choisit juste en dessous ; la liste complète se règle dans config.ini.",
                  "Auto: Redlib (live), then the Arctic Shift archive if Redlib doesn't respond. "
                  "Pick the Redlib server just below; the full list is set in config.ini.");
    case SET_SERVER:
        return TR("Automatique : les serveurs Redlib sont essayés l'un après l'autre, en commençant par le dernier "
                  "qui a marché. Sinon, seul le serveur choisi est utilisé (puis l'archive si la source est « Auto »). "
                  "Ouvre « Statut des serveurs » pour voir lesquels répondent.",
                  "Automatic: Redlib servers are tried one after another, starting with the last one that worked. "
                  "Otherwise only the chosen server is used (then the archive if the source is \"Auto\"). "
                  "Open \"Server status\" to see which ones respond.");
    case SET_STATUS:
        return TR("Teste chaque serveur Redlib (chargement de r/popular) : temps de réponse, et s'il est bloqué "
                  "(anti-robot, trop de requêtes) ou hors ligne. Tu peux y choisir le serveur à utiliser.",
                  "Tests each Redlib server (loads r/popular): response time, and whether it is blocked "
                  "(anti-bot, too many requests) or offline. You can pick the server to use there.");
    case SET_CLEAR:
        return TR("Libère la mémoire utilisée par les images déjà chargées.",
                  "Frees the memory used by images already loaded.");
    }
    return "";
}

/* ------------------------------------------------------------------ */
/* Carte de profil (Mii, pseudo, subreddits préférés, bio)            */

/* Couleurs Nintendo : couleur préférée (12), peau (7), cheveux (8) */
#define MIIRGB(r, g, b, a) ((u32)(r) | ((u32)(g) << 8) | ((u32)(b) << 16) | ((u32)(a) << 24)) /* = C2D_Color32, constant */
static const u32 MII_FAV[12] = {
    MIIRGB(0xD2, 0x1E, 0x14, 0xFF), MIIRGB(0xFF, 0x6E, 0x19, 0xFF), MIIRGB(0xFF, 0xD8, 0x20, 0xFF),
    MIIRGB(0x78, 0xD2, 0x20, 0xFF), MIIRGB(0x00, 0x78, 0x30, 0xFF), MIIRGB(0x20, 0x48, 0x98, 0xFF),
    MIIRGB(0x3C, 0xAA, 0xDE, 0xFF), MIIRGB(0xF5, 0x5A, 0x7D, 0xFF), MIIRGB(0x73, 0x28, 0xAD, 0xFF),
    MIIRGB(0x48, 0x38, 0x18, 0xFF), MIIRGB(0xE0, 0xE0, 0xE0, 0xFF), MIIRGB(0x18, 0x18, 0x14, 0xFF) };
static const u32 MII_SKIN[7] = {
    MIIRGB(0xFF, 0xD3, 0xAD, 0xFF), MIIRGB(0xFF, 0xB6, 0x7D, 0xFF), MIIRGB(0xDE, 0x79, 0x42, 0xFF),
    MIIRGB(0xFF, 0xAA, 0x8C, 0xFF), MIIRGB(0xAD, 0x51, 0x29, 0xFF), MIIRGB(0x63, 0x2C, 0x18, 0xFF),
    MIIRGB(0xFF, 0xC8, 0x9B, 0xFF) };
static const u32 MII_HAIR[8] = {
    MIIRGB(0x1E, 0x1A, 0x18, 0xFF), MIIRGB(0x40, 0x20, 0x10, 0xFF), MIIRGB(0x5C, 0x18, 0x0A, 0xFF),
    MIIRGB(0x7C, 0x3A, 0x14, 0xFF), MIIRGB(0x78, 0x78, 0x80, 0xFF), MIIRGB(0x4E, 0x3E, 0x10, 0xFF),
    MIIRGB(0x88, 0x58, 0x18, 0xFF), MIIRGB(0xD0, 0xA0, 0x4A, 0xFF) };

/* Vrai visage du Mii (rendu officiel Mii Studio, téléchargé puis gardé en cache) ; sinon, tant qu'il n'est pas
 * chargé ou sans Internet (jeu local en cours) : avatar stylisé (haut à la couleur préférée, tête, cheveux, yeux) */
static void draw_avatar(float cx, float cy, float r, const ProfileCard *c)
{
    char url[200];
    if (g_online && social_state() == SOC_OFF && c->face[0] && mii_studio_url(c->face, 96, url, sizeof(url))) {
        const C2D_Image *im = img_get(url, IMG_THUMB, NULL);
        if (im) {
            C2D_DrawCircleSolid(cx, cy, 0.5f, r, COL_CARD_HI);
            img_draw_fit(im, cx - r, cy - r, 2 * r, 2 * r, 1.0f, 0, 0);
            return;
        }
    }
    u32 fav = MII_FAV[c->color % 12], skin = MII_SKIN[c->skin % 7], hair = MII_HAIR[c->hair % 8];
    C2D_DrawCircleSolid(cx, cy, 0.5f, r, COL_CARD_HI);
    C2D_DrawEllipseSolid(cx - r * 0.62f, cy + r * 0.30f, 0.5f, r * 1.24f, r * 0.9f, fav);     /* épaules */
    C2D_DrawCircleSolid(cx, cy - r * 0.12f, 0.5f, r * 0.48f, skin);                             /* tête */
    C2D_DrawEllipseSolid(cx - r * 0.5f, cy - r * 0.66f, 0.5f, r * 1.0f, r * 0.42f, hair);       /* cheveux */
    C2D_DrawCircleSolid(cx - r * 0.17f, cy - r * 0.08f, 0.5f, r * 0.06f, C2D_Color32(0x20, 0x20, 0x20, 0xFF));
    C2D_DrawCircleSolid(cx + r * 0.17f, cy - r * 0.08f, 0.5f, r * 0.06f, C2D_Color32(0x20, 0x20, 0x20, 0xFF));
}

/* Carte complète (h ~ 64) ; compact : une ligne de subs, pas de bio */
static void draw_profile_card(float x, float y, float w, float h, const ProfileCard *c, bool sel, bool compact)
{
    ui_card(x, y, w, h, 10, sel);
    u32 fav = MII_FAV[c->color % 12];
    C2D_DrawRectSolid(x + 2, y + 6, 0.5f, 4, h - 12, fav); /* liseré à la couleur préférée */
    float r = compact ? 18 : 24;
    draw_avatar(x + 14 + r, y + h / 2, r, c);
    float tx = x + 24 + 2 * r, tw = w - (tx - x) - 8;
    char line[160];
    snprintf(line, sizeof(line), "%s", c->name[0] ? c->name : (c->mii[0] ? c->mii : "?"));
    ui_text(tx, y + 6, 0.52f, COL_WHITE, line);
    if (c->has_mii && c->mii[0] && strcmp(c->mii, c->name)) {
        snprintf(line, sizeof(line), "Mii : %s", c->mii);
        ui_text(tx + ui_text_width(c->name[0] ? c->name : c->mii, 0.52f) + 8, y + 9, 0.38f, COL_DIM, line);
    }
    float ty = y + 6 + ui_line_height(0.52f);
    if (c->subs[0]) {
        snprintf(line, sizeof(line), "r/%s", c->subs);
        for (char *p = line; *p; p++) if (*p == ',') *p = ' ';
        Doc d;
        memset(&d, 0, sizeof(d));
        doc_text(&d, line, 0.4f, 0, tw, COL_ACCENT2, 0);
        doc_truncate(&d, 1);
        doc_draw(&d, tx, ty, w, SCR_H, 0, -1);
        doc_free(&d);
        ty += ui_line_height(0.4f);
    }
    if (!compact && c->bio[0]) {
        Doc d;
        memset(&d, 0, sizeof(d));
        doc_text(&d, c->bio, 0.4f, 0, tw, COL_TEXT, 0);
        doc_truncate(&d, 2);
        doc_draw(&d, tx, ty, w, SCR_H, 0, -1);
        doc_free(&d);
    }
}

/* Ma carte, d'après les paramètres (subs : ceux choisis, sinon mes 3 premiers abonnements) */
static void my_card(ProfileCard *c)
{
    memset(c, 0, sizeof(*c));
    snprintf(c->name, sizeof(c->name), "%s", g_cfg.prof_name[0] ? g_cfg.prof_name : (g_cfg.mii_set ? g_cfg.mii_name : "Red3D"));
    snprintf(c->mii, sizeof(c->mii), "%s", g_cfg.mii_name);
    c->has_mii = g_cfg.mii_set != 0;
    c->color = (u8)g_cfg.mii_color;
    c->skin = (u8)g_cfg.mii_skin;
    c->hair = (u8)g_cfg.mii_hair;
    if (g_cfg.mii_set) snprintf(c->face, sizeof(c->face), "%s", g_cfg.mii_face);
    snprintf(c->bio, sizeof(c->bio), "%s", g_cfg.prof_bio);
    if (g_cfg.prof_subs[0]) {
        snprintf(c->subs, sizeof(c->subs), "%s", g_cfg.prof_subs);
    } else {
        char subs[MAX_SUBS][64];
        int n = settings_subs(subs, MAX_SUBS);
        for (int i = 0; i < n && i < 3; i++) {
            size_t l = strlen(c->subs);
            snprintf(c->subs + l, sizeof(c->subs) - l, "%s%.38s", l ? "," : "", subs[i]);
        }
    }
}

/* Clavier système (pseudo, bio, subs) */
static void edit_text(const char *hint, char *buf, size_t n)
{
    SwkbdState kb;
    swkbdInit(&kb, SWKBD_TYPE_NORMAL, 2, (int)n - 1);
    swkbdSetHintText(&kb, hint);
    swkbdSetInitialText(&kb, buf);
    char out[128];
    if (swkbdInputText(&kb, out, sizeof(out)) == SWKBD_BUTTON_CONFIRM) {
        for (char *p = out; *p; p++) if (*p == '\t' || *p == '\n' || *p == '#') *p = ' ';
        snprintf(buf, n, "%.*s", (int)n - 1, out);
    }
}

/* Sélecteur de Mii du système : nom et couleurs du Mii choisi */
static void pick_mii(void)
{
    MiiSelectorConf conf;
    miiSelectorInit(&conf);
    miiSelectorSetTitle(&conf, TR("Mii de ta carte Red3D", "Mii for your Red3D card"));
    MiiSelectorReturn ret;
    miiSelectorLaunch(&conf, &ret);
    if (ret.no_mii_selected || !miiSelectorChecksumIsValid(&ret)) return;
    miiSelectorReturnGetName(&ret, g_cfg.mii_name, sizeof(g_cfg.mii_name));
    for (char *p = g_cfg.mii_name; *p; p++) if (*p == '|' || *p == '\t') *p = ' ';
    g_cfg.mii_color = ret.mii.mii_details.shirt_color % 12;
    g_cfg.mii_skin = ret.mii.face_style.skinColor % 7;
    g_cfg.mii_hair = ret.mii.hair_details.color % 8;
    mii_studio_from_3ds((const u8 *)&ret.mii, g_cfg.mii_face); /* vrai visage (rendu Mii Studio) */
    g_cfg.mii_set = 1;
}

static void open_servers(void);
static void open_link(const char *url);
static bool feed_special(void);
static void open_feed_target(const char *target);
static void open_menu(void);
static void menu_choose_current(void);
static void social_open_current(void);
static void social_action(Action a);
static void menu_social_back(void);
static void links_open_current(void);
static void open_post_links(void);
static bool post_has_links(const Post *p);
static void close_qr(void);
static void qr_open_browser(void);
static void qr_open_app(void);
static void url_ext(const char *path, char *ext, size_t n);
static int  srv_pref_index(void);

static int cycle(int v, int d, int n)
{
    return (v + d + n) % n;
}

static void set_change(int i, int d)
{
    switch (i) {
    case SET_UI_LANG:
        g_cfg.ui_lang = cycle(g_cfg.ui_lang, d, UI_LANGS);
        rebuild_all();
        break;
    case SET_CONTENT:
        g_cfg.content_lang = cycle(g_cfg.content_lang, d, CONTENT_LANGS);
        if (!g_sub[0]) g_set_reload = true;
        break;
    case SET_HOME:
        g_cfg.home_mode = cycle(g_cfg.home_mode, d == 0 ? 1 : d, HOME_MODES);
        if (!g_sub[0]) g_set_reload = true;
        break;
    case SET_SUGGEST:
        g_cfg.sug_theme = cycle(g_cfg.sug_theme, d == 0 ? 1 : d, SUG_THEMES);
        if (!g_sub[0]) g_set_reload = true;
        build_cards(); /* rangée de l'accueil */
        if (g_sel < 0 && !home_strip()) g_sel = 0;
        break;
    case SET_SORT:
        g_cfg.default_sort = cycle(g_cfg.default_sort, d, NSORTS);
        g_sort = g_cfg.default_sort;
        g_set_reload = true;
        break;
    case SET_START:
        if ((d == 0 || !g_cfg.start_sub[0]) && !feed_special()) snprintf(g_cfg.start_sub, sizeof(g_cfg.start_sub), "%.63s", g_sub);
        else g_cfg.start_sub[0] = '\0';
        break;
    case SET_NSFW:
        g_cfg.nsfw = cycle(g_cfg.nsfw, d, NSFW_MODES);
        g_set_reload = true; /* « Masquer » filtre au chargement */
        break;
    case SET_IMAGES:
        g_cfg.images = cycle(g_cfg.images, d, IMAGES_MODES);
        break;
    case SET_IMGQ:
        g_cfg.img_quality = cycle(g_cfg.img_quality, d, IMG_QUALITIES);
        if (g_online) {
            img_set_quality(g_cfg.img_quality);
            img_drop_all(); /* les images en cache gardent l'ancienne qualité */
        }
        break;
    case SET_COMBATCH:
        g_cfg.com_batch = cycle(g_cfg.com_batch, d, COM_BATCHES);
        if (g_comments.n) {
            g_com_shown = com_batch_size();
            build_comments(true);
        }
        break;
    case SET_TEXT:
        g_cfg.text_size = cycle(g_cfg.text_size, d, TEXT_SIZES);
        apply_text_scale();
        rebuild_all();
        break;
    case SET_THEME:
        g_cfg.theme = cycle(g_cfg.theme, d == 0 ? 1 : d, ui_theme_count()); /* + thèmes de la carte SD */
        apply_look();
        rebuild_all(); /* les textes mis en page gardent leur couleur : on les refait */
        break;
    case SET_FONT: { /* auto, puis système, intégrées, carte SD */
        int nf = ui_font_count(), cur = strcmp(g_cfg.font, "auto") ? ui_font_find(g_cfg.font) + 1 : 0;
        cur = cycle(cur, d == 0 ? 1 : d, nf + 1);
        snprintf(g_cfg.font, sizeof(g_cfg.font), "%s", cur == 0 ? "auto" : ui_font_key(cur - 1));
        apply_look();
        rebuild_all(); /* largeurs du texte changées : mise en page refaite */
        break;
    }
    case SET_THEME_EXPORT: {
        if (d != 0) break; /* seulement avec A */
        char name[40] = "mon_theme", path[96];
        for (int k = 2; k < 100; k++) { /* sans écraser un thème déjà modifié */
            snprintf(path, sizeof(path), UI_THEME_DIR "/%s.ini", name);
            FILE *ex = fopen(path, "r");
            if (!ex) break;
            fclose(ex);
            snprintf(name, sizeof(name), "mon_theme_%d", k);
        }
        if (ui_theme_export(name)) {
            char key[48];
            snprintf(key, sizeof(key), "file:%s", name);
            int t = ui_theme_find(key);
            if (t >= 0) g_cfg.theme = t;
            apply_look();
            rebuild_all();
            char msg[160];
            snprintf(msg, sizeof(msg), TR("Thème créé : themes/%s.ini (à modifier sur la carte SD)",
                                          "Theme created: themes/%s.ini (edit it on the SD card)"), name);
            ui_toast_for(msg, 300);
        } else {
            ui_toast(TR("Impossible d'écrire sur la carte SD", "Couldn't write to the SD card"));
        }
        break;
    }
    case SET_DENSITY:
        g_cfg.density = cycle(g_cfg.density, d == 0 ? 1 : d, DENSITIES);
        apply_look();
        rebuild_all();
        break;
    case SET_THUMBS:
        g_cfg.thumb_left = !g_cfg.thumb_left;
        break;
    case SET_BUTTONS:
        g_cfg.buttons = cycle(g_cfg.buttons, d == 0 ? 1 : d, BTN_LAYOUTS);
        apply_look();
        break;
    case SET_LR:
        g_cfg.lr_mode = cycle(g_cfg.lr_mode, d == 0 ? 1 : d, LR_MODES);
        break;
    case SET_PASS: /* en développement : le lancement de Red3D Pass fait planter le pm de Luma */
        ui_toast(TR("Mode passage : en développement", "Pass mode: in development"));
        break;
    case SET_PASS_INT:
        g_cfg.pass_interval = cycle(g_cfg.pass_interval, d == 0 ? 1 : d, 3);
        break;
    case SET_FRIENDS:
        g_cfg.friends_on = !g_cfg.friends_on;
        if (g_cfg.friends_on && g_online) friends_init(g_cfg.friends_relay); /* déjà lancé : sans effet */
        break;
    case SET_PASS_SLEEP:
        g_cfg.pass_sleep = !g_cfg.pass_sleep;
        pocket_setup();
        break;
    case SET_PROF_MII:
        pick_mii();
        break;
    case SET_PROF_NAME:
        edit_text(TR("Ton pseudo", "Your nickname"), g_cfg.prof_name, sizeof(g_cfg.prof_name));
        break;
    case SET_PROF_BIO:
        edit_text(TR("Quelques mots sur toi", "A few words about you"), g_cfg.prof_bio, sizeof(g_cfg.prof_bio));
        break;
    case SET_PROF_SUBS:
        edit_text(TR("ex : 3DS, gaming, france", "e.g. 3DS, gaming, france"), g_cfg.prof_subs, sizeof(g_cfg.prof_subs));
        { /* espaces retirés : « 3DS, gaming » -> « 3DS,gaming » */
            char *w = g_cfg.prof_subs;
            for (const char *r = g_cfg.prof_subs; *r; r++) if (*r != ' ') *w++ = *r;
            *w = '\0';
        }
        break;
    case SET_SOCAUTO:
        g_cfg.social_auto = !g_cfg.social_auto;
        social_set_auto(g_cfg.social_auto);
        break;
    case SET_LED:
        g_cfg.led_color = cycle(g_cfg.led_color, d == 0 ? 1 : d, 6);
        if (g_cfg.led_color) social_notify(TR("Aperçu de la LED", "LED preview")); /* aperçu */
        break;
    case SET_NOTIF:
        g_cfg.notif_time = cycle(g_cfg.notif_time, d == 0 ? 1 : d, 3);
        break;
    case SET_HDIMG:
        g_cfg.hd_images = cycle(g_cfg.hd_images, d == 0 ? 1 : d, 3);
        apply_look();
        if (g_online) img_drop_kind(IMG_FULL); /* nouvelle définition au prochain chargement */
        break;
    case SET_POSTSCROLL:
        g_cfg.post_scroll = cycle(g_cfg.post_scroll, d == 0 ? 1 : d, POST_SCROLL_MODES);
        break;
    case SET_LINKS:
        g_cfg.link_mode = cycle(g_cfg.link_mode, d == 0 ? 1 : d, LINK_MODES);
        break;
    case SET_CVD:
        g_cfg.colorblind = cycle(g_cfg.colorblind, d == 0 ? 1 : d, CVD_MODES);
        apply_look();
        img_drop_all(); /* les images sont recorrigées au prochain affichage */
        rebuild_all();
        break;
    case SET_CONTRAST:
        g_cfg.high_contrast = !g_cfg.high_contrast;
        apply_look();
        rebuild_all();
        break;
    case SET_MOTION:
        g_cfg.reduce_motion = !g_cfg.reduce_motion;
        apply_look();
        break;
    case SET_STEREO:
        g_cfg.stereo = !g_cfg.stereo;
        g_slider_text = 1.0f; /* le curseur change de rôle : taille du texte remise au réglage */
        apply_text_scale();
        rebuild_all();
        break;
    case SET_STEREO_PARTS:
        g_cfg.stereo_parts = cycle(g_cfg.stereo_parts, d == 0 ? 1 : d, S3D_PARTS);
        break;
    case SET_STEREO_DEPTH:
        g_cfg.stereo_depth = cycle(g_cfg.stereo_depth, d == 0 ? 1 : d, 3);
        break;
    case SET_STEREO_SLIDER:
        g_cfg.stereo_slider = cycle(g_cfg.stereo_slider, d == 0 ? 1 : d, S3D_SLIDER_MODES);
        break;
    case SET_SFX:
        g_cfg.sfx = !g_cfg.sfx;
        audio_apply();
        break;
    case SET_SFXPACK: {
        char packs[24][48];
        int np = audio_packs(packs, 24), cur = -1;
        for (int k = 0; k < np; k++)
            if (!strcmp(packs[k], g_cfg.sfx_pack)) cur = k;
        int v = cycle(cur + 1, d == 0 ? 1 : d, np + 1) - 1; /* -1 = par défaut */
        snprintf(g_cfg.sfx_pack, sizeof(g_cfg.sfx_pack), "%s", v < 0 ? "" : packs[v]);
        audio_apply();
        if (np == 0) ui_toast(TR("Aucun pack dans sdmc:/3ds/reddit3ds/sons", "No pack in sdmc:/3ds/reddit3ds/sons"));
        break;
    }
    case SET_MUSIC: {
        /* ordre : désactivée, par défaut, au hasard, puis chaque morceau du dossier musique */
        char tracks[32][96];
        int nt = audio_tracks(tracks, 32), cur = 0;
        if (!g_cfg.music[0]) cur = 1;
        else if (!strcmp(g_cfg.music, "*")) cur = 2;
        else if (strcmp(g_cfg.music, "off"))
            for (int k = 0; k < nt; k++)
                if (!strcmp(tracks[k], g_cfg.music)) cur = 3 + k;
        int nopt = nt > 0 ? 3 + nt : 2;
        if (cur >= nopt) cur = 0;
        int v = cycle(cur, d == 0 ? 1 : d, nopt);
        snprintf(g_cfg.music, sizeof(g_cfg.music), "%s", v == 0 ? "off" : v == 1 ? "" : v == 2 ? "*" : tracks[v - 3]);
        audio_apply();
        break;
    }
    case SET_MUSICVOL:
        g_cfg.music_vol = cycle(g_cfg.music_vol, d == 0 ? 1 : d, 4);
        audio_apply();
        break;
    case SET_SLIDER:
        g_cfg.slider = cycle(g_cfg.slider, d == 0 ? 1 : d, S3D_MODES);
        g_slider_text = 1.0f;
        apply_text_scale();
        rebuild_all();
        break;
    case SET_TRANSLATE:
        g_cfg.tr_lang = cycle(g_cfg.tr_lang, d, TL_LANGS);
        break;
    case SET_VIDEO:
        g_cfg.video_q = cycle(g_cfg.video_q, d, VIDEO_QUALITIES);
        break;
    case SET_VMODE:
        g_cfg.video_mode = cycle(g_cfg.video_mode, d, VIDEO_MODES);
        break;
    case SET_SOURCE:
        g_cfg.source = cycle(g_cfg.source, d, SRC_MODES);
        settings_apply_source();
        g_set_reload = true;
        break;
    case SET_SERVER: {
        int n = reddit_instance_count();
        int v = cycle(srv_pref_index() + 1, d == 0 ? 1 : d, n + 1) - 1; /* -1 = automatique */
        if (v < 0) g_cfg.redlib_server[0] = '\0';
        else snprintf(g_cfg.redlib_server, sizeof(g_cfg.redlib_server), "%s", reddit_instance(v));
        settings_apply_source();
        g_set_reload = true;
        break;
    }
    case SET_STATUS:
        open_servers();
        return;
    case SET_CLEAR:
        if (g_online) img_drop_all();
        ui_toast(TR("Cache d'images vidé", "Image cache cleared"));
        sfx_play(SFX_NOTIFY);
        return;
    }
    g_set_dirty = true;
    g_set_help_for = -2;
}

/* Paramètres rangés par sections : en-têtes (valeurs négatives) puis lignes SET_* */
enum { SEC_DISPLAY = -1, SEC_CONTENT = -2, SEC_VIDEO = -3, SEC_CONTROLS = -4, SEC_SOUND = -5, SEC_NETWORK = -6, SEC_3D = -7, SEC_A11Y = -8, SEC_SOCIAL = -9, SEC_PROFILE = -10 };
static const int SET_ORDER[] = {
    SEC_DISPLAY,  SET_UI_LANG, SET_THEME, SET_FONT, SET_THEME_EXPORT, SET_TEXT, SET_DENSITY, SET_THUMBS, SET_IMAGES, SET_IMGQ, SET_HDIMG,
    SEC_CONTENT,  SET_CONTENT, SET_HOME, SET_SUGGEST, SET_SORT, SET_START, SET_NSFW, SET_COMBATCH, SET_TRANSLATE, SET_LINKS,
    SEC_VIDEO,    SET_VIDEO, SET_VMODE,
    SEC_CONTROLS, SET_BUTTONS, SET_LR, SET_SLIDER, SET_POSTSCROLL,
    SEC_3D,       SET_STEREO, SET_STEREO_PARTS, SET_STEREO_DEPTH, SET_STEREO_SLIDER,
    SEC_A11Y,     SET_CVD, SET_CONTRAST, SET_MOTION,
    SEC_SOCIAL,   SET_SOCAUTO, SET_FRIENDS, SET_LED, SET_NOTIF, SET_PASS, SET_PASS_INT, SET_PASS_SLEEP,
    SEC_PROFILE,  SET_PROF_MII, SET_PROF_NAME, SET_PROF_BIO, SET_PROF_SUBS,
    SEC_SOUND,    SET_SFX, SET_SFXPACK, SET_MUSIC, SET_MUSICVOL,
    SEC_NETWORK,  SET_SOURCE, SET_SERVER, SET_STATUS, SET_CLEAR,
};
#define NORDER ((int)(sizeof(SET_ORDER) / sizeof(SET_ORDER[0])))
_Static_assert(sizeof(SET_ORDER) / sizeof(SET_ORDER[0]) == SET_COUNT + 10, "chaque réglage SET_* doit figurer une fois dans SET_ORDER");
#define SEC_H  24.0f

static const char *sec_name(int s)
{
    switch (s) {
    case SEC_DISPLAY:  return TR("Affichage", "Display");
    case SEC_CONTENT:  return TR("Contenu", "Content");
    case SEC_VIDEO:    return TR("Vidéo", "Video");
    case SEC_CONTROLS: return TR("Commandes", "Controls");
    case SEC_SOUND:    return TR("Sons", "Sound");
    case SEC_3D:       return TR("Relief 3D", "Stereoscopic 3D");
    case SEC_A11Y:     return TR("Accessibilité", "Accessibility");
    case SEC_SOCIAL:   return TR("Social (jeu local)", "Social (local play)");
    case SEC_PROFILE:  return TR("Profil (carte de rencontre)", "Profile (encounter card)");
    default:           return TR("Réseau et données", "Network and data");
    }
}

/* Position verticale (sans défilement) de l'élément k de SET_ORDER */
static float set_item_y(int k)
{
    float y = HEAD_H + 6;
    for (int i = 0; i < k; i++) y += SET_ORDER[i] < 0 ? SEC_H : SET_ROW_H + 4;
    return y;
}

static int set_index(int id)
{
    for (int k = 0; k < NORDER; k++)
        if (SET_ORDER[k] == id) return k;
    return 1;
}

/* Section de la ligne id */
static int set_section(int id)
{
    int sec = SEC_DISPLAY;
    for (int k = 0; k < NORDER; k++) {
        if (SET_ORDER[k] < 0) sec = SET_ORDER[k];
        else if (SET_ORDER[k] == id) break;
    }
    return sec;
}

/* Ligne suivante / précédente (les en-têtes sont sautés, la liste boucle) */
static void set_step(int d)
{
    int k = set_index(g_set_sel);
    do { k = (k + d + NORDER) % NORDER; } while (SET_ORDER[k] < 0);
    g_set_sel = SET_ORDER[k];
    sfx_play(SFX_NAV);
}

static float set_total_h(void)
{
    return set_item_y(NORDER) + 40;
}

static void set_ensure_visible(void)
{
    int k = set_index(g_set_sel);
    float top = set_item_y(k);
    /* la ligne juste sous un en-tête : on montre aussi l'en-tête */
    if (k > 0 && SET_ORDER[k - 1] < 0) top -= SEC_H;
    if (top - 6 < g_set_to + HEAD_H) g_set_to = top - 6 - HEAD_H;
    if (set_item_y(k) + SET_ROW_H + 6 > g_set_to + SCR_H) g_set_to = set_item_y(k) + SET_ROW_H + 6 - SCR_H;
    clamp_scroll(&g_set_to, set_total_h(), SCR_H);
}

static void open_settings(void)
{
    g_set_back = g_screen == SCR_SETTINGS ? SCR_FEED : g_screen;
    g_set_dirty = g_set_reload = false;
    g_set_help_for = -2;
    g_screen = SCR_SETTINGS;
    /* thèmes et polices copiés sur la carte SD depuis le dernier passage (le thème choisi garde sa place) */
    char key[64];
    snprintf(key, sizeof(key), "%s", ui_theme_key_ex(g_cfg.theme));
    ui_themes_scan();
    ui_fonts_scan();
    int t = ui_theme_find(key);
    g_cfg.theme = t >= 0 ? t : TH_DARK;
}

/* ------------------------------------------------------------------ */
/* Serveurs Redlib : choix et statut                                  */

/* Index du serveur imposé dans la liste, -1 = automatique */
static int srv_pref_index(void)
{
    if (!g_cfg.redlib_server[0]) return -1;
    for (int i = 0; i < reddit_instance_count(); i++)
        if (!strcasecmp(reddit_instance(i), g_cfg.redlib_server)) return i;
    return -1;
}

static void srv_reset_list(void)
{
    g_nsrv = reddit_instance_count();
    if (g_nsrv > REDDIT_MAX_INSTANCES) g_nsrv = REDDIT_MAX_INSTANCES;
    for (int i = 0; i < g_nsrv; i++) {
        memset(&g_srv[i], 0, sizeof(g_srv[i]));
        snprintf(g_srv[i].host, sizeof(g_srv[i].host), "%s", reddit_instance(i));
    }
    if (g_srv_sel >= g_nsrv) g_srv_sel = 0;
}

/* Récupère les résultats déjà prêts (pendant ou après le test) */
static void srv_collect(Job *j)
{
    int pg = j->progress;
    __sync_synchronize();
    for (int i = 0; i < pg && i < REDDIT_MAX_INSTANCES && i < g_nsrv; i++)
        if (!strcmp(j->stat[i].host, g_srv[i].host)) g_srv[i] = j->stat[i];
}

static void srv_start_test(void)
{
    srv_reset_list();
    if (!g_online) {
        ui_toast(TR("Réseau indisponible", "Network unavailable"));
        return;
    }
    Job j;
    memset(&j, 0, sizeof(j));
    j.type = JOB_STATUS;
    submit(&j);
}

static void open_servers(void)
{
    g_srv_back = g_screen;
    g_screen = SCR_SERVERS;
    int p = srv_pref_index();
    g_srv_sel = p >= 0 ? p : 0;
    g_srv_scroll = g_srv_to = 0;
    srv_start_test();
}

static void close_servers(void)
{
    if (loading(JOB_STATUS, -1)) {
        job_cancel();
        drop_pending();
    }
    g_screen = g_srv_back;
    g_set_help_for = -2;
}

/* i < 0 : retour au choix automatique */
static void srv_use(int i)
{
    if (i < 0 || i >= g_nsrv) g_cfg.redlib_server[0] = '\0';
    else snprintf(g_cfg.redlib_server, sizeof(g_cfg.redlib_server), "%s", g_srv[i].host);
    settings_apply_source();
    g_set_dirty = g_set_reload = true; /* enregistré et fil rechargé en quittant les paramètres */
    g_set_help_for = -2;
    char msg[96];
    if (g_cfg.redlib_server[0]) snprintf(msg, sizeof(msg), TR("Serveur : %s", "Server: %s"), g_cfg.redlib_server);
    else snprintf(msg, sizeof(msg), "%s", TR("Serveur : automatique", "Server: automatic"));
    ui_toast(msg);
}

static void srv_ensure_visible(void)
{
    float top = HEAD_H + 6 + g_srv_sel * (SRV_ROW_H + 4);
    if (top - 6 < g_srv_to + HEAD_H) g_srv_to = top - 6 - HEAD_H;
    if (top + SRV_ROW_H + 6 > g_srv_to + SCR_H) g_srv_to = top + SRV_ROW_H + 6 - SCR_H;
    clamp_scroll(&g_srv_to, HEAD_H + 6 + g_nsrv * (SRV_ROW_H + 4) + 6, SCR_H);
}

/* ------------------------------------------------------------------ */
/* Actions                                                            */

static void open_post(int idx)
{
    if (idx < 0 || idx >= g_feed.n) return;
    g_post = idx;
    snprintf(g_post_id, sizeof(g_post_id), "%s", g_feed.items[idx].id);
    comments_clear(&g_comments);
    g_com_err[0] = '\0';
    clear_translation();
    build_body(false);
    request_comments();
    build_comments(false);
    g_screen = SCR_POST;
}

/* Récupère les traductions déjà prêtes (pendant ou après le travail) */
static void tr_collect(Job *j)
{
    if (!g_tr || !j->out || strcmp(j->post_id, g_tr_post) || strcmp(g_tr_post, g_post_id)) return;
    int pg = j->progress;
    __sync_synchronize();
    if (pg > g_tr_n) pg = g_tr_n;
    if (pg <= g_tr_got) return;
    for (int i = g_tr_got; i < pg; i++)
        if (j->out[i] && !g_tr[i]) g_tr[i] = strdup(j->out[i]);
    g_tr_got = pg;
    if (g_tr_show) {
        build_body(true);
        build_comments(true);
    }
}

static void toggle_translation(void)
{
    Post *p = cur_post();
    if (!p) return;
    if (g_tr_n && !strcmp(g_tr_post, p->id)) {
        if (loading(JOB_TRANSLATE, -1)) {
            ui_toast(TR("Traduction en cours...", "Translating..."));
            return;
        }
        g_tr_show = !g_tr_show; /* bascule traduction / original */
        build_body(true);
        build_comments(true);
        ui_toast(g_tr_show ? TR("Traduction affichée", "Showing translation") : TR("Texte original", "Original text"));
        return;
    }
    if (loading(JOB_COMMENTS, -1)) {
        ui_toast(TR("Attends la fin du chargement des commentaires", "Wait for the comments to load"));
        return;
    }

    clear_translation();
    int nc = (g_com_shown > 0 && g_com_shown < g_comments.n) ? g_com_shown : g_comments.n;
    int n = 2 + nc;
    Job j;
    memset(&j, 0, sizeof(j));
    j.type = JOB_TRANSLATE;
    snprintf(j.post_id, sizeof(j.post_id), "%s", p->id);
    snprintf(j.tl, sizeof(j.tl), "%s", settings_tr_code(g_cfg.tr_lang));
    j.texts = calloc(n, sizeof(char *));
    j.out = calloc(n, sizeof(char *));
    g_tr = calloc(n, sizeof(char *));
    if (!j.texts || !j.out || !g_tr) {
        free(j.texts);
        free(j.out);
        free(g_tr);
        g_tr = NULL;
        return;
    }
    j.ntexts = n;
    j.texts[0] = strdup(p->title);
    j.texts[1] = strdup(p->selftext);
    for (int i = 0; i < nc; i++)
        j.texts[2 + i] = strdup(g_comments.items[i].more ? "" : g_comments.items[i].body);
    g_tr_n = n;
    g_tr_got = 0;
    g_tr_show = true;
    snprintf(g_tr_post, sizeof(g_tr_post), "%s", p->id);
    submit(&j);

    char msg[96];
    snprintf(msg, sizeof(msg), TR("Traduction en %s...", "Translating to %s..."), settings_tr_name(g_cfg.tr_lang));
    ui_toast(msg);
}

/* Image d'un post en pleine définition : l'original (i.redd.it) plutôt que l'aperçu réduit (archive : aperçu
 * 1080 px dans p->image). Même URL pour la visionneuse et l'image HD du post : chargée une seule fois. */
static const char *post_full_url(const Post *p)
{
    char ext[8] = "";
    url_ext(p->url, ext, sizeof(ext));
    if (!strncmp(p->url, "https://i.redd.it/", 18) && (!strcmp(ext, "jpg") || !strcmp(ext, "jpeg") || !strcmp(ext, "png")))
        return p->url;
    return post_media(p);
}

/* Image HD du post affichée dans le post (réglage expérimental) */
static bool post_hd(const Post *p)
{
    return g_cfg.hd_images && p && !p->is_video && !p->is_gallery && has_media(p);
}

static void open_viewer(void)
{
    Post *p = cur_post();
    if (!p || !has_media(p)) return;
    if (media_hidden(p)) { /* premier appui : on dévoile l'image NSFW */
        snprintf(g_reveal_id, sizeof(g_reveal_id), "%s", p->id);
        return;
    }
    snprintf(g_view_url, sizeof(g_view_url), "%s", post_full_url(p));
    g_zoom = 1;
    g_pan_x = g_pan_y = 0;
    g_view_back = g_screen;
    g_screen = SCR_IMAGE;
}

static void close_viewer(void)
{
    g_screen = g_view_back;
    /* image HD du post encore affichée dans le post : on la garde */
    const Post *p = cur_post();
    if (!(g_screen == SCR_POST && post_hd(p) && !strcmp(g_view_url, post_full_url(p)))) img_drop_kind(IMG_FULL);
}

static void open_video_id(const char *id)
{
    if (!id || !*id) return;
    g_video_back = g_screen;
    g_screen = SCR_VIDEO;
    g_vid_tab = 0;
    g_zoom = 1; /* même zoom que la visionneuse d'images */
    g_pan_x = g_pan_y = 0;
    g_scrubbing = false;
    music_pause(true); /* la musique de fond se tait pendant la vidéo */
    if (!video_open(id, settings_video_maxp(), g_cfg.video_mode == VM_PRELOAD))
        ui_toast(video_error());
}

static void open_video(void)
{
    Post *p = cur_post();
    if (p && p->video_id[0]) open_video_id(p->video_id);
}

static void close_video(void)
{
    video_close();
    music_pause(false);
    g_screen = g_video_back;
}

static void open_search_tab(void)
{
    /* subreddit ouvert : proposé comme filtre « dans r/... » des recherches de posts */
    if (g_sub[0] && !strchr(g_sub, '+') && !feed_special()) snprintf(g_ssub_ctx, sizeof(g_ssub_ctx), "%.63s", g_sub);
    else g_ssub_ctx[0] = '\0';
    g_sin_sub = g_ssub_ctx[0] != '\0';
    g_screen = SCR_SEARCH;
    build_search_cards();
    search_ensure_visible();
}

static void open_feed(const char *name) /* "" = fil d'accueil */
{
    char s[64];
    snprintf(s, sizeof(s), "%s", name);
    sanitize_sub(s);
    if (s[0] && settings_add_recent(s)) settings_save();
    snprintf(g_sub, sizeof(g_sub), "%s", s);
    feed_clear(&g_feed);
    g_status[0] = '\0';
    g_sel = 0;
    g_scroll = g_scroll_to = 0;
    build_cards();
    request_feed(false);
    g_screen = SCR_FEED;
}

/* Fil spécial : « user:NOM » ou « search:tri|période|sub|requête » (pas de nettoyage, pas dans les récents) */
static void open_feed_target(const char *target)
{
    snprintf(g_sub, sizeof(g_sub), "%s", target);
    feed_clear(&g_feed);
    g_status[0] = '\0';
    g_sel = 0;
    g_scroll = g_scroll_to = 0;
    build_cards();
    request_feed(false);
    g_screen = SCR_FEED;
}

static bool feed_special(void)
{
    return !strncmp(g_sub, "user:", 5) || !strncmp(g_sub, "search:", 7);
}

/* Onglet Subs, mode Posts ou Utilisateur : ouvre la recherche / le profil */
static void search_open_target(void)
{
    char t[200], name[64];
    if (g_smode == SM_POSTS && g_query[0]) {
        snprintf(t, sizeof(t), "search:%s|%s|%s|%s", SSORT_KEYS[g_ssort], STIME_KEYS[g_stime],
                 g_sin_sub && g_ssub_ctx[0] ? g_ssub_ctx : "", g_query);
        open_feed_target(t);
    } else if (g_smode == SM_USER) {
        snprintf(name, sizeof(name), "%.63s", g_query);
        sanitize_sub(name); /* mêmes caractères permis qu'un nom d'utilisateur */
        if (!name[0]) return;
        snprintf(t, sizeof(t), "user:%s", name);
        open_feed_target(t);
    }
}

/* Abonnement local (enregistré dans config.ini) */
static void toggle_subscription(const char *sub)
{
    if (!sub || !*sub || strchr(sub, '+')) return;
    bool was = settings_is_sub(sub);
    bool now = settings_toggle_sub(sub);
    char msg[96];
    if (!was && !now) snprintf(msg, sizeof(msg), TR("Liste d'abonnements pleine (%d max)", "Subscription list full (%d max)"), MAX_SUBS);
    else if (now) snprintf(msg, sizeof(msg), TR("Abonné à r/%s", "Joined r/%s"), sub);
    else snprintf(msg, sizeof(msg), TR("Désabonné de r/%s", "Left r/%s"), sub);
    ui_toast(msg);
    sfx_play(was != now ? SFX_NOTIFY : SFX_ERROR);
    if (was != now && !settings_save()) ui_toast(TR("Impossible d'enregistrer config.ini", "Couldn't save config.ini"));
}

static void change_sort(int d)
{
    g_sort = cycle(g_sort, d, NSORTS);
    char msg[64];
    snprintf(msg, sizeof(msg), TR("Tri : %s", "Sort: %s"), sort_label(g_sort));
    ui_toast(msg);
    request_feed(false);
}

/* Vidéo zoomée : les commandes de lecture sont bloquées (la croix déplace l'image, B revient à 100 %) */
static bool video_zoomed(void)
{
    return g_zoom > 1.01f;
}

static void viewer_zoom(float k)
{
    g_zoom *= k;
    if (g_zoom < 1) g_zoom = 1;
    if (g_zoom > ZOOM_MAX) g_zoom = ZOOM_MAX;
    g_pan_x *= k;
    g_pan_y *= k;
}

static void leave_settings(void)
{
    if (g_set_dirty && !settings_save())
        ui_toast(TR("Impossible d'enregistrer config.ini", "Couldn't save config.ini"));
    g_screen = g_set_back;
    if (g_set_reload) {
        g_set_reload = false;
        if (g_screen != SCR_FEED) g_screen = SCR_FEED;
        open_feed(g_sub);
    }
}

/* Son associé à une action de l'utilisateur */
static void action_sound(Action a)
{
    switch (a) {
    case ACT_BACK: sfx_play(SFX_BACK); break;
    case ACT_OPEN: case ACT_VIEW: sfx_play(SFX_OPEN); break;
    case ACT_VIDEO_PLAY: case ACT_SET_ACTIVATE: case ACT_SRV_USE: case ACT_SRV_AUTO: case ACT_SUBSCRIBE:
    case ACT_ZOOM_RESET: case ACT_REFRESH: case ACT_SRV_TEST:
        sfx_play(SFX_OK); break;
    case ACT_SORT_NEXT: case ACT_SORT_PREV: case ACT_SET_PREV: case ACT_SET_NEXT: case ACT_VOL_UP: case ACT_VOL_DOWN:
    case ACT_ZOOM_IN: case ACT_ZOOM_OUT: case ACT_SEEK_BACK: case ACT_SEEK_FWD:
        sfx_play(SFX_CHANGE); break;
    case ACT_SEARCH: case ACT_SETTINGS: case ACT_TRANSLATE: sfx_play(SFX_TAB); break;
    default: break;
    }
}

static void do_action(Action a)
{
    action_sound(a);
    switch (a) {
    case ACT_SEARCH: open_search_tab(); break;
    case ACT_SORT_NEXT: change_sort(+1); break;
    case ACT_SORT_PREV: change_sort(-1); break;
    case ACT_SETTINGS: open_settings(); break;
    case ACT_REFRESH:
        if (g_screen == SCR_POST) {
            comments_clear(&g_comments);
            clear_translation();
            build_body(true);
            g_com_err[0] = '\0';
            request_comments();
            build_comments(false);
        } else {
            request_feed(false);
        }
        break;
    case ACT_OPEN:
        if (g_screen == SCR_MENU) { menu_choose_current(); break; }
        if (g_screen == SCR_LINKS) { links_open_current(); break; }
        if (g_screen == SCR_SOCIAL) { social_open_current(); break; }
        if (g_screen == SCR_FRIENDS) { friends_send_current(); break; }
        if (g_screen == SCR_CHAT) { chat_open_current(); break; }
        if (g_screen == SCR_FEED) {
            if (g_sel < 0 && home_strip()) open_feed(g_chips[g_chip_sel]);
            else if (g_sel >= 0 && g_sel < g_feed.n) open_post(g_sel);
            else if (g_feed.after[0] && !loading(JOB_FEED, -1)) request_feed(true);
        } else if (g_screen == SCR_SEARCH) {
            if (g_s_sel >= 0 && g_s_sel < g_nscards) {
                char name[96];
                if (g_scards[g_s_sel].kind == SC_POSTQ || g_scards[g_s_sel].kind == SC_USERQ) { search_open_target(); break; }
                snprintf(name, sizeof(name), "%s", scard_name(&g_scards[g_s_sel]));
                if (name[0]) open_feed(name);
            }
        }
        break;
    case ACT_BROWSER: qr_open_browser(); break;
    case ACT_APP: qr_open_app(); break;
    case ACT_MENU: open_menu(); break;
    case ACT_CHAT_WRITE: chat_write(); break;
    case ACT_SOC_SEND: case ACT_SOC_CLEAR: social_action(a); break;
    case ACT_BACK:
        if (g_screen == SCR_QR) {
            close_qr();
        } else if (g_screen == SCR_LINKS) {
            g_screen = SCR_POST;
        } else if (g_screen == SCR_CHAT) {
            open_friends(NULL); /* retour à la liste des discussions */
        } else if (g_screen == SCR_FRIENDS) {
            g_screen = g_fr_back;
        } else if (g_screen == SCR_MENU || g_screen == SCR_SOCIAL) {
            menu_social_back();
        } else if (g_screen == SCR_SERVERS) {
            close_servers();
        } else if (g_screen == SCR_VIDEO) {
            close_video();
        } else if (g_screen == SCR_IMAGE) {
            close_viewer();
        } else if (g_screen == SCR_SETTINGS) {
            leave_settings();
        } else if (g_screen == SCR_POST || g_screen == SCR_SEARCH) {
            if (loading(JOB_COMMENTS, -1) || loading(JOB_SEARCH, -1)) {
                job_cancel();
                drop_pending();
            }
            g_screen = SCR_FEED;
        } else if (job_busy() || g_has_pending) {
            job_cancel();
            drop_pending();
            ui_toast(TR("Chargement annulé", "Loading cancelled"));
        } else if (g_sub[0]) {
            open_feed(""); /* B sur un subreddit : retour au fil d'accueil */
        }
        break;
    case ACT_VIEW: {
        Post *p = cur_post();
        if (p && media_hidden(p)) snprintf(g_reveal_id, sizeof(g_reveal_id), "%s", p->id); /* NSFW : d'abord dévoiler */
        else if (p && p->video_id[0]) open_video();
        else if (p && has_media(p)) open_viewer();
        else if (p && post_has_links(p)) open_post_links(); /* lien du post ou liens de son texte */
        break;
    }
    case ACT_VIDEO_PLAY:
        if (video_status() == VS_ERROR) video_restart();
        else video_toggle_pause();
        break;
    case ACT_VOL_UP: video_set_volume(video_volume() + 0.1f); break;
    case ACT_VOL_DOWN: video_set_volume(video_volume() - 0.1f); break;
    case ACT_SEEK_BACK: video_seek_by(-5); break;
    case ACT_SEEK_FWD: video_seek_by(+5); break;
    case ACT_SRV_TEST: srv_start_test(); break;
    case ACT_SRV_USE: srv_use(g_srv_sel); break;
    case ACT_SRV_AUTO: srv_use(-1); break;
    case ACT_SUBSCRIBE: toggle_subscription(g_sub); break;
    case ACT_TRANSLATE: toggle_translation(); break;
    case ACT_ZOOM_IN: viewer_zoom(1.5f); break;
    case ACT_ZOOM_OUT: viewer_zoom(1 / 1.5f); break;
    case ACT_ZOOM_RESET: g_zoom = 1; g_pan_x = g_pan_y = 0; break;
    case ACT_SET_PREV: set_change(g_set_sel, -1); break;
    case ACT_SET_NEXT: set_change(g_set_sel, +1); break;
    case ACT_SET_ACTIVATE: set_change(g_set_sel, g_set_sel == SET_START ? 0 : +1); break;
    default: break;
    }
}

/* ------------------------------------------------------------------ */
/* Résultats des requêtes                                             */

static void handle_job(Job *j)
{
    if (j->rc != 0 && j->rc != -2 && j->type != JOB_STATUS) sfx_play(SFX_ERROR);
    if (j->type == JOB_STATUS && j->rc != -2) sfx_play(SFX_NOTIFY);
    if (j->rc == 0) snprintf(g_source, sizeof(g_source), "%s", reddit_source());

    switch (j->type) {
    case JOB_FEED:
        if (strcmp(j->sub, feed_target())) break; /* on a changé de fil entre-temps */
        if (j->rc == 0) {
            if (g_cfg.nsfw == NSFW_HIDE)
                for (int i = j->feed.n - 1; i >= 0; i--)
                    if (j->feed.items[i].nsfw) feed_remove(&j->feed, i);
            g_status[0] = '\0';
            if (j->more) {
                /* posts déjà affichés (le classement bouge entre deux pages) : retirés */
                for (int i = j->feed.n - 1; i >= 0; i--)
                    for (int k = 0; k < g_feed.n; k++)
                        if (!strcmp(g_feed.items[k].id, j->feed.items[i].id)) { feed_remove(&j->feed, i); break; }
                bool nothing_new = j->feed.n == 0;
                feed_append(&g_feed, &j->feed); /* recopie aussi le curseur */
                /* 3 pages de suite sans rien de nouveau : fin du fil (jamais de boucle infinie) */
                static int empty_pages;
                empty_pages = nothing_new ? empty_pages + 1 : 0;
                if (empty_pages >= 3) { g_feed.after[0] = '\0'; empty_pages = 0; }
                /* la sélection reste sur une carte qui existe */
                if (g_sel >= feed_items()) g_sel = feed_items() ? feed_items() - 1 : 0;
            } else {
                feed_clear(&g_feed);
                g_feed = j->feed;
                memset(&j->feed, 0, sizeof(j->feed));
                g_sel = 0;
                g_sel_stable = 0;
                g_scroll = g_scroll_to = 0;
                img_drop_kind(IMG_PREVIEW);
            }
            build_cards();
        } else if (j->rc != -2) {
            if (j->more) g_more_retry = g_ui_frame + 300;
            if (g_feed.n == 0) {
                snprintf(g_status, sizeof(g_status), "%s", j->err);
                build_cards();
            } else {
                ui_toast(j->err);
            }
        }
        break;
    case JOB_COMMENTS:
        if (g_screen != SCR_POST && g_screen != SCR_IMAGE && g_screen != SCR_VIDEO) break;
        if (strcmp(j->post_id, g_post_id)) break;
        comments_clear(&g_comments);
        if (j->rc == 0) {
            g_comments = j->comments;
            memset(&j->comments, 0, sizeof(j->comments));
            g_com_shown = com_batch_size();
            g_com_err[0] = '\0';
            Post *cp = cur_post();
            if (cp && cp->stub && g_comments.post) { /* post ouvert depuis un lien : vrai titre, texte, image... */
                post_replace(cp, g_comments.post);
                g_comments.post = NULL;
                build_cards();
                build_body(true);
            }
            if (cp && g_comments.ratio > 0) { /* ratio de votes lu sur la page du post */
                cp->ratio = g_comments.ratio;
                build_body(true);
                g_info_for = -2;
            }
        } else {
            snprintf(g_com_err, sizeof(g_com_err), "%s", j->err);
        }
        if (g_tr_n) { clear_translation(); build_body(true); }
        build_comments(false);
        break;
    case JOB_STATUS: {
        srv_collect(j);
        int ok = 0;
        for (int i = 0; i < g_nsrv; i++) ok += g_srv[i].state == INST_OK;
        if (j->rc != -2 && g_screen == SCR_SERVERS) {
            char msg[96];
            snprintf(msg, sizeof(msg), TR("%d serveur(s) sur %d fonctionnent", "%d of %d servers working"), ok, g_nsrv);
            ui_toast(msg);
        }
        break;
    }
    case JOB_MORE: {
        if (strcmp(j->post_id, g_post_id)) break;
        if (j->rc != 0) { if (j->rc != -2) ui_toast(j->err); break; }
        int idx = -1;
        for (int i = 0; i < g_comments.n; i++)
            if (g_comments.items[i].more && g_comments.items[i].link && !strcmp(g_comments.items[i].link, j->path)) { idx = i; break; }
        int added = idx >= 0 ? comments_splice(&g_comments, idx, &j->comments) : 0;
        if (added > 0) {
            if (g_tr_n) clear_translation(); /* les index des traductions ont bougé */
            if (g_com_shown > 0 && g_com_shown < (1 << 30)) g_com_shown += added - 1;
            build_comments(true);
        } else {
            ui_toast(TR("Aucune réponse de plus", "No more replies"));
        }
        break;
    }
    case JOB_TRANSLATE:
        tr_collect(j);
        if (j->rc != 0 && j->rc != -2 && !strcmp(j->post_id, g_post_id)) ui_toast(j->err);
        break;
    case JOB_SEARCH:
        if (strcmp(j->query, g_query)) break;
        sublist_clear(&g_subs);
        if (j->rc == 0) {
            g_subs = j->subs;
            memset(&j->subs, 0, sizeof(j->subs));
            if (g_cfg.nsfw == NSFW_HIDE) {
                int o = 0;
                for (int i = 0; i < g_subs.n; i++) {
                    if (g_subs.items[i].nsfw) {
                        free(g_subs.items[i].name);
                        free(g_subs.items[i].desc);
                        free(g_subs.items[i].icon);
                    } else {
                        g_subs.items[o++] = g_subs.items[i];
                    }
                }
                g_subs.n = o;
            }
            g_s_err[0] = '\0';
        } else {
            snprintf(g_s_err, sizeof(g_s_err), "%s", j->err);
        }
        build_search_cards();
        if (g_s_sel >= g_nscards) g_s_sel = 0;
        break;
    default:
        break;
    }
}

static void pump_jobs(void)
{
    Job *cur = job_current();
    if (cur && cur->type == JOB_TRANSLATE) tr_collect(cur); /* affichage progressif */
    if (cur && cur->type == JOB_STATUS) srv_collect(cur);
    Job *j = job_poll();
    if (j) {
        /* résultat remplacé par une demande plus récente du même type : on l'ignore */
        if (!g_has_pending || g_pending.type != j->type) handle_job(j);
        job_release();
    }
    if (g_has_pending && !job_busy() && !job_poll()) {
        if (job_start(&g_pending)) {
            g_running = g_pending;
            g_has_pending = false;
        }
    }
}

/* ------------------------------------------------------------------ */
/* Rendu : éléments communs                                           */

static void draw_header(float w, const char *title, const char *right, bool busy)
{
    ui_layer(g_d_bar); /* relief : l'en-tête sort de l'écran */
    ui_bar_bg(0, 0, w, HEAD_H, true);
    ui_logo(14, HEAD_H / 2, 8);
    ui_text(28, (HEAD_H - ui_line_height(0.55f)) / 2, 0.55f, COL_WHITE, title);
    float rx = w - 8;
    if (right && *right) {
        float pw = ui_pill_width(right, 0.4f);
        rx -= pw;
        ui_pill(rx, (HEAD_H - ui_line_height(0.4f) - 2) / 2, right, 0.4f, COL_CARD_HI, COL_TEXT);
        rx -= 6;
    }
    if (busy) ui_spinner(rx - 9, HEAD_H / 2, 6, COL_ACCENT);
    ui_layer(0);
}

static void draw_toolbar_bg(void)
{
    ui_bar_bg(0, TOOL_Y, BOT_W, TOOL_H, false);
}

/*
 * Zone d'image. load : on peut lancer le téléchargement ; hidden : NSFW flouté ;
 * placeholder_hint : texte affiché quand l'image n'est pas chargée (mode « Aucune »).
 */
static void draw_media_box(const char *url, float x, float y, float w, float h, ImgKind kind,
                           bool load, bool video, bool hidden, const char *placeholder_hint)
{
    ui_rrect(x, y, w, h, 8, COL_BG);
    bool small = w < 80;
    if (hidden) {
        ui_rrect(x + 2, y + 2, w - 4, h - 4, 7, C2D_Color32(0x3A, 0x16, 0x18, 0xFF));
        ui_text_center(x + w / 2, y + h / 2 - (small ? 7 : 14), small ? 0.42f : 0.55f, COL_RED, "NSFW");
        if (!small) ui_text_center(x + w / 2, y + h / 2 + 4, 0.4f, COL_DIM,
                                   TR(BTN_A " pour afficher", BTN_A " to show"));
        return;
    }
    ImgState st = IMGS_LOADING;
    const C2D_Image *im = (load && url && *url) ? img_get(url, kind, &st) : NULL;
    if (im) {
        img_draw_fit(im, x + 2, y + 2, w - 4, h - 4, 1, 0, 0);
    } else if (load && st == IMGS_FAILED) {
        ui_text_center(x + w / 2, y + h / 2 - 6, 0.38f, COL_DIM, TR("image indisponible", "image unavailable"));
    } else if (load) {
        ui_spinner(x + w / 2, y + h / 2, small ? 8 : 12, COL_DIM);
    } else {
        /* icône « image » */
        float cx = x + w / 2, cy = y + h / 2, s = small ? 1.0f : 1.4f;
        C2D_DrawTriangle(cx - 18 * s, cy + 12 * s, COL_DIM, cx - 2 * s, cy - 10 * s, COL_DIM,
                         cx + 12 * s, cy + 12 * s, COL_DIM, 0.5f);
        C2D_DrawTriangle(cx + 2 * s, cy + 12 * s, COL_LINE, cx + 12 * s, cy - 2 * s, COL_LINE,
                         cx + 22 * s, cy + 12 * s, COL_LINE, 0.5f);
        C2D_DrawCircleSolid(cx + 14 * s, cy - 12 * s, 0.5f, 4 * s, COL_DIM);
        if (placeholder_hint && !small) ui_text_center(cx, y + h - 22, 0.4f, COL_DIM, placeholder_hint);
    }
    if (video && !hidden) {
        float r = small ? 10 : 18;
        C2D_DrawCircleSolid(x + w / 2, y + h / 2, 0.5f, r, COL_SCRIM);
        C2D_DrawTriangle(x + w / 2 - r * 0.35f, y + h / 2 - r * 0.5f, COL_OVERLAY,
                         x + w / 2 - r * 0.35f, y + h / 2 + r * 0.5f, COL_OVERLAY,
                         x + w / 2 + r * 0.55f, y + h / 2, COL_OVERLAY, 0.5f);
    }
}

/* ------------------------------------------------------------------ */
/* Rendu : fil                                                        */

static void draw_card(int i, float y)
{
    const Post *p = &g_feed.items[i];
    const Card *c = &g_cards[i];
    bool sel = (i == g_sel);
    ui_card(CARD_X, y, CARD_W, c->h, 9, sel);

    bool left = g_cfg.thumb_left && has_media(p); /* miniature à gauche : le texte se décale */
    float tx = CARD_X + PAD + (left ? THUMB + PAD : 0), ty = y + PAD;
    char buf[160], age[24];
    snprintf(buf, sizeof(buf), "r/%s", p->sub);
    ui_text(tx, ty, 0.4f, COL_ACCENT2, buf);
    float sw = ui_text_width(buf, 0.4f);
    fmt_age(age, sizeof(age), p->created);
    snprintf(buf, sizeof(buf), " · u/%s · %s", p->author, age);
    ui_text(tx + sw, ty, 0.4f, COL_DIM, buf);
    ty += ui_line_height(0.4f) + 3;

    doc_draw(&c->title, tx, ty, CARD_W, SCR_H, 0, -1);
    ty += c->title.h + 5;

    char score[16], ncom[16];
    fmt_num(score, sizeof(score), p->score);
    fmt_num(ncom, sizeof(ncom), p->ncomments);
    float x = tx;
    ui_icon_up(x, ty + 2, 9, COL_ACCENT);
    ui_text(x + 12, ty, 0.42f, COL_TEXT, score);
    x += 12 + ui_text_width(score, 0.42f) + 10;
    int downs;
    if (post_downvotes(p, &downs, NULL)) { /* votes négatifs (estimés), quand le ratio est connu */
        char dn[16];
        fmt_num(dn, sizeof(dn), downs);
        ui_icon_down(x, ty + 2, 9, COL_LINK);
        ui_text(x + 12, ty, 0.42f, COL_TEXT, dn);
        x += 12 + ui_text_width(dn, 0.42f) + 10;
    }
    ui_icon_comment(x, ty + 2, 10, COL_DIM);
    ui_text(x + 13, ty, 0.42f, COL_DIM, ncom);
    x += 13 + ui_text_width(ncom, 0.42f) + 10;

    float limit = CARD_X + CARD_W - PAD - (has_media(p) && !left ? THUMB + PAD : 0);
    const char *vid = TR("Vidéo", "Video"), *gal = TR("Galerie", "Gallery");
    if (p->nsfw && x + ui_pill_width("NSFW", 0.38f) < limit)
        x += ui_pill(x, ty, "NSFW", 0.38f, COL_RED, COL_ONACC) + 4;
    if (p->is_video && x + ui_pill_width(vid, 0.38f) < limit)
        x += ui_pill(x, ty, vid, 0.38f, C2D_Color32(0x1E, 0x4E, 0x78, 0xFF), COL_ONACC) + 4;
    if (p->is_gallery && x + ui_pill_width(gal, 0.38f) < limit)
        x += ui_pill(x, ty, gal, 0.38f, C2D_Color32(0x2E, 0x5E, 0x3A, 0xFF), COL_ONACC) + 4;
    if (p->flair[0] && x + ui_pill_width(p->flair, 0.38f) < limit)
        x += ui_pill(x, ty, p->flair, 0.38f, COL_LINE, COL_TEXT) + 4;

    if (has_media(p)) {
        const char *t = card_thumb(p);
        draw_media_box(t, left ? CARD_X + PAD : CARD_X + CARD_W - PAD - THUMB, y + PAD, THUMB, THUMB, IMG_THUMB,
                       t != NULL, p->is_video, media_hidden(p), NULL);
    }
}

/* Rangée de l'accueil : pastilles r/xxx (abonnements en orange, suggestions en gris) */
#define CHIP_SC  0.45f
#define CHIP_GAP 6.0f

static float chip_x(int i) /* position (sans défilement) de la pastille i */
{
    float x = 0;
    for (int k = 0; k < i; k++) {
        char b[72];
        snprintf(b, sizeof(b), "r/%.63s", g_chips[k]);
        x += ui_pill_width(b, CHIP_SC) + CHIP_GAP;
    }
    return x;
}

static void chip_ensure_visible(void)
{
    char b[72];
    snprintf(b, sizeof(b), "r/%.63s", g_chips[g_chip_sel]);
    float x = chip_x(g_chip_sel), w = ui_pill_width(b, CHIP_SC);
    float view = CARD_W - 16;
    if (x < g_chip_to) g_chip_to = x;
    if (x + w > g_chip_to + view) g_chip_to = x + w - view;
    float total = chip_x(g_nchips);
    if (g_chip_to > total - view) g_chip_to = total - view;
    if (g_chip_to < 0) g_chip_to = 0;
}

static void chip_move(int d)
{
    if (g_nchips == 0) return;
    int before = g_chip_sel;
    g_chip_sel += d;
    if (g_chip_sel < 0) g_chip_sel = 0;
    if (g_chip_sel >= g_nchips) g_chip_sel = g_nchips - 1;
    if (g_chip_sel != before) sfx_play(SFX_NAV);
    chip_ensure_visible();
}

static void draw_home_strip(float y)
{
    bool focus = g_sel < 0;
    ui_card(CARD_X, y, CARD_W, STRIP_H, 9, focus);
    float x = CARD_X + 8 - g_chip_scroll;
    float py = y + (STRIP_H - ui_line_height(CHIP_SC) - 2) / 2;
    for (int i = 0; i < g_nchips; i++) {
        char b[72];
        snprintf(b, sizeof(b), "r/%.63s", g_chips[i]);
        float w = ui_pill_width(b, CHIP_SC);
        if (x + w > CARD_X && x < CARD_X + CARD_W) {
            bool sel = focus && i == g_chip_sel;
            bool sub = i < g_nchip_subs;
            if (sel) ui_rrect(x - 2, py - 2, w + 4, ui_line_height(CHIP_SC) + 6, 7, COL_WHITE);
            ui_pill(x, py, b, CHIP_SC, sub ? COL_ACCENT : COL_CARD_HI, sub ? COL_ONACC : COL_WHITE);
        }
        x += w + CHIP_GAP;
    }
    /* bords : la rangée défile horizontalement */
    C2D_DrawRectSolid(CARD_X - 2, y, 0.5f, 4, STRIP_H, COL_BG);
    C2D_DrawRectSolid(CARD_X + CARD_W - 2, y, 0.5f, 4, STRIP_H, COL_BG);
}

/* Écran du bas quand la rangée est sélectionnée : les pastilles en boutons tactiles */
static void draw_home_chips_bottom(void)
{
    ui_text(12, 8, 0.5f, COL_WHITE, g_nchip_subs ? TR("Abonnements et suggestions", "Subscriptions and suggestions")
                                                 : TR("Suggestions", "Suggestions"));
    const int per = 15, cols = 3;
    int page = g_chip_sel / per;
    float bw = (BOT_W - 16 - (cols - 1) * 4) / cols, bh = 26;
    for (int k = 0; k < per; k++) {
        int i = page * per + k;
        if (i >= g_nchips) break;
        float x = 8 + (k % cols) * (bw + 4), y = 30 + (k / cols) * (bh + 4);
        char b[72];
        snprintf(b, sizeof(b), "r/%.63s", g_chips[i]);
        if (ui_button(x, y, bw, bh, b, i == g_chip_sel || i < g_nchip_subs, true)) {
            g_chip_sel = i;
            g_act = ACT_OPEN;
        }
    }
    ui_text_center(BOT_W / 2, TOOL_Y - 18, 0.38f, COL_DIM,
                   TR(BTN_DPAD " gauche/droite choisir · " BTN_A " ouvrir · bas : posts",
                      BTN_DPAD " left/right choose · " BTN_A " open · down: posts"));
}

static void draw_feed_top(void)
{
    ui_screen_begin(g_top, TOP_W);
    float off = -g_scroll;
    if (home_strip()) {
        float sy = HEAD_H + 6 + off;
        if (sy + STRIP_H > HEAD_H - 4) draw_home_strip(sy);
    }

    for (int i = 0; i < g_ncards; i++) {
        float y = g_cards[i].y + off;
        if (y > SCR_H || y + g_cards[i].h < HEAD_H) continue;
        draw_card(i, y);
    }

    if (g_feed.after[0]) {
        float y = g_feed_h - 38 + off;
        bool sel = (g_sel == g_feed.n);
        ui_card(CARD_X, y, CARD_W, 28, 9, sel);
        if (loading(JOB_FEED, 1)) {
            ui_spinner(TOP_W / 2 - 50, y + 14, 6, COL_ACCENT);
            ui_text(TOP_W / 2 - 38, y + 7, 0.45f, COL_DIM, TR("Chargement...", "Loading..."));
        } else {
            ui_text_center(TOP_W / 2, y + 7, 0.45f, COL_LINK, TR(BTN_A " Charger plus", BTN_A " Load more"));
        }
    }

    char title[96];
    feed_title(title, sizeof(title));
    if (g_feed.n == 0) {
        if (loading(JOB_FEED, 0)) {
            ui_spinner(TOP_W / 2, 118, 16, COL_ACCENT);
            char msg[128];
            snprintf(msg, sizeof(msg), TR("Chargement de %s", "Loading %s"), title);
            ui_text_center(TOP_W / 2, 146, 0.5f, COL_DIM, msg);
            ui_text_center(TOP_W / 2, 166, 0.4f, COL_DIM, TR(BTN_B " annuler", BTN_B " cancel"));
        } else if (g_status[0]) {
            float h = g_status_doc.h + 2 * PAD + 22;
            float y = 60;
            ui_rrect(CARD_X, y, CARD_W, h, 10, COL_CARD);
            ui_text(CARD_X + PAD, y + PAD, 0.5f, COL_RED, TR("Impossible de charger", "Couldn't load"));
            doc_draw(&g_status_doc, CARD_X + PAD, y + PAD + 20, CARD_W, SCR_H, 0, -1);
            ui_text_center(TOP_W / 2, y + h + 10, 0.42f, COL_DIM,
                           TR(BTN_X " réessayer   " BTN_Y " autre subreddit",
                              BTN_X " retry   " BTN_Y " another subreddit"));
        } else if (!job_busy() && !g_has_pending) {
            ui_text_center(TOP_W / 2, 110, 0.5f, COL_DIM, TR("Aucun post.", "No posts."));
        }
    }

    draw_scrollbar(TOP_W - 4, HEAD_H + 2, SCR_H - HEAD_H - 4, g_feed_h, g_scroll);

    char right[48];
    snprintf(right, sizeof(right), "%s",
             !strncmp(g_source, "Archive", 7) ? TR("Récents (archive)", "Newest (archive)") : sort_label(g_sort));
    draw_header(TOP_W, title, right, job_busy() || g_has_pending);
    ui_draw_toast(TOP_W);
}

static void draw_feed_bottom(void)
{
    ui_screen_begin(g_bot, BOT_W);

    if (g_sel >= 0 && g_sel < g_feed.n) {
        const Post *p = &g_feed.items[g_sel];
        build_info_doc();
        float y = 8;
        if (has_media(p)) {
            /* on attend que la sélection se stabilise avant de télécharger l'aperçu */
            bool load = g_cfg.images != IMAGES_NONE && g_sel_stable > 12;
            draw_media_box(post_media(p), 8, y, BOT_W - 16, 116, IMG_PREVIEW, load, p->is_video,
                           media_hidden(p), TR(BTN_A " ouvrir le post", BTN_A " open post"));
            y += 116 + 8;
        }
        ui_rrect(8, y, BOT_W - 16, TOOL_Y - y - 6, 9, COL_CARD);
        doc_draw(&g_info, 16, y + 6, BOT_W - 32, TOOL_Y - y - 14, 0, -1);
        C2D_DrawRectSolid(8, TOOL_Y - 6, 0.5f, BOT_W - 16, 6, COL_BG); /* masque le débordement */

        if (ui_touch_tap() && ui_touch_y() < TOOL_Y) g_act = ACT_OPEN;
    } else if (g_sel < 0 && home_strip()) {
        draw_home_chips_bottom();
    } else {
        ui_logo(BOT_W / 2, 52, 26);
        ui_text_center(BOT_W / 2, 86, 0.65f, COL_WHITE, "Reddit3DS");
        ui_text_center(BOT_W / 2, 110, 0.42f, COL_DIM,
                       TR(BTN_DPAD " naviguer   " BTN_A " ouvrir   " BTN_Y " subreddits",
                          BTN_DPAD " browse   " BTN_A " open   " BTN_Y " subreddits"));
        ui_text_center(BOT_W / 2, 126, 0.42f, COL_DIM,
                       TR(BTN_L BTN_R " tri   " BTN_X " actualiser   SELECT réglages",
                          BTN_L BTN_R " sort   " BTN_X " refresh   SELECT settings"));
        if (g_source[0]) {
            char src[128];
            snprintf(src, sizeof(src), TR("Source : %s", "Source: %s"), g_source);
            ui_text_center(BOT_W / 2, 154, 0.38f, COL_DIM, src);
        }
    }

    draw_toolbar_bg();
    /* sur un subreddit : bouton d'abonnement local en plus */
    bool one_sub = g_sub[0] && !strchr(g_sub, '+') && strncmp(g_sub, "user:", 5) && strncmp(g_sub, "search:", 7);
    const float by = TOOL_Y + 5, bh = 26, bw = one_sub ? 49 : 59, st = bw + 4;
    float bx = 5;
    if (ui_button(bx, by, bw, bh, BTN_Y " Subs", false, true)) g_act = ACT_SEARCH;
    bx += st;
    if (ui_button(bx, by, bw, bh, g_cfg.lr_mode == LR_PAGE ? TR(BTN_DPAD " Tri", BTN_DPAD " Sort") : TR(BTN_R " Tri", BTN_R " Sort"),
                  false, true))
        g_act = ACT_SORT_NEXT;
    bx += st;
    if (ui_button(bx, by, bw, bh, TR(BTN_X " Actu.", BTN_X " Reload"), false, true)) g_act = ACT_REFRESH;
    bx += st;
    if (ui_button(bx, by, bw, bh, "...", false, true)) g_act = ACT_MENU; /* Social, Paramètres, serveurs... */
    bx += st;
    if (one_sub) {
        bool subbed = settings_is_sub(g_sub);
        if (ui_button(bx, by, bw, bh, subbed ? TR("Abonné", "Joined") : TR("+ Abo.", "+ Join"), !subbed, true))
            g_act = ACT_SUBSCRIBE;
        bx += st;
    }
    if (ui_button(bx, by, BOT_W - 5 - bx, bh, TR(BTN_A " Ouvrir", BTN_A " Open"), true, g_sel < feed_items()))
        g_act = ACT_OPEN;
}

/* ------------------------------------------------------------------ */
/* Rendu : post                                                       */

static void draw_post_top(void)
{
    const Post *p = cur_post();
    ui_screen_begin(g_top, TOP_W);
    if (!p) return;

    if (g_body_img_y >= 0) {
        float iy = HEAD_H + g_body_img_y - g_body_scroll;
        if (iy < SCR_H && iy + BODY_IMG_H > HEAD_H) {
            bool hidden = media_hidden(p);
            bool load = (g_cfg.images != IMAGES_NONE || !strcmp(g_reveal_id, p->id)) && post_media(p)[0];
            /* expérimental : image en haute définition dès l'ouverture (la même que la visionneuse) */
            bool hd = post_hd(p);
            draw_media_box(hd ? post_full_url(p) : post_media(p), 10, iy, TOP_W - 20, BODY_IMG_H, hd ? IMG_FULL : IMG_PREVIEW, load, p->is_video,
                           hidden, TR(BTN_A " afficher l'image", BTN_A " show image"));
            if (!hidden && (load || p->video_id[0])) {
                const char *hint = p->video_id[0] ? TR(BTN_A " lire la vidéo", BTN_A " play video")
                                                  : TR(BTN_A " plein écran", BTN_A " full screen");
                float pw = ui_pill_width(hint, 0.38f);
                ui_pill(TOP_W - 16 - pw, iy + BODY_IMG_H - 20, hint, 0.38f, COL_BAR, COL_WHITE);
            }
        }
    }
    doc_draw(&g_body, 0, HEAD_H, TOP_W, SCR_H - HEAD_H, g_body_scroll, -1);
    draw_scrollbar(TOP_W - 4, HEAD_H + 2, SCR_H - HEAD_H - 4, g_body.h, g_body_scroll);

    char title[96], score[16], right[32];
    snprintf(title, sizeof(title), "r/%s", p->sub);
    fmt_num(score, sizeof(score), p->score);
    int pct;
    if (post_downvotes(p, NULL, &pct)) snprintf(right, sizeof(right), "%s pts · %d %%", score, pct);
    else snprintf(right, sizeof(right), "%s pts", score);
    Job *cur = job_current();
    if (cur && cur->type == JOB_TRANSLATE && job_busy() && cur->ntexts > 0 && !strcmp(cur->post_id, p->id))
        snprintf(right, sizeof(right), TR("Traduction %d %%", "Translating %d %%"), cur->progress * 100 / cur->ntexts);
    else if (g_tr_n && g_tr_show && !strcmp(g_tr_post, p->id))
        snprintf(right, sizeof(right), TR("Traduit · %s", "Translated · %s"), settings_tr_code(g_cfg.tr_lang));
    draw_header(TOP_W, title, right, loading(JOB_COMMENTS, -1) || loading(JOB_TRANSLATE, -1));
    ui_draw_toast(TOP_W);
}

/* ------------------------------------------------------------------ */
/* Médias et liens des commentaires                                   */

static void add_hit(float x, float y, float w, float h, int idx, int what)
{
    if (g_nhits >= (int)(sizeof(g_hits) / sizeof(g_hits[0]))) return;
    g_hits[g_nhits++] = (Hit){ x, y, w, h, idx, what };
}

static bool clip_is(const char *url)
{
    return url && video_is_clip() && !strcmp(video_clip_url(), url);
}

/* Vignette d'un commentaire : image, ou GIF / MP4 animé (celui du commentaire sélectionné) */
static void draw_comment_media(const Comment *c, int i, float x, float y)
{
    const float w = CM_MEDIA_W, h = CM_MEDIA_H;
    if (c->media_kind == CM_IMAGE) {
        draw_media_box(c->media, x, y, w, h, IMG_THUMB, g_cfg.images != IMAGES_NONE, false, false,
                       TR("toucher : afficher", "tap to show"));
    } else {
        ui_rrect(x, y, w, h, 8, COL_BG);
        const C2D_Image *im = clip_is(c->media) ? video_image() : NULL;
        if (im) {
            img_draw_fit(im, x + 2, y + 2, w - 4, h - 4, 1, 0, 0);
        } else if (clip_is(c->media) && video_status() != VS_ERROR) {
            ui_spinner(x + w / 2, y + h / 2, 10, COL_DIM);
        } else {
            float cx = x + w / 2, cy = y + h / 2;
            C2D_DrawCircleSolid(cx, cy, 0.5f, 16, COL_SCRIM);
            C2D_DrawTriangle(cx - 5, cy - 8, COL_OVERLAY, cx - 5, cy + 8, COL_OVERLAY, cx + 9, cy, COL_OVERLAY, 0.5f);
        }
        ui_pill(x + 4, y + 4, "GIF", 0.34f, COL_SCRIM, COL_OVERLAY);
    }
    add_hit(x, y, w, h, i, HIT_MEDIA);
}

static void open_viewer_url(const char *url)
{
    if (!url || !*url) return;
    snprintf(g_view_url, sizeof(g_view_url), "%s", url);
    g_zoom = 1;
    g_pan_x = g_pan_y = 0;
    g_view_back = g_screen;
    g_screen = SCR_IMAGE;
}

/* GIF / MP4 en plein écran (lecteur vidéo, en boucle, sans son) */
static void open_clip_url(const char *url, bool gif)
{
    g_video_back = g_screen;
    g_screen = SCR_VIDEO;
    g_vid_tab = 0;
    g_zoom = 1;
    g_pan_x = g_pan_y = 0;
    g_scrubbing = false;
    if (!clip_is(url) && !video_open_clip(url, gif)) ui_toast(video_error());
}

static void open_comment_target(int idx, int what)
{
    if (idx < 0 || idx >= g_comments.n) return;
    const Comment *c = &g_comments.items[idx];
    g_com_sel = idx;
    if (what == HIT_MORE) {
        request_more(idx);
        return;
    }
    if (what == HIT_LINK && c->link) {
        open_link(c->link);
    } else if (what == HIT_MEDIA && c->media) {
        sfx_play(SFX_OPEN);
        if (c->media_kind == CM_IMAGE) open_viewer_url(c->media);
        else open_clip_url(c->media, c->media_kind == CM_CLIP_GIF);
    }
}

/* ------------------------------------------------------------------ */
/* Liens                                                              */

/* Extension du chemin (sans la requête), en minuscules */
static void url_ext(const char *path, char *ext, size_t n)
{
    ext[0] = '\0';
    const char *q = strpbrk(path, "?#");
    size_t len = q ? (size_t)(q - path) : strlen(path);
    const char *dot = NULL;
    for (size_t i = 0; i < len; i++) {
        if (path[i] == '/') dot = NULL;
        else if (path[i] == '.') dot = path + i + 1;
    }
    if (!dot) return;
    size_t k = 0;
    while (dot + k < path + len && k + 1 < n) { ext[k] = (char)tolower((unsigned char)dot[k]); k++; }
    ext[k] = '\0';
}

/* Segment n° idx du chemin "/a/b/c" (0 = "a") */
static bool path_seg(const char *path, int idx, char *out, size_t n)
{
    const char *p = path;
    for (int i = 0; ; i++) {
        while (*p == '/') p++;
        if (!*p || *p == '?' || *p == '#') return false;
        const char *e = p;
        while (*e && *e != '/' && *e != '?' && *e != '#') e++;
        if (i == idx) {
            size_t l = (size_t)(e - p) < n - 1 ? (size_t)(e - p) : n - 1;
            memcpy(out, p, l);
            out[l] = '\0';
            return true;
        }
        p = e;
    }
}

static bool g_audio_restart; /* audio coupé pendant le navigateur : relancé une fois revenu (et HOME traité) */

/* Navigateur internet de la 3DS (applet système). Il ne gère que TLS 1.1 : beaucoup de sites HTTPS récents
 * refusent la connexion. Depuis le Homebrew Launcher (.3dsx), lancer une applet système n'est pas fiable. */
static void open_browser(const char *url)
{
    char msg[160];
    if (envIsHomebrew()) {
        snprintf(msg, sizeof(msg), TR("Version .3dsx : navigateur indisponible. Lien : %.100s", ".3dsx build: no browser. Link: %.100s"), url);
        ui_toast(msg);
        sfx_play(SFX_ERROR);
        return;
    }
    static char buf[1024];
    memset(buf, 0, sizeof(buf));
    snprintf(buf, sizeof(buf), "%s", url); /* l'URL est lue au début du bloc de paramètres (3dbrew) */
    /* Le DSP est mis en veille au lancement, réveillé au retour, puis remis en veille aussitôt si on a quitté le
     * navigateur par HOME : avec la musique (ou une vidéo) encore active, ce double passage pouvait bloquer la
     * transition vers le menu HOME (écran blanc). Le son est donc entièrement coupé pendant le navigateur et
     * relancé par la boucle principale, une fois le passage par le menu HOME terminé. */
    video_close();
    audio_exit();
    services_release();
    aptLaunchSystemApplet(APPID_WEB, buf, sizeof(buf), 0);
    g_audio_restart = true;
}

/* ------------------------------------------------------------------ */
/* Apps dédiées : sdmc:/3ds/reddit3ds/apps.txt associe un site à une app installée */

#define APPS_FILE "sdmc:/3ds/reddit3ds/apps.txt"
#define MAX_APPS 16
typedef struct { char domain[64]; u64 tid; char name[40]; } AppLink;
static AppLink g_apps[MAX_APPS];
static int     g_napps;
static int     g_qr_app = -1;   /* app proposée pour le lien affiché (-1 : aucune) */
static bool    g_quit;          /* quitter Red3D (lancement d'une autre app) */

static const char APPS_README[] =
    "# Red3D : ouvrir certains liens avec une app installée sur la 3DS\n"
    "# Une ligne par site :   domaine = identifiant_du_titre  Nom affiché\n"
    "# L'identifiant (Title ID) se lit dans FBI (Titres > l'app). Exemple (à adapter) :\n"
    "#   github.com = 0x000400000F800100 GitHub3DS\n"
    "# Le lien est transmis à l'app au lancement : seules les apps prévues pour le lire l'ouvriront\n"
    "# directement, les autres démarrent simplement. Red3D se ferme pour lancer l'app.\n";

static void apps_load(void)
{
    FILE *f = fopen(APPS_FILE, "r");
    if (!f) { /* premier lancement : fichier d'exemple */
        f = fopen(APPS_FILE, "w");
        if (f) { fputs(APPS_README, f); fclose(f); }
        return;
    }
    char line[256];
    while (fgets(line, sizeof(line), f) && g_napps < MAX_APPS) {
        char *h = strchr(line, '#');
        if (h) *h = '\0';
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = '\0';
        AppLink *a = &g_apps[g_napps];
        if (sscanf(line, " %63s", a->domain) != 1) continue;
        char *end = NULL;
        a->tid = strtoull(eq + 1, &end, 0);
        if (!a->tid || !end) continue;
        while (*end == ' ' || *end == '\t') end++;
        end[strcspn(end, "\r\n")] = '\0';
        snprintf(a->name, sizeof(a->name), "%s", *end ? end : "App");
        for (char *c = a->domain; *c; c++) *c = (char)tolower((unsigned char)*c);
        g_napps++;
    }
    fclose(f);
}

/* App associée à l'hôte (domaine exact ou sous-domaine), -1 sinon */
static int app_for_host(const char *host)
{
    for (int i = 0; i < g_napps; i++) {
        size_t hl = strlen(host), dl = strlen(g_apps[i].domain);
        if (!strcmp(host, g_apps[i].domain) || (hl > dl && host[hl - dl - 1] == '.' && !strcmp(host + hl - dl, g_apps[i].domain)))
            return i;
    }
    return -1;
}

/* Lance l'app : Red3D se ferme proprement, puis le système démarre l'app avec le lien en paramètre */
static void launch_app(int i, const char *url)
{
    if (i < 0 || i >= g_napps) return;
    if (envIsHomebrew()) {
        ui_toast(TR("Version .3dsx : lancement d'app indisponible", ".3dsx build: can't launch apps"));
        return;
    }
    static u8 hmac[0x20];
    static char arg[1024];
    snprintf(arg, sizeof(arg), "%s", url);
    aptSetChainloader(g_apps[i].tid, MEDIATYPE_SD);
    aptSetChainloaderArgs(arg, strlen(arg) + 1, hmac);
    g_quit = true;
}

/* ------------------------------------------------------------------ */
/* Lien externe : QR code (à scanner avec un téléphone) ou navigateur */

#define QR_MAX_VERSION 25
static uint8_t g_qr[qrcodegen_BUFFER_LEN_FOR_VERSION(QR_MAX_VERSION)];
static bool    g_qr_ok;
static char    g_qr_url[1024];
static Screen  g_qr_back = SCR_POST;
static Doc     g_qr_doc;

static void open_qr(const char *url)
{
    static uint8_t tmp[qrcodegen_BUFFER_LEN_FOR_VERSION(QR_MAX_VERSION)];
    snprintf(g_qr_url, sizeof(g_qr_url), "%s", url);
    /* correction d'erreur faible : le plus petit QR possible, donc des modules plus gros */
    g_qr_ok = qrcodegen_encodeText(g_qr_url, tmp, g_qr, qrcodegen_Ecc_LOW, 1, QR_MAX_VERSION,
                                   qrcodegen_Mask_AUTO, true);
    doc_free(&g_qr_doc);
    doc_text(&g_qr_doc, g_qr_url, 0.45f, 0, CARD_W - 2 * PAD, COL_LINK, 0);
    doc_truncate(&g_qr_doc, 5);
    if (g_screen != SCR_QR) g_qr_back = g_screen;
    g_screen = SCR_QR;
}

static void close_qr(void)
{
    g_screen = g_qr_back;
}

static void draw_qr_top(void)
{
    ui_screen_begin(g_top, TOP_W);
    float y = HEAD_H + 10;
    ui_card(CARD_X, y, CARD_W, g_qr_doc.h + 2 * PAD, 9, false);
    ui_layer(0);
    doc_draw(&g_qr_doc, CARD_X + PAD, y + PAD, CARD_W, SCR_H, 0, -1);
    y += g_qr_doc.h + 2 * PAD + 12;
    Doc d;
    memset(&d, 0, sizeof(d));
    doc_text(&d, g_cfg.link_mode == LINK_QR
                     ? TR("Scanne le QR code de l'écran du bas avec l'appareil photo de ton téléphone pour ouvrir le lien.",
                          "Scan the QR code on the bottom screen with your phone's camera to open the link.")
                     : TR("Scanne le QR code de l'écran du bas avec ton téléphone, ou appuie sur " BTN_A " pour l'ouvrir "
                          "dans le navigateur de la 3DS (sites récents souvent refusés : il ne gère que TLS 1.1).",
                          "Scan the QR code on the bottom screen with your phone, or press " BTN_A " to open it in the 3DS "
                          "browser (recent sites often fail: it only supports TLS 1.1)."),
             0.45f, CARD_X + 4, CARD_W - 8, COL_TEXT, 0);
    doc_draw(&d, 0, y, TOP_W, SCR_H, 0, -1);
    doc_free(&d);
    draw_header(TOP_W, TR("Ouvrir le lien", "Open link"), NULL, false);
    ui_draw_toast(TOP_W);
}

static void draw_qr_bottom(void)
{
    ui_screen_begin(g_bot, BOT_W);
    const float avail = TOOL_Y - 8;
    if (g_qr_ok) {
        int n = qrcodegen_getSize(g_qr);
        int scale = (int)(avail / (n + 8)); /* + marge blanche de 4 modules de chaque côté */
        if (scale < 1) scale = 1;
        float side = (float)(n + 8) * scale;
        float x0 = (BOT_W - side) / 2, y0 = (TOOL_Y - side) / 2;
        /* toujours noir sur blanc pur, quel que soit le thème (lisibilité par les téléphones) */
        C2D_DrawRectSolid(x0, y0, 0.5f, side, side, C2D_Color32(0xFF, 0xFF, 0xFF, 0xFF));
        u32 black = C2D_Color32(0, 0, 0, 0xFF);
        for (int yy = 0; yy < n; yy++)
            for (int xx = 0; xx < n; xx++)
                if (qrcodegen_getModule(g_qr, xx, yy))
                    C2D_DrawRectSolid(x0 + (xx + 4) * scale, y0 + (yy + 4) * scale, 0.5f, scale, scale, black);
        if (scale < 2)
            ui_text_center(BOT_W / 2, TOOL_Y - 16, 0.36f, COL_DIM, TR("Lien long : QR très dense", "Long link: very dense QR"));
    } else {
        ui_text_center(BOT_W / 2, 90, 0.48f, COL_RED, TR("Lien trop long pour un QR code", "Link too long for a QR code"));
    }
    draw_toolbar_bg();
    const float by = TOOL_Y + 5, bh = 26;
    bool app = g_qr_app >= 0;
    if (ui_button(6, by, app ? 70 : 100, bh, TR(BTN_B " Retour", BTN_B " Back"), false, true)) g_act = ACT_BACK;
    if (g_cfg.link_mode != LINK_QR && ui_button(app ? 80 : 110, by, app ? 116 : 204, bh, TR(BTN_A " Navigateur 3DS", BTN_A " 3DS browser"), !app, true))
        g_act = ACT_BROWSER;
    if (app) {
        char lab[64];
        snprintf(lab, sizeof(lab), BTN_Y " %s", g_apps[g_qr_app].name);
        if (ui_button(200, by, 114, bh, lab, true, true)) g_act = ACT_APP;
    }
}

static void qr_open_browser(void)
{
    open_browser(g_qr_url);
}

static void qr_open_app(void)
{
    launch_app(g_qr_app, g_qr_url);
}

static void input_qr(u32 down)
{
    if (down & KEY_B) g_act = ACT_BACK;
    if ((down & KEY_A) && g_cfg.link_mode != LINK_QR) g_act = ACT_BROWSER;
    if ((down & KEY_Y) && g_qr_app >= 0) g_act = ACT_APP;
}

/* Ouvre un lien : dans Red3D quand c'est possible (subreddit, post, image, vidéo Reddit, GIF), sinon le navigateur */
static void open_link(const char *url)
{
    if (!url || !*url) return;
    sfx_play(SFX_OPEN);
    char host[96] = "", seg0[96], seg1[96], seg2[32], seg3[160], ext[8];
    const char *h = strstr(url, "://");
    h = h ? h + 3 : url;
    size_t hl = 0;
    while (h[hl] && h[hl] != '/' && h[hl] != '?' && h[hl] != ':' && hl + 1 < sizeof(host)) {
        host[hl] = (char)tolower((unsigned char)h[hl]);
        hl++;
    }
    host[hl] = '\0';
    const char *path = h + hl;
    while (*path == ':') { while (*path && *path != '/') path++; } /* port */
    const char *hs = host;
    static const char *PFX[] = { "www.", "old.", "new.", "np.", "m." };
    for (int i = 0; i < 5; i++)
        if (!strncmp(hs, PFX[i], strlen(PFX[i]))) { hs += strlen(PFX[i]); break; }
    url_ext(path, ext, sizeof(ext));

    /* lien court redd.it/ID : le post, sans subreddit (Redlib sait ouvrir /comments/ID) */
    if (!strcmp(host, "redd.it") && path_seg(path, 0, seg0, sizeof(seg0))) {
        char id[16];
        snprintf(id, sizeof(id), "%.15s", seg0);
        int idx = feed_add_stub(&g_feed, "", id, "");
        if (idx >= 0) { build_cards(); open_post(idx); }
        return;
    }
    /* Reddit, ou une instance Redlib (mêmes chemins) */
    bool reddit_like = !strcmp(hs, "reddit.com") || strstr(host, "redlib") || strstr(host, "libreddit") ||
                       strstr(host, "safereddit");
    for (int i = 0; !reddit_like && i < reddit_instance_count(); i++)
        if (!strcasecmp(host, reddit_instance(i))) reddit_like = true;
    if (reddit_like && path_seg(path, 0, seg0, sizeof(seg0))) {
        if ((!strcmp(seg0, "u") || !strcmp(seg0, "user")) && path_seg(path, 1, seg1, sizeof(seg1))) {
            char t[96];
            snprintf(t, sizeof(t), "user:%.63s", seg1);
            open_feed_target(t); /* posts de l'utilisateur */
            return;
        }
        if (!strcmp(seg0, "comments") && path_seg(path, 1, seg1, sizeof(seg1))) {
            char id[16];
            snprintf(id, sizeof(id), "%.15s", seg1);
            int idx = feed_add_stub(&g_feed, "", id, "");
            if (idx >= 0) { build_cards(); open_post(idx); }
            return;
        }
        if (!strcmp(seg0, "r") && path_seg(path, 1, seg1, sizeof(seg1))) {
            if (path_seg(path, 2, seg2, sizeof(seg2)) && !strcmp(seg2, "s")) {
                /* lien de partage /r/sub/s/xxx : il ne se résout que chez Reddit, on ouvre le subreddit */
                ui_toast(TR("Lien de partage : ouverture du subreddit", "Share link: opening the subreddit"));
                open_feed(seg1);
                return;
            }
            if (path_seg(path, 2, seg2, sizeof(seg2)) && !strcmp(seg2, "comments") && path_seg(path, 3, seg3, sizeof(seg3))) {
                /* post : ouvert dans Red3D (titre provisoire tiré de l'URL) */
                char id[16], title[160] = "";
                snprintf(id, sizeof(id), "%.15s", seg3);
                if (path_seg(path, 4, seg3, sizeof(seg3))) {
                    snprintf(title, sizeof(title), "%s", seg3);
                    for (char *c = title; *c; c++) if (*c == '_') *c = ' ';
                }
                int idx = feed_add_stub(&g_feed, seg1, id, title);
                if (idx >= 0) { build_cards(); open_post(idx); }
                return;
            }
            open_feed(seg1);
            return;
        }
    }
    if (!strcmp(host, "v.redd.it") && path_seg(path, 0, seg0, sizeof(seg0))) {
        open_video_id(seg0);
        return;
    }
    if (!strcmp(host, "media.giphy.com") || !strcmp(host, "i.giphy.com")) {
        if (!strcmp(ext, "mp4")) { open_clip_url(url, false); return; }
        if (!strcmp(ext, "gif")) { open_clip_url(url, true); return; }
    }
    if (!strcmp(hs, "giphy.com") && path_seg(path, 0, seg0, sizeof(seg0)) && !strcmp(seg0, "gifs") &&
        path_seg(path, 1, seg1, sizeof(seg1))) { /* giphy.com/gifs/titre-ID */
        const char *id = strrchr(seg1, '-');
        char u[160];
        snprintf(u, sizeof(u), "https://media.giphy.com/media/%s/giphy.mp4", id ? id + 1 : seg1);
        open_clip_url(u, false);
        return;
    }
    if (!strcmp(ext, "gifv") || (!strcmp(ext, "mp4") && strstr(host, "imgur"))) { /* Imgur : .gifv = MP4 */
        char u[600];
        snprintf(u, sizeof(u), "%.*s.mp4", (int)(strrchr(url, '.') - url), url);
        open_clip_url(u, false);
        return;
    }
    if (!strcmp(ext, "gif")) { open_clip_url(url, true); return; }
    if (!strcmp(ext, "jpg") || !strcmp(ext, "jpeg") || !strcmp(ext, "png")) { open_viewer_url(url); return; }
    int app = app_for_host(host); /* site associé à une app dans apps.txt */
    if (g_cfg.link_mode == LINK_BROWSER && app < 0) {
        open_browser(url);
    } else {
        open_qr(url); /* QR code à scanner avec un téléphone (+ navigateur 3DS, + app au choix) */
        g_qr_app = app;
    }
}

/* GIF du commentaire sélectionné : lu sur place quand la sélection reste dessus (sauf « réduire les animations ») */
static void comments_clip_update(void)
{
    static int prev = -1, stable;
    if (g_com_sel != prev) { prev = g_com_sel; stable = 0; } else if (stable < 1000) stable++;
    const Comment *c = (g_com_sel >= 0 && g_com_sel < g_comments.n) ? &g_comments.items[g_com_sel] : NULL;
    bool want = c && c->media && c->media_kind != CM_IMAGE && !g_cfg.reduce_motion;
    if (want && stable == 20 && !clip_is(c->media)) video_open_clip(c->media, c->media_kind == CM_CLIP_GIF);
    if (!want && video_is_clip()) video_close();
}

/* Liste des commentaires dans la zone (0, vy) - (BOT_W, vy + vh) de l'écran du bas */
static void draw_comment_list(float vy, float vh)
{
    g_nhits = 0;
    if (loading(JOB_COMMENTS, -1) && g_comments.n == 0) {
        ui_spinner(BOT_W / 2, vy + 90, 14, COL_ACCENT);
        ui_text_center(BOT_W / 2, vy + 114, 0.45f, COL_DIM,
                       TR("Chargement des commentaires...", "Loading comments..."));
    }

    for (int i = 0; i < g_com.nitems && i < g_comments.n; i++) {
        float top = g_com.items[i].top - g_com_scroll + vy;
        float bot = g_com.items[i].bot - g_com_scroll + vy;
        if (bot < vy) continue;
        if (top > vy + vh) break;
        const Comment *c = &g_comments.items[i];
        int d = g_com_depth ? g_com_depth[i] : 0;
        float cx = 6 + d * 7;
        bool sel = (i == g_com_sel);
        ui_rrect(cx, top, BOT_W - 6 - cx, bot - top, 7, sel ? COL_CARD_HI : COL_CARD);
        if (d > 0) ui_rrect(cx + 3, top + 4, 2.5f, bot - top - 8, 1, depth_color(c->depth));
        if (sel) ui_rrect(BOT_W - 9, top + 4, 2.5f, bot - top - 8, 1, COL_ACCENT);
        if (c->more && c->link) { /* toucher (ou A) : charger les réponses */
            add_hit(cx, top, BOT_W - 6 - cx, bot - top, i, HIT_MORE);
            const char *lab = loading(JOB_MORE, -1) ? TR("chargement...", "loading...") : TR("charger", "load");
            ui_pill(BOT_W - 16 - ui_pill_width(lab, 0.34f), top + (bot - top - ui_line_height(0.34f) - 2) / 2, lab, 0.34f, COL_ACCENT, COL_ONACC);
        }
        if (!c->more) {
            float tx = cx + 9;
            char author[96], score[16];
            snprintf(author, sizeof(author), "u/%s", c->author);
            ui_text(tx, top + 5, 0.4f, c->op ? COL_LINK : COL_ACCENT2, author);
            if (c->op) ui_pill(tx + ui_text_width(author, 0.4f) + 4, top + 4, "OP", 0.34f, COL_LINK, COL_BG);
            fmt_num(score, sizeof(score), c->score);
            float sw = ui_text_width(score, 0.4f);
            float sx = BOT_W - 16 - sw;
            ui_icon_up(sx - 11, top + 7, 8, COL_DIM);
            ui_text(sx, top + 5, 0.4f, COL_DIM, score);
            if (c->link) { /* lien du commentaire : pastille touchable */
                const char *lab = TR("Lien", "Link");
                float pw = ui_pill_width(lab, 0.34f), lx = sx - 11 - 8 - pw;
                ui_pill(lx, top + 4, lab, 0.34f, COL_LINK, COL_ONACC);
                add_hit(lx - 4, top, pw + 8, 20, i, HIT_LINK);
            }
            if (c->media && g_com_media_y && g_com_media_y[i] >= 0)
                draw_comment_media(c, i, tx, g_com_media_y[i] - g_com_scroll + vy);
        }
    }
    doc_draw(&g_com, 0, vy, BOT_W, vh, g_com_scroll, -1);
    draw_scrollbar(BOT_W - 4, vy + 2, vh - 4, g_com.h, g_com_scroll);
}

static void draw_post_bottom(void)
{
    ui_screen_begin(g_bot, BOT_W);

    draw_comment_list(0, TOOL_Y);

    draw_toolbar_bg();
    const Post *p = cur_post();
    const float by = TOOL_Y + 5, bh = 26, bw = 60; /* 5 boutons : le dernier ouvre le menu « … » */
    bool tr_on = g_tr_n && g_tr_show && p && !strcmp(g_tr_post, p->id);
    if (ui_button(6, by, bw, bh, TR(BTN_B " Retour", BTN_B " Back"), false, true)) g_act = ACT_BACK;
    bool vid = p && p->video_id[0];
    bool link = p && !vid && !has_media(p) && post_has_links(p);
    if (ui_button(70, by, bw, bh, vid ? TR(BTN_A " Vidéo", BTN_A " Video") : link ? TR(BTN_A " Lien", BTN_A " Link") : BTN_A " Image", false,
                  p && (has_media(p) || vid || link)))
        g_act = ACT_VIEW;
    if (ui_button(134, by, bw, bh, tr_on ? BTN_Y " Original" : TR(BTN_Y " Traduire", BTN_Y " Translate"),
                  true, p != NULL))
        g_act = ACT_TRANSLATE;
    if (ui_button(198, by, bw, bh, TR(BTN_X " Actu.", BTN_X " Reload"), false, true)) g_act = ACT_REFRESH;
    if (ui_button(262, by, 52, bh, "...", false, true)) g_act = ACT_MENU;
}

/* ------------------------------------------------------------------ */
/* Rendu : visionneuse                                                */

static const C2D_Image *viewer_image(ImgState *st)
{
    const C2D_Image *im = img_get(g_view_url, IMG_FULL, st);
    if (!im) im = img_get(g_view_url, IMG_PREVIEW, NULL); /* aperçu en attendant */
    return im;
}

/* Limite le déplacement de l'image zoomée (visionneuse et vidéo) */
static void clamp_pan(const C2D_Image *im)
{
    if (!im) { g_pan_x = g_pan_y = 0; return; }
    float iw, ih;
    img_size(im, &iw, &ih);
    float k = TOP_W / iw;
    if (ih * k > SCR_H) k = SCR_H / ih;
    float mx = (iw * k * g_zoom - TOP_W) / 2, my = (ih * k * g_zoom - SCR_H) / 2;
    if (mx < 0) mx = 0;
    if (my < 0) my = 0;
    if (g_pan_x > mx) g_pan_x = mx;
    if (g_pan_x < -mx) g_pan_x = -mx;
    if (g_pan_y > my) g_pan_y = my;
    if (g_pan_y < -my) g_pan_y = -my;
}

static void viewer_clamp(void)
{
    ImgState st;
    clamp_pan(viewer_image(&st));
}

static void draw_viewer_top(void)
{
    C2D_TargetClear(g_top, C2D_Color32(0, 0, 0, 0xFF));
    C2D_SceneBegin(g_top);
    ImgState st = IMGS_LOADING;
    const C2D_Image *im = viewer_image(&st);
    ui_layer(g_d_media); /* relief : image en retrait, derrière l'écran */
    if (im) img_draw_fit(im, 0, 0, TOP_W, SCR_H, g_zoom, g_pan_x, g_pan_y);
    ui_layer(0);
    if (st == IMGS_LOADING) ui_spinner(TOP_W - 18, 18, 8, COL_ACCENT);
    if (!im && st == IMGS_FAILED)
        ui_text_center(TOP_W / 2, 112, 0.5f, COL_DIM, TR("Image indisponible", "Image unavailable"));
    ui_draw_toast(TOP_W);
}

static void draw_viewer_bottom(void)
{
    ui_screen_begin(g_bot, BOT_W);
    const Post *p = cur_post();
    if (p) {
        Doc d;
        memset(&d, 0, sizeof(d));
        doc_text(&d, p->title, 0.5f, 0, BOT_W - 32, COL_WHITE, 0);
        doc_truncate(&d, 3);
        ui_rrect(8, 8, BOT_W - 16, d.h + 16, 9, COL_CARD);
        doc_draw(&d, 16, 16, BOT_W, SCR_H, 0, -1);
        doc_free(&d);
    }
    char z[32];
    snprintf(z, sizeof(z), "Zoom %d %%", (int)(g_zoom * 100 + 0.5f));
    ui_text_center(BOT_W / 2, 112, 0.55f, COL_TEXT, z);
    ui_text_center(BOT_W / 2, 136, 0.4f, COL_DIM,
                   TR(BTN_L BTN_R " zoom   stick / " BTN_DPAD " / glisser : déplacer",
                      BTN_L BTN_R " zoom   stick / " BTN_DPAD " / drag: pan"));

    draw_toolbar_bg();
    const float by = TOOL_Y + 5, bh = 26;
    if (ui_button(6, by, 70, bh, "-", false, g_zoom > 1)) g_act = ACT_ZOOM_OUT;
    if (ui_button(80, by, 70, bh, "+", false, g_zoom < 8)) g_act = ACT_ZOOM_IN;
    if (ui_button(154, by, 74, bh, TR(BTN_A " Ajuster", BTN_A " Fit"), false, true)) g_act = ACT_ZOOM_RESET;
    if (ui_button(232, by, 82, bh, TR(BTN_B " Retour", BTN_B " Back"), true, true)) g_act = ACT_BACK;
}

/* ------------------------------------------------------------------ */
/* Rendu : onglet Subs (barre de recherche + clavier)                  */

static void draw_search_bar(void)
{
    ui_rrect(CARD_X, SBAR_Y, CARD_W, SBAR_H, SBAR_H / 2, COL_CARD_HI);
    /* loupe */
    float cx = CARD_X + 17, cy = SBAR_Y + SBAR_H / 2 - 1;
    C2D_DrawCircleSolid(cx, cy, 0.5f, 6.5f, COL_DIM);
    C2D_DrawCircleSolid(cx, cy, 0.5f, 4.5f, COL_CARD_HI);
    for (int i = 0; i < 4; i++) C2D_DrawCircleSolid(cx + 5 + i * 1.3f, cy + 5 + i * 1.3f, 0.5f, 1.4f, COL_DIM);

    float tx = CARD_X + 32, ty = SBAR_Y + (SBAR_H - ui_line_height(0.5f)) / 2;
    if (g_query[0]) {
        ui_text(tx, ty, 0.5f, COL_WHITE, g_query);
        tx += ui_text_width(g_query, 0.5f) + 1;
    } else {
        ui_text(tx + 3, ty, 0.5f, COL_DIM, TR("Rechercher un subreddit...", "Search subreddits..."));
    }
    if ((g_ui_frame / 30) % 2 == 0) /* curseur clignotant */
        C2D_DrawRectSolid(tx, SBAR_Y + 7, 0.5f, 1.5f, SBAR_H - 14, COL_ACCENT);
    if (loading(JOB_SEARCH, -1)) ui_spinner(CARD_X + CARD_W - 18, SBAR_Y + SBAR_H / 2, 6, COL_ACCENT);
}

static void draw_search_top(void)
{
    ui_screen_begin(g_top, TOP_W);
    float off = -g_s_scroll;
    char buf[160];
    bool icons = g_cfg.images != IMAGES_NONE;

    for (int i = 0; i < g_nscards; i++) {
        const SubCard *c = &g_scards[i];
        float y = c->y + off;
        if (y > SCR_H || y + c->h < LIST_Y - 20) continue;
        if (c->section) ui_text(CARD_X + 4, y - 17, 0.42f, COL_DIM, c->section);
        bool sel = (i == g_s_sel);
        ui_card(CARD_X, y, CARD_W, c->h, 9, sel);
        const char *name = scard_name(c);

        if (c->kind != SC_RESULT) {
            ui_logo(CARD_X + 18, y + c->h / 2, 9);
            if (c->kind == SC_GOTO) snprintf(buf, sizeof(buf), TR("Aller à r/%s", "Go to r/%s"), name);
            else if (c->kind == SC_POSTQ) snprintf(buf, sizeof(buf), TR("Chercher « %s » dans les posts", "Search posts for \"%s\""), name);
            else if (c->kind == SC_USERQ) snprintf(buf, sizeof(buf), TR("Voir les posts de u/%s", "See posts by u/%s"), name);
            else snprintf(buf, sizeof(buf), "r/%s", name);
            ui_text(CARD_X + 34, y + (c->h - ui_line_height(0.5f)) / 2, 0.5f, COL_TEXT, buf);
            if (c->kind != SC_GOTO && settings_is_sub(name))
                ui_pill(CARD_X + CARD_W - 12 - ui_pill_width(TR("abonné", "joined"), 0.38f), y + (c->h - ui_line_height(0.38f) - 2) / 2,
                        TR("abonné", "joined"), 0.38f, COL_ACCENT, COL_ONACC);
            continue;
        }
        const SubInfo *s = &g_subs.items[c->idx];
        float ix = CARD_X + PAD, iy = y + PAD;
        if (s->icon[0] && icons) draw_media_box(s->icon, ix, iy, 48, 48, IMG_THUMB, true, false, false, NULL);
        else ui_logo(ix + 24, iy + 24, 20);
        float tx = ix + 48 + PAD, ty = iy;
        snprintf(buf, sizeof(buf), "r/%s", s->name);
        ui_text(tx, ty, 0.55f, COL_WHITE, buf);
        if (s->nsfw) ui_pill(tx + ui_text_width(buf, 0.55f) + 6, ty + 2, "NSFW", 0.36f, COL_RED, COL_ONACC);
        ty += ui_line_height(0.55f);
        fmt_members(buf, sizeof(buf), s->subscribers);
        ui_text(tx, ty, 0.4f, COL_ACCENT2, buf);
        ty += ui_line_height(0.4f) + 2;
        doc_draw(&c->desc, tx, ty, CARD_W, SCR_H, 0, -1);
    }

    /* état de la recherche sous la liste */
    float ly = (g_nscards > 0 ? g_scards[g_nscards - 1].y + g_scards[g_nscards - 1].h + 10 : LIST_Y + 10) + off;
    if (g_query[0]) {
        if (loading(JOB_SEARCH, -1)) {
            ui_spinner(TOP_W / 2 - 46, ly + 8, 7, COL_ACCENT);
            ui_text(TOP_W / 2 - 32, ly + 1, 0.45f, COL_DIM, TR("Recherche...", "Searching..."));
        } else if (g_s_err[0]) {
            ui_text_center(TOP_W / 2, ly, 0.42f, COL_RED, g_s_err);
        } else if (g_q_dirty || strlen(g_query) < 2) {
            ui_text_center(TOP_W / 2, ly, 0.42f, COL_DIM, TR("Continue d'écrire...", "Keep typing..."));
        } else if (g_subs.n == 0 && !strcmp(g_query, g_last_q)) {
            ui_text_center(TOP_W / 2, ly, 0.45f, COL_DIM, TR("Aucun subreddit trouvé.", "No subreddit found."));
        }
    }

    draw_scrollbar(TOP_W - 4, LIST_Y, SCR_H - LIST_Y - 4, g_s_h - LIST_Y + 30, g_s_scroll);
    /* barre de recherche fixe au-dessus de la liste */
    C2D_DrawRectSolid(0, HEAD_H, 0.5f, TOP_W, LIST_Y - HEAD_H - 2, COL_BG);
    draw_search_bar();
    /* onglets : ce que l'on cherche (L / R pour changer) */
    {
        const char *tab[SM_COUNT] = { "Subreddits", TR("Posts", "Posts"), TR("Utilisateur", "User") };
        float tw = (CARD_W - 8) / 3.0f;
        for (int i = 0; i < SM_COUNT; i++) {
            float tx = CARD_X + i * (tw + 4);
            bool on = i == g_smode;
            ui_rrect(tx, TABS_Y, tw, 20, 10, on ? COL_ACCENT : COL_CARD);
            ui_text_center(tx + tw / 2, TABS_Y + (20 - ui_line_height(0.42f)) / 2, 0.42f, on ? COL_ONACC : COL_DIM, tab[i]);
        }
        ui_text(CARD_X + 2, TABS_Y + 2, 0.36f, COL_DIM, BTN_L);
        ui_text(CARD_X + CARD_W - 14, TABS_Y + 2, 0.36f, COL_DIM, BTN_R);
    }
    draw_header(TOP_W, "Subreddits", TR(BTN_B " Retour", BTN_B " Back"), false);
    ui_draw_toast(TOP_W);
}

static void draw_search_bottom(void)
{
    ui_screen_begin(g_bot, BOT_W);
    char buf[128];

    /* mode Posts : le bandeau devient les filtres (toucher pour changer) */
    if (g_smode == SM_POSTS) {
        const char *sl[] = { TR("Pertinence", "Relevance"), TR("Nouveaux", "New"), "Top", TR("Commentés", "Comments") };
        const char *tl[] = { TR("Tout", "All time"), TR("Année", "Year"), TR("Mois", "Month"), TR("Semaine", "Week"), TR("Jour", "Day") };
        char b1[48], b2[48], b3[80];
        snprintf(b1, sizeof(b1), TR("Tri : %s", "Sort: %s"), sl[g_ssort]);
        snprintf(b2, sizeof(b2), TR("Période : %s", "Time: %s"), tl[g_stime]);
        if (g_ssub_ctx[0]) snprintf(b3, sizeof(b3), "%s r/%s", g_sin_sub ? "[x]" : "[ ]", g_ssub_ctx);
        else snprintf(b3, sizeof(b3), "%s", TR("Tout Reddit", "All Reddit"));
        if (ui_button(4, 6, 100, 22, b1, false, true)) { g_ssort = (g_ssort + 1) % 4; sfx_play(SFX_CHANGE); }
        if (ui_button(108, 6, 100, 22, b2, false, true)) { g_stime = (g_stime + 1) % 5; sfx_play(SFX_CHANGE); }
        if (ui_button(212, 6, 104, 22, b3, g_sin_sub, g_ssub_ctx[0] != '\0')) { g_sin_sub = !g_sin_sub; sfx_play(SFX_CHANGE); }
        ui_text_center(BOT_W / 2, 33, 0.38f, COL_DIM, TR(BTN_DPAD " gauche/droite : tri · OK : chercher", BTN_DPAD " left/right: sort · OK: search"));
    } else if (g_smode == SM_USER) {
        ui_rrect(4, 4, BOT_W - 8, 48, 9, COL_CARD);
        ui_text_center(BOT_W / 2, 12, 0.45f, COL_TEXT, TR("Nom exact de l'utilisateur, puis OK", "Exact user name, then OK"));
        ui_text_center(BOT_W / 2, 30, 0.38f, COL_DIM, TR("Redlib ne sait pas chercher les utilisateurs par nom", "Redlib can't search users by name"));
    } else {
    ui_rrect(4, 4, BOT_W - 8, 48, 9, COL_CARD);
    if (g_s_sel >= 0 && g_s_sel < g_nscards) {
        const SubCard *c = &g_scards[g_s_sel];
        const SubInfo *s = c->kind == SC_RESULT ? &g_subs.items[c->idx] : NULL;
        if (s && s->icon[0] && g_cfg.images != IMAGES_NONE)
            draw_media_box(s->icon, 8, 8, 40, 40, IMG_THUMB, true, false, false, NULL);
        else
            ui_logo(28, 28, 16);
        snprintf(buf, sizeof(buf), "r/%s", scard_name(c));
        ui_text(54, 10, 0.5f, COL_WHITE, buf);
        if (s) fmt_members(buf, sizeof(buf), s->subscribers);
        else snprintf(buf, sizeof(buf), "%s", TR(BTN_A " ou toucher ici pour ouvrir", BTN_A " or tap here to open"));
        ui_text(54, 30, 0.4f, s ? COL_ACCENT2 : COL_DIM, buf);
        if (ui_touch_tap() && ui_touch_y() < 54) g_act = ACT_OPEN;
    } else {
        ui_text_center(BOT_W / 2, 20, 0.45f, COL_DIM, TR("Tape le nom d'un subreddit", "Type a subreddit name"));
    }
    }

    /* clavier */
    Key keys[64];
    int n = kb_layout(keys);
    float txp = ui_touch_x(), typ = ui_touch_y();
    for (int i = 0; i < n; i++) {
        const Key *k = &keys[i];
        bool pressed = ui_touch_held() && txp >= k->x && txp < k->x + k->w && typ >= k->y && typ < k->y + k->h;
        u32 bg = k->code == K_OK ? (pressed ? COL_ACCENT2 : COL_ACCENT)
                                 : (pressed ? COL_LINE : (k->code == K_BS ? COL_CARD : COL_CARD_HI));
        ui_rrect(k->x, k->y, k->w, k->h, 7, bg);
        float sc = k->label[1] ? 0.42f : 0.55f;
        ui_text_center(k->x + k->w / 2, k->y + (k->h - ui_line_height(sc)) / 2, sc, k->code == K_OK ? COL_ONACC : COL_WHITE, k->label);
    }
}

/* ------------------------------------------------------------------ */
/* Rendu : lecteur vidéo                                              */

static void fmt_time(char *o, size_t n, float s)
{
    if (s < 0) s = 0;
    int t = (int)s;
    if (t >= 3600) snprintf(o, n, "%d:%02d:%02d", t / 3600, (t / 60) % 60, t % 60);
    else snprintf(o, n, "%d:%02d", t / 60, t % 60);
}

static void draw_video_top(void)
{
    C2D_TargetClear(g_top, C2D_Color32(0, 0, 0, 0xFF));
    C2D_SceneBegin(g_top);
    const C2D_Image *im = video_image();
    if (im) {
        clamp_pan(im);
        img_draw_fit(im, 0, 0, TOP_W, SCR_H, g_zoom, g_pan_x, g_pan_y);
    }
    if (g_zoom > 1.01f) {
        char z[64];
        snprintf(z, sizeof(z), TR("Zoom %d %% · commandes bloquées · " BTN_B " 100 %%",
                                  "Zoom %d %% · controls locked · " BTN_B " 100 %%"), (int)(g_zoom * 100 + 0.5f));
        ui_pill(8, 8, z, 0.4f, COL_SCRIM, COL_OVERLAY);
    }

    VideoStatus st = video_status();
    if (video_seeking()) { /* repositionnement : position visée + roue */
        char a[16], line[48];
        fmt_time(a, sizeof(a), video_position());
        snprintf(line, sizeof(line), "%s %s", video_seek_paused() ? "||" : ">>", a);
        float pw = ui_pill_width(line, 0.5f);
        ui_pill(TOP_W / 2 - pw / 2, SCR_H / 2 - 10, line, 0.5f, COL_SCRIM, COL_OVERLAY);
        ui_spinner(TOP_W / 2, SCR_H / 2 + 30, 10, COL_ACCENT);
    }
    if (st == VS_ERROR) {
        ui_rrect(40, 90, TOP_W - 80, 60, 10, COL_CARD);
        ui_text_center(TOP_W / 2, 100, 0.5f, COL_RED, TR("Lecture impossible", "Can't play video"));
        ui_text_center(TOP_W / 2, 122, 0.42f, COL_DIM, video_error());
    } else if (st == VS_PAUSED || st == VS_ENDED) { /* le chargement s'affiche en bas (pourcentage) */
        float cx = TOP_W / 2, cy = SCR_H / 2;
        C2D_DrawCircleSolid(cx, cy, 0.5f, 26, COL_SCRIM);
        if (st == VS_PAUSED) {
            C2D_DrawTriangle(cx - 8, cy - 13, COL_OVERLAY, cx - 8, cy + 13, COL_OVERLAY, cx + 14, cy, COL_OVERLAY, 0.5f);
        } else {
            ui_text_center(cx, cy - 8, 0.45f, COL_OVERLAY, TR("Fin", "End"));
        }
    }
    ui_draw_toast(TOP_W);
}

static void draw_video_panel(void)
{
    const Post *p = cur_post();
    float y = 8 + VTAB_H;
    if (p) {
        Doc d;
        memset(&d, 0, sizeof(d));
        doc_text(&d, p->title, 0.48f, 0, BOT_W - 32, COL_WHITE, 0);
        doc_truncate(&d, 2);
        ui_rrect(8, y, BOT_W - 16, d.h + 16, 9, COL_CARD);
        doc_draw(&d, 16, y + 8, BOT_W, SCR_H, 0, -1);
        y += d.h + 24;
        doc_free(&d);
    }

    /* barre de progression (touchée ou glissée : déplacement dans la vidéo) */
    float pos = video_position(), dur = video_duration();
    if (g_scrubbing && dur > 0) pos = g_scrub_k * dur;
    char a[16], b[16], line[96];
    fmt_time(a, sizeof(a), pos);
    fmt_time(b, sizeof(b), dur);
    float bx = 16, bw = BOT_W - 32, by = y + 4;
    g_vbar_x = bx;
    g_vbar_y = by;
    g_vbar_w = bw;
    ui_rrect(bx, by, bw, 6, 3, COL_CARD_HI);
    if (video_status() == VS_LOADING && !video_seeking()) {
        /* chargement : juste un pourcentage (barre = progression du téléchargement) */
        int pc = video_load_percent();
        if (pc > 0) ui_rrect(bx, by, bw * pc / 100.0f, 6, 3, COL_ACCENT);
        if (pc >= 0) snprintf(line, sizeof(line), TR("Chargement : %d %%", "Loading: %d %%"), pc);
        else snprintf(line, sizeof(line), "%s", TR("Chargement...", "Loading..."));
    } else {
        if (dur > 0) {
            float k = pos / dur;
            if (k > 1) k = 1;
            if (k < 0) k = 0;
            if (k > 0.01f) ui_rrect(bx, by, bw * k, 6, 3, COL_ACCENT);
            if (video_can_seek()) /* poignée */
                C2D_DrawCircleSolid(bx + bw * k, by + 3, 0.5f, g_scrubbing ? 7 : 5, COL_WHITE);
        }
        if (dur > 0) snprintf(line, sizeof(line), "%s / %s", a, b);
        else snprintf(line, sizeof(line), "%s", a);
        int pc = video_buffering() ? video_load_percent() : -1; /* coupure en cours de lecture */
        if (pc >= 0 && pc < 100) {
            size_t l = strlen(line);
            snprintf(line + l, sizeof(line) - l, " · %d %%", pc);
        }
    }
    ui_text(bx, by + 12, 0.42f, COL_TEXT, line);

    /* qualité et son */
    if (video_quality() > 0) {
        if (video_has_audio())
            snprintf(line, sizeof(line), TR("%dp · son", "%dp · sound"), video_quality());
        else if (!video_sound_ok())
            snprintf(line, sizeof(line), "%dp", video_quality());
        else
            snprintf(line, sizeof(line), TR("%dp · sans son", "%dp · no sound"), video_quality());
        ui_text(bx + bw - ui_text_width(line, 0.42f), by + 12, 0.42f, COL_DIM, line);
    }
    y = by + 34;
    if (!video_sound_ok()) {
        ui_text(bx, y, 0.38f, COL_YELLOW,
                TR("Son désactivé : sdmc:/3ds/dspfirm.cdc manquant (lance DSP1 une fois).",
                   "Sound off: sdmc:/3ds/dspfirm.cdc missing (run DSP1 once)."));
    } else if (video_has_audio()) {
        /* volume */
        snprintf(line, sizeof(line), "Volume %d %%", (int)(video_volume() * 100 + 0.5f));
        ui_text(bx, y, 0.42f, COL_DIM, line);
        float vx = bx + 90, vw = bw - 90;
        ui_rrect(vx, y + 5, vw, 5, 2.5f, COL_CARD_HI);
        ui_rrect(vx, y + 5, vw * video_volume(), 5, 2.5f, COL_LINK);
    }

    /* volume et zoom au doigt */
    float ry = y + 18, rw = (bw - 12) / 4;
    if (ry + 24 > TOOL_Y - 22) ry = TOOL_Y - 22 - 24;
    g_vrow_y = ry;
    bool vol_ok = video_has_audio() && !video_zoomed();
    if (ui_button(bx, ry, rw, 24, "Vol -", false, vol_ok)) g_act = ACT_VOL_DOWN;
    if (ui_button(bx + rw + 4, ry, rw, 24, "Vol +", false, vol_ok)) g_act = ACT_VOL_UP;
    if (ui_button(bx + 2 * (rw + 4), ry, rw, 24, "Zoom -", false, g_zoom > 1)) g_act = ACT_ZOOM_OUT;
    if (ui_button(bx + 3 * (rw + 4), ry, rw, 24, "Zoom +", false, g_zoom < 8)) g_act = ACT_ZOOM_IN;
}

/* Onglets du bas : contrôles / commentaires (se dessinent après la liste pour cacher son débordement) */
static void draw_video_tabs(void)
{
    ui_bar_bg(0, 0, BOT_W, VTAB_H, true);
    const char *lab[2] = { TR("Contrôles", "Controls"), TR("Commentaires", "Comments") };
    for (int i = 0; i < 2; i++) {
        char buf[48];
        bool on = (i == g_vid_tab);
        float x0 = i * (BOT_W / 2.0f);
        if (i == 1 && g_comments.n > 0) snprintf(buf, sizeof(buf), "%s (%d)", lab[i], g_comments.n);
        else snprintf(buf, sizeof(buf), "%s", lab[i]);
        if (on) C2D_DrawRectSolid(x0 + 12, VTAB_H - 3, 0.5f, BOT_W / 2.0f - 24, 3, COL_ACCENT);
        ui_text_center(x0 + BOT_W / 4.0f, (VTAB_H - 3 - ui_line_height(0.45f)) / 2, 0.45f, on ? COL_WHITE : COL_DIM, buf);
    }
}

static void draw_video_bottom(void)
{
    ui_screen_begin(g_bot, BOT_W);
    if (g_vid_tab == 1) draw_comment_list(VTAB_H, com_view_h());
    else draw_video_panel();
    draw_video_tabs();
    if (g_vid_tab == 0)
        ui_text(16, TOOL_Y - 20, 0.36f, COL_DIM,
                TR(BTN_Y " commentaires · " BTN_DPAD " ±5 s / volume · " BTN_L BTN_R " zoom",
                   BTN_Y " comments · " BTN_DPAD " ±5 s / volume · " BTN_L BTN_R " zoom"));

    draw_toolbar_bg();
    const float tby = TOOL_Y + 5, bh = 26;
    VideoStatus st = video_status();
    bool seeking = video_seeking();
    const char *play = seeking ? (video_seek_paused() ? TR(BTN_A " Lecture", BTN_A " Play") : TR(BTN_A " Pause", BTN_A " Pause"))
                     : st == VS_PLAYING ? TR(BTN_A " Pause", BTN_A " Pause")
                     : st == VS_ENDED   ? TR(BTN_A " Revoir", BTN_A " Replay")
                     : st == VS_ERROR   ? TR(BTN_A " Réessayer", BTN_A " Retry")
                                        : TR(BTN_A " Lecture", BTN_A " Play");
    bool zoomed = video_zoomed();
    bool can_seek = video_can_seek() && !zoomed;
    if (zoomed) {
        if (ui_button(6, tby, 72, bh, BTN_B " 100 %", false, true)) { g_zoom = 1; g_pan_x = g_pan_y = 0; }
    } else if (ui_button(6, tby, 72, bh, TR(BTN_B " Retour", BTN_B " Back"), false, true)) {
        g_act = ACT_BACK;
    }
    if (ui_button(82, tby, 62, bh, "<< 5 s", false, can_seek)) g_act = ACT_SEEK_BACK;
    if (ui_button(148, tby, 100, bh, play, true, !zoomed && (st != VS_LOADING || seeking))) g_act = ACT_VIDEO_PLAY;
    if (ui_button(252, tby, 62, bh, "5 s >>", false, can_seek)) g_act = ACT_SEEK_FWD;
}

/* ------------------------------------------------------------------ */
/* Rendu : paramètres                                                 */

static void draw_settings_top(void)
{
    ui_screen_begin(g_top, TOP_W);
    float off = -g_set_scroll;
    char val[96];

    for (int k = 0; k < NORDER; k++) {
        int i = SET_ORDER[k];
        float y = set_item_y(k) + off;
        if (y > SCR_H || y + SET_ROW_H < HEAD_H) continue;
        if (i < 0) { /* en-tête de section */
            float ty = y + SEC_H - 6 - ui_line_height(0.44f);
            ui_text(CARD_X + 4, ty, 0.44f, COL_ACCENT2, sec_name(i));
            float tw = ui_text_width(sec_name(i), 0.44f);
            C2D_DrawRectSolid(CARD_X + 10 + tw, ty + ui_line_height(0.44f) / 2, 0.5f, CARD_W - 14 - tw, 1, COL_LINE);
            continue;
        }
        bool sel = (i == g_set_sel);
        ui_card(CARD_X, y, CARD_W, SET_ROW_H, 9, sel);
        float ty = y + (SET_ROW_H - ui_line_height(0.5f)) / 2;
        ui_text(CARD_X + 12, ty, 0.5f, COL_TEXT, set_label(i));

        set_value(i, val, sizeof(val));
        float vw = ui_text_width(val, 0.46f);
        float vx = CARD_X + CARD_W - 14 - vw;
        float vy = y + (SET_ROW_H - ui_line_height(0.46f)) / 2;
        if (i == SET_CLEAR || i == SET_STATUS) {
            ui_text(vx, vy, 0.46f, sel ? COL_ACCENT2 : COL_DIM, val);
            continue;
        }
        if (sel) {
            /* flèches gauche / droite */
            float cy = y + SET_ROW_H / 2;
            C2D_DrawTriangle(vx - 14, cy, COL_ACCENT, vx - 7, cy - 5, COL_ACCENT, vx - 7, cy + 5, COL_ACCENT, 0.5f);
            C2D_DrawTriangle(CARD_X + CARD_W - 6, cy, COL_ACCENT, CARD_X + CARD_W - 12, cy - 5, COL_ACCENT,
                             CARD_X + CARD_W - 12, cy + 5, COL_ACCENT, 0.5f);
            vx -= 4;
        }
        ui_text(vx, vy, 0.46f, sel ? COL_WHITE : COL_ACCENT2, val);
    }

    float total = set_total_h();
    float fy = set_item_y(NORDER) + 6 + off;
    ui_text_center(TOP_W / 2, fy, 0.38f, COL_DIM, "Reddit3DS v" APP_VERSION " · build " BUILD_STAMP "  ·  sdmc:/3ds/reddit3ds/config.ini");
    draw_scrollbar(TOP_W - 4, HEAD_H + 2, SCR_H - HEAD_H - 4, total, g_set_scroll);
    draw_header(TOP_W, TR("Paramètres", "Settings"), NULL, false);
    ui_draw_toast(TOP_W);
}

static void draw_settings_bottom(void)
{
    ui_screen_begin(g_bot, BOT_W);

    if (g_set_help_for != g_set_sel) {
        g_set_help_for = g_set_sel;
        doc_free(&g_set_help);
        doc_text(&g_set_help, set_help(g_set_sel), 0.45f, 0, BOT_W - 32, COL_TEXT, 0);
    }
    char val[96];
    set_value(g_set_sel, val, sizeof(val));
    ui_text(14, 12, 0.55f, COL_WHITE, set_label(g_set_sel));
    {
        const char *sn = sec_name(set_section(g_set_sel));
        ui_text(BOT_W - 14 - ui_text_width(sn, 0.4f), 15, 0.4f, COL_DIM, sn);
    }
    if (g_set_sel != SET_CLEAR && g_set_sel != SET_STATUS) ui_text(14, 34, 0.48f, COL_ACCENT2, val);
    ui_rrect(8, 58, BOT_W - 16, TOOL_Y - 64, 9, COL_CARD);
    doc_draw(&g_set_help, 16, 66, BOT_W - 32, TOOL_Y - 76, 0, -1);
    if (set_section(g_set_sel) == SEC_PROFILE) { /* aperçu de ma carte de rencontre */
        ProfileCard me;
        my_card(&me);
        draw_profile_card(12, TOOL_Y - 80, BOT_W - 24, 66, &me, false, false);
        ui_layer(0);
    }
    C2D_DrawRectSolid(8, TOOL_Y - 6, 0.5f, BOT_W - 16, 6, COL_BG);

    draw_toolbar_bg();
    const float by = TOOL_Y + 5, bh = 26;
    if (ui_button(6, by, 92, bh, TR(BTN_B " Retour", BTN_B " Back"), false, true)) g_act = ACT_BACK;
    if (g_set_sel == SET_CLEAR || g_set_sel == SET_START || g_set_sel == SET_STATUS) {
        if (ui_button(102, by, 212, bh, g_set_sel == SET_CLEAR  ? TR(BTN_A " Vider", BTN_A " Clear")
                                      : g_set_sel == SET_STATUS ? TR(BTN_A " Tester les serveurs", BTN_A " Test servers")
                                                                : TR(BTN_A " Prendre le sub actuel", BTN_A " Use current sub"),
                      true, true))
            g_act = ACT_SET_ACTIVATE;
    } else {
        if (ui_button(102, by, 104, bh, "<", false, true)) g_act = ACT_SET_PREV;
        if (ui_button(210, by, 104, bh, ">", true, true)) g_act = ACT_SET_NEXT;
    }
}

/* ------------------------------------------------------------------ */
/* Rendu : statut des serveurs Redlib                                 */

static u32 srv_color(int state)
{
    switch (state) {
    case INST_OK:      return COL_GREEN;
    case INST_BLOCKED: return COL_YELLOW;
    case INST_DOWN:    return COL_RED;
    default:           return COL_DIM;
    }
}

static const char *srv_state_label(int state)
{
    switch (state) {
    case INST_OK:      return TR("Fonctionne", "Working");
    case INST_BLOCKED: return TR("Bloqué", "Blocked");
    case INST_DOWN:    return TR("Hors ligne", "Offline");
    default:           return TR("Non testé", "Not tested");
    }
}

/* Index du serveur en cours de test, -1 si aucun */
static int srv_testing_index(void)
{
    Job *cur = job_current();
    if (!cur || cur->type != JOB_STATUS || !job_busy()) return loading(JOB_STATUS, -1) ? 0 : -1;
    return cur->progress;
}

static void draw_servers_top(void)
{
    ui_screen_begin(g_top, TOP_W);
    float off = -g_srv_scroll;
    int pref = srv_pref_index(), testing = srv_testing_index();
    char buf[96];

    for (int i = 0; i < g_nsrv; i++) {
        const InstStatus *s = &g_srv[i];
        float y = HEAD_H + 6 + i * (SRV_ROW_H + 4) + off;
        if (y > SCR_H || y + SRV_ROW_H < HEAD_H) continue;
        bool sel = (i == g_srv_sel);
        ui_card(CARD_X, y, CARD_W, SRV_ROW_H, 9, sel);
        float cy = y + SRV_ROW_H / 2;
        if (i == testing && s->state == INST_UNTESTED) ui_spinner(CARD_X + 16, cy, 6, COL_ACCENT);
        else {
            float dx = CARD_X + 16;
            C2D_DrawCircleSolid(dx, cy, 0.5f, 7, srv_color(s->state));
            /* symbole en plus de la couleur (daltonisme) : coche, « ! » ou « x » */
            if (s->state == INST_OK) {
                C2D_DrawLine(dx - 3.5f, cy, COL_ONACC, dx - 1, cy + 3, COL_ONACC, 1.6f, 0.5f);
                C2D_DrawLine(dx - 1, cy + 3, COL_ONACC, dx + 4, cy - 3, COL_ONACC, 1.6f, 0.5f);
            } else if (s->state == INST_BLOCKED || s->state == INST_DOWN) {
                const char *sym = s->state == INST_BLOCKED ? "!" : "x";
                ui_text_center(dx, cy - ui_line_height(0.36f) / 2, 0.36f, COL_ONACC, sym);
            }
        }

        float tx = CARD_X + 30;
        ui_text(tx, cy - ui_line_height(0.48f) / 2, 0.48f, COL_TEXT, s->host);
        if (i == pref) {
            float hw = ui_text_width(s->host, 0.48f);
            ui_pill(tx + hw + 6, cy - ui_line_height(0.36f) / 2 - 1, TR("choisi", "chosen"), 0.36f, COL_ACCENT, COL_ONACC);
        }
        if (s->state == INST_OK) snprintf(buf, sizeof(buf), "%d ms", s->ms);
        else if (i == testing && s->state == INST_UNTESTED) snprintf(buf, sizeof(buf), "%s", TR("test...", "testing..."));
        else snprintf(buf, sizeof(buf), "%s", srv_state_label(s->state));
        float vw = ui_text_width(buf, 0.44f);
        ui_text(CARD_X + CARD_W - 12 - vw, cy - ui_line_height(0.44f) / 2, 0.44f, srv_color(s->state), buf);
    }
    if (g_nsrv == 0)
        ui_text_center(TOP_W / 2, 110, 0.48f, COL_DIM, TR("Aucun serveur dans config.ini", "No server in config.ini"));

    float total = HEAD_H + 6 + g_nsrv * (SRV_ROW_H + 4) + 6;
    draw_scrollbar(TOP_W - 4, HEAD_H + 2, SCR_H - HEAD_H - 4, total, g_srv_scroll);

    int ok = 0, done = 0;
    for (int i = 0; i < g_nsrv; i++) {
        ok += g_srv[i].state == INST_OK;
        done += g_srv[i].state != INST_UNTESTED;
    }
    char right[32] = "";
    if (done) snprintf(right, sizeof(right), "%d/%d OK", ok, g_nsrv);
    draw_header(TOP_W, TR("Serveurs Redlib", "Redlib servers"), right, testing >= 0);
    ui_draw_toast(TOP_W);
}

static void draw_servers_bottom(void)
{
    ui_screen_begin(g_bot, BOT_W);
    char line[160];
    ui_rrect(8, 8, BOT_W - 16, TOOL_Y - 14, 9, COL_CARD);
    if (g_srv_sel >= 0 && g_srv_sel < g_nsrv) {
        const InstStatus *s = &g_srv[g_srv_sel];
        ui_text(16, 14, 0.52f, COL_WHITE, s->host);
        snprintf(line, sizeof(line), "%s", srv_state_label(s->state));
        if (s->state != INST_UNTESTED) {
            size_t l = strlen(line);
            snprintf(line + l, sizeof(line) - l, " · %d ms", s->ms);
        }
        if (s->state == INST_OK) {
            size_t l = strlen(line);
            snprintf(line + l, sizeof(line) - l, TR(" · %d posts", " · %d posts"), s->posts);
        }
        C2D_DrawCircleSolid(20, 44, 0.5f, 4, srv_color(s->state));
        ui_text(30, 36, 0.45f, srv_color(s->state), line);

        Doc d;
        memset(&d, 0, sizeof(d));
        if (s->err[0]) {
            doc_text(&d, s->err, 0.42f, 0, BOT_W - 40, COL_TEXT, 0);
            doc_truncate(&d, 2);
            doc_space(&d, 6);
        }
        doc_text(&d, TR("Vert : fonctionne. Jaune : bloqué (anti-robot, trop de requêtes, instance fermée). "
                        "Rouge : ne répond pas. " BTN_A " pour utiliser ce serveur, " BTN_Y " pour revenir au choix "
                        "automatique (le plus rapide d'abord).",
                        "Green: working. Yellow: blocked (anti-bot, too many requests, instance closed). "
                        "Red: not responding. " BTN_A " to use this server, " BTN_Y " to go back to automatic "
                        "choice (fastest first)."),
                 0.38f, 0, BOT_W - 40, COL_DIM, 0);
        doc_draw(&d, 18, 60, BOT_W - 36, TOOL_Y - 70, 0, -1);
        doc_free(&d);
    }
    C2D_DrawRectSolid(8, TOOL_Y - 6, 0.5f, BOT_W - 16, 6, COL_BG);

    draw_toolbar_bg();
    const float by = TOOL_Y + 5, bh = 26;
    bool testing = loading(JOB_STATUS, -1);
    if (ui_button(6, by, 72, bh, TR(BTN_B " Retour", BTN_B " Back"), false, true)) g_act = ACT_BACK;
    if (ui_button(82, by, 76, bh, TR(BTN_X " Retester", BTN_X " Retest"), false, !testing)) g_act = ACT_SRV_TEST;
    if (ui_button(162, by, 76, bh, TR(BTN_A " Utiliser", BTN_A " Use"), true, g_nsrv > 0)) g_act = ACT_SRV_USE;
    if (ui_button(242, by, 72, bh, BTN_Y " Auto", false, g_cfg.redlib_server[0] != '\0')) g_act = ACT_SRV_AUTO;
}

/* ------------------------------------------------------------------ */
/* Liens d'un post (texte + lien du post) : liste à choisir           */

#define MAX_PLINKS 9
static char   g_plinks[MAX_PLINKS][600];
static int    g_nplinks, g_plink_sel;
static Screen g_plinks_back = SCR_POST;

/* Lien du post (s'il pointe ailleurs) puis liens de son texte */
static int post_links(const Post *p, char out[][600], int max)
{
    int n = 0;
    if (!p) return 0;
    if (!p->is_self && p->url[0] && !(has_media(p) && !strcmp(p->url, p->image))) snprintf(out[n++], 600, "%s", p->url);
    for (const char *s = p->links; s && *s && n < max;) {
        const char *e = strchr(s, '\n');
        size_t l = e ? (size_t)(e - s) : strlen(s);
        if (l > 0 && l < 600) {
            memcpy(out[n], s, l);
            out[n][l] = '\0';
            bool dup = false;
            for (int k = 0; k < n; k++) if (!strcmp(out[k], out[n])) dup = true;
            if (!dup) n++;
        }
        s = e ? e + 1 : s + l;
    }
    return n;
}

static void open_post_links(void)
{
    g_nplinks = post_links(cur_post(), g_plinks, MAX_PLINKS);
    if (g_nplinks == 0) { ui_toast(TR("Aucun lien dans ce post", "No link in this post")); return; }
    if (g_nplinks == 1) { open_link(g_plinks[0]); return; }
    g_plinks_back = g_screen;
    g_plink_sel = 0;
    g_screen = SCR_LINKS;
}

static void draw_links_top(void)
{
    ui_screen_begin(g_top, TOP_W);
    float y = HEAD_H + 8;
    for (int i = 0; i < g_nplinks; i++) {
        Doc d;
        memset(&d, 0, sizeof(d));
        doc_text(&d, g_plinks[i], 0.42f, 0, CARD_W - 2 * PAD, COL_LINK, 0);
        doc_truncate(&d, 2);
        float h = d.h + 12;
        if (y < SCR_H) {
            ui_card(CARD_X, y, CARD_W, h, 9, i == g_plink_sel);
            doc_draw(&d, CARD_X + PAD, y + 6, CARD_W, SCR_H, 0, -1);
        }
        doc_free(&d);
        y += h + 4;
    }
    ui_layer(0);
    draw_header(TOP_W, TR("Liens du post", "Post links"), NULL, false);
    ui_draw_toast(TOP_W);
}

static void draw_links_bottom(void)
{
    ui_screen_begin(g_bot, BOT_W);
    ui_text_center(BOT_W / 2, 80, 0.45f, COL_DIM, TR(BTN_DPAD " choisir · " BTN_A " ouvrir", BTN_DPAD " choose · " BTN_A " open"));
    draw_toolbar_bg();
    const float by = TOOL_Y + 5, bh = 26;
    if (ui_button(6, by, 120, bh, TR(BTN_B " Retour", BTN_B " Back"), false, true)) g_act = ACT_BACK;
    if (ui_button(130, by, 184, bh, TR(BTN_A " Ouvrir le lien", BTN_A " Open link"), true, g_nplinks > 0)) g_act = ACT_OPEN;
}

static void input_links(u32 down, u32 rep)
{
    if (g_nplinks > 0 && (rep & (KEY_DOWN | KEY_UP))) {
        g_plink_sel = (g_plink_sel + ((rep & KEY_DOWN) ? 1 : g_nplinks - 1)) % g_nplinks;
        sfx_play(SFX_NAV);
    }
    if (down & KEY_A) g_act = ACT_OPEN;
    if (down & KEY_B) g_act = ACT_BACK;
}

static bool post_has_links(const Post *p)
{
    char tmp[MAX_PLINKS][600];
    return post_links(p, tmp, MAX_PLINKS) > 0;
}

static void links_open_current(void)
{
    if (g_plink_sel < 0 || g_plink_sel >= g_nplinks) return;
    char url[600];
    snprintf(url, sizeof(url), "%s", g_plinks[g_plink_sel]);
    g_screen = g_plinks_back;
    open_link(url);
}

/* ------------------------------------------------------------------ */
/* Menu « … » (fonctions en plus quand il n'y a plus de place dans la barre) */

enum { MI_LINKS, MI_SOCIAL, MI_SETTINGS, MI_SERVERS, MI_LIST_POST, MI_LIST_SUB, MI_FRIEND_POST, MI_FRIEND_SUB, MI_CHAT, MI_COUNT };
static int    g_menu_items[MI_COUNT], g_nmenu, g_menu_sel;
static Screen g_menu_back = SCR_FEED;

static const char *menu_label(int mi)
{
    switch (mi) {
    case MI_LINKS:     return TR("Liens du post", "Post links");
    case MI_SOCIAL:    return TR("Social (partage entre consoles)", "Social (share between consoles)");
    case MI_SETTINGS:  return TR("Paramètres", "Settings");
    case MI_SERVERS:   return TR("Statut des serveurs", "Server status");
    case MI_LIST_POST: return TR("Ajouter ce post à ma liste d'échange", "Add this post to my exchange list");
    case MI_FRIEND_POST: return TR("Envoyer ce post à un ami 3DS", "Send this post to a 3DS friend");
    case MI_FRIEND_SUB:  return TR("Envoyer ce subreddit à un ami 3DS", "Send this subreddit to a 3DS friend");
    case MI_CHAT: {
        static char l[96];
        int u = chat_unread(0);
        if (u) snprintf(l, sizeof(l), TR("Discussions avec mes amis 3DS (%d non lu(s))", "Chats with my 3DS friends (%d unread)"), u);
        else snprintf(l, sizeof(l), "%s", TR("Discussions avec mes amis 3DS", "Chats with my 3DS friends"));
        return l;
    }
    default:           return TR("Ajouter ce subreddit à ma liste d'échange", "Add this subreddit to my exchange list");
    }
}

static void open_menu(void)
{
    g_menu_back = g_screen;
    g_nmenu = 0;
    if (g_screen == SCR_POST && cur_post()) {
        char tmp[MAX_PLINKS][600];
        if (post_links(cur_post(), tmp, MAX_PLINKS) > 0) g_menu_items[g_nmenu++] = MI_LINKS;
    }
    if (g_screen == SCR_POST && cur_post()) g_menu_items[g_nmenu++] = MI_LIST_POST;
    if (g_screen == SCR_POST && cur_post() && g_cfg.friends_on) g_menu_items[g_nmenu++] = MI_FRIEND_POST;
    if (g_screen == SCR_FEED && g_sub[0] && !strchr(g_sub, '+') && !feed_special()) {
        g_menu_items[g_nmenu++] = MI_LIST_SUB;
        if (g_cfg.friends_on) g_menu_items[g_nmenu++] = MI_FRIEND_SUB;
    }
    g_menu_items[g_nmenu++] = MI_SOCIAL;
    if (g_cfg.friends_on) g_menu_items[g_nmenu++] = MI_CHAT;
    g_menu_items[g_nmenu++] = MI_SETTINGS;
    g_menu_items[g_nmenu++] = MI_SERVERS;
    g_menu_sel = 0;
    g_screen = SCR_MENU;
}

/* ------------------------------------------------------------------ */
/* Social : listes d'échange et envois directs en sans-fil local       */

#define MAX_MET 20
static ProfileCard g_met[MAX_MET]; /* la plus récente en premier */
static int         g_nmet;

/* « M\tpseudo\tmii\tc,s,h,mii\tsubs\tbio\tconsole » (social.txt et boîte de Red3D Pass) */
static bool card_parse(char *line, ProfileCard *c)
{
    char *f[8];
    int k = 0;
    f[k++] = line;
    for (char *p = line; *p && k < 8; p++)
        if (*p == '\t') { *p = '\0'; f[k++] = p + 1; }
    if (k < 7 || strcmp(f[0], "M")) return false;
    memset(c, 0, sizeof(*c));
    snprintf(c->name, sizeof(c->name), "%s", f[1]);
    snprintf(c->mii, sizeof(c->mii), "%s", f[2]);
    unsigned a = 0, b = 0, d = 0, m = 0;
    sscanf(f[3], "%u,%u,%u,%u", &a, &b, &d, &m);
    c->color = (u8)(a % 12); c->skin = (u8)(b % 7); c->hair = (u8)(d % 8); c->has_mii = m != 0;
    if (strcmp(f[4], "-")) snprintf(c->subs, sizeof(c->subs), "%s", f[4]);
    if (strcmp(f[5], "-")) snprintf(c->bio, sizeof(c->bio), "%s", f[5]);
    if (strcmp(f[6], "-")) snprintf(c->console, sizeof(c->console), "%s", f[6]);
    if (k > 7 && mii_studio_valid(f[7])) snprintf(c->face, sizeof(c->face), "%s", f[7]); /* 8e champ : visage */
    return c->name[0] || c->mii[0];
}

static void card_write(FILE *f, const ProfileCard *c)
{
    fprintf(f, "M\t%s\t%s\t%u,%u,%u,%u\t%s\t%s\t%s\t%s\n", c->name, c->mii, c->color, c->skin, c->hair, c->has_mii ? 1u : 0u,
            c->subs[0] ? c->subs : "-", c->bio[0] ? c->bio : "-", c->console[0] ? c->console : "-",
            mii_studio_valid(c->face) ? c->face : "-");
}

/* Ajoute une rencontre (déjà connue : remontée en tête et mise à jour) ; vrai si nouvelle */
static bool met_add(const ProfileCard *c)
{
    bool known = false;
    for (int i = 0; i < g_nmet; i++)
        if (!strcmp(g_met[i].name, c->name) && !strcmp(g_met[i].mii, c->mii)) {
            memmove(g_met + i, g_met + i + 1, (size_t)(g_nmet - i - 1) * sizeof(ProfileCard));
            g_nmet--;
            known = true;
            break;
        }
    if (g_nmet == MAX_MET) g_nmet--;
    memmove(g_met + 1, g_met, (size_t)g_nmet * sizeof(ProfileCard));
    g_met[0] = *c;
    g_nmet++;
    return !known;
}

#define SOCIAL_FILE "sdmc:/3ds/reddit3ds/social.txt"
#define MAX_RECV 40
static ShareItem g_mylist[SHARE_LIST_MAX];
static int       g_nmylist;
static ShareItem g_recv[MAX_RECV]; /* reçus, le plus récent en premier */
static int       g_nrecv, g_soc_sel;
static float     g_soc_scroll, g_soc_to;
static Screen    g_soc_back = SCR_FEED;

static void social_save(void)
{
    FILE *f = fopen(SOCIAL_FILE, "w");
    if (!f) return;
    fprintf(f, "# Red3D : ma liste d'échange (L) et éléments reçus (R)\n");
    for (int i = 0; i < g_nmylist; i++) {
        const ShareItem *s = &g_mylist[i];
        fprintf(f, "L\t%c\t%s\t%s\t-\t%s\n", s->kind, s->sub, s->id[0] ? s->id : "-", s->title);
    }
    for (int i = 0; i < g_nrecv; i++) {
        const ShareItem *s = &g_recv[i];
        fprintf(f, "R\t%c\t%s\t%s\t%s\t%s\n", s->kind, s->sub, s->id[0] ? s->id : "-", s->from, s->title);
    }
    for (int i = 0; i < g_nmet; i++) card_write(f, &g_met[i]); /* rencontres */
    fclose(f);
}

static void social_load(void)
{
    FILE *f = fopen(SOCIAL_FILE, "r");
    if (!f) return;
    char line[640]; /* ligne M : jusqu'à ~420 caractères avec le visage du Mii */
    while (fgets(line, sizeof(line), f)) {
        line[strcspn(line, "\r\n")] = '\0';
        if (line[0] == 'M') { ProfileCard c; if (card_parse(line, &c) && g_nmet < MAX_MET) g_met[g_nmet++] = c; continue; }
        char *fld[6];
        int k = 0;
        fld[k++] = line;
        for (char *p = line; *p && k < 6; p++)
            if (*p == '\t') { *p = '\0'; fld[k++] = p + 1; }
        if (k < 6 || (fld[1][0] != 'P' && fld[1][0] != 'S')) continue;
        ShareItem it;
        memset(&it, 0, sizeof(it));
        it.kind = fld[1][0];
        snprintf(it.sub, sizeof(it.sub), "%s", fld[2]);
        if (strcmp(fld[3], "-")) snprintf(it.id, sizeof(it.id), "%s", fld[3]);
        if (strcmp(fld[4], "-")) snprintf(it.from, sizeof(it.from), "%s", fld[4]);
        snprintf(it.title, sizeof(it.title), "%s", fld[5]);
        if (line[0] == 'L' && g_nmylist < SHARE_LIST_MAX) g_mylist[g_nmylist++] = it;
        else if (line[0] == 'R' && g_nrecv < MAX_RECV) g_recv[g_nrecv++] = it;
    }
    fclose(f);
}

static bool same_item(const ShareItem *a, const ShareItem *b)
{
    return a->kind == b->kind && !strcasecmp(a->sub, b->sub) && !strcmp(a->id, b->id);
}

/* Ajoute à ma liste d'échange (5 au plus : la plus ancienne part) */
static void mylist_add(const ShareItem *it)
{
    for (int i = 0; i < g_nmylist; i++)
        if (same_item(&g_mylist[i], it)) { ui_toast(TR("Déjà dans ta liste", "Already in your list")); return; }
    if (g_nmylist == SHARE_LIST_MAX) {
        memmove(g_mylist, g_mylist + 1, (SHARE_LIST_MAX - 1) * sizeof(ShareItem));
        g_nmylist--;
    }
    g_mylist[g_nmylist++] = *it;
    social_set_list(g_mylist, g_nmylist);
    social_save();
    sfx_play(SFX_NOTIFY);
    ui_toast(TR("Ajouté à ta liste d'échange", "Added to your exchange list"));
}

static bool item_of_post(const Post *p, ShareItem *it)
{
    if (!p) return false;
    memset(it, 0, sizeof(*it));
    it->kind = 'P';
    snprintf(it->sub, sizeof(it->sub), "%s", p->sub);
    snprintf(it->id, sizeof(it->id), "%s", p->id);
    snprintf(it->title, sizeof(it->title), "%s", p->title);
    return it->sub[0] && it->id[0];
}

static void item_of_sub(const char *sub, ShareItem *it)
{
    memset(it, 0, sizeof(*it));
    it->kind = 'S';
    snprintf(it->sub, sizeof(it->sub), "%.63s", sub);
    snprintf(it->title, sizeof(it->title), "r/%.63s", sub);
}

static void open_social(void)
{
    ProfileCard me;
    my_card(&me);
    social_set_card(&me);
    if (g_screen != SCR_MENU) g_soc_back = g_screen;
    else g_soc_back = g_menu_back;
    /* jeu local : plus d'Internet pendant ce temps (vidéo, GIF et chargements arrêtés) */
    video_close();
    if (job_busy() || g_has_pending) { job_cancel(); drop_pending(); }
    social_set_list(g_mylist, g_nmylist);
    social_set_auto(g_cfg.social_auto);
    social_start();
    g_soc_sel = 0;
    g_soc_scroll = g_soc_to = 0;
    g_screen = SCR_SOCIAL;
}

static void close_social(Screen to)
{
    social_stop();
    img_drop_all(); /* les images qui ont échoué pendant le jeu local seront redemandées */
    ui_toast(TR("Reconnexion à Internet...", "Reconnecting to the Internet..."));
    g_screen = to;
}

/* ------------------------------------------------------------------ */
/* Rencontres (cartes de profil reçues) et mode passage (Red3D Pass)  */

#include "pass_id.h" /* PASS_TID : identifiant de Red3D-Pass.cia */
#define PASS_INBOX "sdmc:/3ds/reddit3ds/pass_inbox.txt"
#define PASS_LOCK  "sdmc:/3ds/reddit3ds/pass.lock"
#define PASS_GUARD "sdmc:/3ds/reddit3ds/pass.starting" /* effacé par Red3D Pass dès qu'il a démarré */
static bool g_pm_ok;

/* Lance Red3D Pass. Un plantage au démarrage fige la console (écran de crash) : le fichier témoin reste
 * alors en place, et au lancement suivant Red3D désactive le mode passage au lieu de replanter. */
static Result pass_launch(void)
{
    FILE *g = fopen(PASS_GUARD, "w");
    if (g) fclose(g);
    /* Lancement direct par pm:app, SANS dépendances ni mode « application » : passer par ns (NS_LaunchTitle)
     * demandait au pm de Luma de charger des dépendances, et il plantait (écran Luma « pm », undefined instruction).
     * Déjà actif : le pm renvoie le processus existant sans en lancer un second. */
    const FS_ProgramInfo pi = { .programId = PASS_TID, .mediaType = MEDIATYPE_NAND };
    Result r = PMAPP_LaunchTitle(&pi, 0);
    if (R_FAILED(r)) remove(PASS_GUARD); /* pas installé ou déjà actif : rien n'a démarré */
    return r;
}

/* Vrai si le dernier lancement de Red3D Pass n'est jamais allé au bout */
static bool pass_crashed_before(void)
{
    FILE *g = fopen(PASS_GUARD, "r");
    if (!g) return false;
    fclose(g);
    remove(PASS_GUARD);
    return true;
}

/* Lance ou arrête le processus de fond selon le réglage (il lit config.ini à chaque cycle) */
__attribute__((unused)) static void pass_apply(void) /* mode passage en développement */
{
    if (envIsHomebrew()) {
        if (g_cfg.pass_on) ui_toast(TR("Mode passage : version .cia de Red3D nécessaire", "Pass mode: needs the .cia build"));
        return;
    }
    if (!g_pm_ok) g_pm_ok = R_SUCCEEDED(pmAppInit());
    if (!g_pm_ok) {
        ui_toast(TR("Mode passage indisponible (service pm:app)", "Pass mode unavailable (pm:app service)"));
        return;
    }
    settings_save(); /* Red3D Pass relit config.ini (activé, intervalle, carte, LED) */
    if (g_cfg.pass_on) {
        Result r = pass_launch();
        char msg[120];
        if (R_SUCCEEDED(r)) snprintf(msg, sizeof(msg), "%s", TR("Mode passage actif (même Red3D fermé)", "Pass mode on (even with Red3D closed)"));
        else snprintf(msg, sizeof(msg), TR("Red3D Pass déjà actif ou non installé (0x%08lX) : installe Red3D-Pass.cia avec FBI",
                                           "Red3D Pass already running or not installed (0x%08lX): install Red3D-Pass.cia with FBI"),
                      (unsigned long)r);
        ui_toast_for(msg, 300);
    } else {
        PMAPP_TerminateTitle(PASS_TID, 1000000000LL); /* 1 s pour s'arrêter proprement */
        ui_toast(TR("Mode passage arrêté", "Pass mode stopped"));
    }
    pmAppExit();
    g_pm_ok = false;
}

/* Red3D ouvert : Red3D Pass ne lance pas de recherche (elle couperait Internet) */
static void pass_lock_touch(bool remove_it)
{
    static u64 last;
    if (remove_it) { remove(PASS_LOCK); return; }
    if (last && osGetTime() - last < 60000) return;
    last = osGetTime();
    FILE *f = fopen(PASS_LOCK, "w");
    if (f) { fprintf(f, "%lld\n", (long long)time(NULL)); fclose(f); }
}

static void social_save(void);

/* Importe ce que Red3D Pass a reçu pendant que Red3D était fermé */
static void pass_import(void)
{
    FILE *f = fopen(PASS_INBOX, "r");
    if (!f) return;
    char line[512];
    int nc = 0, ni = 0;
    while (fgets(line, sizeof(line), f)) {
        line[strcspn(line, "\r\n")] = '\0';
        ProfileCard c;
        if (line[0] == 'M') {
            if (card_parse(line, &c)) { met_add(&c); nc++; }
        } else if (line[0] == 'R' && g_nrecv < MAX_RECV) {
            char *fld[6];
            int k = 0;
            fld[k++] = line;
            for (char *p = line; *p && k < 6; p++)
                if (*p == '\t') { *p = '\0'; fld[k++] = p + 1; }
            if (k < 6) continue;
            ShareItem it;
            memset(&it, 0, sizeof(it));
            it.kind = fld[1][0];
            snprintf(it.sub, sizeof(it.sub), "%s", fld[2]);
            if (strcmp(fld[3], "-")) snprintf(it.id, sizeof(it.id), "%s", fld[3]);
            if (strcmp(fld[4], "-")) snprintf(it.from, sizeof(it.from), "%s", fld[4]);
            snprintf(it.title, sizeof(it.title), "%s", fld[5]);
            bool dup = false;
            for (int i = 0; i < g_nrecv; i++)
                if (same_item(&g_recv[i], &it) && !strcmp(g_recv[i].from, it.from)) dup = true;
            if (dup) continue;
            memmove(g_recv + 1, g_recv, (size_t)g_nrecv * sizeof(ShareItem));
            g_recv[0] = it;
            g_nrecv++;
            ni++;
        }
    }
    fclose(f);
    remove(PASS_INBOX);
    if (nc || ni) {
        char msg[120];
        snprintf(msg, sizeof(msg), TR("Mode passage : %d rencontre(s), %d post(s) reçu(s)", "Pass mode: %d encounter(s), %d post(s) received"), nc, ni);
        social_notify(msg);
        social_save();
    }
}

/* LED de notification (mcu::HWC) : clignote à la réception d'un échange, puis s'éteint */
static bool g_led_ok;
static u64  g_led_until;
static const int NOTIF_FRAMES[3] = { 120, 240, 480 }; /* 2, 4 ou 8 s */

/* Services système ouverts seulement le temps de s'en servir : mcu::HWC, gsp::Lcd et ptm:u acceptent peu de
 * sessions, et un service plein fait ATTENDRE le suivant qui le demande (sans erreur). Gardés ouverts en
 * permanence, ils bloquaient le menu HOME sur un écran blanc au retour du navigateur. */
static void led_set(int color)
{
    if (!g_led_ok || R_FAILED(mcuHwcInit())) return;
    static const u8 RGB_OF[6][3] = { { 0, 0, 0 }, { 0x00, 0x60, 0xFF }, { 0x00, 0xFF, 0x30 },
                                     { 0xFF, 0x30, 0xA0 }, { 0xFF, 0xFF, 0xFF }, { 0xFF, 0x70, 0x00 } };
    InfoLedPattern p;
    memset(&p, 0, sizeof(p));
    p.delay = 0x04;      /* 1/4 s par pas */
    p.smoothing = 0x30;
    p.loopDelay = 0x00;  /* en boucle, arrêtée par led_update() */
    if (color > 0 && color < 6)
        for (int i = 0; i < 32; i++) {
            bool on = (i / 4) % 2 == 0; /* clignotement doux : 1 s allumée, 1 s éteinte */
            p.redPattern[i] = on ? RGB_OF[color][0] : 0;
            p.greenPattern[i] = on ? RGB_OF[color][1] : 0;
            p.bluePattern[i] = on ? RGB_OF[color][2] : 0;
        }
    MCUHWC_SetInfoLedPattern(&p);
    mcuHwcExit();
}

/* Notification d'échange : son, LED et message, pendant la durée choisie */
static void social_notify(const char *msg)
{
    int frames = NOTIF_FRAMES[g_cfg.notif_time >= 0 && g_cfg.notif_time < 3 ? g_cfg.notif_time : 1];
    ui_toast_for(msg, frames);
    sfx_play(SFX_NOTIFY);
    if (g_cfg.led_color > 0 && g_led_ok) {
        led_set(g_cfg.led_color);
        g_led_until = osGetTime() + (u64)frames * 1000 / 60;
    }
}

static void led_update(void)
{
    if (g_led_until && osGetTime() > g_led_until) {
        g_led_until = 0;
        led_set(0);
    }
}

/* Reçus depuis la dernière image : ajoutés en tête (sans doublon), sauvegardés */
static void social_pump(void)
{
    ShareItem in[16];
    int n = social_take_received(in, 16);
    bool added = false;
    int last_from = 0;
    for (int k = 0; k < n; k++) {
        bool dup = false;
        for (int i = 0; i < g_nrecv; i++)
            if (same_item(&g_recv[i], &in[k]) && !strcmp(g_recv[i].from, in[k].from)) { dup = true; break; }
        if (dup) continue;
        if (g_nrecv == MAX_RECV) g_nrecv--;
        memmove(g_recv + 1, g_recv, (size_t)g_nrecv * sizeof(ShareItem));
        g_recv[0] = in[k];
        g_nrecv++;
        added = true;
        last_from = k;
    }
    /* cartes de profil : rencontres */
    ProfileCard cards[8];
    int nc = social_take_cards(cards, 8);
    for (int k = 0; k < nc; k++) {
        bool fresh = met_add(&cards[k]);
        char msg[120];
        snprintf(msg, sizeof(msg), fresh ? TR("Rencontre : %s", "You met %s") : TR("%s est de retour", "%s is back"),
                 cards[k].name[0] ? cards[k].name : cards[k].mii);
        social_notify(msg);
    }
    if (nc && !added) social_save();
    if (added) {
        char msg[120];
        const ShareItem *it = &in[last_from];
        if (it->direct)
            snprintf(msg, sizeof(msg), TR("%s t'a envoyé %s", "%s sent you %s"), it->from,
                     it->kind == 'S' ? it->title : TR("un post", "a post"));
        else
            snprintf(msg, sizeof(msg), TR("Échange avec %s : nouveaux posts reçus", "Exchange with %s: new posts received"), it->from);
        social_notify(msg);
        social_save();
    }
}

/* Ouvre un élément reçu (il faut Internet : on quitte le jeu local) */
static void social_open(int i)
{
    if (i >= 0 && i < g_nmet) { /* carte : ouvre ses subreddits préférés */
        char subs[120];
        snprintf(subs, sizeof(subs), "%s", g_met[i].subs);
        for (char *p = subs; *p; p++) if (*p == ',') *p = '+';
        if (!subs[0]) { ui_toast(TR("Pas de subreddit préféré sur cette carte", "No favourite subreddit on this card")); return; }
        close_social(SCR_FEED);
        open_feed(subs);
        return;
    }
    i -= g_nmet;
    if (i < 0 || i >= g_nrecv) return;
    ShareItem it = g_recv[i];
    close_social(SCR_FEED);
    if (it.kind == 'S') {
        open_feed(it.sub);
    } else {
        int idx = feed_add_stub(&g_feed, it.sub, it.id, it.title);
        if (idx >= 0) { build_cards(); open_post(idx); }
    }
}

static const char *social_status(void)
{
    static char s[64];
    switch (social_state()) {
    case SOC_SEARCHING: return TR("Recherche de consoles...", "Looking for consoles...");
    case SOC_HOSTING:   return TR("En attente d'une console...", "Waiting for a console...");
    case SOC_CONNECTED:
        snprintf(s, sizeof(s), TR("Connecté (%d console(s))", "Connected (%d console(s))"), social_peers());
        return s;
    case SOC_ERROR:
        snprintf(s, sizeof(s), TR("Sans-fil indisponible (%s)", "Wireless unavailable (%s)"), social_error());
        return s;
    default:            return TR("Démarrage...", "Starting...");
    }
}

static void draw_menu_top(void)
{
    ui_screen_begin(g_top, TOP_W);
    float y = HEAD_H + 10;
    for (int i = 0; i < g_nmenu; i++) {
        ui_card(CARD_X, y, CARD_W, 34, 9, i == g_menu_sel);
        ui_text(CARD_X + 12, y + (34 - ui_line_height(0.5f)) / 2, 0.5f, COL_TEXT, menu_label(g_menu_items[i]));
        y += 38;
    }
    ui_layer(0);
    draw_header(TOP_W, TR("Plus d'options", "More options"), NULL, false);
    ui_draw_toast(TOP_W);
}

static void menu_choose(int i);
static void open_friends(const ShareItem *it);

static void draw_menu_bottom(void)
{
    ui_screen_begin(g_bot, BOT_W);
    float y = 10;
    for (int i = 0; i < g_nmenu; i++) {
        if (ui_button(10, y, BOT_W - 20, 30, menu_label(g_menu_items[i]), i == g_menu_sel, true)) {
            g_menu_sel = i;
            g_act = ACT_OPEN;
        }
        y += 36;
    }
    draw_toolbar_bg();
    if (ui_button(6, TOOL_Y + 5, 120, 26, TR(BTN_B " Retour", BTN_B " Back"), false, true)) g_act = ACT_BACK;
}

static void menu_choose(int i)
{
    if (i < 0 || i >= g_nmenu) return;
    g_screen = g_menu_back;
    ShareItem it;
    switch (g_menu_items[i]) {
    case MI_LINKS:    open_post_links(); break;
    case MI_SOCIAL:   open_social(); break;
    case MI_SETTINGS: open_settings(); break;
    case MI_SERVERS:  g_srv_back = g_screen; open_servers(); break;
    case MI_LIST_POST:
        if (item_of_post(cur_post(), &it)) mylist_add(&it);
        break;
    case MI_LIST_SUB:
        item_of_sub(g_sub, &it);
        mylist_add(&it);
        break;
    case MI_FRIEND_POST:
        if (item_of_post(cur_post(), &it)) open_friends(&it);
        break;
    case MI_FRIEND_SUB:
        item_of_sub(g_sub, &it);
        open_friends(&it);
        break;
    case MI_CHAT:
        open_friends(NULL);
        break;
    }
}

static void input_menu(u32 down, u32 rep)
{
    if (g_nmenu > 0 && (rep & (KEY_DOWN | KEY_UP))) {
        g_menu_sel = (g_menu_sel + ((rep & KEY_DOWN) ? 1 : g_nmenu - 1)) % g_nmenu;
        sfx_play(SFX_NAV);
    }
    if (down & KEY_A) g_act = ACT_OPEN;
    if (down & KEY_B) g_act = ACT_BACK;
}

/* ------------------------------------------------------------------ */
/* Amis 3DS : partage à distance (friends.c, relais ntfy)              */

static ShareItem g_fr_item;   /* élément à envoyer (mode envoi) */
static bool g_fr_sending;     /* liste d'amis : choisir à qui envoyer g_fr_item (sinon : ouvrir une discussion) */
static int g_fr_sel;
static u32 g_chat_pid;        /* discussion ouverte */
static int g_chat_sel;        /* message sélectionné (parmi ceux de cet ami) */

static const char *my_nick(void)
{
    return g_cfg.prof_name[0] ? g_cfg.prof_name : (g_cfg.mii_set ? g_cfg.mii_name : "Red3D");
}

/* it == NULL : liste des discussions ; sinon : choisir l'ami à qui envoyer it */
static void open_friends(const ShareItem *it)
{
    g_fr_sending = it != NULL;
    if (it) g_fr_item = *it;
    if (g_screen != SCR_CHAT && g_screen != SCR_FRIENDS) g_fr_back = g_screen;
    g_fr_sel = 0;
    if (!friends_count()) friends_reload();
    g_screen = SCR_FRIENDS;
}

/* Messages de la discussion ouverte : indices dans chat_at() */
static int chat_indices(u32 pid, int *idx, int max)
{
    int n = 0;
    for (int i = 0; i < chat_count() && n < max; i++)
        if (chat_at(i)->pid == pid) idx[n++] = i;
    return n;
}

static void open_chat(u32 pid)
{
    g_chat_pid = pid;
    chat_mark_read(pid);
    int idx[CHAT_MAX];
    g_chat_sel = chat_indices(pid, idx, CHAT_MAX) - 1; /* le plus récent */
    g_screen = SCR_CHAT;
}

/* Chaque image : messages reçus des amis (discussions) et résultats des envois */
static void friends_pump(void)
{
    if (!g_cfg.friends_on) { friends_set_online(false); return; }
    friends_set_online(g_online && social_state() == SOC_OFF);
    ShareItem in[8];
    u32 pids[8];
    int n = friends_take_received(in, pids, 8);
    for (int k = 0; k < n; k++) {
        if (g_screen == SCR_CHAT && pids[k] == g_chat_pid) { /* discussion ouverte : lu, et on suit le fil */
            chat_mark_read(g_chat_pid);
            int idx[CHAT_MAX];
            g_chat_sel = chat_indices(g_chat_pid, idx, CHAT_MAX) - 1;
        }
        char msg[200];
        if (in[k].kind == 'T')
            snprintf(msg, sizeof(msg), TR("%s (ami 3DS) : %s", "%s (3DS friend): %s"), in[k].from, in[k].title);
        else
            snprintf(msg, sizeof(msg), TR("%s (ami 3DS) t'a envoyé %s", "%s (3DS friend) sent you %s"), in[k].from,
                     in[k].kind == 'S' ? in[k].title : TR("un post", "a post"));
        social_notify(msg);
    }
    FriendEvent ev[4];
    n = friends_take_events(ev, 4);
    for (int k = 0; k < n; k++) {
        char msg[160];
        if (ev[k].type == FEV_SENT) {
            snprintf(msg, sizeof(msg), TR("Envoyé à %s", "Sent to %s"), ev[k].name);
            ui_toast(msg);
        } else if (ev[k].type == FEV_SEND_FAILED) {
            snprintf(msg, sizeof(msg), TR("Échec de l'envoi à %s (%s)", "Couldn't send to %s (%s)"), ev[k].name, ev[k].detail);
            ui_toast_for(msg, 300);
            sfx_play(SFX_ERROR);
        }
    }
}

/* Texte d'un message : post / subreddit / texte */
static void chat_line(const ChatMsg *m, char *out, size_t n)
{
    if (m->kind == 'P') snprintf(out, n, TR("Post r/%s : %s", "Post r/%s: %s"), m->sub, m->text);
    else if (m->kind == 'S') snprintf(out, n, TR("Subreddit r/%s", "Subreddit r/%s"), m->sub);
    else snprintf(out, n, "%s", m->text);
}

static void draw_friend_avatar(const Friend *f, float cx, float cy, float r)
{
    ProfileCard pc;
    memset(&pc, 0, sizeof(pc));
    snprintf(pc.name, sizeof(pc.name), "%s", f->name);
    snprintf(pc.face, sizeof(pc.face), "%s", f->face);
    pc.has_mii = true;
    draw_avatar(cx, cy, r, &pc);
}

static void draw_friends_top(void)
{
    ui_screen_begin(g_top, TOP_W);
    float y = HEAD_H + 6;
    char line[240];
    Doc d;
    if (g_fr_sending) {
        snprintf(line, sizeof(line), "%s %s", g_fr_item.kind == 'S' ? TR("Subreddit :", "Subreddit:") : TR("Post :", "Post:"),
                 g_fr_item.title);
        ui_card(CARD_X, y, CARD_W, 26, 8, false);
        memset(&d, 0, sizeof(d));
        doc_text(&d, line, 0.45f, 0, CARD_W - 20, COL_TEXT, 0);
        doc_truncate(&d, 1);
        doc_draw(&d, CARD_X + 10, y + 4, TOP_W, SCR_H, 0, -1);
        doc_free(&d);
        y += 32;
    }
    int n = friends_count();
    if (!n) {
        const char *e = friends_error();
        snprintf(line, sizeof(line), "%s%s%s",
                 TR("Aucun ami 3DS trouvé. Ajoute des amis avec la liste d'amis de la console (menu HOME).",
                    "No 3DS friends found. Add friends with the console's friend list (HOME Menu)."),
                 e[0] ? " — " : "", e);
        memset(&d, 0, sizeof(d));
        doc_text(&d, line, 0.48f, 0, CARD_W - 20, COL_DIM, 0);
        doc_draw(&d, CARD_X + 10, y + 6, TOP_W, SCR_H, 0, -1);
        doc_free(&d);
    } else {
        const float rh = 44;
        int vis = (int)((SCR_H - y - 4) / rh), first = g_fr_sel - vis / 2;
        if (first > n - vis) first = n - vis;
        if (first < 0) first = 0;
        for (int i = first; i < n && i < first + vis; i++) {
            const Friend *f = friends_get(i);
            ui_card(CARD_X, y, CARD_W, rh - 4, 9, i == g_fr_sel);
            draw_friend_avatar(f, CARD_X + 24, y + (rh - 4) / 2, 16);
            ui_text(CARD_X + 48, y + 3, 0.5f, COL_WHITE, f->name);
            int unread = chat_unread(f->pid);
            if (unread) { /* pastille : messages non lus */
                char b[16];
                snprintf(b, sizeof(b), "%d", unread);
                float bw = ui_text_width(b, 0.42f) + 12;
                C2D_DrawRectSolid(CARD_X + CARD_W - bw - 10, y + 6, 0.5f, bw, 18, COL_ACCENT);
                ui_text(CARD_X + CARD_W - bw - 4, y + 7, 0.42f, COL_ONACC, b);
            }
            /* dernier message échangé */
            const ChatMsg *last = NULL;
            for (int k = chat_count() - 1; k >= 0 && !last; k--)
                if (chat_at(k)->pid == f->pid) last = chat_at(k);
            if (last) {
                char t[200];
                chat_line(last, t, sizeof(t));
                snprintf(line, sizeof(line), "%s%s", last->mine ? TR("Toi : ", "You: ") : "", t);
                memset(&d, 0, sizeof(d));
                doc_text(&d, line, 0.4f, 0, CARD_W - 70, COL_DIM, 0);
                doc_truncate(&d, 1);
                doc_draw(&d, CARD_X + 48, y + 3 + ui_line_height(0.5f), TOP_W, SCR_H, 0, -1);
                doc_free(&d);
            }
            y += rh;
        }
    }
    ui_layer(0);
    draw_header(TOP_W, g_fr_sending ? TR("Envoyer à un ami 3DS", "Send to a 3DS friend")
                                    : TR("Discussions avec mes amis 3DS", "Chats with my 3DS friends"), NULL, false);
    ui_draw_toast(TOP_W);
}

static void draw_friends_bottom(void)
{
    ui_screen_begin(g_bot, BOT_W);
    Doc d;
    memset(&d, 0, sizeof(d));
    doc_text(&d, g_fr_sending
                     ? TR("Ton ami le reçoit dans ses discussions (menu ...) dès qu'il ouvre Red3D, s'il le fait dans les "
                          "12 h. Il faut que le partage avec les amis 3DS soit activé chez lui aussi.",
                          "Your friend gets it in their chats (... menu) as soon as they open Red3D, if they do within "
                          "12 h. They need sharing with 3DS friends turned on too.")
                     : TR("Choisis un ami pour voir vos messages et vos posts partagés, et lui écrire. Pour lui envoyer "
                          "un post : bouton ... du post. Les messages attendent 12 h sur le relais.",
                          "Pick a friend to see your messages and shared posts, and write to them. To send a post: "
                          "the post's ... button. Messages wait 12 h on the relay."),
             0.45f, 0, BOT_W - 24, COL_DIM, 0);
    doc_draw(&d, 12, 12, BOT_W, SCR_H, 0, -1);
    doc_free(&d);
    draw_toolbar_bg();
    const float by = TOOL_Y + 5, bh = 26;
    if (ui_button(6, by, 96, bh, TR(BTN_B " Retour", BTN_B " Back"), false, true)) g_act = ACT_BACK;
    if (ui_button(106, by, 100, bh, TR(BTN_Y " Actualiser", BTN_Y " Refresh"), false, true)) friends_reload();
    if (ui_button(210, by, 104, bh, g_fr_sending ? TR(BTN_A " Envoyer", BTN_A " Send") : TR(BTN_A " Ouvrir", BTN_A " Open"),
                  true, friends_count() > 0))
        g_act = ACT_OPEN;
}

static void input_friends(u32 down, u32 rep)
{
    int n = friends_count();
    if (n > 0 && (rep & (KEY_DOWN | KEY_UP))) {
        g_fr_sel = (g_fr_sel + ((rep & KEY_DOWN) ? 1 : n - 1)) % n;
        sfx_play(SFX_NAV);
    }
    if (down & KEY_Y) friends_reload();
    if ((down & KEY_A) && n > 0) g_act = ACT_OPEN;
    if (down & KEY_B) g_act = ACT_BACK;
}

/* A dans la liste : envoyer (mode envoi) ou ouvrir la discussion */
static void friends_send_current(void)
{
    const Friend *f = friends_get(g_fr_sel);
    if (!f) return;
    if (!g_fr_sending) {
        open_chat(f->pid);
        return;
    }
    char msg[120];
    if (friends_send(g_fr_sel, &g_fr_item, my_nick())) snprintf(msg, sizeof(msg), TR("Envoi à %s...", "Sending to %s..."), f->name);
    else snprintf(msg, sizeof(msg), "%s", TR("Envoi impossible pour l'instant", "Can't send right now"));
    ui_toast(msg);
    g_screen = g_fr_back;
}

/* ---- Discussion avec un ami ---- */

static void draw_chat_top(void)
{
    ui_screen_begin(g_top, TOP_W);
    int idx[CHAT_MAX];
    int n = chat_indices(g_chat_pid, idx, CHAT_MAX);
    int fi = friends_find(g_chat_pid);
    const char *name = fi >= 0 ? friends_get(fi)->name : "?";
    if (g_chat_sel >= n) g_chat_sel = n - 1;
    if (n == 0) {
        Doc d;
        memset(&d, 0, sizeof(d));
        doc_text(&d, TR("Pas encore de message. " BTN_X " pour écrire, ou envoie un post avec le bouton ... d'un post.",
                        "No messages yet. " BTN_X " to write, or send a post with a post's ... button."),
                 0.48f, 0, CARD_W - 20, COL_DIM, 0);
        doc_draw(&d, CARD_X + 10, HEAD_H + 12, TOP_W, SCR_H, 0, -1);
        doc_free(&d);
    } else {
        /* bulles mises en page, puis fenêtre qui garde le message choisi visible (le plus récent en bas) */
        static Doc docs[CHAT_MAX];
        float h[CHAT_MAX] = { 0 };
        const float bw = 280, top = HEAD_H + 4, bottom = SCR_H - 4;
        int sel = g_chat_sel < 0 ? n - 1 : g_chat_sel;
        int lo = sel - 12 < 0 ? 0 : sel - 12, hi = sel + 12 > n - 1 ? n - 1 : sel + 12; /* environ 10 visibles */
        for (int i = lo; i <= hi; i++) {
            const ChatMsg *m = chat_at(idx[i]);
            char line[240];
            chat_line(m, line, sizeof(line));
            memset(&docs[i], 0, sizeof(Doc));
            doc_text(&docs[i], line, 0.46f, 0, bw - 20, m->kind == 'T' ? COL_TEXT : COL_LINK, 0);
            doc_truncate(&docs[i], 4);
            h[i] = docs[i].h + 22;
        }
        int a = sel, b = sel;
        float used = h[sel] + 4;
        while (b + 1 <= hi && used + h[b + 1] + 4 <= bottom - top) used += h[++b] + 4;
        while (a - 1 >= lo && used + h[a - 1] + 4 <= bottom - top) used += h[--a] + 4;
        float y = bottom - used;
        for (int i = a; i <= b; i++) {
            const ChatMsg *m = chat_at(idx[i]);
            float x = m->mine ? TOP_W - bw - 10 : 10;
            ui_card(x, y, bw, h[i], 10, i == sel);
            C2D_DrawRectSolid(m->mine ? x + bw - 6 : x + 2, y + 6, 0.5f, 4, h[i] - 12, m->mine ? COL_ACCENT : COL_LINK);
            char t[64];
            time_t tt = (time_t)m->time;
            struct tm *tm = localtime(&tt);
            if (tm) snprintf(t, sizeof(t), "%s · %02d/%02d %02d:%02d", m->mine ? TR("Toi", "You") : name, tm->tm_mday,
                             tm->tm_mon + 1, tm->tm_hour, tm->tm_min);
            else snprintf(t, sizeof(t), "%s", m->mine ? TR("Toi", "You") : name);
            ui_text(x + 10, y + 3, 0.38f, COL_DIM, t);
            doc_draw(&docs[i], x + 10, y + 18, TOP_W, SCR_H, 0, -1);
            y += h[i] + 4;
        }
        for (int i = lo; i <= hi; i++) doc_free(&docs[i]);
    }
    ui_layer(0);
    char title[80];
    snprintf(title, sizeof(title), TR("Discussion avec %s", "Chat with %s"), name);
    draw_header(TOP_W, title, NULL, false);
    ui_draw_toast(TOP_W);
}

static bool chat_sel_openable(void)
{
    int idx[CHAT_MAX];
    int n = chat_indices(g_chat_pid, idx, CHAT_MAX);
    return g_chat_sel >= 0 && g_chat_sel < n && chat_at(idx[g_chat_sel])->kind != 'T';
}

static void draw_chat_bottom(void)
{
    ui_screen_begin(g_bot, BOT_W);
    Doc d;
    memset(&d, 0, sizeof(d));
    doc_text(&d, TR("Haut / bas : choisir un message. Les posts et subreddits partagés s'ouvrent avec " BTN_A ".",
                    "Up / down: pick a message. Shared posts and subreddits open with " BTN_A "."),
             0.45f, 0, BOT_W - 24, COL_DIM, 0);
    doc_draw(&d, 12, 12, BOT_W, SCR_H, 0, -1);
    doc_free(&d);
    draw_toolbar_bg();
    const float by = TOOL_Y + 5, bh = 26;
    if (ui_button(6, by, 96, bh, TR(BTN_B " Retour", BTN_B " Back"), false, true)) g_act = ACT_BACK;
    if (ui_button(106, by, 100, bh, TR(BTN_X " Écrire", BTN_X " Write"), false, true)) g_act = ACT_CHAT_WRITE;
    if (ui_button(210, by, 104, bh, TR(BTN_A " Ouvrir", BTN_A " Open"), true, chat_sel_openable())) g_act = ACT_OPEN;
}

static void input_chat(u32 down, u32 rep)
{
    int idx[CHAT_MAX];
    int n = chat_indices(g_chat_pid, idx, CHAT_MAX);
    if (n > 0 && (rep & KEY_UP) && g_chat_sel > 0) { g_chat_sel--; sfx_play(SFX_NAV); }
    if (n > 0 && (rep & KEY_DOWN) && g_chat_sel < n - 1) { g_chat_sel++; sfx_play(SFX_NAV); }
    if (down & KEY_X) g_act = ACT_CHAT_WRITE;
    if ((down & KEY_A) && chat_sel_openable()) g_act = ACT_OPEN;
    if (down & KEY_B) g_act = ACT_BACK;
}

static void chat_write(void)
{
    int fi = friends_find(g_chat_pid);
    if (fi < 0) { ui_toast(TR("Cet ami n'est plus dans ta liste", "This friend is no longer in your list")); return; }
    char text[120] = "";
    edit_text(TR("Ton message", "Your message"), text, sizeof(text));
    if (!text[0]) return;
    if (!friends_send_text(fi, text, my_nick())) ui_toast(TR("Envoi impossible pour l'instant", "Can't send right now"));
    int idx[CHAT_MAX];
    g_chat_sel = chat_indices(g_chat_pid, idx, CHAT_MAX) - 1;
}

/* A sur un post / subreddit partagé : il s'ouvre (B ramène au fil) */
static void chat_open_current(void)
{
    int idx[CHAT_MAX];
    int n = chat_indices(g_chat_pid, idx, CHAT_MAX);
    if (g_chat_sel < 0 || g_chat_sel >= n) return;
    const ChatMsg *m = chat_at(idx[g_chat_sel]);
    if (m->kind == 'T' || !m->sub[0]) return;
    g_screen = SCR_FEED;
    if (m->kind == 'S') {
        open_feed(m->sub);
    } else {
        int i = feed_add_stub(&g_feed, m->sub, m->id, m->text);
        if (i >= 0) { build_cards(); open_post(i); }
    }
}

static void draw_social_top(void)
{
    ui_screen_begin(g_top, TOP_W);
    float off = -g_soc_scroll, y = HEAD_H + 8;
    char line[200];
    /* rencontres : cartes de profil des consoles croisées (écran Social ou mode passage) */
    if (g_nmet > 0) {
        snprintf(line, sizeof(line), TR("Rencontres (%d)", "Encounters (%d)"), g_nmet);
        ui_text(CARD_X + 4, y + off, 0.42f, COL_ACCENT2, line);
        y += 20;
        for (int i = 0; i < g_nmet; i++) {
            if (y + off < SCR_H && y + off + 64 > HEAD_H) draw_profile_card(CARD_X, y + off, CARD_W, 64, &g_met[i], i == g_soc_sel, false);
            y += 68;
        }
        ui_layer(0);
        y += 4;
    }
    ui_text(CARD_X + 4, y + off, 0.42f, COL_ACCENT2, TR("Reçus", "Received"));
    y += 20;
    if (g_nrecv == 0) {
        Doc d;
        memset(&d, 0, sizeof(d));
        doc_text(&d, TR("Rien reçu pour l'instant. Quand une autre console a aussi cet écran ouvert, vos listes "
                         "d'échange (5 posts) s'échangent toutes seules, et vous pouvez vous envoyer un post ou un "
                         "subreddit. Le vrai StreetPass (console en veille) n'est pas accessible aux homebrews.",
                         "Nothing received yet. When another console also has this screen open, your exchange lists "
                         "(5 posts) are swapped automatically, and you can send each other a post or a subreddit. Real "
                         "StreetPass (console asleep) is not available to homebrew."),
                 0.44f, CARD_X + 4, CARD_W - 8, COL_DIM, 0);
        doc_draw(&d, 0, y + off, TOP_W, SCR_H, 0, -1);
        doc_free(&d);
    }
    for (int i = 0; i < g_nrecv; i++) {
        const ShareItem *s = &g_recv[i];
        float cy = y + off;
        if (cy < SCR_H && cy + 40 > HEAD_H) {
            ui_card(CARD_X, cy, CARD_W, 40, 9, g_nmet + i == g_soc_sel);
            snprintf(line, sizeof(line), "%s · r/%s%s", s->from[0] ? s->from : "?", s->sub,
                     s->direct ? TR(" · envoi direct", " · sent to you") : "");
            ui_text(CARD_X + 10, cy + 4, 0.38f, COL_ACCENT2, line);
            snprintf(line, sizeof(line), "%s", s->kind == 'S' ? TR("Subreddit", "Subreddit") : s->title);
            ui_text(CARD_X + 10, cy + 19, 0.46f, COL_TEXT, line);
        }
        y += 44;
    }
    ui_layer(0);
    draw_scrollbar(TOP_W - 4, HEAD_H + 2, SCR_H - HEAD_H - 4, y + 10, g_soc_scroll);
    draw_header(TOP_W, TR("Social · jeu local", "Social · local play"), social_status(),
                social_state() == SOC_SEARCHING || social_state() == SOC_HOSTING);
    ui_draw_toast(TOP_W);
}

static void draw_social_bottom(void)
{
    ui_screen_begin(g_bot, BOT_W);
    char line[160];
    snprintf(line, sizeof(line), TR("Ma liste d'échange (%d/%d)", "My exchange list (%d/%d)"), g_nmylist, SHARE_LIST_MAX);
    ui_text(10, 6, 0.45f, COL_WHITE, line);
    float y = 24;
    for (int i = 0; i < g_nmylist; i++) {
        const ShareItem *s = &g_mylist[i];
        snprintf(line, sizeof(line), "%s %s", s->kind == 'S' ? "r/" : "·", s->kind == 'S' ? s->sub : s->title);
        Doc d;
        memset(&d, 0, sizeof(d));
        doc_text(&d, line, 0.4f, 0, BOT_W - 24, COL_TEXT, 0);
        doc_truncate(&d, 1);
        doc_draw(&d, 12, y, BOT_W, SCR_H, 0, -1);
        doc_free(&d);
        y += 16;
    }
    if (g_nmylist == 0)
        ui_text(12, y, 0.38f, COL_DIM, TR("Vide : « … » > Ajouter ce post / ce subreddit.", "Empty: \"…\" > Add this post / subreddit."));
    /* envoi direct de ma liste ou de l'élément sélectionné */
    bool conn = social_state() == SOC_CONNECTED;
    float by2 = TOOL_Y - 34;
    if (ui_button(8, by2, BOT_W - 16, 28, TR(BTN_Y " Envoyer ma liste maintenant", BTN_Y " Send my list now"), false,
                  conn && g_nmylist > 0))
        g_act = ACT_SOC_SEND;
    draw_toolbar_bg();
    const float by = TOOL_Y + 5, bh = 26;
    if (ui_button(6, by, 96, bh, TR(BTN_B " Retour", BTN_B " Back"), false, true)) g_act = ACT_BACK;
    if (ui_button(106, by, 100, bh, TR(BTN_X " Vider liste", BTN_X " Clear list"), false, g_nmylist > 0)) g_act = ACT_SOC_CLEAR;
    if (ui_button(210, by, 104, bh, TR(BTN_A " Ouvrir", BTN_A " Open"), true, g_nrecv + g_nmet > 0)) g_act = ACT_OPEN;
}

static void input_social(u32 down, u32 rep)
{
    social_pump();
    int total = g_nmet + g_nrecv; /* rencontres puis reçus */
    if (total > 0 && (rep & (KEY_DOWN | KEY_UP))) {
        g_soc_sel = (g_soc_sel + ((rep & KEY_DOWN) ? 1 : total - 1)) % total;
        float top = g_soc_sel < g_nmet ? HEAD_H + 28 + g_soc_sel * 68
                                       : HEAD_H + 28 + (g_nmet ? g_nmet * 68 + 24 : 0) + (g_soc_sel - g_nmet) * 44;
        if (top - 6 < g_soc_to + HEAD_H) g_soc_to = top - 6 - HEAD_H;
        if (top + 46 > g_soc_to + SCR_H) g_soc_to = top + 46 - SCR_H;
        if (g_soc_to < 0) g_soc_to = 0;
        sfx_play(SFX_NAV);
    }
    if (down & KEY_A) g_act = ACT_OPEN;
    if (down & KEY_B) g_act = ACT_BACK;
    if (down & KEY_X) g_act = ACT_SOC_CLEAR;
    if (down & KEY_Y) g_act = ACT_SOC_SEND;
}

static void menu_choose_current(void) { menu_choose(g_menu_sel); }
static void social_open_current(void) { social_open(g_soc_sel); }

static void menu_social_back(void)
{
    if (g_screen == SCR_MENU) g_screen = g_menu_back;
    else close_social(g_soc_back);
}

static void social_action(Action a)
{
    if (a == ACT_SOC_CLEAR) {
        g_nmylist = 0;
        social_set_list(g_mylist, 0);
        social_save();
        ui_toast(TR("Liste d'échange vidée", "Exchange list cleared"));
    } else if (a == ACT_SOC_SEND) {
        int sent = 0;
        for (int i = 0; i < g_nmylist; i++) sent += social_send(&g_mylist[i]);
        ui_toast(sent ? TR("Envoyé", "Sent") : TR("Aucune console connectée", "No console connected"));
    }
}

/* ------------------------------------------------------------------ */
/* Entrées                                                            */

static void input_feed(u32 down, u32 rep)
{
    if (rep & KEY_DOWN) feed_move(+1);
    if (rep & KEY_UP) feed_move(-1);
    if (g_sel < 0) { /* rangée des suggestions */
        if (rep & KEY_RIGHT) chip_move(+1);
        if (rep & KEY_LEFT) chip_move(-1);
    } else if (g_cfg.lr_mode == LR_PAGE) { /* L / R défilent, la croix change le tri */
        if (down & KEY_RIGHT) g_act = ACT_SORT_NEXT;
        if (down & KEY_LEFT) g_act = ACT_SORT_PREV;
    } else {
        if (rep & KEY_RIGHT) feed_move(+4);
        if (rep & KEY_LEFT) feed_move(-4);
    }
    if (down & KEY_A) g_act = ACT_OPEN;
    if (down & KEY_B) g_act = ACT_BACK;
    if (down & KEY_X) g_act = ACT_REFRESH;
    if (down & KEY_Y) g_act = ACT_SEARCH;
    if (down & KEY_SELECT) g_act = ACT_SETTINGS;
    if (g_cfg.lr_mode == LR_PAGE) {
        if (rep & (KEY_R | KEY_ZR)) feed_move(+4);
        if (rep & (KEY_L | KEY_ZL)) feed_move(-4);
    } else {
        if (down & (KEY_R | KEY_ZR)) g_act = ACT_SORT_NEXT;
        if (down & (KEY_L | KEY_ZL)) g_act = ACT_SORT_PREV;
    }

    /* défilement infini */
    if (g_feed.after[0] && g_feed.n > 0 && g_sel >= g_feed.n - 3 && !job_busy() && !g_has_pending &&
        g_ui_frame >= g_more_retry)
        request_feed(true);
}

/* Défilement des commentaires (croix directionnelle, doigt avec inertie, chargement des lots suivants)
 * dans la zone (0, vy) - (BOT_W, vy + vh). */
static void input_comments(u32 rep, float vy, float vh)
{
    if (ui_touch_tap()) /* toucher une vignette ou une pastille « Lien » */
        for (int k = 0; k < g_nhits; k++) {
            const Hit *h = &g_hits[k];
            float x = ui_touch_x(), y = ui_touch_y();
            if (x >= h->x && x < h->x + h->w && y >= h->y && y < h->y + h->h && y >= vy && y < vy + vh) {
                open_comment_target(h->idx, h->what);
                return;
            }
        }
    int sel_before = g_com_sel;
    if (rep & KEY_DOWN) doc_step(&g_com, +1, vh, &g_com_sel, &g_com_to);
    if (rep & KEY_UP) doc_step(&g_com, -1, vh, &g_com_sel, &g_com_to);
    if (rep & KEY_RIGHT) for (int i = 0; i < 4; i++) doc_step(&g_com, +1, vh, &g_com_sel, &g_com_to);
    if (rep & KEY_LEFT) for (int i = 0; i < 4; i++) doc_step(&g_com, -1, vh, &g_com_sel, &g_com_to);
    if (g_com_sel != sel_before) sfx_play(SFX_NAV);

    /* glisser du doigt sur les commentaires, avec inertie */
    if (ui_touch_held() && ui_touch_y() >= vy && ui_touch_y() < vy + vh) {
        float d = ui_touch_dy();
        g_com_to -= d;
        g_com_vel = -d;
        g_com_scroll = g_com_to;
    } else if (fabsf(g_com_vel) > 0.3f) {
        g_com_to += g_com_vel;
        g_com_vel *= 0.92f;
    }
    clamp_scroll(&g_com_to, g_com.h, vh);
    /* chargement progressif : arrivé en bas de la liste, on affiche le lot suivant */
    if (com_has_more() && !loading(JOB_COMMENTS, -1)) {
        float maxs = g_com.h - vh;
        if (maxs <= 0 || g_com_to >= maxs - 48) com_show_more();
    }
    if (ui_touch_held() || fabsf(g_com_vel) > 0.3f) {
        for (int i = 0; i < g_com.nitems; i++) /* la sélection suit le défilement */
            if (g_com.items[i].bot > g_com_to + 4) { g_com_sel = i; break; }
    }
}

static void input_post(u32 down, u32 rep, u32 held, const circlePosition *cp)
{
    comments_clip_update();
    /* défilement du texte du post et des commentaires séparés (réglage « Défilement du post ») */
    int mode = g_cfg.post_scroll;
    circlePosition cs = { 0, 0 };
    if (mode == PS_CSTICK) {
        if (g_new3ds) hidCstickRead(&cs);
        else mode = PS_STICK; /* Old 3DS : pas de C-Stick */
    }
    float dy = 0;
    const circlePosition *post_stick = mode == PS_CSTICK ? &cs : mode == PS_STICK ? cp : NULL;
    if (post_stick && abs(post_stick->dy) > 20) dy -= post_stick->dy / 10.0f;
    if (mode == PS_DPAD) {
        if (held & KEY_DUP) dy -= 6;
        if (held & KEY_DDOWN) dy += 6;
    }
    if (held & (KEY_R | KEY_ZR)) dy += 7;
    if (held & (KEY_L | KEY_ZL)) dy -= 7;
    if (dy != 0) {
        g_body_to += dy;
        clamp_scroll(&g_body_to, g_body.h, SCR_H - HEAD_H);
    }

    /* commentaires : la croix (sauf si elle fait défiler le post), et le stick s'il est libre */
    u32 crep = mode == PS_DPAD ? (rep & ~(KEY_DUP | KEY_DDOWN | KEY_DLEFT | KEY_DRIGHT)) : rep;
    if (mode != PS_STICK && abs(cp->dy) > 20) {
        g_com_to -= cp->dy / 10.0f;
        clamp_scroll(&g_com_to, g_com.h, TOOL_Y);
        for (int i = 0; i < g_com.nitems; i++) /* la sélection suit le défilement */
            if (g_com.items[i].bot > g_com_to + 4) { g_com_sel = i; break; }
    }
    input_comments(crep, 0, TOOL_Y);

    /* A sur « + N réponses » : charge le fil ; sinon l'image / la vidéo / le lien du post */
    bool on_more = g_com_sel >= 0 && g_com_sel < g_comments.n && g_comments.items[g_com_sel].more &&
                   g_comments.items[g_com_sel].link;
    if (down & KEY_A) {
        if (on_more) request_more(g_com_sel);
        else g_act = ACT_VIEW;
    }
    if (down & KEY_B) g_act = ACT_BACK;
    if (down & KEY_X) g_act = ACT_REFRESH;
    if (down & KEY_Y) g_act = ACT_TRANSLATE;
    if (down & KEY_SELECT) g_act = ACT_SETTINGS;
}

static void input_viewer(u32 down, u32 held, const circlePosition *cp)
{
    if (held & (KEY_R | KEY_ZR)) viewer_zoom(1.03f);
    if (held & (KEY_L | KEY_ZL)) viewer_zoom(1 / 1.03f);
    if (abs(cp->dx) > 20) g_pan_x -= cp->dx / 12.0f;
    if (abs(cp->dy) > 20) g_pan_y += cp->dy / 12.0f;
    if (held & KEY_DLEFT) g_pan_x += 5;
    if (held & KEY_DRIGHT) g_pan_x -= 5;
    if (held & KEY_DUP) g_pan_y += 5;
    if (held & KEY_DDOWN) g_pan_y -= 5;
    if (ui_touch_held() && ui_touch_y() < TOOL_Y) {
        g_pan_x += ui_touch_dx() * 1.5f;
        g_pan_y += ui_touch_dy() * 1.5f;
    }
    viewer_clamp();
    if (down & KEY_A) g_act = ACT_ZOOM_RESET;
    if (down & KEY_B) g_act = ACT_BACK;
}

static void input_search(u32 down, u32 rep)
{
    if (g_nscards > 0 && (rep & (KEY_DOWN | KEY_UP))) {
        g_s_sel += (rep & KEY_DOWN) ? 1 : -1;
        if (g_s_sel < 0) g_s_sel = 0;
        if (g_s_sel >= g_nscards) g_s_sel = g_nscards - 1;
        search_ensure_visible();
        sfx_play(SFX_NAV);
    }
    /* clavier tactile : la touche réagit dès que le doigt se pose */
    if (ui_touch_down()) {
        Key keys[64];
        int n = kb_layout(keys);
        float x = ui_touch_x(), y = ui_touch_y();
        for (int i = 0; i < n; i++)
            if (x >= keys[i].x && x < keys[i].x + keys[i].w && y >= keys[i].y && y < keys[i].y + keys[i].h) {
                kb_type(keys[i].code);
                break;
            }
    }
    if (rep & KEY_X) kb_type(K_BS);
    if (down & KEY_Y) kb_type(K_OK);
    /* L / R : Subreddits / Posts / Utilisateur ; ← / → : tri des posts */
    if (down & (KEY_L | KEY_R)) {
        g_smode = (g_smode + ((down & KEY_R) ? 1 : SM_COUNT - 1)) % SM_COUNT;
        g_s_sel = 0;
        g_s_scroll = g_s_to = 0;
        build_search_cards();
        sfx_play(SFX_TAB);
    }
    if (g_smode == SM_POSTS && (down & (KEY_LEFT | KEY_RIGHT))) {
        g_ssort = (g_ssort + ((down & KEY_RIGHT) ? 1 : 3)) % 4;
        sfx_play(SFX_CHANGE);
    }
    /* recherche automatique après une courte pause dans la saisie */
    if (g_q_dirty && g_ui_frame - g_q_changed > 40) search_now();

    if (down & KEY_A) g_act = ACT_OPEN;
    if (down & KEY_B) g_act = ACT_BACK;
    if (down & KEY_SELECT) g_act = ACT_SETTINGS;
}

static void input_video(u32 down, u32 rep, u32 held, const circlePosition *cp)
{
    bool zoomed = video_zoomed();
    if (zoomed) {
        if (down & KEY_B) {
            g_zoom = 1;
            g_pan_x = g_pan_y = 0;
            g_scrubbing = false;
            sfx_play(SFX_BACK);
        }
    } else {
        if (down & KEY_A) g_act = ACT_VIDEO_PLAY;
        if (down & KEY_B) g_act = ACT_BACK;
    }
    if (down & KEY_Y) { g_vid_tab = !g_vid_tab; sfx_play(SFX_TAB); } /* contrôles <-> commentaires */

    /* zoom et déplacement, comme dans la visionneuse d'images */
    if (held & (KEY_R | KEY_ZR)) viewer_zoom(1.03f);
    if (held & (KEY_L | KEY_ZL)) viewer_zoom(1 / 1.03f);
    if (abs(cp->dx) > 20) g_pan_x -= cp->dx / 12.0f;
    if (abs(cp->dy) > 20) g_pan_y += cp->dy / 12.0f;
    if (zoomed) { /* la croix déplace l'image zoomée */
        if (held & KEY_DLEFT) g_pan_x += 5;
        if (held & KEY_DRIGHT) g_pan_x -= 5;
        if (held & KEY_DUP) g_pan_y += 5;
        if (held & KEY_DDOWN) g_pan_y -= 5;
    }
    clamp_pan(video_image());

    if (g_vid_tab == 0) {
        if (!zoomed) {
            if (rep & KEY_UP) g_act = ACT_VOL_UP;
            if (rep & KEY_DOWN) g_act = ACT_VOL_DOWN;
            if (rep & KEY_LEFT) g_act = ACT_SEEK_BACK;
            if (rep & KEY_RIGHT) g_act = ACT_SEEK_FWD;
        }
    } else {
        /* zoomée : la croix sert au déplacement, les commentaires défilent au doigt */
        input_comments(zoomed ? 0 : rep, VTAB_H, com_view_h());
    }

    /* barre de progression : toucher ou glisser puis relâcher pour se déplacer */
    bool scrub_end = false;
    if (!zoomed && g_vid_tab == 0 && ui_touch_down() && video_can_seek() && video_duration() > 0 &&
        ui_touch_y() >= g_vbar_y - 10 && ui_touch_y() <= g_vbar_y + 16 &&
        ui_touch_x() >= g_vbar_x - 8 && ui_touch_x() <= g_vbar_x + g_vbar_w + 8)
        g_scrubbing = true;
    if (g_scrubbing) {
        float k = (ui_touch_x() - g_vbar_x) / g_vbar_w;
        g_scrub_k = k < 0 ? 0 : k > 1 ? 1 : k;
        if (!ui_touch_held()) {
            g_scrubbing = false;
            scrub_end = true;
            if (g_vid_tab == 0) video_seek(g_scrub_k * video_duration());
        }
    }
    if (!scrub_end && ui_touch_tap() && ui_touch_y() < TOOL_Y) {
        if (ui_touch_y() < VTAB_H) g_vid_tab = ui_touch_x() < BOT_W / 2.0f ? 0 : 1;
        else if (!zoomed && g_vid_tab == 0 && (ui_touch_y() < g_vrow_y - 2 || ui_touch_y() > g_vrow_y + 26))
            g_act = ACT_VIDEO_PLAY;
    }
}

static void input_settings(u32 down, u32 rep)
{
    if (rep & KEY_DOWN) { set_step(+1); set_ensure_visible(); }
    if (rep & KEY_UP) { set_step(-1); set_ensure_visible(); }
    if (rep & KEY_LEFT) g_act = ACT_SET_PREV;
    if (rep & KEY_RIGHT) g_act = ACT_SET_NEXT;
    if (down & KEY_A) g_act = ACT_SET_ACTIVATE;
    if (down & (KEY_B | KEY_SELECT)) g_act = ACT_BACK;
}

static void input_servers(u32 down, u32 rep)
{
    if (g_nsrv > 0 && (rep & (KEY_DOWN | KEY_UP))) {
        g_srv_sel = (g_srv_sel + ((rep & KEY_DOWN) ? 1 : g_nsrv - 1)) % g_nsrv;
        sfx_play(SFX_NAV);
        srv_ensure_visible();
    }
    /* toucher une ligne de l'écran du haut n'est pas possible : le choix se fait à la croix */
    if (down & KEY_A) g_act = ACT_SRV_USE;
    if (down & KEY_Y) g_act = ACT_SRV_AUTO;
    if ((down & KEY_X) && !loading(JOB_STATUS, -1)) g_act = ACT_SRV_TEST;
    if (down & (KEY_B | KEY_SELECT)) g_act = ACT_BACK;
}

/* ------------------------------------------------------------------ */
/* Relief 3D                                                          */

/* Écrans toujours à plat : la vidéo (jamais de relief), et les images si le curseur y garde sa fonction */
static bool stereo_flat_screen(void)
{
    return g_screen == SCR_VIDEO || (g_screen == SCR_IMAGE && g_cfg.stereo_slider == S3S_MEDIA);
}

/* Le curseur 3D règle la profondeur (et pas sa fonction zoom / volume / texte) */
static bool slider_is_depth(void)
{
    if (!g_cfg.stereo) return false;
    return g_cfg.stereo_slider == S3S_DEPTH || !stereo_flat_screen();
}

static void draw_top_once(void)
{
    switch (g_screen) {
    case SCR_FEED:     draw_feed_top();     break;
    case SCR_POST:     draw_post_top();     break;
    case SCR_IMAGE:    draw_viewer_top();   break;
    case SCR_SEARCH:   draw_search_top();   break;
    case SCR_SETTINGS: draw_settings_top(); break;
    case SCR_VIDEO:    draw_video_top();    break;
    case SCR_SERVERS:  draw_servers_top();  break;
    case SCR_QR:       draw_qr_top();       break;
    case SCR_LINKS:    draw_links_top();    break;
    case SCR_MENU:     draw_menu_top();     break;
    case SCR_SOCIAL:   draw_social_top();   break;
    case SCR_FRIENDS:  draw_friends_top();  break;
    case SCR_CHAT:     draw_chat_top();     break;
    }
}

/* Écran du haut : une fois, ou une fois par œil quand le relief est activé */
static void draw_top_screens(void)
{
    static int stereo_on = -1;
    if (stereo_on != g_cfg.stereo) { /* allume ou coupe le mode 3D de l'écran du haut */
        stereo_on = g_cfg.stereo;
        gfxSet3D(stereo_on != 0);
    }
    if (!g_cfg.stereo) {
        g_d_bar = g_d_media = 0;
        ui_stereo_set(0, 0, 0, 0, 0);
        g_top = g_top_l;
        draw_top_once();
        return;
    }
    static const float DEPTH_PX[3] = { 3.0f, 5.0f, 8.0f };
    float s = osGet3DSliderState();
    bool flat = stereo_flat_screen() || s < 0.01f;
    float px = flat ? 0 : s * DEPTH_PX[g_cfg.stereo_depth < 0 || g_cfg.stereo_depth > 2 ? 1 : g_cfg.stereo_depth];
    int parts = g_cfg.stereo_parts;
    bool ui = parts != S3P_SEL, sel = parts != S3P_UI, all = parts == S3P_ALL;
    g_d_bar = ui ? 1.0f : 0;          /* en-têtes en avant */
    g_d_media = all ? -0.8f : 0;      /* image de la visionneuse en retrait */
    float bg = ui ? -0.5f : 0, toast = (ui || all) ? 1.3f : 0, seld = sel ? 0.6f : 0;

    /* l'œil droit doit toujours être dessiné quand le mode 3D est actif (sinon image figée à droite) */
    ui_stereo_set(-1, px, bg, toast, seld);
    g_top = g_top_l;
    draw_top_once();
    ui_stereo_set(+1, px, bg, toast, seld);
    g_top = g_top_r;
    draw_top_once();
    g_top = g_top_l;
    ui_stereo_set(0, 0, 0, 0, 0);
    g_d_bar = g_d_media = 0;
}

/* A<->B (et X<->Y) selon le réglage « Boutons » */
static u32 swap_bits(u32 k, u32 a, u32 b)
{
    u32 ka = k & a, kb = k & b;
    k &= ~(a | b);
    return k | (ka ? b : 0) | (kb ? a : 0);
}

static u32 swap_keys(u32 k)
{
    k = swap_bits(k, KEY_A, KEY_B);
    if (g_cfg.buttons == BTN_SWAP_ABXY) k = swap_bits(k, KEY_X, KEY_Y);
    return k;
}

/* Curseur 3D : appliqué quand il bouge (les boutons gardent la main le reste du temps) */
static void slider_update(void)
{
    static float last = -1;
    static int still;
    float s = osGet3DSliderState();
    if (last < 0) { last = s; return; }
    bool moved = fabsf(s - last) > 0.015f;
    if (moved) { last = s; still = 0; } else if (still < 1000) still++;
    if (slider_is_depth()) return; /* relief actif : le curseur ne règle que la profondeur */
    switch (g_cfg.slider) {
    case S3D_ZOOM: {
        /* position absolue du curseur, avec aimant aux deux bouts : en bas = 100 % (recentré), en haut = max.
         * Appliqué quand le curseur bouge, ou en arrivant sur une image / vidéo (les boutons gardent la main sinon). */
        static Screen last_screen = SCR_FEED;
        bool zoom_screen = g_screen == SCR_IMAGE || g_screen == SCR_VIDEO;
        /* en relief (mode « média »), le curseur sert aussi à la profondeur ailleurs : pas de zoom à l'arrivée */
        bool entered = zoom_screen && g_screen != last_screen && !g_cfg.stereo;
        last_screen = g_screen;
        if (zoom_screen && (moved || entered)) {
            float z;
            if (s <= SLIDER_SNAP) z = 1;
            else if (s >= 1 - SLIDER_SNAP) z = ZOOM_MAX;
            else z = 1 + (s - SLIDER_SNAP) / (1 - 2 * SLIDER_SNAP) * (ZOOM_MAX - 1);
            if (z <= 1.001f) {
                g_zoom = 1;
                g_pan_x = g_pan_y = 0;
            } else {
                float k = z / g_zoom;
                g_zoom = z;
                g_pan_x *= k;
                g_pan_y *= k;
            }
        }
        break;
    }
    case S3D_VOLUME:
        if (moved && g_screen == SCR_VIDEO) video_set_volume(s);
        break;
    case S3D_TEXT:
        /* on attend que le curseur s'arrête : refaire la mise en page à chaque cran serait lent */
        if (still == 8 && fabsf(1 + s * 0.5f - g_slider_text) > 0.02f) {
            g_slider_text = 1 + s * 0.5f;
            apply_text_scale();
            rebuild_all();
        }
        break;
    default:
        break;
    }
}

/* ------------------------------------------------------------------ */

/* ------------------------------------------------------------------ */
/* Console fermée : écrans éteints, échanges actifs (au lieu de la veille).
 * En vraie veille, le système coupe le sans-fil local (seul le StreetPass de Nintendo y fonctionne) :
 * Red3D refuse donc la veille quand ce réglage est actif et éteint lui-même les écrans. */

static bool g_ptm_ok, g_lcd_ok, g_pocket, g_pocket_soc;

static void pocket_setup(void)
{
    aptSetSleepAllowed(!g_cfg.pass_sleep);
    /* ptm:u (état du couvercle) seulement si le réglage « Console fermée » est actif */
    if (g_cfg.pass_sleep && !g_ptm_ok) g_ptm_ok = R_SUCCEEDED(ptmuInit());
    else if (!g_cfg.pass_sleep && g_ptm_ok) { ptmuExit(); g_ptm_ok = false; }
}

/* Avant une applet système (navigateur) : plus aucune session de service gardée ouverte */
static void services_release(void)
{
    if (g_ptm_ok) { ptmuExit(); g_ptm_ok = false; }
}

static bool lid_closed(void)
{
    u8 open = 1;
    return g_ptm_ok && R_SUCCEEDED(PTMU_GetShellState(&open)) && open == 0;
}

/* Vrai tant que la console est fermée : la boucle principale ne lit pas les touches et ne dessine rien */
static bool pocket_update(void)
{
    bool closed = g_cfg.pass_sleep && lid_closed();
    if (closed && !g_pocket) {
        g_pocket = true;
        g_lcd_ok = R_SUCCEEDED(gspLcdInit()); /* gardé seulement tant que la console est fermée */
        if (g_lcd_ok) GSPLCD_PowerOffAllBacklights();
        video_close();
        music_pause(true);
        if (g_screen != SCR_SOCIAL) { /* jeu local lancé pour la veille (plus d'Internet pendant ce temps) */
            if (job_busy() || g_has_pending) { job_cancel(); drop_pending(); }
            ProfileCard me;
            my_card(&me);
            social_set_card(&me);
            social_set_list(g_mylist, g_nmylist);
            g_pocket_soc = true;
            social_start();
        }
        social_set_auto(true); /* personne ne peut appuyer sur « Échanger » : échange automatique */
    } else if (!closed && g_pocket) {
        g_pocket = false;
        if (g_lcd_ok) { GSPLCD_PowerOnAllBacklights(); gspLcdExit(); g_lcd_ok = false; }
        music_pause(false);
        social_set_auto(g_cfg.social_auto);
        if (g_pocket_soc) {
            social_stop();
            img_drop_all();
            g_pocket_soc = false;
        }
    }
    if (!g_pocket) return false;
    social_pump(); /* rencontres : notification + LED (elle reste allumée jusqu'à l'ouverture) */
    pass_lock_touch(false);
    svcSleepThread(100 * 1000000LL);
    return true;
}

int main(void)
{
    gfxInitDefault();
    romfsInit();
    psInit();                 /* entropie matérielle pour mbedTLS */
    osSetSpeedupEnable(true); /* New 3DS : 804 MHz + cache L2 */
    APT_CheckNew3DS(&g_new3ds);

    C3D_Init(C3D_DEFAULT_CMDBUF_SIZE);
    C2D_Init(20000); /* marge : l'écran du haut peut être dessiné deux fois (relief) */
    C2D_Prepare();
    g_top = g_top_l = C2D_CreateScreenTarget(GFX_TOP, GFX_LEFT);
    g_top_r = C2D_CreateScreenTarget(GFX_TOP, GFX_RIGHT);
    g_bot = C2D_CreateScreenTarget(GFX_BOTTOM, GFX_LEFT);
    ui_init();
    hidSetRepeatParameters(16, 4);

    settings_load();
    audio_init(); /* sons et musique (romfs + carte SD) */
    g_led_ok = R_SUCCEEDED(mcuHwcInit()); /* LED de notification (mcu::HWC) : disponible ? (rouvert à chaque usage) */
    if (g_led_ok) mcuHwcExit();
    social_load(); /* listes d'échange (sdmc:/3ds/reddit3ds/social.txt) */
    pass_import();  /* reçu par Red3D Pass pendant que Red3D était fermé */
    pass_lock_touch(false); /* Red3D ouvert : Red3D Pass ne coupe pas Internet pendant le démarrage */
    /* Mode passage en développement : jamais lancé (le pm de Luma plantait au lancement de Red3D Pass) */
    if (g_cfg.pass_on) {
        g_cfg.pass_on = 0;
        settings_save();
    }
    remove(PASS_GUARD);
    if (g_cfg.pass_on && pass_crashed_before()) {
        g_cfg.pass_on = 0;
        settings_save();
        ui_toast_for(TR("Red3D Pass a planté au dernier lancement : mode passage désactivé (réinstalle Red3D-Pass.cia)",
                        "Red3D Pass crashed last time: pass mode turned off (reinstall Red3D-Pass.cia)"), 400);
    }
    if (g_cfg.pass_on && !envIsHomebrew() && R_SUCCEEDED(pmAppInit())) { /* relance silencieuse (déjà actif : sans effet) */
        pass_launch();
        pmAppExit(); /* session libérée tout de suite : pm:app n'en accepte que quelques-unes */
    }
    pocket_setup();
    apps_load();   /* sites ouverts avec une app installée (sdmc:/3ds/reddit3ds/apps.txt) */
    apply_look();
    apply_text_scale();
    g_sort = g_cfg.default_sort;
    snprintf(g_sub, sizeof(g_sub), "%s", g_cfg.start_sub);
    sanitize_sub(g_sub);

    FILE *ca = fopen(NET_CA_PATH, "r");
    int net = net_init();
    settings_apply_source();

    if (!ca) {
        snprintf(g_status, sizeof(g_status), TR("Certificats introuvables (%s).", "Certificates not found (%s)."),
                 NET_CA_PATH);
    } else if (net != 0) {
        snprintf(g_status, sizeof(g_status), TR("Impossible d'initialiser le réseau (%d).",
                                                "Couldn't initialise the network (%d)."), net);
    } else {
        job_init();
        img_init();
        img_set_quality(g_cfg.img_quality);
        g_online = true;
        request_feed(false);
        if (g_cfg.friends_on) friends_init(g_cfg.friends_relay); /* liste d'amis + lecture de ma boîte */
    }
    if (ca) fclose(ca);
    build_cards();

    while (aptMainLoop()) {
        hidScanInput();
        u32 down = hidKeysDown(), held = hidKeysHeld(), rep = hidKeysDownRepeat();
        if (g_cfg.buttons != BTN_STD) { /* boutons inversés : tout le reste du code voit la touche logique */
            down = swap_keys(down);
            held = swap_keys(held);
            rep = swap_keys(rep);
        }
        slider_update();
        circlePosition cp;
        hidCircleRead(&cp);
        ui_touch_update();
        if (down & KEY_START) break;
        if (g_quit) break; /* une autre app va être lancée */
        if (g_audio_restart && !aptShouldJumpToHome()) { /* retour du navigateur (après HOME s'il y a lieu) */
            g_audio_restart = false;
            audio_init();
            pocket_setup(); /* ptm:u rouvert si « Console fermée » est actif */
        }
        if (pocket_update()) continue; /* console fermée : écrans éteints, échanges actifs */
        led_update();
        pass_lock_touch(false); /* Red3D ouvert : pas de recherche en arrière-plan */
        friends_pump(); /* amis 3DS : reçus à distance, résultats des envois */

        if (g_online) pump_jobs();
        /* GIF d'un commentaire : arrêté dès qu'on quitte le post (ou son plein écran) */
        if (video_is_clip() && g_screen != SCR_POST && g_screen != SCR_VIDEO) video_close();

        switch (g_screen) {
        case SCR_FEED:     input_feed(down, rep); break;
        case SCR_POST:     input_post(down, rep, held, &cp); break;
        case SCR_IMAGE:    input_viewer(down, held, &cp); break;
        case SCR_SEARCH:   input_search(down, rep); break;
        case SCR_SETTINGS: input_settings(down, rep); break;
        case SCR_VIDEO:    input_video(down, rep, held, &cp); break;
        case SCR_SERVERS:  input_servers(down, rep); break;
        case SCR_QR:       input_qr(down); break;
        case SCR_LINKS:    input_links(down, rep); break;
        case SCR_MENU:     input_menu(down, rep); break;
        case SCR_SOCIAL:   input_social(down, rep); break;
        case SCR_FRIENDS:  input_friends(down, rep); break;
        case SCR_CHAT:     input_chat(down, rep); break;
        }
        if (g_sel_stable < 1000) g_sel_stable++;

        smooth(&g_scroll, g_scroll_to);
        smooth(&g_body_scroll, g_body_to);
        smooth(&g_com_scroll, g_com_to);
        smooth(&g_s_scroll, g_s_to);
        smooth(&g_set_scroll, g_set_to);
        smooth(&g_srv_scroll, g_srv_to);
        smooth(&g_chip_scroll, g_chip_to);
        smooth(&g_soc_scroll, g_soc_to);

        C3D_FrameBegin(C3D_FRAME_SYNCDRAW);
        ui_frame_begin();
        if (g_online) {
            img_frame();
            video_frame();
        }
        draw_top_screens();
        switch (g_screen) {
        case SCR_FEED:     draw_feed_bottom();     break;
        case SCR_POST:     draw_post_bottom();     break;
        case SCR_IMAGE:    draw_viewer_bottom();   break;
        case SCR_SEARCH:   draw_search_bottom();   break;
        case SCR_SETTINGS: draw_settings_bottom(); break;
        case SCR_VIDEO:    draw_video_bottom();    break;
        case SCR_SERVERS:  draw_servers_bottom();  break;
        case SCR_QR:       draw_qr_bottom();     break;
        case SCR_LINKS:    draw_links_bottom();  break;
        case SCR_MENU:     draw_menu_bottom();   break;
        case SCR_SOCIAL:   draw_social_bottom(); break;
        case SCR_FRIENDS:  draw_friends_bottom(); break;
        case SCR_CHAT:     draw_chat_bottom(); break;
        }
        C3D_FrameEnd(0);

        /* actions hors du rendu (le clavier système ne doit pas s'ouvrir pendant un frame) */
        Action a = g_act;
        g_act = ACT_NONE;
        if (a != ACT_NONE && (g_online || a == ACT_BACK || a == ACT_SETTINGS || a >= ACT_SET_PREV))
            do_action(a);
    }

    if (g_screen == SCR_SETTINGS && g_set_dirty) settings_save();
    friends_exit();
    if (g_online) {
        video_exit();
        job_exit();
        img_exit();
    }
    social_stop();
    led_set(0);
    if (g_lcd_ok) { GSPLCD_PowerOnAllBacklights(); gspLcdExit(); }
    if (g_ptm_ok) ptmuExit();
    pass_lock_touch(true);
    audio_exit(); /* après la vidéo : ndspExit */
    free_cards();
    free_scards();
    doc_free(&g_info);
    doc_free(&g_status_doc);
    doc_free(&g_body);
    doc_free(&g_com);
    doc_free(&g_set_help);
    free(g_com_depth);
    free(g_com_media_y);
    feed_clear(&g_feed);
    comments_clear(&g_comments);
    sublist_clear(&g_subs);

    net_exit();
    ui_exit();
    C2D_Fini();
    C3D_Fini();
    psExit();
    romfsExit();
    gfxExit();
    return 0;
}
