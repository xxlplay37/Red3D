#pragma once
#include <stdbool.h>
#include <3ds/types.h>

/*
 * Partage entre consoles en sans-fil local (UDS, jeu local) : deux 3DS qui ont l'écran Social de Red3D
 * ouvert se trouvent toutes seules, s'échangent leurs listes de 5 posts et peuvent s'envoyer un post ou
 * un subreddit. Le vrai StreetPass (en veille) n'est pas accessible : libctru n'a pas le service cecd et
 * le format des boîtes StreetPass n'est pas documenté.
 * Attention : pendant le jeu local, la console n'a plus Internet.
 */

#define SHARE_LIST_MAX 5

typedef struct {
    char kind;        /* 'P' post, 'S' subreddit */
    char sub[64];
    char id[16];      /* post : identifiant */
    char title[120];
    char from[32];    /* reçu : nom de la console qui l'a envoyé */
    bool direct;      /* reçu : envoi direct (sinon : liste d'échange) */
} ShareItem;

/* Carte de profil échangée à la rencontre */
typedef struct {
    char name[32];     /* pseudo */
    char mii[24];      /* nom du Mii (UTF-8) */
    u8   color, skin, hair; /* couleur préférée, peau, cheveux du Mii (index Nintendo) */
    bool has_mii;
    char bio[96];
    char subs[120];    /* subreddits préférés, séparés par des virgules */
    char console[32];  /* nom de la console (reçu) */
    char face[93];     /* vrai visage : données Mii Studio en hexadécimal (miistudio.h), "" = avatar simplifié */
    u64  met;          /* reçu : date de la rencontre (ms, osGetTime) */
} ProfileCard;

enum { SOC_OFF, SOC_STARTING, SOC_SEARCHING, SOC_HOSTING, SOC_CONNECTED, SOC_ERROR };

bool social_start(void);
void social_stop(void);
int  social_state(void);
int  social_peers(void);              /* autres consoles connectées */
const char *social_error(void);
/* Ma liste d'échange (copiée ; envoyée régulièrement pendant la connexion) */
void social_set_list(const ShareItem *items, int n);
/* Envoi direct à toutes les consoles connectées (faux si pas connecté) */
bool social_send(const ShareItem *it);
/* Échange automatique de ma liste (sinon : seulement à la demande) */
void social_set_auto(bool on);
/* Éléments reçus depuis le dernier appel (le module les oublie ensuite) */
int  social_take_received(ShareItem *out, int max);
/* Ma carte (envoyée avec la liste) et cartes reçues depuis le dernier appel */
void social_set_card(const ProfileCard *c);
int  social_take_cards(ProfileCard *out, int max);
