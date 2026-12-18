#pragma once
#include <stdbool.h>

/* Paramètres de l'appli, enregistrés dans sdmc:/3ds/reddit3ds/config.ini */

enum { LANG_FR, LANG_EN, UI_LANGS };
enum { CL_ALL, CL_FR, CL_EN, CL_ES, CL_DE, CL_IT, CL_PT, CONTENT_LANGS };
enum { NSFW_HIDE, NSFW_BLUR, NSFW_SHOW, NSFW_MODES };
enum { IMAGES_ALL, IMAGES_LIGHT, IMAGES_NONE, IMAGES_MODES };
enum { TEXT_SMALL, TEXT_NORMAL, TEXT_LARGE, TEXT_SIZES };
enum { SRC_AUTO, SRC_REDLIB, SRC_ARCHIVE, SRC_MODES };
enum { TL_FR, TL_EN, TL_ES, TL_DE, TL_IT, TL_PT, TL_LANGS };
enum { VQ_AUTO, VQ_220, VQ_270, VQ_360, VIDEO_QUALITIES };
enum { VM_DIRECT, VM_PRELOAD, VIDEO_MODES };
enum { IQ_NORMAL, IQ_HIGH, IQ_MAX, IMG_QUALITIES };   /* qualité des images */
enum { HOME_SUGGEST, HOME_SUBS, HOME_BOTH, HOME_MODES };   /* contenu du fil d'accueil */
enum { SUG_LANG, SUG_GAMING, SUG_NINTENDO, SUG_TECH, SUG_SCIENCE, SUG_NEWS, SUG_FUN, SUG_OFF, SUG_THEMES };
enum { DENS_NORMAL, DENS_COMPACT, DENS_LARGE, DENSITIES };    /* disposition du fil */
enum { BTN_STD, BTN_SWAP_AB, BTN_SWAP_ABXY, BTN_LAYOUTS }; /* boutons inversés */
enum { LR_SORT, LR_PAGE, LR_MODES };                      /* L / R dans le fil */
enum { S3D_OFF, S3D_ZOOM, S3D_VOLUME, S3D_TEXT, S3D_MODES }; /* curseur 3D */
enum { S3P_UI_SEL, S3P_UI, S3P_SEL, S3P_ALL, S3D_PARTS };   /* relief : ce qui sort de l'écran */
enum { S3S_DEPTH, S3S_MEDIA, S3D_SLIDER_MODES };          /* curseur 3D quand le relief est actif */
enum { PS_STICK, PS_CSTICK, PS_DPAD, POST_SCROLL_MODES };     /* ce qui fait défiler le texte d'un post */
enum { LINK_ASK, LINK_QR, LINK_BROWSER, LINK_MODES };      /* liens externes */
#define MAX_SUBS 40                                    /* abonnements locaux */
#define NSUGGEST 8                                     /* suggestions par thème */
#define COM_BATCHES 5                                  /* 4, 8, 12, 20, tous */   /* lecture en flux / après chargement complet */

typedef struct {
    int ui_lang;
    int content_lang;
    int default_sort;   /* 0..3 : hot, new, top, rising */
    int nsfw;
    int images;
    int text_size;
    int source;
    int tr_lang;        /* langue cible de la traduction */
    int video_q;        /* qualité vidéo maximale */
    int img_quality;    /* IQ_* : décodage JPEG plus précis + aperçus plus grands */
    int com_batch;      /* commentaires affichés à la fois (index : 4, 8, 12, 20, tous) */
    int video_mode;     /* VM_DIRECT : en flux, VM_PRELOAD : démarre une fois tout chargé */
    char start_sub[64]; /* "" = fil d'accueil */
    char recent[700];   /* subreddits récents, séparés par des virgules */
    int home_mode;      /* HOME_* : suggestions, abonnements ou les deux */
    int sug_theme;      /* SUG_* : thème des suggestions (accueil, onglet Subs) */
    int theme;          /* TH_* (ui.h) */
    int density;        /* DENS_* : taille des cartes et des miniatures */
    int thumb_left;     /* miniature à gauche des cartes */
    int buttons;        /* BTN_* : A/B (et X/Y) inversés */
    int lr_mode;        /* LR_* : L/R = tri ou page */
    int slider;         /* S3D_* : fonction du curseur 3D */
    int sfx;            /* sons de l'interface activés */
    char sfx_pack[48];  /* pack de sons (dossier de sdmc:/3ds/reddit3ds/sons), "" = par défaut */
    char font[48];      /* "auto" (celle du thème), "system", atkinson, dys, pixel ou fichier .bcfnt */
    char music[96];     /* "off", "" (par défaut), "*" (au hasard) ou un fichier du dossier musique */
    int music_vol;      /* 0..3 : 25, 50, 75, 100 % */
    int stereo;         /* relief 3D activé */
    int stereo_parts;   /* S3P_* : éléments en relief */
    int stereo_depth;   /* 0..2 : faible, moyen, fort */
    int stereo_slider;  /* S3S_* : le curseur ne règle que la profondeur, ou garde sa fonction dans images / vidéos */
    int reduce_motion;  /* accessibilité : pas de clignotement, défilement instantané, GIF non lus d'office */
    int colorblind;     /* CVD_* (ui.h) : palette adaptée au daltonisme */
    int high_contrast;  /* contraste élevé */
    int post_scroll;    /* PS_* */
    int link_mode;      /* LINK_* : QR code, navigateur 3DS, ou demander */
    int hd_images;      /* expérimental : image des posts en haute définition (0 non, 1 720p, 2 max) */
    int social_auto;    /* échange automatique de la liste quand une console est connectée */
    int led_color;      /* LED de notification à la réception : 0 éteinte, 1 bleu, 2 vert, 3 rose, 4 blanc, 5 orange */
    int notif_time;     /* durée d'affichage d'une notification d'échange : 0 courte, 1 normale, 2 longue */
    /* carte de profil (rencontres) */
    char prof_name[32], prof_bio[96], prof_subs[120], mii_name[24];
    int  mii_set, mii_color, mii_skin, mii_hair;
    char mii_face[93];  /* vrai visage du Mii : données Mii Studio en hexadécimal (miistudio.h), "" = inconnu */
    /* mode passage : processus de fond Red3D Pass (échanges même hors de l'appli) */
    int  pass_on;       /* lancé au démarrage de Red3D et laissé actif en le quittant */
    int  pass_interval; /* 0 : 2 min, 1 : 5 min, 2 : 15 min entre deux recherches */
    int  friends_on;    /* partage à distance avec les amis 3DS (relais ntfy) */
    char friends_relay[128]; /* URL du relais ("" : https://ntfy.sh) */
    int  pass_sleep;    /* console fermée dans Red3D : écrans éteints mais échanges actifs (au lieu de la veille) */
    char subs[1200];    /* abonnements locaux, séparés par des virgules */
    /* conservés tels quels (édition manuelle du fichier) */
    char client_id[64];
    char redlib[1024];
    char redlib_server[64]; /* instance Redlib imposée ("" = automatique) */
} Settings;

extern Settings g_cfg;

void settings_load(void);
bool settings_save(void);
/* Ajoute un subreddit en tête des récents ; vrai si la liste a changé */
bool settings_add_recent(const char *sub);
int  settings_recent(char out[][64], int max);
/* Applique les réglages réseau à reddit.c */
void settings_apply_source(void);

/* Multi-subreddit du fil d'accueil (suggestions, abonnements ou les deux) */
const char *settings_home_feed(void);
const char *settings_home_mode_name(int m);

/* Suggestions du thème choisi (0 si désactivées) */
int settings_suggestions(const char *out[], int max);
const char *settings_sug_name(int theme);

/* Abonnements locaux */
int  settings_subs(char out[][64], int max);
bool settings_is_sub(const char *sub);
/* Abonne ou désabonne ; renvoie le nouvel état (vrai = abonné). Faux aussi si la liste est pleine. */
bool settings_toggle_sub(const char *sub);
const char *settings_content_lang_name(int cl);
const char *settings_content_lang_code(int cl);
const char *settings_tr_code(int tl);
const char *settings_tr_name(int tl);
/* Qualité vidéo maximale en pixels (plus petit côté), selon le réglage et le modèle */
int settings_video_maxp(void);
/* Nombre de commentaires affichés à la fois (0 = tous) */
int settings_comment_batch(void);

/* Traduction : TR("français", "english") */
#define TR(fr, en) (g_cfg.ui_lang == LANG_EN ? (en) : (fr))
