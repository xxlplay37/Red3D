#include "miistudio.h"

#include <stdio.h>
#include <string.h>

static u32 rd16(const u8 *d, int off) { return (u32)d[off] | (u32)d[off + 1] << 8; }
static u32 rd32(const u8 *d, int off) { return rd16(d, off) | rd16(d, off + 2) << 16; }
static u8 bits(u32 v, int shift, int width) { return (u8)((v >> shift) & ((1u << width) - 1)); }

void mii_studio_from_3ds(const u8 *d, char out[MII_STUDIO_HEX])
{
    /* champs du Mii 3DS (petit-boutiste) */
    u32 info = rd16(d, 0x18);
    u32 face = d[0x30], feat = d[0x31], hair = d[0x33];
    u32 eye = rd32(d, 0x34), brow = rd32(d, 0x38);
    u32 nose = rd16(d, 0x3C), mouth = rd16(d, 0x3E), mouth2 = rd16(d, 0x40);
    u32 beard = rd16(d, 0x42), glasses = rd16(d, 0x44), mole = rd16(d, 0x46);

    u8 beard_color = bits(beard, 3, 3), brow_color = bits(brow, 5, 3), hair_color = bits(hair, 0, 3);
    u8 glass_color = bits(glasses, 4, 3), mouth_color = bits(mouth, 6, 3);

    /* ordre imposé par Mii Studio ; couleurs 3DS -> palette Studio comme mii2studio */
    const u8 s[MII_STUDIO_LEN] = {
        beard_color ? beard_color : 8,        /* facial_hair_color */
        bits(beard, 0, 3),                    /* beard_goatee */
        d[0x2F],                              /* body_weight */
        bits(eye, 13, 3),                     /* eye_stretch */
        (u8)(bits(eye, 6, 3) + 8),            /* eye_color */
        bits(eye, 16, 5),                     /* eye_rotation */
        bits(eye, 9, 4),                      /* eye_size */
        bits(eye, 0, 6),                      /* eye_type */
        bits(eye, 21, 4),                     /* eye_horizontal */
        bits(eye, 25, 5),                     /* eye_vertical */
        bits(brow, 12, 3),                    /* eyebrow_stretch */
        brow_color ? brow_color : 8,          /* eyebrow_color */
        bits(brow, 16, 4),                    /* eyebrow_rotation */
        bits(brow, 8, 4),                     /* eyebrow_size */
        bits(brow, 0, 5),                     /* eyebrow_type */
        bits(brow, 21, 4),                    /* eyebrow_horizontal */
        bits(brow, 25, 5),                    /* eyebrow_vertical */
        bits(face, 5, 3),                     /* face_color */
        bits(feat, 4, 4),                     /* face_makeup */
        bits(face, 1, 4),                     /* face_type */
        bits(feat, 0, 4),                     /* face_wrinkles */
        bits(info, 10, 4),                    /* favorite_color */
        bits(info, 0, 1),                     /* gender */
        glass_color == 0 ? 8 : glass_color < 6 ? (u8)(glass_color + 13) : 0, /* glasses_color */
        bits(glasses, 7, 4),                  /* glasses_size */
        bits(glasses, 0, 4),                  /* glasses_type */
        bits(glasses, 11, 5),                 /* glasses_vertical */
        hair_color ? hair_color : 8,          /* hair_color */
        bits(hair, 3, 1),                     /* hair_flip */
        d[0x32],                              /* hair_type */
        d[0x2E],                              /* body_height */
        bits(mole, 1, 4),                     /* mole_size */
        bits(mole, 0, 1),                     /* mole_enable */
        bits(mole, 5, 5),                     /* mole_horizontal */
        bits(mole, 10, 5),                    /* mole_vertical */
        bits(mouth, 13, 3),                   /* mouth_stretch */
        mouth_color < 4 ? (u8)(mouth_color + 19) : 0, /* mouth_color */
        bits(mouth, 9, 4),                    /* mouth_size */
        bits(mouth, 0, 6),                    /* mouth_type */
        bits(mouth2, 0, 5),                   /* mouth_vertical */
        bits(beard, 6, 4),                    /* beard_size */
        bits(mouth2, 5, 3),                   /* beard_mustache */
        bits(beard, 10, 5),                   /* beard_vertical */
        bits(nose, 5, 4),                     /* nose_size */
        bits(nose, 0, 5),                     /* nose_type */
        bits(nose, 9, 5),                     /* nose_vertical */
    };
    for (int i = 0; i < MII_STUDIO_LEN; i++) snprintf(out + i * 2, 3, "%02x", s[i]);
}

static int hexval(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

bool mii_studio_valid(const char *hex)
{
    if (!hex || strlen(hex) != MII_STUDIO_LEN * 2) return false;
    for (int i = 0; hex[i]; i++)
        if (hexval(hex[i]) < 0) return false;
    return true;
}

bool mii_studio_url(const char *hex, int width, char *url, size_t n)
{
    if (!mii_studio_valid(hex)) return false;
    /* encodage attendu par le serveur : octet 0, puis chaque octet = 7 + (valeur XOR précédent) */
    char enc[MII_STUDIO_HEX + 2] = "00";
    u8 prev = 0;
    for (int i = 0; i < MII_STUDIO_LEN; i++) {
        u8 v = (u8)(hexval(hex[i * 2]) << 4 | hexval(hex[i * 2 + 1]));
        prev = (u8)(7 + (v ^ prev));
        snprintf(enc + 2 + i * 2, 3, "%02x", prev);
    }
    int l = snprintf(url, n, "https://studio.mii.nintendo.com/miis/image.png?data=%s&type=face&width=%d"
                             "&bgColor=FFFFFF00&instanceCount=1", enc, width);
    return l > 0 && (size_t)l < n;
}
