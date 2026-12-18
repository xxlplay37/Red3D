#pragma once
/*
 * Identifiant de Red3D Pass (processus de fond). Lu par pass/Makefile (UniqueId de la .cia) et par Red3D
 * (NS_LaunchTitle) : ne le changer qu'ici. Title ID = 00040130 | UniqueId << 8 (catégorie module système).
 * Catégorie module système (00040130) obligatoire pour un processus de fond : 3dsDL refuse de l'installer
 * (« does not install this system title ») ; installer Red3D-Pass.cia avec FBI.
 */
#define PASS_UNIQUE_ID 0xC5A71
#define PASS_TID (0x0004013000000000ULL | ((unsigned long long)PASS_UNIQUE_ID << 8))
