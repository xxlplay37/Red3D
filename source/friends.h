#pragma once
#include <stdbool.h>
#include <3ds/types.h>

#include "social.h"

/*
 * Partage à distance avec les amis 3DS (liste d'amis de la console : Red3D n'ajoute pas d'amis).
 * Pas de serveur Red3D : les messages passent par un relais public de notifications (ntfy, https://ntfy.sh par
 * défaut, réglable avec friends_relay= dans config.ini). Chaque console lit sa « boîte » (un sujet ntfy dérivé de
 * son identifiant d'ami) toutes les 45 s ; un ami y dépose un post ou un subreddit. Le relais garde les messages
 * 12 h. Seuls les messages d'un ami de la liste sont acceptés. Les messages ne sont pas chiffrés : n'importe qui
 * connaissant l'identifiant d'ami pourrait lire la boîte (on n'y met que des liens Reddit publics et un pseudo).
 */

#define FRIENDS_MAX 100

typedef struct {
    u32  pid;          /* identifiant d'ami (principal ID) */
    char name[32];     /* pseudo (Mii) */
    char face[93];     /* visage du Mii (miistudio.h) */
} Friend;

enum { FEV_SENT, FEV_SEND_FAILED, FEV_POLL_FAILED };
typedef struct {
    int  type;
    char name[32];     /* ami concerné (envoi) */
    char detail[48];   /* erreur */
} FriendEvent;

/* Lit la liste d'amis (service frd) et démarre le thread réseau. relay : URL du relais ("" : ntfy.sh) */
void friends_init(const char *relay);
void friends_exit(void);
/* Relit la liste d'amis (Y dans l'écran Amis) */
void friends_reload(void);
/* Internet disponible (faux pendant le jeu local : pas d'envoi ni de lecture) */
void friends_set_online(bool on);

int  friends_count(void);
const Friend *friends_get(int i);
/* Erreur de lecture de la liste ("" si aucune) */
const char *friends_error(void);

/* Met un envoi dans la file (from_name : mon pseudo) ; ajouté aussi à la discussion avec cet ami */
bool friends_send(int i, const ShareItem *it, const char *from_name);
/* Message texte (kind 'T') */
bool friends_send_text(int i, const char *text, const char *from_name);
/* Reçus depuis le dernier appel, déjà ajoutés aux discussions (it->from : pseudo de l'ami) ; pids : expéditeurs */
int  friends_take_received(ShareItem *out, u32 *pids, int max);

/* Discussions (sdmc:/3ds/reddit3ds/amis_chat.txt), le plus ancien d'abord. kind : 'P' post, 'S' subreddit,
 * 'T' texte (dans text). Fonctions du thread principal uniquement. */
#define CHAT_MAX 300
typedef struct {
    u32  pid;          /* ami */
    bool mine;         /* envoyé par moi */
    bool unread;
    u32  time;         /* secondes (horloge de la console) */
    char kind;
    char sub[64], id[16];
    char text[120];    /* texte, ou titre du post / subreddit */
} ChatMsg;
int  chat_count(void);
const ChatMsg *chat_at(int i);
int  chat_unread(u32 pid);       /* 0 : tous les amis */
void chat_mark_read(u32 pid);
int  friends_find(u32 pid);      /* index dans la liste d'amis, -1 si absent */
/* Événements (envoi réussi ou raté...) depuis le dernier appel */
int  friends_take_events(FriendEvent *out, int max);
