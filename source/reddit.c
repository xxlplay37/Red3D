/*
 * Accès aux données Reddit, sans compte ni client_id :
 *
 *   1. Redlib  : front-end Reddit libre (instances publiques), données en direct,
 *                tris hot/new/top/rising. On lit son HTML.
 *   2. Arctic Shift : archive JSON de Reddit, quasi temps réel, très fiable,
 *                mais uniquement « récents » et scores figés à l'archivage.
 *   3. (optionnel) API officielle si un client_id est configuré.
 *
 * L'ordre est automatique : client_id > Redlib (instances essayées une par une) > archive.
 */
#include "reddit.h"
#include "html.h"
#include "json.h"
#include "net.h"
#include "settings.h"

#include <3ds.h>
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>

#define MAX_COMMENTS 400
#define MAX_INSTANCES REDDIT_MAX_INSTANCES
#define ARCTIC_BASE  "https://arctic-shift.photon-reddit.com/api"

typedef enum { MODE_AUTO, MODE_REDLIB, MODE_ARCHIVE } Mode;

static char s_client_id[64];
static char s_token[512];
static u64  s_token_expiry;

static char s_instances[MAX_INSTANCES][64];
static int  s_ninstances;
static int  s_good_instance; /* dernière instance qui a répondu */
static int  s_pref = -1;     /* instance imposée dans les paramètres, -1 = automatique */
static Mode s_mode = MODE_AUTO;
static char s_source[96] = "";

/* ------------------------------------------------------------------ */
/* Utilitaires                                                        */

static char *xstrdup(const char *s)
{
    if (!s) s = "";
    size_t n = strlen(s);
    char *d = malloc(n + 1);
    if (d) memcpy(d, s, n + 1);
    return d;
}

static void set_instances(const char *list)
{
    s_ninstances = 0;
    char tmp[1024];
    snprintf(tmp, sizeof(tmp), "%s", list);
    for (char *tok = strtok(tmp, ", \t"); tok && s_ninstances < MAX_INSTANCES; tok = strtok(NULL, ", \t")) {
        if (!strncmp(tok, "https://", 8)) tok += 8;
        else if (!strncmp(tok, "http://", 7)) tok += 7;
        char *slash = strchr(tok, '/');
        if (slash) *slash = '\0';
        if (*tok) snprintf(s_instances[s_ninstances++], sizeof(s_instances[0]), "%s", tok);
    }
    s_good_instance = 0;
}

const char *reddit_source(void)
{
    return s_source;
}

/* "https://hote/chemin" -> "hote" */
static void host_only(const char *in, char *out, size_t n)
{
    if (!strncmp(in, "https://", 8)) in += 8;
    else if (!strncmp(in, "http://", 7)) in += 7;
    size_t i = 0;
    while (in[i] && in[i] != '/' && !isspace((unsigned char)in[i]) && i + 1 < n) { out[i] = in[i]; i++; }
    out[i] = '\0';
}

void reddit_configure(const char *client_id, const char *instances, int mode, const char *server)
{
    if (strcmp(s_client_id, client_id ? client_id : "")) s_token[0] = '\0';
    snprintf(s_client_id, sizeof(s_client_id), "%s", client_id ? client_id : "");
    set_instances(instances && *instances ? instances : REDDIT_DEFAULT_INSTANCES);
    s_mode = mode == 1 ? MODE_REDLIB : mode == 2 ? MODE_ARCHIVE : MODE_AUTO;

    s_pref = -1;
    char h[64];
    host_only(server ? server : "", h, sizeof(h));
    if (h[0]) {
        for (int i = 0; i < s_ninstances; i++)
            if (!strcasecmp(s_instances[i], h)) { s_pref = i; break; }
        if (s_pref < 0) { /* serveur absent de la liste : on l'ajoute (ou il remplace le dernier) */
            int i = s_ninstances < MAX_INSTANCES ? s_ninstances++ : MAX_INSTANCES - 1;
            snprintf(s_instances[i], sizeof(s_instances[0]), "%s", h);
            s_pref = i;
        }
    }
}

int reddit_instance_count(void)
{
    return s_ninstances;
}

const char *reddit_instance(int i)
{
    return (i >= 0 && i < s_ninstances) ? s_instances[i] : "";
}

/* Instances à essayer : la seule imposée, sinon toutes en commençant par la dernière qui a marché */
static int tries_count(void)
{
    return s_pref >= 0 ? 1 : s_ninstances;
}

static int try_index(int k)
{
    return s_pref >= 0 ? s_pref : (s_good_instance + k) % s_ninstances;
}

bool reddit_estimate_votes(int score, float ratio, int *ups, int *downs)
{
    if (ratio <= 0.0f || ratio > 1.0f || fabsf(ratio - 0.5f) < 0.005f) return false;
    double u = score * (double)ratio / (2.0 * ratio - 1.0);
    if (u < 0) return false;
    int up = (int)(u + 0.5);
    int down = up - score;
    if (down < 0) down = 0;
    if (ups) *ups = up;
    if (downs) *downs = down;
    return true;
}

bool reddit_using_oauth(void)
{
    return s_client_id[0] != '\0';
}

/* ------------------------------------------------------------------ */
/* Modèle                                                             */

static void post_free(Post *p)
{
    free(p->title); free(p->author); free(p->sub); free(p->selftext);
    free(p->url); free(p->domain); free(p->flair); free(p->thumb); free(p->image); free(p->links);
}

void feed_clear(Feed *f)
{
    for (int i = 0; i < f->n; i++) post_free(&f->items[i]);
    free(f->items);
    memset(f, 0, sizeof(*f));
}

void feed_append(Feed *dst, Feed *src)
{
    if (src->n > 0) {
        if (dst->n + src->n > dst->cap) {
            int nc = dst->n + src->n + 16;
            Post *p = realloc(dst->items, nc * sizeof(Post));
            if (!p) { feed_clear(src); return; }
            dst->items = p;
            dst->cap = nc;
        }
        memcpy(dst->items + dst->n, src->items, src->n * sizeof(Post));
        dst->n += src->n;
    }
    snprintf(dst->after, sizeof(dst->after), "%s", src->after);
    free(src->items);
    memset(src, 0, sizeof(*src));
}

void feed_remove(Feed *f, int idx)
{
    if (idx < 0 || idx >= f->n) return;
    post_free(&f->items[idx]);
    memmove(&f->items[idx], &f->items[idx + 1], (f->n - idx - 1) * sizeof(Post));
    f->n--;
}

void sublist_clear(SubList *l)
{
    for (int i = 0; i < l->n; i++) {
        free(l->items[i].name);
        free(l->items[i].desc);
        free(l->items[i].icon);
    }
    free(l->items);
    memset(l, 0, sizeof(*l));
}

static SubInfo *sublist_push(SubList *l)
{
    if (l->n == l->cap) {
        int nc = l->cap ? l->cap * 2 : 32;
        SubInfo *p = realloc(l->items, nc * sizeof(SubInfo));
        if (!p) return NULL;
        l->items = p;
        l->cap = nc;
    }
    SubInfo *s = &l->items[l->n++];
    memset(s, 0, sizeof(*s));
    return s;
}

/* "a&amp;b" -> "a&b" (les URL de l'archive sont échappées HTML) */
static char *unescape_amp(const char *s)
{
    char *r = xstrdup(s);
    if (!r) return NULL;
    char *o = r;
    for (const char *p = r; *p;) {
        if (!strncmp(p, "&amp;", 5)) { *o++ = '&'; p += 5; }
        else *o++ = *p++;
    }
    *o = '\0';
    return r;
}

static bool is_http(const char *s)
{
    return s && !strncmp(s, "http", 4);
}

/* Copie l'identifiant qui suit `marker` (jusqu'à / ? " ou &) */
static void copy_id_after(const char *s, const char *marker, char *out, size_t n)
{
    const char *p = s ? strstr(s, marker) : NULL;
    if (!p) return;
    p += strlen(marker);
    size_t i = 0;
    while (p[i] && p[i] != '/' && p[i] != '?' && p[i] != '"' && p[i] != '&' && i + 1 < n) {
        out[i] = p[i];
        i++;
    }
    out[i] = '\0';
}

static bool is_direct_image(const char *url)
{
    if (!url) return false;
    const char *q = strchr(url, '?');
    size_t n = q ? (size_t)(q - url) : strlen(url);
    return (n > 4 && (!strncasecmp(url + n - 4, ".jpg", 4) || !strncasecmp(url + n - 4, ".png", 4))) ||
           (n > 5 && !strncasecmp(url + n - 5, ".jpeg", 5));
}

void comments_clear(Comments *c)
{
    if (c->post) { post_free(c->post); free(c->post); }
    for (int i = 0; i < c->n; i++) {
        free(c->items[i].author);
        free(c->items[i].body);
        free(c->items[i].media);
        free(c->items[i].link);
    }
    free(c->items);
    memset(c, 0, sizeof(*c));
}

static Post *feed_push(Feed *f)
{
    if (f->n == f->cap) {
        int nc = f->cap ? f->cap * 2 : 32;
        Post *p = realloc(f->items, nc * sizeof(Post));
        if (!p) return NULL;
        f->items = p;
        f->cap = nc;
    }
    Post *p = &f->items[f->n++];
    memset(p, 0, sizeof(*p));
    return p;
}

static void feed_pop(Feed *f)
{
    if (f->n > 0) post_free(&f->items[--f->n]);
}

static Comment *comments_push(Comments *c)
{
    if (c->n == c->cap) {
        int nc = c->cap ? c->cap * 2 : 64;
        Comment *p = realloc(c->items, nc * sizeof(Comment));
        if (!p) return NULL;
        c->items = p;
        c->cap = nc;
    }
    Comment *p = &c->items[c->n++];
    memset(p, 0, sizeof(*p));
    return p;
}

static Comment *add_more(Comments *out, int depth, int count)
{
    Comment *cm = comments_push(out);
    if (!cm) return NULL;
    char txt[64];
    if (count > 0)
        snprintf(txt, sizeof(txt), TR("+ %d réponse%s non chargée%s", "+ %d more repl%s not loaded%s"),
                 count, count > 1 ? TR("s", "ies") : TR("", "y"), count > 1 ? TR("s", "") : "");
    else
        snprintf(txt, sizeof(txt), TR("+ autres réponses non chargées", "+ more replies not loaded"));
    cm->author = xstrdup("");
    cm->body   = xstrdup(txt);
    cm->depth  = depth;
    cm->more   = true;
    return cm;
}

/* Remplit un Post depuis un objet JSON au format Reddit (API officielle / Arctic Shift). */
static char *collect_links_md(const char *s, int max);

static void fill_post_json(Post *p, const JVal *d)
{
    snprintf(p->id, sizeof(p->id), "%s", json_str(d, "id", ""));
    p->title     = xstrdup(json_str(d, "title", ""));
    p->author    = xstrdup(json_str(d, "author", "[supprimé]"));
    p->sub       = xstrdup(json_str(d, "subreddit", ""));
    p->selftext  = xstrdup(json_str(d, "selftext", ""));
    p->links     = collect_links_md(p->selftext, 8);
    p->url       = xstrdup(json_str(d, "url", ""));
    p->domain    = xstrdup(json_str(d, "domain", ""));
    p->flair     = xstrdup(json_str(d, "link_flair_text", ""));
    p->score     = (int)json_num(d, "score", 0);
    p->ncomments = (int)json_num(d, "num_comments", 0);
    p->ratio     = (float)json_num(d, "upvote_ratio", 0);
    p->created   = json_num(d, "created_utc", 0);
    p->is_self   = json_bool(d, "is_self", false);
    p->nsfw      = json_bool(d, "over_18", false);
    p->stickied  = json_bool(d, "stickied", false);
    p->is_video  = json_bool(d, "is_video", false);
    p->is_gallery = json_bool(d, "is_gallery", false);
    /* vidéo hébergée par Reddit */
    static const char *VKEYS[] = { "fallback_url", "dash_url", "hls_url" };
    for (int m = 0; m < 2 && !p->video_id[0]; m++) {
        JVal *rv = json_get(json_get(d, m ? "secure_media" : "media"), "reddit_video");
        for (int k = 0; k < 3 && !p->video_id[0]; k++)
            copy_id_after(json_str(rv, VKEYS[k], NULL), "v.redd.it/", p->video_id, sizeof(p->video_id));
    }
    if (!p->video_id[0]) copy_id_after(p->url, "v.redd.it/", p->video_id, sizeof(p->video_id));
    if (p->video_id[0]) p->is_video = true;
    if (!strcmp(p->selftext, "[removed]") || !strcmp(p->selftext, "[deleted]")) {
        free(p->selftext);
        p->selftext = xstrdup(TR("[supprimé]", "[deleted]"));
    }

    /* Images : on préfère les aperçus redimensionnés par Reddit (JPEG légers). */
    const char *thumb = NULL, *image = NULL;
    JVal *img0 = json_idx(json_get(json_get(d, "preview"), "images"), 0);
    JVal *res = json_get(img0, "resolutions");
    if (res && res->type == J_ARR) {
        int best_t = 0, best_i = 0;
        for (JVal *r = res->child; r; r = r->next) {
            int w = (int)json_num(r, "width", 0);
            const char *u = json_str(r, "url", NULL);
            if (!u) continue;
            if (w <= 320 && w > best_t) { best_t = w; thumb = u; }
            if (w <= 1080 && w > best_i) { best_i = w; image = u; }
        }
    }
    const char *tn = json_str(d, "thumbnail", NULL);
    if (!thumb && is_http(tn)) thumb = tn;
    if (is_direct_image(p->url) && strstr(p->url, "i.redd.it")) image = p->url;
    if (!image && thumb) image = thumb;
    p->thumb = unescape_amp(thumb ? thumb : "");
    p->image = unescape_amp(image ? image : "");
}

static char *map_media_url(const char *host, char *path);

/* ------------------------------------------------------------------ */
/* Médias et liens des commentaires                                   */

/* Le chemin (sans la requête) se termine par .gif */
static bool url_is_gif(const char *u)
{
    const char *q = strchr(u, '?');
    size_t n = q ? (size_t)(q - u) : strlen(u);
    return n > 4 && !strncasecmp(u + n - 4, ".gif", 4);
}

static void set_media(Comment *cm, char *url, int kind)
{
    if (!url || !*url || cm->media) { free(url); return; }
    cm->media = url;
    cm->media_kind = kind == CM_IMAGE && url_is_gif(url) ? CM_CLIP_GIF : kind;
}

/* Lien relatif de Redlib (/r/..., /u/...) -> lien Reddit absolu */
static char *abs_link(const char *href)
{
    if (!href || !*href || href[0] == '#') return NULL;
    if (is_http(href)) return xstrdup(href);
    if (href[0] == '/' && href[1] != '/') {
        char *o = malloc(strlen(href) + 32);
        if (o) sprintf(o, "https://www.reddit.com%s", href);
        return o;
    }
    return NULL;
}

/* Liens (absolus) d'un fragment HTML, séparés par \n, sans doublon ni lien vers un média déjà affiché */
static char *collect_links_html(const char *b, const char *e, int max)
{
    char *out = NULL;
    size_t len = 0;
    int n = 0;
    for (const char *p = b; n < max && (p = html_find(p, e, "<a ")) != NULL; p += 3) {
        const char *te = memchr(p, '>', (size_t)(e - p));
        if (!te) break;
        char *href = html_copy_after(p, te, "href=\"", '"');
        if (!href) continue;
        char *dec = html_to_text(href, strlen(href));
        free(href);
        char *l = (dec && strncmp(dec, "/img/", 5) && strncmp(dec, "/preview/", 9)) ? abs_link(dec) : NULL;
        free(dec);
        if (!l) continue;
        if (out && strstr(out, l)) { free(l); continue; }
        size_t ll = strlen(l);
        char *no = realloc(out, len + ll + 2);
        if (!no) { free(l); break; }
        out = no;
        if (len) out[len++] = '\n';
        memcpy(out + len, l, ll + 1);
        len += ll;
        n++;
        free(l);
    }
    return out;
}

/* Liens http(s) d'un texte (markdown de l'archive / de l'API) */
static char *collect_links_md(const char *s, int max)
{
    char *out = NULL;
    size_t len = 0;
    int n = 0;
    for (const char *p = s; p && *p && n < max; p++) {
        if (strncmp(p, "https://", 8) && strncmp(p, "http://", 7)) continue;
        size_t k = 0;
        while (p[k] && !isspace((unsigned char)p[k]) && p[k] != ')' && p[k] != ']' && p[k] != '"') k++;
        char *no = realloc(out, len + k + 2);
        if (!no) break;
        out = no;
        if (len) out[len++] = '\n';
        memcpy(out + len, p, k);
        len += k;
        out[len] = '\0';
        n++;
        p += k - 1;
    }
    return out;
}

/* Corps HTML d'un commentaire Redlib : premier média (<video> Giphy, sinon <img>) et premier lien */
static void comment_media_html(const char *host, const char *b, const char *e, Comment *cm)
{
    const char *v = html_find(b, e, "<video");
    if (v) set_media(cm, map_media_url(host, html_copy_after(v, e, "src=\"", '"')), CM_CLIP_MP4);
    for (const char *p = b; !cm->media && (p = html_find(p, e, "<img")) != NULL; p += 4) {
        const char *te = memchr(p, '>', (size_t)(e - p));
        if (!te) break;
        char *src = html_copy_after(p, te, "src=\"", '"');
        /* émojis, avatars et récompenses : trop petits pour être des médias */
        if (src && (strstr(src, "emote") || strstr(src, "snoovatar") || strstr(src, "redditstatic"))) {
            free(src);
            continue;
        }
        set_media(cm, map_media_url(host, src), CM_IMAGE);
    }
    for (const char *p = b; !cm->link && (p = html_find(p, e, "<a ")) != NULL; p += 3) {
        const char *te = memchr(p, '>', (size_t)(e - p));
        if (!te) break;
        char *href = html_copy_after(p, te, "href=\"", '"');
        if (!href) continue;
        char *dec = html_to_text(href, strlen(href));
        free(href);
        /* liens vers le média lui-même (déjà affiché) ignorés */
        if (dec && strncmp(dec, "/img/", 5) && strncmp(dec, "/preview/", 9) && !strstr(dec, "giphy.com"))
            cm->link = abs_link(dec);
        free(dec);
    }
}

/* Corps markdown (archive / API) : ![gif](giphy|ID), ![img](id) + media_metadata, premier lien http.
 * Les balises d'image sont retirées du texte affiché. */
static void comment_media_md(const JVal *d, Comment *cm)
{
    char *body = cm->body;
    if (!body) return;
    JVal *meta = json_get(d, "media_metadata");
    char *o = body;
    for (const char *p = body; *p;) {
        if (p[0] == '!' && p[1] == '[') {
            const char *cl = strstr(p, "](");
            const char *pe = cl ? strchr(cl + 2, ')') : NULL;
            if (cl && pe && cl - p < 40) {
                char ref[128];
                size_t n = (size_t)(pe - cl - 2) < sizeof(ref) - 1 ? (size_t)(pe - cl - 2) : sizeof(ref) - 1;
                memcpy(ref, cl + 2, n);
                ref[n] = '\0';
                if (!strncmp(ref, "giphy|", 6)) {
                    char id[64];
                    size_t k = 0;
                    for (const char *q = ref + 6; *q && *q != '|' && k + 1 < sizeof(id); q++) id[k++] = *q;
                    id[k] = '\0';
                    char *u = malloc(112);
                    if (u) snprintf(u, 112, "https://media.giphy.com/media/%s/giphy.mp4", id);
                    set_media(cm, u, CM_CLIP_MP4);
                } else if (meta) {
                    JVal *s = json_get(json_get(meta, ref), "s");
                    const char *mp4 = json_str(s, "mp4", NULL), *img = json_str(s, "u", NULL);
                    if (mp4) set_media(cm, unescape_amp(mp4), CM_CLIP_MP4);
                    else if (img) set_media(cm, unescape_amp(img), CM_IMAGE);
                } else if (is_http(ref)) {
                    set_media(cm, xstrdup(ref), CM_IMAGE);
                }
                p = pe + 1;
                continue;
            }
        }
        if (!cm->link && (!strncmp(p, "https://", 8) || !strncmp(p, "http://", 7))) {
            size_t k = 0;
            while (p[k] && !isspace((unsigned char)p[k]) && p[k] != ')' && p[k] != ']' && p[k] != '"') k++;
            char *l = malloc(k + 1);
            if (l) { memcpy(l, p, k); l[k] = '\0'; }
            cm->link = l;
        }
        *o++ = *p++;
    }
    *o = '\0';
}

static void walk_comments(const JVal *children, int depth, const char *op, Comments *out)
{
    if (!children || children->type != J_ARR) return;
    for (JVal *c = children->child; c && out->n < MAX_COMMENTS; c = c->next) {
        const char *kind = json_str(c, "kind", "");
        JVal *d = json_get(c, "data");
        if (!strcmp(kind, "t1")) {
            Comment *cm = comments_push(out);
            if (!cm) return;
            const char *author = json_str(d, "author", "[supprimé]");
            cm->author = xstrdup(author);
            cm->body   = xstrdup(json_str(d, "body", ""));
            comment_media_md(d, cm);
            cm->score  = (int)json_num(d, "score", 0);
            cm->depth  = depth;
            cm->op     = op && *op && !strcmp(author, op);

            JVal *replies = json_get(d, "replies");
            if (replies && replies->type == J_OBJ)
                walk_comments(json_get(json_get(replies, "data"), "children"), depth + 1, op, out);
        } else if (!strcmp(kind, "more")) {
            int count = (int)json_num(d, "count", 0);
            if (count > 0) add_more(out, depth, count);
        }
    }
}

/* ------------------------------------------------------------------ */
/* Requête générique                                                  */

static NetConn *s_conn;

void reddit_attach(NetConn *conn)
{
    s_conn = conn;
}

static int fetch(const char *url, const char *bearer, const char *accept, Buf *b, long *code,
                 char *err, size_t errlen)
{
    memset(b, 0, sizeof(*b));
    if (http_request(s_conn, url, bearer, NULL, NULL, accept, 0, b, code, err, errlen)) {
        buf_free(b);
        return -1;
    }
    if (*code != 200) {
        switch (*code) {
        case 403: snprintf(err, errlen, TR("Accès refusé (403)", "Access denied (403)")); break;
        case 404: snprintf(err, errlen, TR("Introuvable (404)", "Not found (404)")); break;
        case 429: snprintf(err, errlen, TR("Trop de requêtes (429)", "Too many requests (429)")); break;
        default:  snprintf(err, errlen, TR("Erreur HTTP %ld", "HTTP error %ld"), *code); break;
        }
        buf_free(b);
        return -1;
    }
    if (!b->data) {
        snprintf(err, errlen, TR("Réponse vide", "Empty response"));
        return -1;
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* Source 1 (optionnelle) : API officielle avec client_id             */

static int ensure_token(char *err, size_t errlen)
{
    if (s_token[0] && osGetTime() < s_token_expiry) return 0;

    Buf b = {0};
    long code = 0;
    int r = http_request(s_conn, "https://www.reddit.com/api/v1/access_token", NULL, s_client_id,
                         "grant_type=https%3A%2F%2Foauth.reddit.com%2Fgrants%2Finstalled_client"
                         "&device_id=DO_NOT_TRACK_THIS_DEVICE",
                         ACCEPT_JSON, 0, &b, &code, err, errlen);
    if (r) { buf_free(&b); return -1; }
    if (code != 200) {
        snprintf(err, errlen, TR("OAuth : HTTP %ld (client_id invalide ?)", "OAuth: HTTP %ld (invalid client_id?)"), code);
        buf_free(&b);
        return -1;
    }
    JVal *j = json_parse(b.data);
    buf_free(&b);
    const char *tok = json_str(j, "access_token", NULL);
    if (!tok || strlen(tok) >= sizeof(s_token)) {
        snprintf(err, errlen, TR("OAuth : réponse invalide", "OAuth: invalid response"));
        json_free(j);
        return -1;
    }
    snprintf(s_token, sizeof(s_token), "%s", tok);
    double exp = json_num(j, "expires_in", 3600);
    if (exp < 120) exp = 120;
    s_token_expiry = osGetTime() + (u64)((exp - 60) * 1000.0);
    json_free(j);
    return 0;
}

static JVal *oauth_get(const char *path, const char *query, char *err, size_t errlen)
{
    for (int attempt = 0; attempt < 2; attempt++) {
        if (ensure_token(err, errlen)) return NULL;
        char url[512];
        snprintf(url, sizeof(url), "https://oauth.reddit.com%s?%s", path, query);
        Buf b;
        long code = 0;
        if (fetch(url, s_token, ACCEPT_JSON, &b, &code, err, errlen)) {
            if (code == 401 && attempt == 0) { s_token[0] = '\0'; continue; }
            return NULL;
        }
        JVal *j = json_parse(b.data);
        buf_free(&b);
        if (!j) snprintf(err, errlen, TR("Réponse JSON invalide", "Invalid JSON response"));
        return j;
    }
    return NULL;
}

static int oauth_feed(const char *sub, const char *sort, const char *after, Feed *feed,
                      char *err, size_t errlen)
{
    char path[128], query[192];
    snprintf(path, sizeof(path), "/r/%s/%s", *sub ? sub : "popular", sort);
    snprintf(query, sizeof(query), "limit=25&raw_json=1%s%s%s",
             !strcmp(sort, "top") ? "&t=day" : "", after[0] ? "&after=" : "", after);
    JVal *j = oauth_get(path, query, err, errlen);
    if (!j) return -1;
    JVal *data = json_get(j, "data");
    JVal *children = json_get(data, "children");
    if (!children || children->type != J_ARR) {
        snprintf(err, errlen, TR("Réponse inattendue", "Unexpected response"));
        json_free(j);
        return -1;
    }
    for (JVal *c = children->child; c; c = c->next) {
        if (strcmp(json_str(c, "kind", ""), "t3")) continue;
        Post *p = feed_push(feed);
        if (!p) break;
        fill_post_json(p, json_get(c, "data"));
    }
    snprintf(feed->after, sizeof(feed->after), "%s", json_str(data, "after", ""));
    json_free(j);
    snprintf(s_source, sizeof(s_source), "API Reddit");
    return 0;
}

static int oauth_comments(const Post *post, Comments *out, char *err, size_t errlen)
{
    char path[64];
    snprintf(path, sizeof(path), "/comments/%s", post->id);
    JVal *j = oauth_get(path, "raw_json=1&limit=150&depth=8", err, errlen);
    if (!j) return -1;
    JVal *pd = json_get(json_idx(json_get(json_get(json_idx(j, 0), "data"), "children"), 0), "data");
    out->ratio = (float)json_num(pd, "upvote_ratio", 0);
    walk_comments(json_get(json_get(json_idx(j, 1), "data"), "children"), 0, post->author, out);
    json_free(j);
    return 0;
}

/* ------------------------------------------------------------------ */
/* Source 2 : Redlib (HTML)                                           */

/* Chemins Redlib -> CDN Reddit (pris en charge : /img, /preview, /style). Libère path. */
static char *map_media_url(const char *host, char *path)
{
    if (!path) return NULL;
    char *dec = html_to_text(path, strlen(path)); /* &#38; -> & */
    free(path);
    if (!dec) return NULL;
    if (!*dec || is_http(dec)) return dec;
    static const struct { const char *prefix, *base; } MAP[] = {
        { "/img/", "https://i.redd.it/" },
        { "/preview/pre/", "https://preview.redd.it/" },
        { "/preview/external-pre/", "https://external-preview.redd.it/" },
        { "/style/", "https://styles.redditmedia.com/" },
    };
    const char *base = NULL, *rest = dec;
    for (size_t i = 0; i < sizeof(MAP) / sizeof(MAP[0]); i++) {
        size_t n = strlen(MAP[i].prefix);
        if (!strncmp(dec, MAP[i].prefix, n)) { base = MAP[i].base; rest = dec + n; break; }
    }
    char *out = malloc(strlen(dec) + strlen(host) + 48);
    if (out) {
        if (base) sprintf(out, "%s%s", base, rest);
        else sprintf(out, "https://%s%s", host, dec);
    }
    free(dec);
    return out;
}

/* Prochain "<div class="post" ou "<div class="post ..." (pas post_xxx) */
static const char *next_post_div(const char *p, const char *end)
{
    while ((p = html_find(p, end, "<div class=\"post")) != NULL) {
        char c = p[16];
        if (c == ' ' || c == '"') return p;
        p += 16;
    }
    return NULL;
}

static char *text_between(const char *s, const char *e)
{
    return html_to_text(s, (size_t)(e - s));
}

static bool redlib_parse_post(const char *b, const char *e, const char *host, Post *p)
{
    char *id = html_copy_after(b, e, "id=\"", '"');
    if (!id) return false;
    snprintf(p->id, sizeof(p->id), "%s", id);
    free(id);

    const char *tag_end = memchr(b, '>', (size_t)(e - b));
    p->stickied = tag_end && html_find(b, tag_end, "stickied") != NULL;
    p->nsfw = html_find(b, e, "class=\"nsfw\"") != NULL;

    p->sub = html_copy_after(b, e, "class=\"post_subreddit\" href=\"/r/", '"');
    const char *a = html_find(b, e, "class=\"post_author");
    p->author = a ? html_copy_after(a, e, "href=\"/u/", '"') : NULL;

    char *date = html_copy_after(b, e, "class=\"created\" title=\"", '"');
    p->created = html_parse_date(date);
    free(date);

    /* Titre : le lien vers /comments/ dans le <h2 class="post_title"> */
    const char *h2 = html_find(b, e, "class=\"post_title\"");
    const char *h2e = h2 ? html_find(h2, e, "</h2>") : NULL;
    if (h2 && h2e) {
        const char *l = html_find(h2, h2e, "/comments/");
        const char *gt = l ? memchr(l, '>', (size_t)(h2e - l)) : NULL;
        const char *ae = gt ? html_find(gt, h2e, "</a>") : NULL;
        if (gt && ae) p->title = text_between(gt + 1, ae);

        const char *fl = html_find(h2, h2e, "class=\"post_flair\"");
        const char *sp = fl ? html_find(fl, h2e, "<span>") : NULL;
        const char *spe = sp ? html_find(sp, h2e, "</span>") : NULL;
        if (sp && spe) p->flair = text_between(sp + 6, spe);
    }

    char *score = html_copy_after(b, e, "class=\"post_score\" title=\"", '"');
    p->score = score ? atoi(score) : 0;
    free(score);
    char *ncom = html_copy_after(b, e, "class=\"post_comments\" title=\"", '"');
    p->ncomments = ncom ? atoi(ncom) : 0;
    free(ncom);

    /* Lien externe, miniature et média */
    char *url = NULL, *thumb = NULL, *image = NULL;
    const char *th = html_find(b, e, "class=\"post_thumbnail\"");
    if (th) {
        const char *the = html_find(th, e, "</a>");
        if (!the) the = e;
        url = html_copy_after(th, the, "href=\"", '"');
        if (url && !strncmp(url, "/r/", 3)) { /* lien interne : galerie */
            p->is_gallery = html_find(th, the, "<span>gallery</span>") != NULL;
            free(url);
            url = NULL;
        }
        thumb = html_copy_after(th, the, "src=\"", '"');
    }
    const char *md = html_find(b, e, "class=\"post_media_content\"");
    if (md) {
        const char *vid = html_find(md, e, "<video");
        if (vid) {
            p->is_video = true;
            image = html_copy_after(vid, e, "poster=\"", '"');
            const char *ve = html_find(vid, e, "</video>");
            if (ve) {
                size_t vn = (size_t)(ve - vid);
                char *vb = malloc(vn + 1);
                if (vb) {
                    memcpy(vb, vid, vn);
                    vb[vn] = '\0';
                    /* selon l'instance : /vid/ID/..., /hls/ID/..., /packaged/ID/... ou https://v.redd.it/ID/... */
                    static const char *VMARK[] = { "/vid/", "/hls/", "/packaged/", "v.redd.it/" };
                    for (int m = 0; m < 4 && !p->video_id[0]; m++)
                        copy_id_after(vb, VMARK[m], p->video_id, sizeof(p->video_id));
                    free(vb);
                }
            }
        } else {
            image = html_copy_after(md, e, "href=\"", '"');
        }
    }
    url = map_media_url(host, url);
    p->thumb = map_media_url(host, thumb);
    p->image = map_media_url(host, image);
    if (!p->thumb) p->thumb = xstrdup("");
    if (!p->image) p->image = xstrdup("");
    if (!p->thumb || !p->image) return false; /* mémoire épuisée */
    if (!p->image[0] && p->thumb[0]) {
        free(p->image);
        p->image = xstrdup(p->thumb);
        if (!p->image) return false;
    }
    if (!url && !p->is_video && is_direct_image(p->image)) url = xstrdup(p->image);

    /* Texte du post */
    const char *body = html_find(b, e, "<div class=\"post_body");
    const char *mds = body ? html_find(body, e, "<div class=\"md\">") : NULL;
    const char *mde = mds ? html_find(mds, e, "<!-- SC_ON -->") : NULL;
    p->selftext = (mds && mde) ? text_between(mds, mde) : NULL;
    if (mds && mde) p->links = collect_links_html(mds, mde, 8);

    p->is_self = (url == NULL && !p->image[0] && !p->is_gallery);
    p->url = url;
    if (!p->title) p->title = xstrdup("(sans titre)");
    if (!p->sub) p->sub = xstrdup("");
    if (!p->author) p->author = xstrdup(TR("[supprimé]", "[deleted]"));
    if (!p->flair) p->flair = xstrdup("");
    if (!p->selftext) p->selftext = xstrdup("");
    if (!p->url) p->url = xstrdup("");
    p->domain = xstrdup("");
    return true;
}

/* Message d'erreur lisible à partir du <title> d'une page Redlib */
static void redlib_page_error(const char *html, char *err, size_t errlen)
{
    const char *end = html + strlen(html);
    const char *t = html_find(html, end, "<title>");
    const char *te = t ? html_find(t, end, "</title>") : NULL;
    if (t && te && te - t < 200) {
        char *s = text_between(t + 7, te);
        snprintf(err, errlen, "%s", s ? s : TR("page invalide", "invalid page"));
        free(s);
    } else {
        snprintf(err, errlen, TR("page invalide (protection anti-robot ?)", "invalid page (anti-bot protection?)"));
    }
}

/*
 * Curseur de la page suivante. On ne prend QUE le lien relatif « ?...&after=t3_X » du <footer> (lien NEXT) :
 * sur certaines instances (utilibre, hbubli), les posts vidéo contiennent des liens de réglage HLS
 * « redirect=...%26after=t3_<curseur ACTUEL> » qui faisaient recharger la même page à l'infini.
 */
static char *redlib_next_cursor(const char *posts, const char *end)
{
    const char *foot = html_find(posts, end, "<footer");
    for (const char *p = foot ? foot : posts; (p = html_find(p, end, "after=")) != NULL; p += 6) {
        if (p > posts && (p[-1] != '&' && p[-1] != '?')) continue; /* « %26after= » (lien HLS) : ignoré */
        const char *q = p;
        while (q > posts && *q != '"' && p - q < 900) q--;
        if (*q != '"' || q[1] != '?') continue; /* pas un lien relatif "?..." : ignoré */
        const char *v = p + 6;
        size_t n = 0;
        while (v + n < end && v[n] != '&' && v[n] != '"' && v[n] != '#' && n < 500) n++;
        if (n == 0 || n >= 500) continue;
        char *out = malloc(n + 1);
        if (out) { memcpy(out, v, n); out[n] = '\0'; }
        return out;
    }
    return NULL;
}

/* Cible spéciale d'un fil : « user:NOM » (posts d'un utilisateur) ou « search:tri|période|sub|requête » */
static void redlib_feed_url(char *url, size_t n, const char *host, const char *sub, const char *sort, const char *after)
{
    char aft[560] = "";
    if (after[0]) snprintf(aft, sizeof(aft), "&after=%s", after);
    if (!strncmp(sub, "user:", 5)) {
        snprintf(url, n, "https://%s/user/%s/submitted?sort=%s%s", host, sub + 5, sort, aft);
    } else if (!strncmp(sub, "search:", 7)) {
        char srt[16] = "relevance", t[8] = "all", rs[64] = "", q[160] = "", enc[480];
        const char *f = sub + 7;
        const char *b1 = strchr(f, '|'), *b2 = b1 ? strchr(b1 + 1, '|') : NULL, *b3 = b2 ? strchr(b2 + 1, '|') : NULL;
        if (b1 && b2 && b3) {
            snprintf(srt, sizeof(srt), "%.*s", (int)(b1 - f), f);
            snprintf(t, sizeof(t), "%.*s", (int)(b2 - b1 - 1), b1 + 1);
            snprintf(rs, sizeof(rs), "%.*s", (int)(b3 - b2 - 1), b2 + 1);
            snprintf(q, sizeof(q), "%s", b3 + 1);
        }
        url_encode(q, enc, sizeof(enc));
        snprintf(url, n, "https://%s%s%s/search?q=%s&type=link&sort=%s&t=%s%s%s", host, rs[0] ? "/r/" : "", rs, enc,
                 srt, t, rs[0] ? "&restrict_sr=on" : "", aft);
    } else {
        snprintf(url, n, "https://%s/r/%s/%s?t=%s%s", host, *sub ? sub : "popular", sort,
                 !strcmp(sort, "top") ? "day" : "", aft);
    }
}

static int redlib_feed_from(const char *host, const char *sub, const char *sort, const char *after,
                            Feed *feed, char *err, size_t errlen)
{
    char url[1100];
    redlib_feed_url(url, sizeof(url), host, sub, sort, after);

    Buf b;
    long code = 0;
    if (fetch(url, NULL, ACCEPT_HTML, &b, &code, err, errlen)) return -1;

    const char *html = b.data, *end = b.data + b.len;
    const char *posts = html_find(html, end, "<div id=\"posts\"");
    if (!posts) posts = html_find(html, end, "<div class=\"search_results\""); /* page de recherche */
    if (!posts) {
        redlib_page_error(html, err, errlen);
        buf_free(&b);
        return -1;
    }

    int start_n = feed->n;
    const char *p = next_post_div(posts, end);
    while (p) {
        const char *next = next_post_div(p + 16, end);
        const char *pe = next ? next : end;
        Post *post = feed_push(feed);
        if (!post) break;
        if (!redlib_parse_post(p, pe, host, post)) feed_pop(feed);
        p = next;
    }

    char *aft = redlib_next_cursor(posts, end);
    /* curseur identique à celui demandé : la page suivante serait la même (boucle infinie) */
    if (aft && after[0] && !strcmp(after, aft)) {
        free(aft);
        aft = NULL;
    }
    snprintf(feed->after, sizeof(feed->after), "%s", aft ? aft : ""); /* jeton brut (t3_xxx ou jeton de recherche) */
    free(aft);
    buf_free(&b);

    if (feed->n == start_n && !after[0]) {
        /* page valide mais vide : sub vide ou inexistant, inutile d'essayer ailleurs */
        feed->after[0] = '\0';
    }
    snprintf(s_source, sizeof(s_source), "Redlib (%s)", host);
    return 0;
}

/* Page d'un post : « <p>98%<span id="upvoted"> Upvoted</span></p> » -> 0.98 (0 si absent) */
static float redlib_ratio(const char *html, const char *end)
{
    const char *u = html_find(html, end, "id=\"upvoted\"");
    if (!u) return 0;
    const char *pc = NULL;
    for (const char *q = u; q > html && q > u - 48; q--)
        if (*q == '%') { pc = q; break; }
    if (!pc) return 0;
    const char *d = pc;
    while (d > html && (isdigit((unsigned char)d[-1]) || d[-1] == '.')) d--;
    if (d == pc) return 0;
    float v = (float)atof(d) / 100.0f;
    return (v > 0 && v <= 1) ? v : 0;
}

static int redlib_comments_path(const char *host, const char *path, Comments *out, char *err, size_t errlen);

static int redlib_comments_from(const char *host, const Post *post, Comments *out,
                                char *err, size_t errlen)
{
    char path[160];
    /* sans subreddit (lien court redd.it) : Redlib sait ouvrir /comments/<id> */
    if (post->sub && post->sub[0]) snprintf(path, sizeof(path), "/r/%s/comments/%s/", post->sub, post->id);
    else snprintf(path, sizeof(path), "/comments/%s/", post->id);
    return redlib_comments_path(host, path, out, err, errlen);
}

static int redlib_comments_path(const char *host, const char *path, Comments *out, char *err, size_t errlen)
{
    char url[384];
    snprintf(url, sizeof(url), "https://%s%s", host, path);
    Buf b;
    long code = 0;
    if (fetch(url, NULL, ACCEPT_HTML, &b, &code, err, errlen)) return -1;

    const char *html = b.data, *end = b.data + b.len;
    if (!html_find(html, end, "class=\"post_title\"")) {
        redlib_page_error(html, err, errlen);
        buf_free(&b);
        return -1;
    }
    out->ratio = redlib_ratio(html, end);
    /* le post lui-même (complète un post ouvert depuis un lien : titre, texte, image, vidéo) */
    const char *pd = next_post_div(html, end);
    if (pd) {
        const char *pe = html_find(pd + 16, end, "<div class=\"thread\"");
        Post *full = calloc(1, sizeof(Post));
        if (full && redlib_parse_post(pd, pe ? pe : end, host, full)) out->post = full;
        else if (full) { post_free(full); free(full); }
    }

    /* « class="comment" data-comment-id=... » ou « id="..." class="comment" » (utilibre) : le guillemet fermant
     * exclut comment_body, comment_author... */
    static const char *T_COMMENT = "class=\"comment\"";
    static const char *T_REPLIES = "<blockquote class=\"replies\">";
    static const char *T_CLOSE   = "</blockquote>";
    static const char *T_MORE    = "class=\"deeper_replies\"";

    const char *p = html_find(html, end, "<div class=\"thread\"");
    int depth = 0;
    /* Positions des prochains jetons, mises en cache : on ne cherche à nouveau que lorsqu'on a
     * dépassé la position mémorisée (avant : 4 recherches jusqu'à la fin de la page à chaque tour). */
    const char *c = NULL, *r = NULL, *x = NULL, *m = NULL;
    if (p) {
        c = html_find(p, end, T_COMMENT);
        r = html_find(p, end, T_REPLIES);
        x = html_find(p, end, T_CLOSE);
        m = html_find(p, end, T_MORE);
    }
    while (p && out->n < MAX_COMMENTS) {
        if (c && c < p) c = html_find(p, end, T_COMMENT);
        if (r && r < p) r = html_find(p, end, T_REPLIES);
        if (x && x < p) x = html_find(p, end, T_CLOSE);
        if (m && m < p) m = html_find(p, end, T_MORE);
        const char *first = NULL;
        const char *cand[4] = { c, r, x, m };
        for (int i = 0; i < 4; i++)
            if (cand[i] && (!first || cand[i] < first)) first = cand[i];
        if (!first) break;

        if (first == r) {
            depth++;
            p = r + strlen(T_REPLIES);
        } else if (first == x) {
            if (depth > 0) depth--;
            p = x + strlen(T_CLOSE);
        } else if (first == m) {
            const char *gt = memchr(m, '>', (size_t)(end - m));
            const char *ae = gt ? html_find(gt, end, "</a>") : NULL;
            int count = 0;
            if (gt && ae) {
                const char *par = html_find(gt, ae, "(");
                if (par) count = atoi(par + 1);
            }
            Comment *mc = add_more(out, depth, count);
            /* lien du fil (Redlib : /r/sub/comments/post/titre/commentaire/#thread_nav) : chargé à la demande */
            char *href = (mc && gt) ? html_copy_after(m, gt, "href=\"", '"') : NULL;
            if (href) {
                href[strcspn(href, "#?")] = '\0';
                if (href[0] == '/') mc->link = href;
                else free(href);
            }
            p = ae ? ae + 4 : m + strlen(T_MORE);
        } else {
            /* Un commentaire : on lit ses champs puis on saute son corps (qui peut
             * contenir des <blockquote> de citation) jusqu'au bloc de réponses. */
            const char *next_c = html_find(c + 10, end, T_COMMENT);
            const char *limit = next_c ? next_c : end;
            const char *rep = html_find(c, limit, T_REPLIES);
            const char *det = html_find(c, limit, "</details>");
            const char *ce = rep ? rep : (det ? det : limit);

            Comment *cm = comments_push(out);
            if (!cm) break;
            char *score = html_copy_after(c, ce, "class=\"comment_score\" title=\"", '"');
            cm->score = score ? atoi(score) : 0;
            free(score);

            const char *au = html_find(c, ce, "class=\"comment_author");
            const char *aq = au ? memchr(au + 7, '"', (size_t)(ce - au - 7)) : NULL; /* fin de class="..." */
            cm->op = au && aq && html_find(au, aq + 1, " op\"") != NULL;
            cm->author = au ? html_copy_after(au, ce, "href=\"/user/", '"') : NULL;
            if (!cm->author) cm->author = xstrdup(TR("[supprimé]", "[deleted]"));

            const char *bd = html_find(c, ce, "<div class=\"comment_body");
            const char *mds = bd ? html_find(bd, ce, "<div class=\"md\">") : NULL;
            if (mds) comment_media_html(host, mds, ce, cm);
            cm->body = mds ? text_between(mds, ce) : xstrdup(TR("[supprimé]", "[deleted]"));
            if (!cm->body) cm->body = xstrdup("");
            cm->depth = depth;

            p = ce;
        }
    }
    buf_free(&b);
    snprintf(s_source, sizeof(s_source), "Redlib (%s)", host);
    return 0;
}

/* ------------------------------------------------------------------ */
/* Source 3 : archive Arctic Shift (JSON)                             */

/* r/popular n'existe pas dans l'archive : on le remplace par de grands subreddits */
#define ARCHIVE_POPULAR "AskReddit+worldnews+todayilearned+gaming+movies+science+pics+technology"
#define ARCHIVE_MULTI_MAX 10   /* subreddits interrogés au plus par page */
#define ARCHIVE_PER_SUB   10   /* posts demandés par subreddit */
#define ARCHIVE_WINDOW    (3 * 86400) /* fenêtre de dates : sans elle, les gros subreddits dépassent le délai */

static int post_newer_first(const void *a, const void *b)
{
    double x = ((const Post *)a)->created, y = ((const Post *)b)->created;
    return x < y ? 1 : x > y ? -1 : 0;
}

/*
 * Fil de plusieurs subreddits depuis l'archive (fil d'accueil, multi « a+b+c ») : l'API n'accepte qu'un
 * subreddit par requête, donc une requête par subreddit, puis fusion par date. Les posts plus anciens
 * que la coupure (voir plus bas) reviennent à la page suivante. Testé sur l'API réelle : pages triées,
 * sans doublon, ~10 posts par subreddit.
 */
static int archive_multi(const char *list, const char *after, Feed *feed, char *err, size_t errlen)
{
    char tmp[256];
    snprintf(tmp, sizeof(tmp), "%s", list);
    char *subs[ARCHIVE_MULTI_MAX];
    int ns = 0;
    char *sv = NULL;
    for (char *t = strtok_r(tmp, "+", &sv); t && ns < ARCHIVE_MULTI_MAX; t = strtok_r(NULL, "+", &sv))
        if (*t) subs[ns++] = t;
    if (ns == 0) {
        snprintf(err, errlen, "%s", TR("Archive : aucun subreddit", "Archive: no subreddit"));
        return -1;
    }

    double before = 0;
    if (!strncmp(after, "as:", 3)) before = atof(after + 3);
    if (before <= 0) before = (double)time(NULL) + 60;

    const int per_sub = ns == 1 ? 25 : ARCHIVE_PER_SUB;
    Feed all = {0};
    double cutoff = 0;
    int ok = 0;
    char last_err[160] = "";
    for (int i = 0; i < ns; i++) {
        char url[384];
        snprintf(url, sizeof(url), ARCTIC_BASE "/posts/search?subreddit=%s&limit=%d&sort=desc&before=%.0f&after=%.0f",
                 subs[i], per_sub, before, before - ARCHIVE_WINDOW);
        Buf b;
        long code = 0;
        if (i > 0) svcSleepThread(300 * 1000000LL); /* l'archive répond « slow down » aux rafales */
        int r = fetch(url, NULL, ACCEPT_JSON, &b, &code, last_err, sizeof(last_err));
        if (r && code == 422) { /* « Timeout » ponctuel côté archive : une seconde tentative passe presque toujours */
            svcSleepThread(1000 * 1000000LL);
            r = fetch(url, NULL, ACCEPT_JSON, &b, &code, last_err, sizeof(last_err));
        }
        if (r) {
            if (!strcmp(last_err, "Annulé")) break;
            continue; /* un subreddit en échec ne bloque pas les autres */
        }
        JVal *j = json_parse(b.data);
        buf_free(&b);
        JVal *data = json_get(j, "data");
        if (data && data->type == J_ARR) {
            ok++;
            int got = 0;
            double oldest = 0;
            for (JVal *c = data->child; c; c = c->next) {
                Post *p = feed_push(&all);
                if (!p) break;
                fill_post_json(p, c);
                got++;
                if (oldest == 0 || p->created < oldest) oldest = p->created;
            }
            /* lot complet : la suite viendra à la page suivante. On coupe au plus ancien des lots complets les
             * PLUS RÉCENTS : chaque subreddit garde ses posts (fil équilibré), quitte à sauter quelques posts des
             * subreddits très actifs entre deux pages. */
            if (got >= per_sub && (cutoff == 0 || oldest < cutoff)) cutoff = oldest;
        } else {
            snprintf(last_err, sizeof(last_err), "%s", json_str(j, "error", TR("réponse inattendue", "unexpected response")));
        }
        json_free(j);
    }
    if (ok == 0) {
        feed_clear(&all);
        snprintf(err, errlen, TR("Archive : %s", "Archive: %s"), last_err[0] ? last_err : TR("aucune réponse", "no response"));
        return -1;
    }

    if (all.n > 1) qsort(all.items, (size_t)all.n, sizeof(Post), post_newer_first);
    double oldest_kept = 0;
    int kept = 0;
    for (int i = 0; i < all.n; i++) {
        Post *p = &all.items[i];
        if (cutoff > 0 && p->created <= cutoff) { post_free(p); continue; }
        Post *d = feed_push(feed);
        if (!d) { post_free(p); continue; }
        *d = *p; /* on déplace le post (ses chaînes changent de propriétaire) */
        oldest_kept = p->created;
        kept++;
    }
    free(all.items);

    if (cutoff > 0) snprintf(feed->after, sizeof(feed->after), "as:%.0f", cutoff + 1);
    else if (kept > 0) snprintf(feed->after, sizeof(feed->after), "as:%.0f", oldest_kept); /* fenêtre épuisée */
    else if (before - ARCHIVE_WINDOW > (double)time(NULL) - 60.0 * 86400) /* rien dans la fenêtre : plus loin */
        snprintf(feed->after, sizeof(feed->after), "as:%.0f", before - ARCHIVE_WINDOW);
    else feed->after[0] = '\0';
    snprintf(s_source, sizeof(s_source), TR("Archive Arctic Shift (récents)", "Archive Arctic Shift (newest)"));
    return 0;
}

static int archive_feed(const char *sub, const char *after, double last_created, Feed *feed,
                        char *err, size_t errlen)
{
    if (!strncmp(sub, "search:", 7)) {
        snprintf(err, errlen, "%s", TR("La recherche de posts nécessite Redlib", "Post search needs Redlib"));
        return -1;
    }
    if (!strncmp(sub, "user:", 5)) { /* posts d'un utilisateur : paramètre author de l'archive */
        char url[384], before[48] = "";
        if (!strncmp(after, "as:", 3)) snprintf(before, sizeof(before), "&before=%.20s", after + 3);
        snprintf(url, sizeof(url), ARCTIC_BASE "/posts/search?author=%s&limit=25&sort=desc%s", sub + 5, before);
        Buf b;
        long code = 0;
        if (fetch(url, NULL, ACCEPT_JSON, &b, &code, err, errlen)) return -1;
        JVal *j = json_parse(b.data);
        buf_free(&b);
        JVal *data = json_get(j, "data");
        double last = 0;
        int added = 0;
        for (JVal *c = data && data->type == J_ARR ? data->child : NULL; c; c = c->next) {
            Post *p = feed_push(feed);
            if (!p) break;
            fill_post_json(p, c);
            last = p->created;
            added++;
        }
        json_free(j);
        if (added >= 25 && last > 0) snprintf(feed->after, sizeof(feed->after), "as:%.0f", last);
        else feed->after[0] = '\0';
        snprintf(s_source, sizeof(s_source), "%s", TR("Archive Arctic Shift", "Archive Arctic Shift"));
        return 0;
    }
    if (!*sub || !strcasecmp(sub, "popular") || !strcasecmp(sub, "all"))
        return archive_multi(ARCHIVE_POPULAR, after, feed, err, errlen);
    if (strchr(sub, '+')) return archive_multi(sub, after, feed, err, errlen);
    char url[384], before[48] = "";
    if (!strncmp(after, "as:", 3)) snprintf(before, sizeof(before), "&before=%.20s", after + 3);
    else if (after[0] && last_created > 0) snprintf(before, sizeof(before), "&before=%.0f", last_created);
    snprintf(url, sizeof(url), ARCTIC_BASE "/posts/search?subreddit=%s&limit=25&sort=desc%s", sub, before);

    Buf b;
    long code = 0;
    if (fetch(url, NULL, ACCEPT_JSON, &b, &code, err, errlen)) {
        /* gros subreddit : l'archive dépasse son délai (HTTP 422 « Timeout ») sans fenêtre de dates */
        if (code == 422 || code >= 500) return archive_multi(sub, after, feed, err, errlen);
        return -1;
    }
    JVal *j = json_parse(b.data);
    buf_free(&b);
    JVal *data = json_get(j, "data");
    if (!data || data->type != J_ARR) {
        snprintf(err, errlen, TR("Archive : réponse inattendue", "Archive: unexpected response"));
        json_free(j);
        return -1;
    }
    double last = 0;
    int added = 0;
    for (JVal *c = data->child; c; c = c->next) {
        Post *p = feed_push(feed);
        if (!p) break;
        fill_post_json(p, c);
        last = p->created;
        added++;
    }
    json_free(j);
    if (added >= 25 && last > 0) snprintf(feed->after, sizeof(feed->after), "as:%.0f", last);
    else feed->after[0] = '\0';
    snprintf(s_source, sizeof(s_source), TR("Archive Arctic Shift (récents)", "Archive Arctic Shift (newest)"));
    return 0;
}

static int archive_comments(const Post *post, Comments *out, char *err, size_t errlen)
{
    char url[256];
    snprintf(url, sizeof(url), ARCTIC_BASE "/comments/tree?link_id=%s&limit=500", post->id);
    Buf b;
    long code = 0;
    if (fetch(url, NULL, ACCEPT_JSON, &b, &code, err, errlen)) return -1;
    JVal *j = json_parse(b.data);
    buf_free(&b);
    JVal *data = json_get(j, "data");
    if (!data || data->type != J_ARR) {
        snprintf(err, errlen, TR("Archive : réponse inattendue", "Archive: unexpected response"));
        json_free(j);
        return -1;
    }
    walk_comments(data, 0, post->author, out);
    json_free(j);
    snprintf(s_source, sizeof(s_source), "Archive Arctic Shift");
    return 0;
}

/* ------------------------------------------------------------------ */
/* Points d'entrée                                                    */

int reddit_fetch_feed(const char *sub, const char *sort, const char *after, double last_created,
                      Feed *feed, char *err, size_t errlen)
{
    char aft[512] = "";
    if (after) snprintf(aft, sizeof(aft), "%s", after);
    if (!sub) sub = "";

    if (s_client_id[0]) return oauth_feed(sub, sort, aft, feed, err, errlen);

    char last_err[160] = "";
    bool archive_cursor = !strncmp(aft, "as:", 3);

    if (s_mode != MODE_ARCHIVE && !archive_cursor) {
        for (int k = 0; k < tries_count(); k++) {
            int i = try_index(k);
            if (redlib_feed_from(s_instances[i], sub, sort, aft, feed, last_err, sizeof(last_err)) == 0) {
                s_good_instance = i;
                return 0;
            }
        }
    }
    if (s_mode == MODE_REDLIB) {
        snprintf(err, errlen, TR("Aucune instance Redlib ne répond (%s).", "No Redlib instance is responding (%s)."), last_err);
        return -1;
    }
    if (archive_feed(sub, aft, last_created, feed, err, errlen) == 0) return 0;
    if (last_err[0]) {
        size_t l = strlen(err);
        snprintf(err + l, errlen - l, " / Redlib : %s", last_err);
    }
    return -1;
}

int reddit_fetch_comments(const Post *post, Comments *out, char *err, size_t errlen)
{
    if (s_client_id[0]) return oauth_comments(post, out, err, errlen);

    char last_err[160] = "";
    if (s_mode != MODE_ARCHIVE) {
        for (int k = 0; k < tries_count(); k++) {
            int i = try_index(k);
            comments_clear(out);
            if (redlib_comments_from(s_instances[i], post, out, last_err, sizeof(last_err)) == 0) {
                s_good_instance = i;
                return 0;
            }
        }
    }
    if (s_mode == MODE_REDLIB) {
        snprintf(err, errlen, TR("Aucune instance Redlib ne répond (%s).", "No Redlib instance is responding (%s)."), last_err);
        return -1;
    }
    comments_clear(out);
    return archive_comments(post, out, err, errlen);
}

/* ------------------------------------------------------------------ */
/* Recherche de subreddits                                            */

static int redlib_search_from(const char *host, const char *q, SubList *out, char *err, size_t errlen)
{
    char enc[192], url[384];
    url_encode(q, enc, sizeof(enc));
    snprintf(url, sizeof(url), "https://%s/search?q=%s&type=sr_user", host, enc);
    Buf b;
    long code = 0;
    if (fetch(url, NULL, ACCEPT_HTML, &b, &code, err, errlen)) return -1;

    const char *html = b.data, *end = b.data + b.len;
    if (!html_find(html, end, "id=\"search_sort\"") && !html_find(html, end, "class=\"search_subreddit\"") &&
        !html_find(html, end, "id=\"posts\"")) {
        redlib_page_error(html, err, errlen);
        buf_free(&b);
        return -1;
    }
    static const char *MARK = "class=\"search_subreddit\">";
    const char *p = html_find(html, end, MARK);
    while (p) {
        const char *next = html_find(p + 10, end, MARK);
        const char *be = next ? next : end;
        /* le href est juste avant, dans la même balise <a> */
        const char *a = p;
        while (a > html && p - a < 300 && strncmp(a, "<a href=\"/r/", 12)) a--;
        if (!strncmp(a, "<a href=\"/r/", 12)) {
            SubInfo *s = sublist_push(out);
            if (!s) break;
            s->name = html_copy_after(a, p, "<a href=\"/r/", '"');
            if (s->name) {
                size_t n = strlen(s->name);
                if (n && s->name[n - 1] == '/') s->name[n - 1] = '\0';
            }
            char *icon = html_copy_after(p, be, "src=\"", '"');
            s->icon = map_media_url(host, icon);
            char *mem = html_copy_after(p, be, "class=\"search_subreddit_members\" title=\"", '"');
            s->subscribers = mem ? atoi(mem) : 0;
            free(mem);
            static const char *DESC = "class=\"search_subreddit_description\">";
            const char *d = html_find(p, be, DESC);
            const char *de = d ? html_find(d, be, "</p>") : NULL;
            s->desc = (d && de) ? text_between(d + strlen(DESC), de) : NULL;
            if (!s->name) s->name = xstrdup("?");
            if (!s->icon) s->icon = xstrdup("");
            if (!s->desc) s->desc = xstrdup("");
        }
        p = next;
    }
    buf_free(&b);
    snprintf(s_source, sizeof(s_source), "Redlib (%s)", host);
    return 0;
}

static void fill_sub_json(SubInfo *s, const JVal *d)
{
    s->name = xstrdup(json_str(d, "display_name", "?"));
    s->desc = xstrdup(json_str(d, "public_description", ""));
    const char *icon = json_str(d, "community_icon", NULL);
    if (!is_http(icon)) icon = json_str(d, "icon_img", NULL);
    s->icon = unescape_amp(is_http(icon) ? icon : "");
    s->subscribers = (int)json_num(d, "subscribers", 0);
    s->nsfw = json_bool(d, "over18", false);
}

static int archive_search(const char *q, SubList *out, char *err, size_t errlen)
{
    char enc[192], url[384];
    url_encode(q, enc, sizeof(enc));
    snprintf(url, sizeof(url), ARCTIC_BASE "/subreddits/search?subreddit_prefix=%s&limit=25", enc);
    Buf b;
    long code = 0;
    if (fetch(url, NULL, ACCEPT_JSON, &b, &code, err, errlen)) return -1;
    JVal *j = json_parse(b.data);
    buf_free(&b);
    JVal *data = json_get(j, "data");
    if (!data || data->type != J_ARR) {
        snprintf(err, errlen, TR("Archive : réponse inattendue", "Archive: unexpected response"));
        json_free(j);
        return -1;
    }
    for (JVal *c = data->child; c; c = c->next) {
        SubInfo *s = sublist_push(out);
        if (!s) break;
        fill_sub_json(s, c);
    }
    json_free(j);
    snprintf(s_source, sizeof(s_source), "Archive Arctic Shift");
    return 0;
}

static int oauth_search(const char *q, SubList *out, char *err, size_t errlen)
{
    char enc[192], query[256];
    url_encode(q, enc, sizeof(enc));
    snprintf(query, sizeof(query), "q=%s&limit=25&raw_json=1", enc);
    JVal *j = oauth_get("/subreddits/search", query, err, errlen);
    if (!j) return -1;
    JVal *children = json_get(json_get(j, "data"), "children");
    for (JVal *c = children ? children->child : NULL; c; c = c->next) {
        SubInfo *s = sublist_push(out);
        if (!s) break;
        fill_sub_json(s, json_get(c, "data"));
    }
    json_free(j);
    snprintf(s_source, sizeof(s_source), "API Reddit");
    return 0;
}

int reddit_search_subs(const char *query, SubList *out, char *err, size_t errlen)
{
    if (s_client_id[0]) return oauth_search(query, out, err, errlen);

    char last_err[160] = "";
    if (s_mode != MODE_ARCHIVE) {
        for (int k = 0; k < tries_count(); k++) {
            int i = try_index(k);
            sublist_clear(out);
            if (redlib_search_from(s_instances[i], query, out, last_err, sizeof(last_err)) == 0) {
                s_good_instance = i;
                return 0;
            }
        }
    }
    sublist_clear(out);
    if (s_mode == MODE_REDLIB) {
        snprintf(err, errlen, TR("Aucune instance Redlib ne répond (%s).", "No Redlib instance is responding (%s)."), last_err);
        return -1;
    }
    return archive_search(query, out, err, errlen);
}

/* ------------------------------------------------------------------ */
/* Statut des instances Redlib                                        */

int reddit_check_instances(InstStatus *out, int max, volatile int *progress)
{
    int n = s_ninstances < max ? s_ninstances : max;
    for (int i = 0; i < n; i++) {
        memset(&out[i], 0, sizeof(out[i]));
        snprintf(out[i].host, sizeof(out[i].host), "%.63s", s_instances[i]);
    }
    if (progress) *progress = 0;

    int best = -1;
    for (int i = 0; i < n; i++) {
        InstStatus *st = &out[i];
        char url[160], err[160] = "";
        snprintf(url, sizeof(url), "https://%s/r/popular/hot", st->host);
        Buf b = {0};
        long code = 0;
        u64 t0 = osGetTime();
        int r = http_request(s_conn, url, NULL, NULL, NULL, ACCEPT_HTML, 0, &b, &code, err, sizeof(err));
        st->ms = (int)(osGetTime() - t0);
        if (r != 0) {
            st->state = INST_DOWN;
            snprintf(st->err, sizeof(st->err), "%s", err);
            buf_free(&b);
            if (!strcmp(err, "Annulé")) break; /* requête annulée (B) : on arrête là */
        } else if (code != 200 || !b.data) {
            st->state = (code == 403 || code == 429) ? INST_BLOCKED : INST_DOWN;
            if (code == 429) snprintf(st->err, sizeof(st->err), TR("HTTP 429 : trop de requêtes", "HTTP 429: too many requests"));
            else if (code == 403) snprintf(st->err, sizeof(st->err), TR("HTTP 403 : accès refusé", "HTTP 403: access denied"));
            else if (code >= 300 && code < 400) snprintf(st->err, sizeof(st->err), TR("HTTP %ld : redirection (instance déplacée ?)", "HTTP %ld: redirect (instance moved?)"), code);
            else snprintf(st->err, sizeof(st->err), "HTTP %ld", code);
            buf_free(&b);
        } else {
            const char *html = b.data, *end = b.data + b.len;
            const char *posts = html_find(html, end, "<div id=\"posts\"");
            if (posts) {
                for (const char *p = next_post_div(posts, end); p; p = next_post_div(p + 16, end)) st->posts++;
            }
            if (st->posts > 0) {
                st->state = INST_OK;
                if (best < 0 || st->ms < out[best].ms) best = i;
            } else {
                st->state = INST_BLOCKED; /* page reçue mais sans posts : anti-robot, instance fermée... */
                redlib_page_error(html, st->err, sizeof(st->err));
                if (!st->err[0]) snprintf(st->err, sizeof(st->err), "%s", TR("page sans posts", "page without posts"));
            }
            buf_free(&b);
        }
        if (progress) {
            __sync_synchronize();
            *progress = i + 1;
        }
    }
    /* mode automatique : on commence désormais par l'instance la plus rapide */
    if (best >= 0 && s_pref < 0) s_good_instance = best;
    return n;
}

/* Post minimal (lien vers un post : r/<sub>/comments/<id>/<titre_en_slug>) ajouté à la fin du fil */
int feed_add_stub(Feed *f, const char *sub, const char *id, const char *title)
{
    Post *p = feed_push(f);
    if (!p) return -1;
    snprintf(p->id, sizeof(p->id), "%s", id);
    p->title = xstrdup(title && *title ? title : "(post)");
    p->author = xstrdup("?");
    p->sub = xstrdup(sub);
    p->selftext = xstrdup("");
    p->url = xstrdup("");
    p->domain = xstrdup("");
    p->flair = xstrdup("");
    p->thumb = xstrdup("");
    p->image = xstrdup("");
    p->is_self = true;
    p->stub = true;
    return f->n - 1;
}

/* Fil d'un commentaire (« + N réponses non chargées » : lien Redlib du commentaire parent) */
int reddit_fetch_thread(const char *path, Comments *out, char *err, size_t errlen)
{
    if (!path || path[0] != '/') {
        snprintf(err, errlen, "%s", TR("Lien de réponses invalide", "Invalid replies link"));
        return -1;
    }
    if (s_mode == MODE_ARCHIVE) {
        snprintf(err, errlen, "%s", TR("Réponses supplémentaires : Redlib nécessaire", "More replies: Redlib needed"));
        return -1;
    }
    char last_err[160] = "";
    for (int k = 0; k < tries_count(); k++) {
        int i = try_index(k);
        comments_clear(out);
        if (redlib_comments_path(s_instances[i], path, out, last_err, sizeof(last_err)) == 0) {
            s_good_instance = i;
            return 0;
        }
    }
    comments_clear(out);
    snprintf(err, errlen, "%s", last_err[0] ? last_err : TR("Aucune instance ne répond", "No instance responds"));
    return -1;
}

/*
 * Remplace c->items[idx] (« + N réponses ») par les réponses du fil chargé : le premier commentaire du fil
 * est le parent, déjà affiché, on le saute ; les autres sont décalés sous la profondeur de l'élément remplacé.
 * ins est vidé (ses chaînes changent de propriétaire). Renvoie le nombre de commentaires insérés.
 */
int comments_splice(Comments *c, int idx, Comments *ins)
{
    if (idx < 0 || idx >= c->n || ins->n < 2) { comments_clear(ins); return 0; }
    int base = c->items[idx].depth - 1, add = ins->n - 1;
    if (c->n - 1 + add > c->cap) {
        int nc = c->n - 1 + add + 8;
        Comment *p = realloc(c->items, (size_t)nc * sizeof(Comment));
        if (!p) { comments_clear(ins); return 0; }
        c->items = p;
        c->cap = nc;
    }
    Comment old = c->items[idx];
    memmove(c->items + idx + add, c->items + idx + 1, (size_t)(c->n - idx - 1) * sizeof(Comment));
    for (int k = 0; k < add; k++) {
        c->items[idx + k] = ins->items[k + 1];
        int d = base + ins->items[k + 1].depth;
        c->items[idx + k].depth = d < 0 ? 0 : d;
    }
    c->n += add - 1;
    free(old.author); free(old.body); free(old.media); free(old.link);
    /* le parent (non inséré) est libéré avec le reste */
    free(ins->items[0].author); free(ins->items[0].body); free(ins->items[0].media); free(ins->items[0].link);
    free(ins->items);
    memset(ins, 0, sizeof(*ins));
    return add;
}

/* Remplace le contenu de dst par src (src libéré) : post ouvert depuis un lien, complété par sa page */
void post_replace(Post *dst, Post *src)
{
    post_free(dst);
    *dst = *src;
    dst->stub = false;
    free(src);
}
