#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <3ds/types.h>

/*
 * Vrai visage du Mii : les données du Mii 3DS (0x5C octets, renvoyées par le sélecteur de Mii) sont
 * converties au format « Mii Studio » de Nintendo (46 octets), dont le serveur renvoie le rendu officiel
 * en PNG. Conversion reprise de mii2studio (HEYimHeroic) ; disposition des bits : format Mii 3DS / Wii U.
 */

#define MII_STUDIO_LEN 46
#define MII_STUDIO_HEX (MII_STUDIO_LEN * 2 + 1)

/* Mii 3DS brut (0x5C octets) -> 92 caractères hexadécimaux (données Studio non chiffrées) */
void mii_studio_from_3ds(const u8 *mii3ds, char out[MII_STUDIO_HEX]);
/* Vrai si la chaîne est une donnée Studio valide (92 caractères hexadécimaux) */
bool mii_studio_valid(const char *hex);
/* URL du rendu du visage (PNG transparent, width pixels) ; faux si hex invalide */
bool mii_studio_url(const char *hex, int width, char *url, size_t n);
