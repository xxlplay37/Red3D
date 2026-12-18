#include "ui.h"
#include "emoji_data.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <stddef.h>
#include <dirent.h>
#include <sys/stat.h>

static C2D_TextBuf s_buf;
static float s_line_feed = 30.0f;
static float s_ascii_adv[128];
static float s_mul = 1.0f; /* taille du texte (paramètres) */
static float s_user_mul = 1.0f, s_theme_mul = 1.0f; /* taille choisie × facteur du thème (fichier de thème) */

/* Police : NULL = police du système. Une police personnalisée (.bcfnt) est mise à l'échelle pour garder la même
 * hauteur de ligne que celle du système (mise en page inchangée) ; les caractères qu'elle n'a pas (japonais,
 * symboles...) sont dessinés avec la police du système. */
static C2D_Font s_font;
static float s_font_k = 1.0f, s_font_dy;
static int s_font_alter = -1;

static bool font_has(u32 cp)
{
    if (!s_font) return false;
    return C2D_FontGlyphIndexFromCodePoint(s_font, cp) != s_font_alter;
}
static bool s_reduce_motion; /* accessibilité : pas de clignotement ni de glissement */

void ui_set_text_scale(float m)
{
    s_user_mul = m;
    s_mul = s_user_mul * s_theme_mul;
}

static int utf8_next(const char *p, u32 *cp)
{
    const unsigned char *s = (const unsigned char *)p;
    if (s[0] < 0x80) { *cp = s[0]; return 1; }
    if ((s[0] & 0xE0) == 0xC0 && (s[1] & 0xC0) == 0x80) {
        *cp = ((s[0] & 0x1F) << 6) | (s[1] & 0x3F);
        return 2;
    }
    if ((s[0] & 0xF0) == 0xE0 && (s[1] & 0xC0) == 0x80 && (s[2] & 0xC0) == 0x80) {
        *cp = ((s[0] & 0x0F) << 12) | ((s[1] & 0x3F) << 6) | (s[2] & 0x3F);
        return 3;
    }
    if ((s[0] & 0xF8) == 0xF0 && (s[1] & 0xC0) == 0x80 && (s[2] & 0xC0) == 0x80 &&
        (s[3] & 0xC0) == 0x80) {
        *cp = ((s[0] & 0x07) << 18) | ((s[1] & 0x3F) << 12) | ((s[2] & 0x3F) << 6) | (s[3] & 0x3F);
        return 4;
    }
    *cp = '?';
    return 1;
}

static float glyph_adv_raw(u32 cp)
{
    C2D_Font f = font_has(cp) ? s_font : NULL;
    int gi = C2D_FontGlyphIndexFromCodePoint(f, cp);
    charWidthInfo_s *w = C2D_FontGetCharWidthInfo(f, gi);
    return w ? (float)w->charWidth * (f ? s_font_k : 1.0f) : 0.0f;
}

/* ------------------------------------------------------------------ */
/* Emoji : images pré-rendues (romfs:/emoji.bin), affichées dans le texte */

static C3D_Tex s_emoji_tex;
static bool s_emoji_ok, s_emoji_failed;

static int emoji_index(u32 cp)
{
    int lo = 0, hi = EMOJI_COUNT - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        if (EMOJI_CP[mid] == cp) return mid;
        if (EMOJI_CP[mid] < cp) lo = mid + 1;
        else hi = mid - 1;
    }
    return -1;
}

/* Caractères invisibles qui accompagnent les emoji : sélecteurs, jonction, teintes de peau, étiquettes */
static bool emoji_ignored(u32 cp)
{
    return cp == 0xFE0F || cp == 0xFE0E || cp == 0x200D || cp == 0x20E3 ||
           (cp >= 0x1F3FB && cp <= 0x1F3FF) || (cp >= 0xE0020 && cp <= 0xE007F);
}

static bool is_regional(u32 cp)
{
    return cp >= 0x1F1E6 && cp <= 0x1F1FF; /* drapeaux : affichés en lettres (FR, US...) */
}

/* Faut-il un traitement particulier pour ce caractère ? */
static bool cp_special(u32 cp)
{
    if (cp < 0x200D) return false;
    return emoji_ignored(cp) || is_regional(cp) || emoji_index(cp) >= 0;
}

static bool text_has_special(const char *s)
{
    for (const char *p = s; *p;) {
        if ((unsigned char)*p >= 0xE2) {
            u32 cp;
            int n = utf8_next(p, &cp);
            if (cp_special(cp)) return true;
            p += n;
        } else {
            p++;
        }
    }
    return false;
}

static float emoji_adv(void)
{
    return s_line_feed * 0.92f;
}

static float glyph_adv(u32 cp)
{
    if (cp < 128) return s_ascii_adv[cp];
    if (cp >= 0x200D) {
        if (emoji_ignored(cp)) return 0.0f;
        if (is_regional(cp)) return s_ascii_adv['A' + (cp - 0x1F1E6)];
        if (emoji_index(cp) >= 0) return emoji_adv();
    }
    return glyph_adv_raw(cp);
}

static void emoji_load(void)
{
    if (s_emoji_ok || s_emoji_failed) return;
    s_emoji_failed = true;
    FILE *f = fopen("romfs:/emoji.bin", "rb");
    if (!f) return;
    size_t size = (size_t)EMOJI_TW * EMOJI_TH * 4;
    if (C3D_TexInit(&s_emoji_tex, EMOJI_TW, EMOJI_TH, GPU_RGBA8)) {
        if (fread(s_emoji_tex.data, 1, size, f) == size) {
            C3D_TexFlush(&s_emoji_tex);
            C3D_TexSetFilter(&s_emoji_tex, GPU_LINEAR, GPU_LINEAR);
            C3D_TexSetWrap(&s_emoji_tex, GPU_CLAMP_TO_EDGE, GPU_CLAMP_TO_EDGE);
            s_emoji_ok = true;
            s_emoji_failed = false;
        } else {
            C3D_TexDelete(&s_emoji_tex);
        }
    }
    fclose(f);
}

/* Dessine l'emoji idx dans la ligne de texte dont le coin haut-gauche est (x, y) */
static void emoji_draw(int idx, float x, float y, float scale)
{
    emoji_load();
    if (!s_emoji_ok) return; /* pas de texture : on laisse un espace */
    const float lh = s_line_feed * scale;
    const float g = emoji_adv() * scale;                          /* taille visible du dessin */
    const float d = g * (float)EMOJI_CELL / (EMOJI_CELL - 2);     /* case entière (marge de 1 px) */
    int col = idx % EMOJI_COLS, row = idx / EMOJI_COLS;
    Tex3DS_SubTexture st;
    st.width = EMOJI_CELL;
    st.height = EMOJI_CELL;
    st.left = (float)(col * EMOJI_CELL) / EMOJI_TW;
    st.right = (float)((col + 1) * EMOJI_CELL) / EMOJI_TW;
    st.top = 1.0f - (float)(row * EMOJI_CELL) / EMOJI_TH;
    st.bottom = 1.0f - (float)((row + 1) * EMOJI_CELL) / EMOJI_TH;
    C2D_Image img = { &s_emoji_tex, &st };
    float k = d / EMOJI_CELL;
    C2D_DrawImageAt(img, x - (d - g) / 2, y + (lh - d) / 2 + lh * 0.04f, 0.5f, NULL, k, k);
}

void ui_init(void)
{
    ui_set_theme(TH_DARK);
    fontEnsureMapped();
    s_buf = C2D_TextBufNew(20000); /* marge pour le relief (écran du haut dessiné deux fois) */
    FINF_s *info = C2D_FontGetInfo(NULL);
    if (info && info->lineFeed) s_line_feed = info->lineFeed;
    for (u32 c = 0; c < 128; c++)
        s_ascii_adv[c] = (c < 32) ? 0.0f : glyph_adv_raw(c);
    ui_themes_scan();
    ui_fonts_scan();
}

void ui_exit(void)
{
    C2D_TextBufDelete(s_buf);
    if (s_emoji_ok) C3D_TexDelete(&s_emoji_tex);
}

u32 g_ui_frame;

static int s_toast_t;

void ui_frame_begin(void)
{
    C2D_TextBufClear(s_buf);
    g_ui_frame++;
    if (s_toast_t > 0) s_toast_t--; /* une fois par image, même si l'écran du haut est dessiné deux fois (3D) */
}

/* ------------------------------------------------------------------ */
/* Relief (3D stéréoscopique)                                         */

static float s_eye;       /* -1 œil gauche, +1 œil droit, 0 : pas de relief */
static float s_eye_px;    /* décalage (px) d'un élément au plan 1 */
static float s_bg_depth, s_toast_depth, s_sel_depth;

void ui_stereo_set(float eye, float px, float bg_depth, float toast_depth, float sel_depth)
{
    s_sel_depth = sel_depth;
    s_eye = eye;
    s_eye_px = px;
    s_bg_depth = bg_depth;
    s_toast_depth = toast_depth;
    C2D_ViewReset();
}

void ui_layer(float depth)
{
    C2D_ViewReset();
    /* plan > 0 : en avant de l'écran (image de l'œil gauche décalée à droite, celle de l'œil droit à gauche) */
    if (s_eye != 0 && s_eye_px > 0 && depth != 0) C2D_ViewTranslate(-s_eye * depth * s_eye_px, 0);
}

float ui_line_height(float scale)
{
    return s_line_feed * scale * s_mul;
}

float ui_text_width(const char *s, float scale)
{
    scale *= s_mul;
    float w = 0;
    while (*s) {
        u32 cp;
        s += utf8_next(s, &cp);
        w += glyph_adv(cp);
    }
    return w * scale;
}

static void draw_seg(const char *seg, bool custom, float x, float y, float scale, u32 color)
{
    C2D_Text t;
    if (custom) C2D_TextFontParse(&t, s_font, s_buf, seg);
    else C2D_TextParse(&t, s_buf, seg);
    C2D_TextOptimize(&t);
    float k = custom ? scale * s_font_k : scale;
    C2D_DrawText(&t, C2D_WithColor, x, custom ? y + s_font_dy * scale : y, 0.5f, k, k, color);
}

static void draw_run(const char *run, float x, float y, float scale, u32 color)
{
    if (!s_font) {
        draw_seg(run, false, x, y, scale, color);
        return;
    }
    /* police personnalisée : morceaux successifs, police du système pour les caractères absents */
    char seg[520];
    size_t sn = 0;
    bool cur = true;
    float sx = x, w = 0;
    for (const char *p = run; *p;) {
        u32 cp;
        int n = utf8_next(p, &cp);
        bool c = cp < 32 || font_has(cp);
        if (sn && c != cur) {
            seg[sn] = '\0';
            draw_seg(seg, cur, sx, y, scale, color);
            sx += w;
            sn = 0;
            w = 0;
        }
        cur = c;
        if (sn + (size_t)n < sizeof(seg)) { memcpy(seg + sn, p, (size_t)n); sn += (size_t)n; }
        w += glyph_adv(cp) * scale;
        p += n;
    }
    if (sn) { seg[sn] = '\0'; draw_seg(seg, cur, sx, y, scale, color); }
}

static const char *swap_glyphs(const char *s, char *tmp, size_t n);

void ui_text(float x, float y, float scale, u32 color, const char *s)
{
    if (!s || !*s) return;
    char swapped[512];
    s = swap_glyphs(s, swapped, sizeof(swapped));
    scale *= s_mul;
    if (!text_has_special(s)) {
        draw_run(s, x, y, scale, color);
        return;
    }
    /* Texte avec emoji : on dessine les morceaux de texte et les images l'un après l'autre */
    char run[200];
    size_t rn = 0;
    float rw = 0, cx = x;
    for (const char *p = s; *p;) {
        u32 cp;
        int n = utf8_next(p, &cp);
        const char *src = p;
        p += n;
        if (emoji_ignored(cp)) continue;
        int ei = (cp >= 0x200D && !is_regional(cp)) ? emoji_index(cp) : -1;
        if (ei >= 0) {
            if (rn) { run[rn] = '\0'; draw_run(run, cx, y, scale, color); cx += rw; rn = 0; rw = 0; }
            emoji_draw(ei, cx, y, scale);
            cx += emoji_adv() * scale;
            continue;
        }
        char one[1];
        if (is_regional(cp)) { one[0] = (char)('A' + (cp - 0x1F1E6)); src = one; n = 1; }
        if (rn + (size_t)n >= sizeof(run) - 1) {
            run[rn] = '\0';
            draw_run(run, cx, y, scale, color);
            cx += rw;
            rn = 0;
            rw = 0;
        }
        memcpy(run + rn, src, (size_t)n);
        rn += (size_t)n;
        rw += glyph_adv(cp) * scale;
    }
    if (rn) { run[rn] = '\0'; draw_run(run, cx, y, scale, color); }
}

void ui_bar(float x, float y, float w, float h, const char *left, const char *right)
{
    const float sc = 0.5f;
    float ty = y + (h - ui_line_height(sc)) / 2.0f;
    C2D_DrawRectSolid(x, y, 0.6f, w, h, COL_BAR);
    if (left) ui_text(x + 6, ty, sc, COL_WHITE, left);
    if (right) ui_text(x + w - 6 - ui_text_width(right, sc), ty, sc, COL_DIM, right);
}

/* ------------------------------------------------------------------ */

void doc_free(Doc *d)
{
    for (int i = 0; i < d->nlines; i++) free(d->lines[i].text);
    free(d->lines);
    free(d->items);
    memset(d, 0, sizeof(*d));
}

static void doc_push_line(Doc *d, const char *s, size_t n, float scale, float x, u32 color, u32 bar)
{
    if (d->nlines == d->capl) {
        int nc = d->capl ? d->capl * 2 : 128;
        DocLine *l = realloc(d->lines, nc * sizeof(DocLine));
        if (!l) return;
        d->lines = l;
        d->capl = nc;
    }
    char *t = malloc(n + 1);
    if (!t) return;
    size_t o = 0;
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        if (c == '\r') continue;
        t[o++] = (c == '\t') ? ' ' : c;
    }
    t[o] = '\0';

    DocLine *l = &d->lines[d->nlines++];
    l->text = t;
    l->x = x;
    l->y = d->h;
    l->scale = scale;
    l->color = color;
    l->bar = bar;
    d->h += ui_line_height(scale);
}

void doc_text(Doc *d, const char *s, float scale, float x, float maxw, u32 color, u32 bar)
{
    if (!s) s = "";
    const char *p = s, *ls = s, *sp = NULL;
    float w = 0, wsp = 0;

    while (*p) {
        u32 cp;
        int n = utf8_next(p, &cp);
        if (cp == '\n') {
            doc_push_line(d, ls, p - ls, scale, x, color, bar);
            p += n;
            ls = p;
            sp = NULL;
            w = 0;
            continue;
        }
        if (cp == '\t') cp = ' ';
        float a = glyph_adv(cp) * scale * s_mul;
        if (w + a > maxw && p > ls) {
            if (sp) {
                doc_push_line(d, ls, sp - ls, scale, x, color, bar);
                ls = sp + 1;
                w -= wsp;
            } else {
                doc_push_line(d, ls, p - ls, scale, x, color, bar);
                ls = p;
                w = 0;
            }
            sp = NULL;
        }
        if (cp == ' ') {
            sp = p;
            wsp = w + a;
        }
        w += a;
        p += n;
    }
    if (p > ls || p == s)
        doc_push_line(d, ls, p - ls, scale, x, color, bar);
}

void doc_space(Doc *d, float px)
{
    d->h += px;
}

void doc_item_begin(Doc *d)
{
    if (d->nitems == d->capi) {
        int nc = d->capi ? d->capi * 2 : 64;
        DocItem *it = realloc(d->items, nc * sizeof(DocItem));
        if (!it) return;
        d->items = it;
        d->capi = nc;
    }
    d->items[d->nitems].top = d->h;
    d->items[d->nitems].bot = d->h;
    d->nitems++;
    d->h += 3; /* marge haute */
}

void doc_item_end(Doc *d)
{
    d->h += 3; /* marge basse */
    if (d->nitems > 0) d->items[d->nitems - 1].bot = d->h;
}

void doc_draw(const Doc *d, float vx, float vy, float vw, float vh, float scroll, int sel)
{
    if (sel >= 0 && sel < d->nitems) {
        float t = d->items[sel].top - scroll + vy;
        float b = d->items[sel].bot - scroll + vy;
        C2D_DrawRectSolid(vx, t, 0.4f, vw, b - t, COL_SEL);
        C2D_DrawRectSolid(vx, t, 0.45f, 3, b - t, COL_ACCENT);
    }
    /* première ligne visible par dichotomie (lignes rangées par hauteur) : les longs fils ne sont plus
     * parcourus depuis le début à chaque image */
    int lo = 0, hi = d->nlines;
    while (lo < hi) {
        int mid = (lo + hi) / 2;
        if (d->lines[mid].y - scroll + vy + 40 < vy) lo = mid + 1; /* 40 px : plus haute ligne possible */
        else hi = mid;
    }
    for (int i = lo; i < d->nlines; i++) {
        const DocLine *l = &d->lines[i];
        float lh = ui_line_height(l->scale);
        float y = l->y - scroll + vy;
        if (y + lh < vy) continue;
        if (y > vy + vh) break;
        if (l->bar) C2D_DrawRectSolid(vx + l->x - 5, y, 0.45f, 2, lh, l->bar);
        ui_text(vx + l->x, y, l->scale, l->color, l->text);
    }
}

void doc_clamp(const Doc *d, float vh, float *scroll)
{
    float max = d->h - vh;
    if (max < 0) max = 0;
    if (*scroll > max) *scroll = max;
    if (*scroll < 0) *scroll = 0;
}

void doc_ensure_visible(const Doc *d, int item, float vh, float *scroll)
{
    if (item < 0 || item >= d->nitems) return;
    const DocItem *it = &d->items[item];
    if (it->top < *scroll) {
        *scroll = it->top;
    } else if (it->bot > *scroll + vh) {
        float s = it->bot - vh;
        *scroll = (s > it->top) ? it->top : s; /* item plus grand que l'écran : on montre le haut */
    }
    doc_clamp(d, vh, scroll);
}

void doc_step(const Doc *d, int dir, float vh, int *sel, float *scroll)
{
    if (d->nitems == 0) {
        *scroll += dir * vh * 0.5f;
        doc_clamp(d, vh, scroll);
        return;
    }
    if (*sel < 0 || *sel >= d->nitems) *sel = 0;
    const DocItem *it = &d->items[*sel];
    const float step = vh * 0.6f;

    if (dir > 0) {
        float hidden = it->bot - (*scroll + vh);
        if (hidden > 1) *scroll += hidden < step ? hidden : step;
        else if (*sel < d->nitems - 1) { (*sel)++; doc_ensure_visible(d, *sel, vh, scroll); }
    } else {
        float hidden = *scroll - it->top;
        if (hidden > 1) *scroll -= hidden < step ? hidden : step;
        else if (*sel > 0) { (*sel)--; doc_ensure_visible(d, *sel, vh, scroll); }
    }
    doc_clamp(d, vh, scroll);
}

/* ------------------------------------------------------------------ */
/* Formes et widgets                                                  */

static inline u32 with_alpha(u32 c, u8 a)
{
    return (c & 0x00FFFFFFu) | ((u32)a << 24);
}

static void rrect_raw(float x, float y, float w, float h, float r, u32 c)
{
    if (w <= 0 || h <= 0) return;
    if (r * 2 > h) r = h / 2;
    if (r * 2 > w) r = w / 2;
    if (r < 1) { C2D_DrawRectSolid(x, y, 0.5f, w, h, c); return; }
    C2D_DrawRectSolid(x + r, y, 0.5f, w - 2 * r, h, c);
    C2D_DrawRectSolid(x, y + r, 0.5f, r, h - 2 * r, c);
    C2D_DrawRectSolid(x + w - r, y + r, 0.5f, r, h - 2 * r, c);
    C2D_DrawCircleSolid(x + r, y + r, 0.5f, r, c);
    C2D_DrawCircleSolid(x + w - r, y + r, 0.5f, r, c);
    C2D_DrawCircleSolid(x + r, y + h - r, 0.5f, r, c);
    C2D_DrawCircleSolid(x + w - r, y + h - r, 0.5f, r, c);
}

/* Rectangle arrondi selon le thème ; les panneaux (couleur des cartes) reçoivent le contour du thème */
void ui_rrect(float x, float y, float w, float h, float r, u32 c)
{
    r *= g_th.radius;
    if (g_th.border_w && c == g_th.card && w > 30 && h > 20) {
        float b = g_th.border_w;
        rrect_raw(x - b, y - b, w + 2 * b, h + 2 * b, r > 0 ? r + b : 0, g_th.border);
    }
    rrect_raw(x, y, w, h, r, c);
}

void ui_rrect_outline(float x, float y, float w, float h, float r, float t, u32 color, u32 inner)
{
    ui_rrect(x, y, w, h, r, color);
    ui_rrect(x + t, y + t, w - 2 * t, h - 2 * t, r - t > 1 ? r - t : 1, inner);
}

float ui_pill_width(const char *text, float scale)
{
    return ui_text_width(text, scale) + 12;
}

float ui_pill(float x, float y, const char *text, float scale, u32 bg, u32 fg)
{
    float w = ui_pill_width(text, scale);
    float h = ui_line_height(scale) + 2;
    ui_rrect(x, y, w, h, h / 2, bg);
    ui_text(x + 6, y + 1, scale, fg, text);
    return w;
}

void ui_spinner(float cx, float cy, float r, u32 color)
{
    const int N = 8;
    int head = (g_ui_frame / 4) % N;
    for (int i = 0; i < N; i++) {
        float a = (float)i / N * 6.2831853f;
        int age = (head - i + N) % N;
        u32 alpha = 255 - age * 28;
        u32 c = (color & 0x00FFFFFF) | (alpha << 24);
        float dr = r * 0.22f * (1.0f - age * 0.07f);
        C2D_DrawCircleSolid(cx + cosf(a) * r, cy + sinf(a) * r, 0.5f, dr, c);
    }
}

void ui_icon_up(float x, float y, float s, u32 c)
{
    /* flèche : triangle + tige */
    C2D_DrawTriangle(x + s / 2, y, c, x, y + s * 0.55f, c, x + s, y + s * 0.55f, c, 0.5f);
    C2D_DrawRectSolid(x + s * 0.32f, y + s * 0.5f, 0.5f, s * 0.36f, s * 0.5f, c);
}

void ui_icon_down(float x, float y, float s, u32 c)
{
    /* flèche vers le bas : tige + triangle */
    C2D_DrawRectSolid(x + s * 0.32f, y, 0.5f, s * 0.36f, s * 0.5f, c);
    C2D_DrawTriangle(x + s / 2, y + s, c, x, y + s * 0.45f, c, x + s, y + s * 0.45f, c, 0.5f);
}

void ui_icon_comment(float x, float y, float s, u32 c)
{
    ui_rrect(x, y, s, s * 0.72f, s * 0.2f, c);
    C2D_DrawTriangle(x + s * 0.2f, y + s * 0.6f, c, x + s * 0.5f, y + s * 0.6f, c,
                     x + s * 0.18f, y + s * 0.95f, c, 0.5f);
}

void ui_logo(float cx, float cy, float r)
{
    C2D_DrawCircleSolid(cx, cy, 0.5f, r, COL_ACCENT);
    /* visage */
    C2D_DrawEllipseSolid(cx - r * 0.62f, cy - r * 0.30f, 0.5f, r * 1.24f, r * 0.84f, COL_ONACC);
    C2D_DrawCircleSolid(cx - r * 0.25f, cy + r * 0.05f, 0.5f, r * 0.13f, COL_ACCENT);
    C2D_DrawCircleSolid(cx + r * 0.25f, cy + r * 0.05f, 0.5f, r * 0.13f, COL_ACCENT);
}

void ui_text_center(float cx, float y, float scale, u32 color, const char *s)
{
    ui_text(cx - ui_text_width(s, scale) / 2, y, scale, color, s);
}

/* ------------------------------------------------------------------ */
/* Tactile                                                            */

static bool s_t_held, s_t_prev, s_t_moved, s_t_tap;
static float s_t_x, s_t_y, s_t_px, s_t_py, s_t_sx, s_t_sy;

void ui_touch_update(void)
{
    touchPosition tp;
    s_t_prev = s_t_held;
    s_t_held = (hidKeysHeld() & KEY_TOUCH) != 0;
    s_t_tap = false;
    s_t_px = s_t_x;
    s_t_py = s_t_y;
    if (s_t_held) {
        hidTouchRead(&tp);
        s_t_x = tp.px;
        s_t_y = tp.py;
        if (!s_t_prev) {
            s_t_sx = s_t_px = s_t_x;
            s_t_sy = s_t_py = s_t_y;
            s_t_moved = false;
        }
        if (fabsf(s_t_x - s_t_sx) > 8 || fabsf(s_t_y - s_t_sy) > 8) s_t_moved = true;
    } else if (s_t_prev && !s_t_moved) {
        s_t_tap = true; /* position = dernière position connue */
    }
}

bool  ui_touch_down(void) { return s_t_held && !s_t_prev; }
bool  ui_touch_held(void) { return s_t_held; }
bool  ui_touch_tap(void)  { return s_t_tap; }
float ui_touch_x(void)    { return s_t_x; }
float ui_touch_y(void)    { return s_t_y; }
float ui_touch_dy(void)   { return (s_t_held && s_t_prev) ? s_t_y - s_t_py : 0; }
float ui_touch_dx(void)   { return (s_t_held && s_t_prev) ? s_t_x - s_t_px : 0; }

bool ui_button(float x, float y, float w, float h, const char *label, bool primary, bool enabled)
{
    bool inside = s_t_x >= x && s_t_x < x + w && s_t_y >= y && s_t_y < y + h;
    bool pressed = enabled && s_t_held && inside && !s_t_moved;
    u32 bg = !enabled ? COL_CARD : primary ? (pressed ? COL_ACCENT2 : COL_ACCENT)
                                           : (pressed ? COL_LINE : COL_CARD_HI);
    switch (g_th.sel) {
    case SEL_GLOW: { /* 3DS : bouton en relief (contour, reflet en haut, ombre en bas) */
        float r = 7 * g_th.radius;
        rrect_raw(x, y + 1, w, h, r, C2D_Color32(0, 0, 0, 0x30));
        rrect_raw(x, y, w, h, r, primary && enabled ? COL_ACCENT2 : g_th.border);
        rrect_raw(x + 1, y + 1, w - 2, h - 2, r > 1 ? r - 1 : 0, bg == COL_CARD_HI ? COL_CARD : bg);
        if (!pressed) C2D_DrawRectSolid(x + 3, y + 2, 0.5f, w - 6, h / 2 - 2, C2D_Color32(0xFF, 0xFF, 0xFF, 0x38));
        break;
    }
    case SEL_AERO: { /* Aero : bouton vitré (contour sombre, moitié haute claire, reflet) */
        float r = 4;
        u32 top = primary && enabled ? (pressed ? COL_ACCENT2 : COL_ACCENT) : (pressed ? COL_CARD_HI : COL_CARD);
        rrect_raw(x, y, w, h, r, enabled ? (primary ? COL_ACCENT2 : g_th.border) : COL_LINE);
        rrect_raw(x + 1, y + 1, w - 2, h - 2, r - 1, top);
        C2D_DrawRectangle(x + 2, y + h / 2, 0.5f, w - 4, h / 2 - 2, with_alpha(0, 0x00), with_alpha(0, 0x00),
                          with_alpha(0, 0x22), with_alpha(0, 0x22));
        if (!pressed) C2D_DrawRectSolid(x + 2, y + 2, 0.5f, w - 4, h / 2 - 2, with_alpha(0xFFFFFFFFu, 0x60));
        break;
    }
    case SEL_BOX: { /* rétro : case carrée à contour épais, couleurs inversées quand on appuie */
        float b = g_th.border_w ? g_th.border_w : 1;
        C2D_DrawRectSolid(x, y, 0.5f, w, h, enabled ? (primary ? COL_ACCENT : g_th.border) : COL_LINE);
        C2D_DrawRectSolid(x + b, y + b, 0.5f, w - 2 * b, h - 2 * b,
                          pressed ? COL_ACCENT : primary && enabled ? COL_ACCENT : COL_CARD);
        break;
    }
    default:
        rrect_raw(x, y, w, h, h / 2, bg);
        break;
    }
    float sc = 0.45f;
    float tw = ui_text_width(label, sc);
    if (tw > w - 8) { sc = 0.4f; tw = ui_text_width(label, sc); }
    ui_text(x + (w - tw) / 2, y + (h - ui_line_height(sc)) / 2, sc,
            !enabled ? COL_DIM : (primary || (pressed && g_th.sel == SEL_BOX)) ? COL_ONACC : COL_WHITE, label);
    return enabled && s_t_tap && inside;
}

/* ------------------------------------------------------------------ */
/* Notification                                                       */

static char s_toast[160];

void ui_toast(const char *msg)
{
    snprintf(s_toast, sizeof(s_toast), "%s", msg);
    s_toast_t = 150;
}

void ui_toast_for(const char *msg, int frames)
{
    snprintf(s_toast, sizeof(s_toast), "%s", msg);
    s_toast_t = frames < 30 ? 30 : frames;
}

void ui_draw_toast(float sw)
{
    if (s_toast_t <= 0) return;
    ui_layer(s_toast_depth);
    const float sc = 0.45f;
    float tw = ui_text_width(s_toast, sc);
    if (tw > sw - 40) tw = sw - 40;
    float w = tw + 24, h = ui_line_height(sc) + 10;
    float x = (sw - w) / 2, y = 240 - h - 10;
    if (s_toast_t < 15 && !s_reduce_motion) y += (15 - s_toast_t) * 3; /* glisse vers le bas en disparaissant */
    ui_rrect(x, y, w, h, h / 2, g_th.toast);
    ui_text(x + 12, y + 5, sc, COL_OVERLAY, s_toast);
    ui_layer(0);
}

/* ------------------------------------------------------------------ */

void doc_truncate(Doc *d, int max_lines)
{
    if (d->nlines <= max_lines || max_lines <= 0) return;
    for (int i = max_lines; i < d->nlines; i++) free(d->lines[i].text);
    d->nlines = max_lines;
    DocLine *l = &d->lines[max_lines - 1];
    size_t n = strlen(l->text);
    /* retire quelques caractères pour faire de la place au "…" */
    int cut = 0;
    while (n > 0 && cut < 3) {
        n--;
        while (n > 0 && ((unsigned char)l->text[n] & 0xC0) == 0x80) n--;
        cut++;
    }
    char *t = malloc(n + 4);
    if (!t) return;
    memcpy(t, l->text, n);
    memcpy(t + n, "\xE2\x80\xA6", 4);
    free(l->text);
    l->text = t;
    d->h = l->y + ui_line_height(l->scale);
}

/* ------------------------------------------------------------------ */
/* Thèmes : couleurs + aspect                                         */

#define RGB(r, g, b) ((u32)(r) | ((u32)(g) << 8) | ((u32)(b) << 16) | 0xFF000000u) /* = C2D_Color32, mais constant */
#define WHITE RGB(0xFF, 0xFF, 0xFF)

/* Aspect « standard » : coins arrondis, pas de contour, sélection par anneau, barres unies */
#define STD_LOOK .radius = 1.0f, .border_w = 0, .shadow = 0, .sel = SEL_RING, .bar_style = BAR_FLAT, .bg_style = BG_PLAIN

static const Theme THEMES_TAB[THEMES] = {
    [TH_DARK] = { .bg = RGB(0x0F, 0x10, 0x12), .bar = RGB(0x17, 0x18, 0x1B), .card = RGB(0x1C, 0x1D, 0x21),
                  .card_hi = RGB(0x26, 0x28, 0x2E), .line = RGB(0x2C, 0x2E, 0x34), .text = RGB(0xE6, 0xE8, 0xEB),
                  .strong = WHITE, .dim = RGB(0x8E, 0x93, 0x9A), .accent = RGB(0xFF, 0x45, 0x00),
                  .accent2 = RGB(0xFF, 0x7A, 0x3D), .link = RGB(0x4F, 0xBC, 0xFF), .green = RGB(0x46, 0xD1, 0x60),
                  .red = RGB(0xFF, 0x58, 0x5B), .yellow = RGB(0xFF, 0xD6, 0x35), .toast = RGB(0x33, 0x35, 0x3B),
                  .onacc = WHITE, .border = RGB(0x2C, 0x2E, 0x34), .bar2 = RGB(0x17, 0x18, 0x1B), STD_LOOK },
    [TH_LIGHT] = { .bg = RGB(0xEE, 0xF0, 0xF3), .bar = WHITE, .card = WHITE, .card_hi = RGB(0xE4, 0xEA, 0xF2),
                   .line = RGB(0xD3, 0xD7, 0xDD), .text = RGB(0x24, 0x28, 0x2E), .strong = RGB(0x0B, 0x0C, 0x0E),
                   .dim = RGB(0x6A, 0x71, 0x7A), .accent = RGB(0xFF, 0x45, 0x00), .accent2 = RGB(0xD9, 0x48, 0x0F),
                   .link = RGB(0x0A, 0x66, 0xC2), .green = RGB(0x1F, 0x9D, 0x3A), .red = RGB(0xD9, 0x30, 0x35),
                   .yellow = RGB(0x9A, 0x6E, 0x00), .toast = RGB(0x30, 0x33, 0x38), .onacc = WHITE,
                   .border = RGB(0xD3, 0xD7, 0xDD), .bar2 = WHITE, STD_LOOK },
    [TH_BLACK] = { .bg = RGB(0x00, 0x00, 0x00), .bar = RGB(0x0A, 0x0A, 0x0A), .card = RGB(0x11, 0x11, 0x11),
                   .card_hi = RGB(0x1E, 0x1E, 0x1E), .line = RGB(0x26, 0x26, 0x26), .text = RGB(0xE6, 0xE6, 0xE6),
                   .strong = WHITE, .dim = RGB(0x8A, 0x8A, 0x8A), .accent = RGB(0xFF, 0x45, 0x00),
                   .accent2 = RGB(0xFF, 0x7A, 0x3D), .link = RGB(0x4F, 0xBC, 0xFF), .green = RGB(0x46, 0xD1, 0x60),
                   .red = RGB(0xFF, 0x58, 0x5B), .yellow = RGB(0xFF, 0xD6, 0x35), .toast = RGB(0x2A, 0x2A, 0x2A),
                   .onacc = WHITE, .border = RGB(0x26, 0x26, 0x26), .bar2 = RGB(0x0A, 0x0A, 0x0A), STD_LOOK },
    [TH_NAVY] = { .bg = RGB(0x0D, 0x14, 0x21), .bar = RGB(0x13, 0x1C, 0x2E), .card = RGB(0x17, 0x22, 0x38),
                  .card_hi = RGB(0x21, 0x30, 0x50), .line = RGB(0x2A, 0x3A, 0x5C), .text = RGB(0xDC, 0xE6, 0xF5),
                  .strong = WHITE, .dim = RGB(0x87, 0x96, 0xB0), .accent = RGB(0x4F, 0x8C, 0xFF),
                  .accent2 = RGB(0x7F, 0xB0, 0xFF), .link = RGB(0x6C, 0xC7, 0xFF), .green = RGB(0x46, 0xD1, 0x60),
                  .red = RGB(0xFF, 0x58, 0x5B), .yellow = RGB(0xFF, 0xD6, 0x35), .toast = RGB(0x2A, 0x36, 0x52),
                  .onacc = WHITE, .border = RGB(0x2A, 0x3A, 0x5C), .bar2 = RGB(0x13, 0x1C, 0x2E), STD_LOOK },
    /* Menu HOME de la 3DS : fond gris rayé, panneaux blancs bordés avec ombre, halo autour de la
     * sélection, barres brillantes en dégradé, boutons en relief. Une variante par couleur de console :
     * accent, accent foncé, fond de la sélection. */
#define HOME_LOOK(acc, acc2, sel_bg)                                                                           \
    { .bg = RGB(0xE2, 0xE2, 0xE2), .pattern = RGB(0xD7, 0xD7, 0xD7), .bar = WHITE, .bar2 = RGB(0xDC, 0xDC, 0xDC), \
      .card = WHITE, .card_hi = sel_bg, .line = RGB(0xC4, 0xC4, 0xC4), .text = RGB(0x3C, 0x3C, 0x3C),            \
      .strong = RGB(0x1E, 0x1E, 0x1E), .dim = RGB(0x7C, 0x7C, 0x7C), .accent = acc, .accent2 = acc2,             \
      .link = RGB(0x16, 0x78, 0xC8), .green = RGB(0x36, 0xA8, 0x32), .red = RGB(0xC8, 0x2A, 0x24),               \
      .yellow = RGB(0x9A, 0x6E, 0x00), .toast = RGB(0x46, 0x46, 0x46), .onacc = WHITE,                           \
      .border = RGB(0xC0, 0xC0, 0xC0), .radius = 0.75f, .border_w = 1, .shadow = 2,                             \
      .sel = SEL_GLOW, .bar_style = BAR_GLOSS, .bg_style = BG_STRIPES }
    [TH_3DS]        = HOME_LOOK(RGB(0x12, 0x8A, 0xD0), RGB(0x0E, 0x70, 0xB4), RGB(0xDD, 0xF3, 0xFE)), /* bleu cobalt */
    [TH_3DS_RED]    = HOME_LOOK(RGB(0xD0, 0x1F, 0x2E), RGB(0xA8, 0x14, 0x22), RGB(0xFC, 0xE4, 0xE4)), /* rouge flamme */
    [TH_3DS_AQUA]   = HOME_LOOK(RGB(0x00, 0x8C, 0xA8), RGB(0x00, 0x70, 0x88), RGB(0xD6, 0xF4, 0xF8)), /* bleu aqua */
    [TH_3DS_PINK]   = HOME_LOOK(RGB(0xD0, 0x3C, 0x7E), RGB(0xA8, 0x2C, 0x64), RGB(0xFC, 0xE4, 0xEF)), /* rose corail */
    [TH_3DS_PURPLE] = HOME_LOOK(RGB(0x6E, 0x40, 0xAA), RGB(0x56, 0x30, 0x88), RGB(0xEC, 0xE2, 0xF8)), /* violet minuit */
    [TH_3DS_GREEN]  = HOME_LOOK(RGB(0x2E, 0x8A, 0x2A), RGB(0x22, 0x6E, 0x20), RGB(0xE0, 0xF4, 0xDC)), /* vert lime */
    [TH_3DS_WHITE]  = HOME_LOOK(RGB(0x5A, 0x6E, 0x84), RGB(0x46, 0x58, 0x6C), RGB(0xE8, 0xEE, 0xF4)), /* blanc glacier */
    /* Noir cosmos : même aspect, version sombre */
    [TH_3DS_BLACK] = { .bg = RGB(0x2A, 0x2B, 0x2E), .pattern = RGB(0x24, 0x25, 0x28), .bar = RGB(0x4A, 0x4C, 0x52),
                       .bar2 = RGB(0x2E, 0x30, 0x34), .card = RGB(0x3A, 0x3C, 0x41), .card_hi = RGB(0x24, 0x3E, 0x52),
                       .line = RGB(0x55, 0x58, 0x5F), .text = RGB(0xE4, 0xE6, 0xEA), .strong = WHITE,
                       .dim = RGB(0xA0, 0xA4, 0xAC), .accent = RGB(0x3C, 0xB4, 0xF0), .accent2 = RGB(0x6C, 0xC8, 0xF6),
                       .link = RGB(0x6C, 0xC8, 0xF6), .green = RGB(0x5C, 0xD0, 0x5A), .red = RGB(0xFF, 0x6A, 0x5E),
                       .yellow = RGB(0xFF, 0xD0, 0x40), .toast = RGB(0x1C, 0x1D, 0x20), .onacc = RGB(0x08, 0x1E, 0x2C),
                       .border = RGB(0x1C, 0x1D, 0x20), .radius = 0.75f, .border_w = 1, .shadow = 2,
                       .sel = SEL_GLOW, .bar_style = BAR_GLOSS, .bg_style = BG_STRIPES },
    /* Aero (Windows Vista / 7) : fond dégradé ciel avec reflets, barres en verre, cartes lumineuses à
     * contour bleuté, sélection en dégradé bleu, boutons vitrés */
    [TH_AERO] = { .bg = RGB(0xB9, 0xD8, 0xF2), .bg2 = RGB(0xEC, 0xF5, 0xFC), .pattern = 0, .bar = RGB(0xE8, 0xF2, 0xFB),
                  .bar2 = RGB(0xA9, 0xCB, 0xEA), .card = RGB(0xFB, 0xFD, 0xFF), .card_hi = RGB(0xD9, 0xEB, 0xFB),
                  .line = RGB(0xA8, 0xC4, 0xE0), .text = RGB(0x1E, 0x2E, 0x42), .strong = RGB(0x0A, 0x16, 0x26),
                  .dim = RGB(0x4E, 0x62, 0x7A), .accent = RGB(0x1C, 0x6E, 0xC4), .accent2 = RGB(0x15, 0x5A, 0xA4),
                  .link = RGB(0x0A, 0x5C, 0xB8), .green = RGB(0x1E, 0x8A, 0x32), .red = RGB(0xC8, 0x24, 0x24),
                  .yellow = RGB(0x8A, 0x64, 0x00), .toast = RGB(0x1E, 0x3A, 0x5C), .onacc = WHITE,
                  .border = RGB(0x7D, 0xA2, 0xCE), .radius = 0.45f, .border_w = 1, .shadow = 2,
                  .sel = SEL_AERO, .bar_style = BAR_GLASS, .bg_style = BG_AERO },
    [TH_AERO_DARK] = { .bg = RGB(0x0A, 0x1C, 0x34), .bg2 = RGB(0x1E, 0x44, 0x6E), .pattern = 0, .bar = RGB(0x4A, 0x6E, 0x96),
                       .bar2 = RGB(0x14, 0x2C, 0x4C), .card = RGB(0x17, 0x2E, 0x4C), .card_hi = RGB(0x22, 0x4C, 0x7C),
                       .line = RGB(0x34, 0x58, 0x84), .text = RGB(0xE0, 0xEC, 0xF8), .strong = WHITE,
                       .dim = RGB(0x9C, 0xB4, 0xCE), .accent = RGB(0x4C, 0xA8, 0xF0), .accent2 = RGB(0x80, 0xC4, 0xF6),
                       .link = RGB(0x80, 0xCC, 0xFF), .green = RGB(0x5C, 0xD0, 0x6A), .red = RGB(0xFF, 0x6E, 0x6E),
                       .yellow = RGB(0xFF, 0xD6, 0x50), .toast = RGB(0x0A, 0x16, 0x28), .onacc = RGB(0x06, 0x14, 0x26),
                       .border = RGB(0x4E, 0x7A, 0xAE), .radius = 0.45f, .border_w = 1, .shadow = 2,
                       .sel = SEL_AERO, .bar_style = BAR_GLASS, .bg_style = BG_AERO },
    /* Menu Paramètres de la 3DS : fond gris bleuté pointillé, listes en cases blanches bien bordées,
     * coins peu arrondis, barres grises brillantes, sélection verte */
    [TH_3DS_SET] = { .bg = RGB(0xD5, 0xDB, 0xE3), .pattern = RGB(0xC3, 0xCB, 0xD6), .bar = RGB(0xFA, 0xFB, 0xFC),
                     .bar2 = RGB(0xC9, 0xD0, 0xDA), .card = RGB(0xFB, 0xFC, 0xFD), .card_hi = RGB(0xDF, 0xF5, 0xEA),
                     .line = RGB(0xB4, 0xBD, 0xC9), .text = RGB(0x33, 0x3A, 0x44), .strong = RGB(0x15, 0x1A, 0x20),
                     .dim = RGB(0x6E, 0x77, 0x84), .accent = RGB(0x1B, 0x8A, 0x5A), .accent2 = RGB(0x14, 0x6E, 0x48),
                     .link = RGB(0x16, 0x6E, 0xC0), .green = RGB(0x2E, 0x9A, 0x3C), .red = RGB(0xCC, 0x33, 0x33),
                     .yellow = RGB(0x8A, 0x64, 0x00), .toast = RGB(0x3C, 0x44, 0x50), .onacc = WHITE,
                     .border = RGB(0xA3, 0xAE, 0xBC), .radius = 0.4f, .border_w = 1, .shadow = 1,
                     .sel = SEL_GLOW, .bar_style = BAR_GLOSS, .bg_style = BG_DOTS },
    /* Rétro Game Boy : 4 teintes de vert, coins carrés, cases à double contour, sélection par cadre
     * clignotant, lignes d'écran */
    [TH_GB] = { .bg = RGB(0x9B, 0xBC, 0x0F), .pattern = RGB(0x93, 0xB3, 0x0E), .bar = RGB(0x8B, 0xAC, 0x0F),
                .bar2 = RGB(0x8B, 0xAC, 0x0F), .card = RGB(0x9B, 0xBC, 0x0F), .card_hi = RGB(0x8B, 0xAC, 0x0F),
                .line = RGB(0x30, 0x62, 0x30), .text = RGB(0x0F, 0x38, 0x0F), .strong = RGB(0x0F, 0x38, 0x0F),
                .dim = RGB(0x30, 0x62, 0x30), .accent = RGB(0x0F, 0x38, 0x0F), .accent2 = RGB(0x30, 0x62, 0x30),
                .link = RGB(0x30, 0x62, 0x30), .green = RGB(0x30, 0x62, 0x30), .red = RGB(0x0F, 0x38, 0x0F),
                .yellow = RGB(0x30, 0x62, 0x30), .toast = RGB(0x0F, 0x38, 0x0F), .onacc = RGB(0x9B, 0xBC, 0x0F),
                .border = RGB(0x30, 0x62, 0x30), .radius = 0, .border_w = 2, .shadow = 0,
                .sel = SEL_BOX, .bar_style = BAR_RETRO, .bg_style = BG_SCAN },
    /* Rétro terminal : vert phosphore sur noir, lignes CRT, cadres fins */
    [TH_TERM] = { .bg = RGB(0x00, 0x00, 0x00), .pattern = RGB(0x00, 0x14, 0x06), .bar = RGB(0x00, 0x12, 0x06),
                  .bar2 = RGB(0x00, 0x12, 0x06), .card = RGB(0x00, 0x06, 0x02), .card_hi = RGB(0x00, 0x2A, 0x10),
                  .line = RGB(0x0F, 0x5F, 0x2A), .text = RGB(0x33, 0xFF, 0x66), .strong = RGB(0x8C, 0xFF, 0xAA),
                  .dim = RGB(0x1E, 0x9E, 0x46), .accent = RGB(0x33, 0xFF, 0x66), .accent2 = RGB(0x22, 0xCC, 0x55),
                  .link = RGB(0x66, 0xFF, 0xCC), .green = RGB(0x33, 0xFF, 0x66), .red = RGB(0xFF, 0x55, 0x44),
                  .yellow = RGB(0xFF, 0xDD, 0x33), .toast = RGB(0x0A, 0x3A, 0x18), .onacc = RGB(0x00, 0x12, 0x06),
                  .border = RGB(0x1E, 0x9E, 0x46), .radius = 0, .border_w = 1, .shadow = 0,
                  .sel = SEL_BOX, .bar_style = BAR_RETRO, .bg_style = BG_SCAN },
};

Theme g_th;

static Theme s_base;            /* thème choisi, avant les réglages d'accessibilité (exporté tel quel) */
static char s_theme_font[48];    /* police demandée par le thème ("" : celle du système) */
static bool theme_load_file(int i);

void ui_set_theme(int t)
{
    if (t < 0 || t >= ui_theme_count()) t = TH_DARK;
    s_theme_mul = 1.0f;
    s_theme_font[0] = '\0';
    if (t >= THEMES && theme_load_file(t - THEMES)) {
        g_th = s_base;
    } else {
        if (t >= THEMES) t = TH_DARK;
        g_th = s_base = THEMES_TAB[t];
        if (t == TH_GB || t == TH_TERM) snprintf(s_theme_font, sizeof(s_theme_font), "pixel");
    }
    s_mul = s_user_mul * s_theme_mul;
}

static const struct { const char *key, *fr, *en; } THEME_INFO[THEMES] = {
    [TH_DARK]       = { "dark",         "Standard sombre",            "Standard dark" },
    [TH_LIGHT]      = { "light",        "Standard clair",             "Standard light" },
    [TH_BLACK]      = { "black",        "Standard noir",              "Standard black" },
    [TH_NAVY]       = { "navy",         "Standard nuit bleue",        "Standard midnight" },
    [TH_3DS]        = { "3ds",          "3DS HOME bleu cobalt",       "3DS HOME cobalt blue" },
    [TH_3DS_RED]    = { "3ds_red",      "3DS HOME rouge flamme",      "3DS HOME flame red" },
    [TH_3DS_AQUA]   = { "3ds_aqua",     "3DS HOME bleu aqua",         "3DS HOME aqua blue" },
    [TH_3DS_PINK]   = { "3ds_pink",     "3DS HOME rose corail",       "3DS HOME coral pink" },
    [TH_3DS_PURPLE] = { "3ds_purple",   "3DS HOME violet minuit",     "3DS HOME midnight purple" },
    [TH_3DS_GREEN]  = { "3ds_green",    "3DS HOME vert lime",         "3DS HOME lime green" },
    [TH_3DS_WHITE]  = { "3ds_white",    "3DS HOME blanc glacier",     "3DS HOME ice white" },
    [TH_3DS_BLACK]  = { "3ds_black",    "3DS HOME noir cosmos",       "3DS HOME cosmos black" },
    [TH_3DS_SET]    = { "3ds_settings", "3DS Paramètres",             "3DS System Settings" },
    [TH_AERO]       = { "aero",         "Aero",                       "Aero" },
    [TH_AERO_DARK]  = { "aero_dark",    "Aero nuit",                  "Aero night" },
    [TH_GB]         = { "retro_gb",     "Rétro Game Boy",             "Retro Game Boy" },
    [TH_TERM]       = { "retro_term",   "Rétro terminal",             "Retro terminal" },
};

const char *ui_theme_name(int t, int fr)
{
    if (t >= THEMES && t < ui_theme_count()) return ui_custom_theme_name(t - THEMES);
    if (t < 0 || t >= THEMES) t = TH_DARK;
    return fr ? THEME_INFO[t].fr : THEME_INFO[t].en;
}

/* ------------------------------------------------------------------ */
/* Thèmes personnalisés : sdmc:/3ds/reddit3ds/themes/<nom>.ini                                         */

#define MAX_CUSTOM 24
static char s_custom[MAX_CUSTOM][40];
static int s_ncustom;

int ui_theme_count(void) { return THEMES + s_ncustom; }

const char *ui_custom_theme_name(int i)
{
    return (i >= 0 && i < s_ncustom) ? s_custom[i] : "?";
}

int ui_theme_find(const char *key)
{
    if (!strncmp(key, "file:", 5)) {
        for (int i = 0; i < s_ncustom; i++)
            if (!strcmp(s_custom[i], key + 5)) return THEMES + i;
        return -1;
    }
    for (int t = 0; t < THEMES; t++)
        if (!strcmp(key, THEME_INFO[t].key)) return t;
    return -1;
}

const char *ui_theme_key_ex(int t)
{
    static char k[48];
    if (t >= THEMES && t < ui_theme_count()) {
        snprintf(k, sizeof(k), "file:%s", s_custom[t - THEMES]);
        return k;
    }
    return ui_theme_key(t);
}

static const char *SEL_NAMES[] = { "ring", "glow", "box", "aero" };
static const char *BAR_NAMES[] = { "flat", "gloss", "retro", "glass" };
static const char *BG_NAMES[] = { "plain", "stripes", "dots", "scanlines", "aero" };

static const struct { const char *key; size_t off; } COLOR_KEYS[] = {
    { "background", offsetof(Theme, bg) },       { "background_bottom", offsetof(Theme, bg2) },
    { "bar", offsetof(Theme, bar) },             { "bar_bottom", offsetof(Theme, bar2) },
    { "card", offsetof(Theme, card) },           { "card_selected", offsetof(Theme, card_hi) },
    { "line", offsetof(Theme, line) },           { "border", offsetof(Theme, border) },
    { "text", offsetof(Theme, text) },           { "title", offsetof(Theme, strong) },
    { "text_dim", offsetof(Theme, dim) },        { "accent", offsetof(Theme, accent) },
    { "accent2", offsetof(Theme, accent2) },     { "on_accent", offsetof(Theme, onacc) },
    { "link", offsetof(Theme, link) },           { "green", offsetof(Theme, green) },
    { "red", offsetof(Theme, red) },             { "yellow", offsetof(Theme, yellow) },
    { "toast", offsetof(Theme, toast) },         { "pattern", offsetof(Theme, pattern) },
};

static int name_index(const char *v, const char *const *names, int n, int def)
{
    for (int i = 0; i < n; i++)
        if (!strcasecmp(v, names[i])) return i;
    return def;
}

/* "#RRGGBB" ou "#RRGGBBAA" (le # est facultatif) */
static bool parse_color(const char *v, u32 *out)
{
    if (*v == '#') v++;
    size_t n = strspn(v, "0123456789abcdefABCDEF");
    if (n != 6 && n != 8) return false;
    unsigned long x = strtoul(v, NULL, 16);
    unsigned r, g, b, a = 0xFF;
    if (n == 8) { r = (x >> 24) & 0xFF; g = (x >> 16) & 0xFF; b = (x >> 8) & 0xFF; a = x & 0xFF; }
    else { r = (x >> 16) & 0xFF; g = (x >> 8) & 0xFF; b = x & 0xFF; }
    *out = r | g << 8 | b << 16 | (u32)a << 24;
    return true;
}

static bool theme_load_file(int i)
{
    if (i < 0 || i >= s_ncustom) return false;
    char path[128];
    snprintf(path, sizeof(path), UI_THEME_DIR "/%s.ini", s_custom[i]);
    FILE *f = fopen(path, "r");
    if (!f) return false;
    s_base = THEMES_TAB[TH_DARK];
    char line[200];
    while (fgets(line, sizeof(line), f)) {
        line[strcspn(line, "\r\n")] = '\0';
        char *eq = strchr(line, '=');
        if (!eq || line[0] == '#' || line[0] == ';') continue;
        *eq = '\0';
        char *k = line, *v = eq + 1;
        while (*k == ' ') k++;
        for (char *e = k + strlen(k); e > k && e[-1] == ' '; ) *--e = '\0';
        while (*v == ' ') v++;
        for (char *e = v + strlen(v); e > v && (e[-1] == ' ' || e[-1] == '\t'); ) *--e = '\0';
        char *hash = strstr(v, " #"); /* commentaire en fin de ligne */
        if (hash) { *hash = '\0'; for (char *e = v + strlen(v); e > v && e[-1] == ' '; ) *--e = '\0'; }
        if (!strcmp(k, "base")) { /* point de départ : un thème intégré, puis les lignes suivantes le modifient */
            for (int t = 0; t < THEMES; t++)
                if (!strcmp(v, THEME_INFO[t].key)) s_base = THEMES_TAB[t];
            continue;
        }
        bool done = false;
        for (size_t c = 0; c < sizeof(COLOR_KEYS) / sizeof(COLOR_KEYS[0]); c++)
            if (!strcmp(k, COLOR_KEYS[c].key)) {
                parse_color(v, (u32 *)((u8 *)&s_base + COLOR_KEYS[c].off));
                done = true;
            }
        if (done) continue;
        if (!strcmp(k, "corners")) s_base.radius = strtof(v, NULL) < 0 ? 0 : strtof(v, NULL) > 3 ? 3 : strtof(v, NULL);
        else if (!strcmp(k, "border_width")) s_base.border_w = (u8)(atoi(v) < 0 ? 0 : atoi(v) > 4 ? 4 : atoi(v));
        else if (!strcmp(k, "shadow")) s_base.shadow = (u8)(atoi(v) < 0 ? 0 : atoi(v) > 8 ? 8 : atoi(v));
        else if (!strcmp(k, "selection")) s_base.sel = (u8)name_index(v, SEL_NAMES, 4, s_base.sel);
        else if (!strcmp(k, "bars")) s_base.bar_style = (u8)name_index(v, BAR_NAMES, 4, s_base.bar_style);
        else if (!strcmp(k, "background_style")) s_base.bg_style = (u8)name_index(v, BG_NAMES, 5, s_base.bg_style);
        else if (!strcmp(k, "font")) snprintf(s_theme_font, sizeof(s_theme_font), "%s", strcmp(v, "system") ? v : "");
        else if (!strcmp(k, "text_size")) {
            float m = strtof(v, NULL);
            s_theme_mul = m < 0.7f ? 0.7f : m > 1.4f ? 1.4f : m;
        }
    }
    fclose(f);
    return true;
}

static void hexcol(FILE *f, const char *key, u32 c, const char *comment)
{
    fprintf(f, "%-18s= #%02X%02X%02X", key, (unsigned)(c & 0xFF), (unsigned)((c >> 8) & 0xFF), (unsigned)((c >> 16) & 0xFF));
    if ((c >> 24) != 0xFF) fprintf(f, "%02X", (unsigned)(c >> 24));
    fprintf(f, "%s%s\n", comment ? "   # " : "", comment ? comment : "");
}

static const char THEME_HELP[] =
    "# Thème Red3D. Modifie les valeurs, enregistre, puis choisis le thème dans Paramètres > Affichage > Thème\n"
    "# (le fichier est relu à chaque fois). Couleurs : #RRGGBB ou #RRGGBBAA (AA = opacité). Lignes absentes :\n"
    "# valeur du thème « base ». Police : system, atkinson, dys, pixel, ou un fichier .bcfnt du dossier\n"
    "# sdmc:/3ds/reddit3ds/polices (écrire son nom, ex. font=ma_police.bcfnt).\n";

bool ui_theme_export(const char *name)
{
    mkdir("sdmc:/3ds", 0777);
    mkdir("sdmc:/3ds/reddit3ds", 0777);
    mkdir(UI_THEME_DIR, 0777);
    char path[128];
    snprintf(path, sizeof(path), UI_THEME_DIR "/%.80s.ini", name);
    FILE *f = fopen(path, "w");
    if (!f) return false;
    const Theme *t = &s_base;
    fputs(THEME_HELP, f);
    fprintf(f, "\n# Police (system, atkinson, dys, pixel, ou fichier.bcfnt) et taille du texte (0.7 à 1.4)\n");
    fprintf(f, "font              = %s\ntext_size         = %.2f\n", s_theme_font[0] ? s_theme_font : "system", s_theme_mul);
    fprintf(f, "\n# Forme : arrondis (0 = coins carrés, 1 = normal, 3 max), contour (0-4 px), ombre (0-8 px)\n");
    fprintf(f, "corners           = %.2f\nborder_width      = %d\nshadow            = %d\n", t->radius, t->border_w, t->shadow);
    fprintf(f, "# Sélection : ring, glow, box, aero ; barres : flat, gloss, retro, glass\n");
    fprintf(f, "# Fond : plain, stripes, dots, scanlines, aero\n");
    fprintf(f, "selection         = %s\nbars              = %s\nbackground_style  = %s\n", SEL_NAMES[t->sel % 4],
            BAR_NAMES[t->bar_style % 4], BG_NAMES[t->bg_style % 5]);
    fprintf(f, "\n# Couleurs\n");
    for (size_t c = 0; c < sizeof(COLOR_KEYS) / sizeof(COLOR_KEYS[0]); c++)
        hexcol(f, COLOR_KEYS[c].key, *(const u32 *)((const u8 *)t + COLOR_KEYS[c].off), NULL);
    fclose(f);
    ui_themes_scan();
    return true;
}

static int cmp_names(const void *a, const void *b) { return strcasecmp((const char *)a, (const char *)b); }

void ui_themes_scan(void)
{
    s_ncustom = 0;
    DIR *d = opendir(UI_THEME_DIR);
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d)) && s_ncustom < MAX_CUSTOM) {
        size_t l = strlen(e->d_name);
        if (l < 5 || l - 4 >= sizeof(s_custom[0]) || strcasecmp(e->d_name + l - 4, ".ini")) continue;
        snprintf(s_custom[s_ncustom], sizeof(s_custom[0]), "%.*s", (int)(l - 4), e->d_name);
        s_ncustom++;
    }
    closedir(d);
    qsort(s_custom, (size_t)s_ncustom, sizeof(s_custom[0]), cmp_names);
}

const char *ui_theme_font(void) { return s_theme_font; }

/* ------------------------------------------------------------------ */
/* Polices : système, intégrées (romfs:/polices) et celles de sdmc:/3ds/reddit3ds/polices (.bcfnt)     */

#define MAX_FONTS 20
static struct { char key[48], name[48], path[128]; } s_fonts[MAX_FONTS];
static int s_nfonts;
static char s_font_key[48] = "system";

void ui_fonts_scan(void)
{
    static const struct { const char *key, *name, *file; } BUILTIN[] = {
        { "atkinson", "Atkinson Hyperlegible", "romfs:/polices/atkinson.bcfnt" },
        { "dys", "Dys (dyslexie)", "romfs:/polices/dys.bcfnt" },
        { "pixel", "Pixel (rétro)", "romfs:/polices/pixel.bcfnt" },
    };
    s_nfonts = 0;
    snprintf(s_fonts[0].key, sizeof(s_fonts[0].key), "system");
    snprintf(s_fonts[0].name, sizeof(s_fonts[0].name), "Système");
    s_fonts[0].path[0] = '\0';
    s_nfonts = 1;
    for (size_t i = 0; i < sizeof(BUILTIN) / sizeof(BUILTIN[0]); i++) {
        FILE *f = fopen(BUILTIN[i].file, "rb");
        if (!f) continue;
        fclose(f);
        snprintf(s_fonts[s_nfonts].key, sizeof(s_fonts[0].key), "%s", BUILTIN[i].key);
        snprintf(s_fonts[s_nfonts].name, sizeof(s_fonts[0].name), "%s", BUILTIN[i].name);
        snprintf(s_fonts[s_nfonts].path, sizeof(s_fonts[0].path), "%s", BUILTIN[i].file);
        s_nfonts++;
    }
    DIR *d = opendir(UI_FONT_DIR);
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d)) && s_nfonts < MAX_FONTS) {
        size_t l = strlen(e->d_name);
        if (l < 7 || l >= 40 || strcasecmp(e->d_name + l - 6, ".bcfnt")) continue;
        snprintf(s_fonts[s_nfonts].key, sizeof(s_fonts[0].key), "%.39s", e->d_name);
        snprintf(s_fonts[s_nfonts].name, sizeof(s_fonts[0].name), "%.*s", (int)(l - 6), e->d_name);
        snprintf(s_fonts[s_nfonts].path, sizeof(s_fonts[0].path), UI_FONT_DIR "/%.39s", e->d_name);
        s_nfonts++;
    }
    closedir(d);
}

int ui_font_count(void) { return s_nfonts; }
const char *ui_font_key(int i) { return (i >= 0 && i < s_nfonts) ? s_fonts[i].key : "system"; }
const char *ui_font_name(int i) { return (i >= 0 && i < s_nfonts) ? s_fonts[i].name : "?"; }

int ui_font_find(const char *key)
{
    for (int i = 0; i < s_nfonts; i++)
        if (!strcasecmp(s_fonts[i].key, key)) return i;
    return -1;
}

static void measure_ascii(void)
{
    for (u32 c = 0; c < 128; c++)
        s_ascii_adv[c] = (c < 32) ? 0.0f : glyph_adv_raw(c);
}

bool ui_set_font(const char *key)
{
    int i = key && *key ? ui_font_find(key) : 0;
    if (i < 0) i = 0;
    if (!strcmp(s_font_key, s_fonts[i].key) && (i == 0) == (s_font == NULL)) return true;
    if (s_font) { C2D_FontFree(s_font); s_font = NULL; }
    s_font_k = 1.0f;
    s_font_dy = 0;
    s_font_alter = -1;
    snprintf(s_font_key, sizeof(s_font_key), "%.47s", s_fonts[i].key);
    bool ok = true;
    if (s_fonts[i].path[0]) {
        s_font = C2D_FontLoad(s_fonts[i].path);
        if (s_font) {
            FINF_s *sys = C2D_FontGetInfo(NULL), *fi = C2D_FontGetInfo(s_font);
            if (fi && sys && fi->lineFeed) {
                s_font_k = (float)sys->lineFeed / fi->lineFeed; /* même hauteur de ligne que la police système */
                s_font_dy = sys->ascent - fi->ascent * s_font_k; /* lignes de base alignées */
                s_font_alter = fi->alterCharIndex;
            }
        } else {
            ok = false;
            snprintf(s_font_key, sizeof(s_font_key), "system");
        }
    }
    measure_ascii();
    return ok;
}

const char *ui_theme_key(int t)
{
    return (t >= 0 && t < THEMES) ? THEME_INFO[t].key : "dark";
}

void ui_screen_begin(C3D_RenderTarget *t, float w)
{
    C2D_TargetClear(t, COL_BG);
    C2D_SceneBegin(t);
    ui_layer(s_bg_depth); /* motif du fond en retrait */
    u32 c = g_th.pattern;
    switch (g_th.bg_style) {
    case BG_STRIPES: /* rayures horizontales du menu HOME */
        for (float y = 0; y < 240; y += 8) C2D_DrawRectSolid(0, y, 0.1f, w, 4, c);
        break;
    case BG_DOTS: /* trame de points */
        for (float y = 6; y < 240; y += 14)
            for (float x = ((int)y / 14 % 2) ? 13 : 6; x < w; x += 14) C2D_DrawRectSolid(x, y, 0.1f, 2, 2, c);
        break;
    case BG_SCAN: /* lignes d'écran cathodique */
        for (float y = 0; y < 240; y += 3) C2D_DrawRectSolid(0, y, 0.1f, w, 1, c);
        break;
    case BG_AERO: { /* dégradé vertical + deux reflets lumineux en diagonale */
        C2D_DrawRectangle(0, 0, 0.1f, w, 240, COL_BG, COL_BG, g_th.bg2, g_th.bg2);
        u32 l1 = C2D_Color32(0xFF, 0xFF, 0xFF, 0x22), l0 = C2D_Color32(0xFF, 0xFF, 0xFF, 0x00);
        C2D_DrawTriangle(w * 0.15f, 0, l1, w * 0.55f, 0, l1, -w * 0.15f, 240, l0, 0.1f);
        C2D_DrawTriangle(w * 0.62f, 0, l1, w * 0.78f, 0, l1, w * 0.40f, 240, l0, 0.1f);
        break;
    }
    default:
        break;
    }
    ui_layer(0);
}

void ui_card(float x, float y, float w, float h, float r, bool sel)
{
    /* l'élément sélectionné (carte ET texte dessiné ensuite) sort de l'écran ; remis à 0 par la carte suivante */
    ui_layer(sel ? s_sel_depth : 0);
    switch (g_th.sel) {
    case SEL_GLOW: /* 3DS : ombre douce, contour fin, halo autour de la sélection */
        if (g_th.shadow) rrect_raw(x + 1, y + g_th.shadow, w, h, r * g_th.radius, C2D_Color32(0, 0, 0, 0x28));
        if (sel) {
            rrect_raw(x - 4, y - 4, w + 8, h + 8, (r + 4) * g_th.radius, with_alpha(COL_ACCENT, 0x50));
            rrect_raw(x - 2, y - 2, w + 4, h + 4, (r + 2) * g_th.radius, COL_ACCENT);
        } else if (g_th.border_w) {
            rrect_raw(x - 1, y - 1, w + 2, h + 2, (r + 1) * g_th.radius, g_th.border);
        }
        rrect_raw(x, y, w, h, r * g_th.radius, sel ? COL_CARD_HI : COL_CARD);
        /* reflet en haut de la carte */
        C2D_DrawRectSolid(x + r * g_th.radius, y + 1, 0.5f, w - 2 * r * g_th.radius, 1, with_alpha(0xFFFFFFFFu, 0xA0));
        break;
    case SEL_BOX: { /* rétro : cadre carré, double contour, coins clignotants sur la sélection */
        float b = g_th.border_w ? g_th.border_w : 1;
        C2D_DrawRectSolid(x, y, 0.5f, w, h, sel ? COL_ACCENT : g_th.border);
        C2D_DrawRectSolid(x + b, y + b, 0.5f, w - 2 * b, h - 2 * b, sel ? COL_CARD_HI : COL_CARD);
        if (sel && (s_reduce_motion || (g_ui_frame / 20) % 2 == 0)) {
            const float L = 8, T = 2;
            float xs[2] = { x - 3, x + w + 3 - T }, ys[2] = { y - 3, y + h + 3 - T };
            for (int i = 0; i < 2; i++)
                for (int j = 0; j < 2; j++) {
                    float cx = xs[i], cy = ys[j];
                    C2D_DrawRectSolid(i ? cx - L + T : cx, cy, 0.5f, L, T, COL_ACCENT);
                    C2D_DrawRectSolid(cx, j ? cy - L + T : cy, 0.5f, T, L, COL_ACCENT);
                }
        }
        break;
    }
    case SEL_AERO: { /* Aero : carte claire à contour bleuté, sélection en dégradé bleu avec reflet */
        float rr = r * g_th.radius;
        if (g_th.shadow) rrect_raw(x + 1, y + g_th.shadow, w, h, rr, C2D_Color32(0, 0x20, 0x50, 0x28));
        rrect_raw(x - 1, y - 1, w + 2, h + 2, rr + 1, sel ? COL_ACCENT : g_th.border);
        rrect_raw(x, y, w, h, rr, sel ? COL_CARD_HI : COL_CARD);
        if (sel) /* dégradé vertical sous le reflet (sans recouvrir les coins arrondis) */
            C2D_DrawRectangle(x + rr, y + 1, 0.5f, w - 2 * rr, h - 2, with_alpha(0xFFFFFFFFu, 0x00), with_alpha(0xFFFFFFFFu, 0x00),
                              with_alpha(COL_ACCENT, 0x30), with_alpha(COL_ACCENT, 0x30));
        C2D_DrawRectSolid(x + rr, y + 1, 0.5f, w - 2 * rr, h / 2 - 1, with_alpha(0xFFFFFFFFu, sel ? 0x70 : 0x48));
        break;
    }
    default: /* standard : anneau de couleur autour de la sélection */
        if (sel) rrect_raw(x - 2, y - 2, w + 4, h + 4, (r + 2) * g_th.radius, COL_ACCENT);
        rrect_raw(x, y, w, h, r * g_th.radius, sel ? COL_CARD_HI : COL_CARD);
        break;
    }
}

void ui_bar_bg(float x, float y, float w, float h, bool edge_bottom)
{
    float ey = edge_bottom ? y + h - 1 : y; /* trait du côté du contenu */
    switch (g_th.bar_style) {
    case BAR_GLOSS:
        C2D_DrawRectangle(x, y, 0.5f, w, h, g_th.bar, g_th.bar, g_th.bar2, g_th.bar2);
        C2D_DrawRectSolid(x, y + (edge_bottom ? 0 : 1), 0.5f, w, 1, with_alpha(0xFFFFFFFFu, 0xC0));
        C2D_DrawRectSolid(x, ey, 0.5f, w, 1, g_th.border);
        if (edge_bottom) C2D_DrawRectSolid(x, y + h, 0.5f, w, 2, C2D_Color32(0, 0, 0, 0x22)); /* ombre */
        else C2D_DrawRectSolid(x, y - 2, 0.5f, w, 2, C2D_Color32(0, 0, 0, 0x22));
        break;
    case BAR_GLASS: /* verre : dégradé, moitié haute brillante, liseré clair et contour */
        C2D_DrawRectangle(x, y, 0.5f, w, h, g_th.bar, g_th.bar, g_th.bar2, g_th.bar2);
        C2D_DrawRectSolid(x, y, 0.5f, w, h / 2, with_alpha(0xFFFFFFFFu, 0x40));
        C2D_DrawRectSolid(x, edge_bottom ? y : y + 1, 0.5f, w, 1, with_alpha(0xFFFFFFFFu, 0xD0));
        C2D_DrawRectSolid(x, ey, 0.5f, w, 1, g_th.border);
        if (edge_bottom) C2D_DrawRectSolid(x, y + h, 0.5f, w, 3, C2D_Color32(0, 0x20, 0x50, 0x20));
        else C2D_DrawRectSolid(x, y - 3, 0.5f, w, 3, C2D_Color32(0, 0x20, 0x50, 0x20));
        break;
    case BAR_RETRO:
        C2D_DrawRectSolid(x, y, 0.5f, w, h, g_th.bar);
        C2D_DrawRectSolid(x, ey, 0.5f, w, 1, COL_ACCENT);
        C2D_DrawRectSolid(x, edge_bottom ? ey - 3 : ey + 3, 0.5f, w, 1, COL_ACCENT);
        break;
    default:
        C2D_DrawRectSolid(x, y, 0.5f, w, h, g_th.bar);
        C2D_DrawRectSolid(x, ey, 0.5f, w, 1, COL_LINE);
        break;
    }
}

static bool s_swap_ab, s_swap_xy;

void ui_set_glyph_swap(bool ab, bool xy)
{
    s_swap_ab = ab;
    s_swap_xy = xy;
}

/* Glyphes de boutons de la police système : EE 80 80 (A), 81 (B), 82 (X), 83 (Y) */
static const char *swap_glyphs(const char *s, char *tmp, size_t n)
{
    if ((!s_swap_ab && !s_swap_xy) || !strstr(s, "\xEE\x80")) return s;
    size_t l = strlen(s);
    if (l >= n) return s;
    memcpy(tmp, s, l + 1);
    for (size_t i = 0; i + 2 < l; i++) {
        if ((unsigned char)tmp[i] != 0xEE || (unsigned char)tmp[i + 1] != 0x80) continue;
        unsigned char c = (unsigned char)tmp[i + 2];
        if (s_swap_ab && (c == 0x80 || c == 0x81)) tmp[i + 2] = (char)(c ^ 1);
        else if (s_swap_xy && (c == 0x82 || c == 0x83)) tmp[i + 2] = (char)(c ^ 1);
        i += 2;
    }
    return tmp;
}

/* ------------------------------------------------------------------ */
/* Accessibilité                                                      */

bool ui_reduce_motion(void) { return s_reduce_motion; }

static float lum(u32 c) /* luminance approchée 0..1 (encodage ABGR de citro2d) */
{
    return (0.2126f * (c & 0xFF) + 0.7152f * ((c >> 8) & 0xFF) + 0.0722f * ((c >> 16) & 0xFF)) / 255.0f;
}

static u32 gray_of(u32 c)
{
    u32 g = (u32)(lum(c) * 255.0f + 0.5f);
    return (c & 0xFF000000u) | g | (g << 8) | (g << 16);
}

static u32 mix(u32 a, u32 b, float k) /* a + (b - a) * k, alpha de a */
{
    u32 o = a & 0xFF000000u;
    for (int s = 0; s < 24; s += 8) {
        float va = (float)((a >> s) & 0xFF), vb = (float)((b >> s) & 0xFF);
        o |= (u32)(va + (vb - va) * k + 0.5f) << s;
    }
    return o;
}

/* Palette Okabe-Ito (lisible par les daltoniens), version foncée pour fond clair / claire pour fond sombre */
#define OI(r, g, b) RGB(r, g, b)

/*
 * Correction « daltonize » (Fidaner et al.) : on simule la vision du daltonien (matrice S), on prend ce qu'il
 * perd (couleur - simulation) et on le reporte sur les canaux qu'il distingue (matrice E). Le tout est linéaire :
 * M = I + E (I - S), une seule matrice 3x3 par mode (entiers ×1024). Les gris ne bougent pas (S les conserve).
 */
static volatile int s_cvd; /* lu aussi par le thread de décodage des images */
static int s_cvd_m[9];

static void cvd_setup(int cvd)
{
    static const float SIM[3][9] = {
        { 0.56667f, 0.43333f, 0, 0.55833f, 0.44167f, 0, 0, 0.24167f, 0.75833f }, /* protanopie */
        { 0.625f, 0.375f, 0, 0.7f, 0.3f, 0, 0, 0.3f, 0.7f },                     /* deutéranopie */
        { 0.95f, 0.05f, 0, 0, 0.43333f, 0.56667f, 0, 0.475f, 0.525f },           /* tritanopie */
    };
    static const float SHIFT_RG[9] = { 0, 0, 0, 0.7f, 1, 0, 0.7f, 0, 1 }; /* rouge/vert perdus -> bleu */
    static const float SHIFT_B[9] = { 1, 0, 0.7f, 0, 1, 0.7f, 0, 0, 0 };  /* bleu/jaune perdus -> rouge, vert */
    s_cvd = cvd;
    if (cvd < CVD_PROTAN || cvd > CVD_TRITAN) return;
    const float *s = SIM[cvd - CVD_PROTAN], *e = cvd == CVD_TRITAN ? SHIFT_B : SHIFT_RG;
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++) {
            float v = i == j ? 1.0f : 0.0f;
            for (int k = 0; k < 3; k++) v += e[i * 3 + k] * ((k == j ? 1.0f : 0.0f) - s[k * 3 + j]);
            s_cvd_m[i * 3 + j] = (int)lroundf(v * 1024.0f);
        }
}

bool ui_cvd_active(void)
{
    return s_cvd != CVD_NONE;
}

void ui_cvd_pixel(u8 *r, u8 *g, u8 *b)
{
    int c = s_cvd;
    if (c == CVD_NONE) return;
    int R = *r, G = *g, B = *b;
    if (c == CVD_GRAY) {
        int y = (R * 77 + G * 150 + B * 29) >> 8;
        *r = *g = *b = (u8)y;
        return;
    }
    const int *m = s_cvd_m;
    int o[3];
    for (int i = 0; i < 3; i++) {
        int v = (m[i * 3] * R + m[i * 3 + 1] * G + m[i * 3 + 2] * B) >> 10;
        o[i] = v < 0 ? 0 : v > 255 ? 255 : v;
    }
    *r = (u8)o[0]; *g = (u8)o[1]; *b = (u8)o[2];
}

static u32 cvd_color(u32 c)
{
    u8 r = c & 0xFF, g = (c >> 8) & 0xFF, b = (c >> 16) & 0xFF;
    ui_cvd_pixel(&r, &g, &b);
    return (c & 0xFF000000u) | r | (u32)g << 8 | (u32)b << 16;
}

void ui_apply_a11y(int cvd, bool high_contrast, bool reduce_motion)
{
    s_reduce_motion = reduce_motion;
    cvd_setup(cvd);
    bool dark = lum(g_th.bg) < 0.5f;
    if (cvd >= CVD_PROTAN && cvd <= CVD_TRITAN) { /* toute la palette du thème corrigée */
        u32 *f[] = { &g_th.bg, &g_th.bar, &g_th.card, &g_th.card_hi, &g_th.line, &g_th.text, &g_th.strong,
                     &g_th.dim, &g_th.accent, &g_th.accent2, &g_th.link, &g_th.toast, &g_th.pattern, &g_th.onacc,
                     &g_th.border, &g_th.bar2, &g_th.bg2 };
        for (size_t i = 0; i < sizeof(f) / sizeof(f[0]); i++) *f[i] = cvd_color(*f[i]);
    }
    switch (cvd) {
    case CVD_PROTAN:
    case CVD_DEUTAN: /* rouge / vert confondus : vert -> bleu, rouge -> orange vermillon */
        g_th.green = dark ? OI(0x56, 0xB4, 0xE9) : OI(0x00, 0x72, 0xB2);
        g_th.red = dark ? OI(0xE6, 0x9F, 0x00) : OI(0xD5, 0x5E, 0x00);
        g_th.yellow = dark ? OI(0xF0, 0xE4, 0x42) : OI(0x8A, 0x64, 0x00);
        break;
    case CVD_TRITAN: /* bleu / jaune confondus : liens -> pourpre, jaune -> vermillon, vert -> vert bleuté */
        g_th.link = dark ? OI(0xE8, 0x9C, 0xC8) : OI(0xA8, 0x3A, 0x7C);
        g_th.yellow = dark ? OI(0xFF, 0x8C, 0x40) : OI(0xD5, 0x5E, 0x00);
        g_th.green = dark ? OI(0x3C, 0xC8, 0x9C) : OI(0x00, 0x7A, 0x58);
        break;
    case CVD_GRAY: { /* niveaux de gris : seules les formes et les textes distinguent les états */
        u32 *f[] = { &g_th.bg, &g_th.bar, &g_th.card, &g_th.card_hi, &g_th.line, &g_th.text, &g_th.strong,
                     &g_th.dim, &g_th.accent, &g_th.accent2, &g_th.link, &g_th.green, &g_th.red, &g_th.yellow,
                     &g_th.toast, &g_th.pattern, &g_th.onacc, &g_th.border, &g_th.bar2, &g_th.bg2 };
        for (size_t i = 0; i < sizeof(f) / sizeof(f[0]); i++) *f[i] = gray_of(*f[i]);
        break;
    }
    default:
        break;
    }
    if (high_contrast) { /* textes secondaires = texte, contours marqués, sélection bien distincte */
        g_th.dim = g_th.text;
        g_th.line = mix(g_th.line, g_th.text, 0.6f);
        g_th.border = mix(g_th.border, g_th.text, 0.7f);
        if (g_th.border_w < 1) g_th.border_w = 1;
        g_th.card_hi = mix(g_th.card_hi, g_th.accent, 0.25f);
        g_th.pattern = 0;
        if (g_th.bg_style != BG_AERO) g_th.bg_style = BG_PLAIN;
    }
}

/* Couleurs des fils de commentaires (par profondeur) */
u32 ui_depth_color(int depth, int cvd)
{
    static const u32 STD[6] = { 0, 0, 0, 0, RGB(0xC5, 0x7B, 0xFF), 0 };
    static const u32 SAFE[6] = { OI(0xE6, 0x9F, 0x00), OI(0x56, 0xB4, 0xE9), OI(0x00, 0x9E, 0x73),
                                 OI(0xF0, 0xE4, 0x42), OI(0xCC, 0x79, 0xA7), OI(0xD5, 0x5E, 0x00) };
    int k = (depth - 1) % 6;
    if (k < 0) k = 0;
    if (cvd != CVD_NONE && cvd != CVD_GRAY) return SAFE[k];
    switch (k) {
    case 0:  return COL_ACCENT;
    case 1:  return COL_LINK;
    case 2:  return COL_GREEN;
    case 3:  return COL_YELLOW;
    case 4:  return cvd == CVD_GRAY ? gray_of(STD[4]) : STD[4];
    default: return COL_RED;
    }
}
