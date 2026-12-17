// QR-код: QR Code generator library (C) by Project Nayuki (MIT)
// https://www.nayuki.io/page/qr-code-generator-library
//
// Copyright (c) Project Nayuki. (MIT License)
// Permission is hereby granted, free of charge, to any person obtaining a copy of
// this software and associated documentation files (the "Software"), to deal in
// the Software without restriction, including without limitation the rights to
// use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of
// the Software, and to permit persons to whom the Software is furnished to do so,
// subject to the following conditions:
// - The above copyright notice and this permission notice shall be included in
//   all copies or substantial portions of the Software.
// - The Software is provided "as is", without warranty of any kind, express or
//   implied, including but not limited to the warranties of merchantability,
//   fitness for a particular purpose and noninfringement. In no event shall the
//   authors or copyright holders be liable for any claim, damages or other
//   liability, whether in an action of contract, tort or otherwise, arising from,
//   out of or in connection with the Software or the use or other dealings in the
//   Software.
//
// Извлечено в отдельный кроссплатформенный модуль (без Windows API).
// Все внутренние функции и типы static, с префиксом nq_/pnqr_/NayukiQr;
// алгоритм и таблицы соответствуют qrcodegen.c (Project Nayuki, MIT).
// ============================================================

#include "qr.h"

typedef unsigned char  pnqr_u8;
typedef unsigned short pnqr_u16;
typedef unsigned int   pnqr_u32;
typedef unsigned long long pnqr_u64;
typedef signed char    pnqr_s8;
typedef signed short   pnqr_s16;
typedef signed int     pnqr_s32;
#define PNQR_INT32_MAX 2147483647

#define MODE_NUMERIC        0
#define MODE_ALPHANUMERIC   1
#define MODE_BYTE           2
#define ECC_LOW             0
#define ECC_MEDIUM          1
#define ECC_QUARTILE        2
#define ECC_HIGH            3


#define NQ_VERSION_MIN 1
#define NQ_VERSION_MAX 40
#define NQ_BUFFER_LEN_FOR_VERSION(n) ((((n) * 4 + 17) * ((n) * 4 + 17) + 7) / 8 + 1)
#define NQ_BUFFER_LEN_MAX NQ_BUFFER_LEN_FOR_VERSION(NQ_VERSION_MAX)
#define NQ_REED_SOLOMON_DEGREE_MAX 30
#define NQ_LENGTH_OVERFLOW (-1)
#define NQ_INT16_MAX 32767
#define NQ_LONG_MAX 2147483647L
#define NQ_SIZE_MAX ((size_t)-1)

#define NQ_MODE_NUMERIC      0x1
#define NQ_MODE_ALPHANUMERIC 0x2
#define NQ_MODE_BYTE         0x4
#define NQ_MODE_KANJI        0x8
#define NQ_MODE_ECI          0x7

#define NQ_ECC_LOW       0
#define NQ_ECC_MEDIUM    1
#define NQ_ECC_QUARTILE  2
#define NQ_ECC_HIGH      3

#define NQ_MASK_AUTO (-1)
#define NQ_MASK_0 0
#define NQ_MASK_1 1
#define NQ_MASK_2 2
#define NQ_MASK_3 3
#define NQ_MASK_4 4
#define NQ_MASK_5 5
#define NQ_MASK_6 6
#define NQ_MASK_7 7

#define NQ_ASSERT(x) ((void)0)

typedef struct NayukiQrSegment {
    int mode;
    int numChars;
    pnqr_u8 *data;
    int bitLength;
} NayukiQrSegment;

// ---- локальные замены libc (CRT запрещён) ----
static void pnqr_memset(void *d, int c, size_t n) {
    unsigned char *p = (unsigned char *)d;
    while (n--) *p++ = (unsigned char)c;
}
static size_t pnqr_strlen(const char *s) {
    const char *p = s;
    while (*p) p++;
    return (size_t)(p - s);
}
static void nq_memmove(void *d, const void *s, size_t n) {
    unsigned char *dp = (unsigned char *)d;
    const unsigned char *sp = (const unsigned char *)s;
    if (dp == sp) return;
    if (dp < sp) {
        while (n--) *dp++ = *sp++;
    } else {
        dp += n;
        sp += n;
        while (n--) *--dp = *--sp;
    }
}
static long nq_labs(long v) { return v < 0 ? -v : v; }
static int nq_abs(int v) { return v < 0 ? -v : v; }

// ---- таблицы ECC (Project Nayuki, qrcodegen.c) ----
static const pnqr_s8 NQ_ECC_CODEWORDS_PER_BLOCK[4][41] = {
    {-1,  7, 10, 15, 20, 26, 18, 20, 24, 30, 18, 20, 24, 26, 30, 22, 24, 28, 30, 28, 28, 28, 28, 30, 30, 26, 28, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30},  // Low
    {-1, 10, 16, 26, 18, 24, 16, 18, 22, 22, 26, 30, 22, 22, 24, 24, 28, 28, 26, 26, 26, 26, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28, 28},  // Medium
    {-1, 13, 22, 18, 26, 18, 24, 18, 22, 20, 24, 28, 26, 24, 20, 30, 24, 28, 28, 26, 30, 28, 30, 30, 30, 30, 28, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30},  // Quartile
    {-1, 17, 28, 22, 16, 22, 28, 26, 26, 24, 28, 24, 28, 22, 24, 24, 30, 28, 28, 26, 28, 30, 24, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30, 30},  // High
};

static const pnqr_s8 NQ_NUM_ERROR_CORRECTION_BLOCKS[4][41] = {
    {-1, 1, 1, 1, 1, 1, 2, 2, 2, 2, 4,  4,  4,  4,  4,  6,  6,  6,  6,  7,  8,  8,  9,  9, 10, 12, 12, 12, 13, 14, 15, 16, 17, 18, 19, 19, 20, 21, 22, 24, 25},  // Low
    {-1, 1, 1, 1, 2, 2, 4, 4, 4, 5, 5,  5,  8,  9,  9, 10, 10, 11, 13, 14, 16, 17, 17, 18, 20, 21, 23, 25, 26, 28, 29, 31, 33, 35, 37, 38, 40, 43, 45, 47, 49},  // Medium
    {-1, 1, 1, 2, 2, 4, 4, 6, 6, 8, 8,  8, 10, 12, 16, 12, 17, 16, 18, 21, 20, 23, 23, 25, 27, 29, 34, 34, 35, 38, 40, 43, 45, 48, 51, 53, 56, 59, 62, 65, 68},  // Quartile
    {-1, 1, 1, 2, 4, 4, 4, 5, 6, 8, 8, 11, 11, 16, 16, 18, 16, 19, 21, 25, 25, 25, 34, 30, 32, 35, 37, 40, 42, 45, 48, 51, 54, 57, 60, 63, 66, 70, 74, 77, 81},  // High
};

static const int NQ_PENALTY_N1 =  3;
static const int NQ_PENALTY_N2 =  3;
static const int NQ_PENALTY_N3 = 40;
static const int NQ_PENALTY_N4 = 10;

static const char NQ_ALPHANUMERIC_CHARSET[] = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ $%*+-./:";

static int nq_alnumIndex(char c) {
    for (int i = 0; NQ_ALPHANUMERIC_CHARSET[i] != 0; i++) {
        if (NQ_ALPHANUMERIC_CHARSET[i] == c) return i;
    }
    return -1;
}

static int nq_isNumeric(const char *text) {
    for (; *text != 0; text++) {
        if (*text < '0' || *text > '9') return 0;
    }
    return 1;
}

static int nq_isAlphanumeric(const char *text) {
    for (; *text != 0; text++) {
        if (nq_alnumIndex(*text) < 0) return 0;
    }
    return 1;
}

// ---- низкоуровневые функции кодирования ----
static void nq_appendBitsToBuffer(unsigned int val, int numBits, pnqr_u8 buffer[], int *bitLen) {
    for (int i = numBits - 1; i >= 0; i--, (*bitLen)++)
        buffer[*bitLen >> 3] |= (pnqr_u8)(((val >> i) & 1) << (7 - (*bitLen & 7)));
}

static int nq_getNumRawDataModules(int ver) {
    int result = (16 * ver + 128) * ver + 64;
    if (ver >= 2) {
        int numAlign = ver / 7 + 2;
        result -= (25 * numAlign - 10) * numAlign - 55;
        if (ver >= 7) result -= 36;
    }
    return result;
}

static int nq_getNumDataCodewords(int version, int ecl) {
    return nq_getNumRawDataModules(version) / 8
        - NQ_ECC_CODEWORDS_PER_BLOCK[ecl][version]
        * NQ_NUM_ERROR_CORRECTION_BLOCKS[ecl][version];
}

static const pnqr_u8 NQ_GF_EXP[512] = {
    0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40, 0x80, 0x1D, 0x3A, 0x74, 0xE8, 0xCD, 0x87, 0x13, 0x26,
    0x4C, 0x98, 0x2D, 0x5A, 0xB4, 0x75, 0xEA, 0xC9, 0x8F, 0x03, 0x06, 0x0C, 0x18, 0x30, 0x60, 0xC0,
    0x9D, 0x27, 0x4E, 0x9C, 0x25, 0x4A, 0x94, 0x35, 0x6A, 0xD4, 0xB5, 0x77, 0xEE, 0xC1, 0x9F, 0x23,
    0x46, 0x8C, 0x05, 0x0A, 0x14, 0x28, 0x50, 0xA0, 0x5D, 0xBA, 0x69, 0xD2, 0xB9, 0x6F, 0xDE, 0xA1,
    0x5F, 0xBE, 0x61, 0xC2, 0x99, 0x2F, 0x5E, 0xBC, 0x65, 0xCA, 0x89, 0x0F, 0x1E, 0x3C, 0x78, 0xF0,
    0xFD, 0xE7, 0xD3, 0xBB, 0x6B, 0xD6, 0xB1, 0x7F, 0xFE, 0xE1, 0xDF, 0xA3, 0x5B, 0xB6, 0x71, 0xE2,
    0xD9, 0xAF, 0x43, 0x86, 0x11, 0x22, 0x44, 0x88, 0x0D, 0x1A, 0x34, 0x68, 0xD0, 0xBD, 0x67, 0xCE,
    0x81, 0x1F, 0x3E, 0x7C, 0xF8, 0xED, 0xC7, 0x93, 0x3B, 0x76, 0xEC, 0xC5, 0x97, 0x33, 0x66, 0xCC,
    0x85, 0x17, 0x2E, 0x5C, 0xB8, 0x6D, 0xDA, 0xA9, 0x4F, 0x9E, 0x21, 0x42, 0x84, 0x15, 0x2A, 0x54,
    0xA8, 0x4D, 0x9A, 0x29, 0x52, 0xA4, 0x55, 0xAA, 0x49, 0x92, 0x39, 0x72, 0xE4, 0xD5, 0xB7, 0x73,
    0xE6, 0xD1, 0xBF, 0x63, 0xC6, 0x91, 0x3F, 0x7E, 0xFC, 0xE5, 0xD7, 0xB3, 0x7B, 0xF6, 0xF1, 0xFF,
    0xE3, 0xDB, 0xAB, 0x4B, 0x96, 0x31, 0x62, 0xC4, 0x95, 0x37, 0x6E, 0xDC, 0xA5, 0x57, 0xAE, 0x41,
    0x82, 0x19, 0x32, 0x64, 0xC8, 0x8D, 0x07, 0x0E, 0x1C, 0x38, 0x70, 0xE0, 0xDD, 0xA7, 0x53, 0xA6,
    0x51, 0xA2, 0x59, 0xB2, 0x79, 0xF2, 0xF9, 0xEF, 0xC3, 0x9B, 0x2B, 0x56, 0xAC, 0x45, 0x8A, 0x09,
    0x12, 0x24, 0x48, 0x90, 0x3D, 0x7A, 0xF4, 0xF5, 0xF7, 0xF3, 0xFB, 0xEB, 0xCB, 0x8B, 0x0B, 0x16,
    0x2C, 0x58, 0xB0, 0x7D, 0xFA, 0xE9, 0xCF, 0x83, 0x1B, 0x36, 0x6C, 0xD8, 0xAD, 0x47, 0x8E, 0x01,
    0x02, 0x04, 0x08, 0x10, 0x20, 0x40, 0x80, 0x1D, 0x3A, 0x74, 0xE8, 0xCD, 0x87, 0x13, 0x26, 0x4C,
    0x98, 0x2D, 0x5A, 0xB4, 0x75, 0xEA, 0xC9, 0x8F, 0x03, 0x06, 0x0C, 0x18, 0x30, 0x60, 0xC0, 0x9D,
    0x27, 0x4E, 0x9C, 0x25, 0x4A, 0x94, 0x35, 0x6A, 0xD4, 0xB5, 0x77, 0xEE, 0xC1, 0x9F, 0x23, 0x46,
    0x8C, 0x05, 0x0A, 0x14, 0x28, 0x50, 0xA0, 0x5D, 0xBA, 0x69, 0xD2, 0xB9, 0x6F, 0xDE, 0xA1, 0x5F,
    0xBE, 0x61, 0xC2, 0x99, 0x2F, 0x5E, 0xBC, 0x65, 0xCA, 0x89, 0x0F, 0x1E, 0x3C, 0x78, 0xF0, 0xFD,
    0xE7, 0xD3, 0xBB, 0x6B, 0xD6, 0xB1, 0x7F, 0xFE, 0xE1, 0xDF, 0xA3, 0x5B, 0xB6, 0x71, 0xE2, 0xD9,
    0xAF, 0x43, 0x86, 0x11, 0x22, 0x44, 0x88, 0x0D, 0x1A, 0x34, 0x68, 0xD0, 0xBD, 0x67, 0xCE, 0x81,
    0x1F, 0x3E, 0x7C, 0xF8, 0xED, 0xC7, 0x93, 0x3B, 0x76, 0xEC, 0xC5, 0x97, 0x33, 0x66, 0xCC, 0x85,
    0x17, 0x2E, 0x5C, 0xB8, 0x6D, 0xDA, 0xA9, 0x4F, 0x9E, 0x21, 0x42, 0x84, 0x15, 0x2A, 0x54, 0xA8,
    0x4D, 0x9A, 0x29, 0x52, 0xA4, 0x55, 0xAA, 0x49, 0x92, 0x39, 0x72, 0xE4, 0xD5, 0xB7, 0x73, 0xE6,
    0xD1, 0xBF, 0x63, 0xC6, 0x91, 0x3F, 0x7E, 0xFC, 0xE5, 0xD7, 0xB3, 0x7B, 0xF6, 0xF1, 0xFF, 0xE3,
    0xDB, 0xAB, 0x4B, 0x96, 0x31, 0x62, 0xC4, 0x95, 0x37, 0x6E, 0xDC, 0xA5, 0x57, 0xAE, 0x41, 0x82,
    0x19, 0x32, 0x64, 0xC8, 0x8D, 0x07, 0x0E, 0x1C, 0x38, 0x70, 0xE0, 0xDD, 0xA7, 0x53, 0xA6, 0x51,
    0xA2, 0x59, 0xB2, 0x79, 0xF2, 0xF9, 0xEF, 0xC3, 0x9B, 0x2B, 0x56, 0xAC, 0x45, 0x8A, 0x09, 0x12,
    0x24, 0x48, 0x90, 0x3D, 0x7A, 0xF4, 0xF5, 0xF7, 0xF3, 0xFB, 0xEB, 0xCB, 0x8B, 0x0B, 0x16, 0x2C,
    0x58, 0xB0, 0x7D, 0xFA, 0xE9, 0xCF, 0x83, 0x1B, 0x36, 0x6C, 0xD8, 0xAD, 0x47, 0x8E, 0x01, 0x02
};
static const pnqr_u8 NQ_GF_LOG[256] = {
      0,   0,   1,  25,   2,  50,  26, 198,   3, 223,  51, 238,  27, 104, 199,  75,
      4, 100, 224,  14,  52, 141, 239, 129,  28, 193, 105, 248, 200,   8,  76, 113,
      5, 138, 101,  47, 225,  36,  15,  33,  53, 147, 142, 218, 240,  18, 130,  69,
     29, 181, 194, 125, 106,  39, 249, 185, 201, 154,   9, 120,  77, 228, 114, 166,
      6, 191, 139,  98, 102, 221,  48, 253, 226, 152,  37, 179,  16, 145,  34, 136,
     54, 208, 148, 206, 143, 150, 219, 189, 241, 210,  19,  92, 131,  56,  70,  64,
     30,  66, 182, 163, 195,  72, 126, 110, 107,  58,  40,  84, 250, 133, 186,  61,
    202,  94, 155, 159,  10,  21, 121,  43,  78, 212, 229, 172, 115, 243, 167,  87,
      7, 112, 192, 247, 140, 128,  99,  13, 103,  74, 222, 237,  49, 197, 254,  24,
    227, 165, 153, 119,  38, 184, 180, 124,  17,  68, 146, 217,  35,  32, 137,  46,
     55,  63, 209,  91, 149, 188, 207, 205, 144, 135, 151, 178, 220, 252, 190,  97,
    242,  86, 211, 171,  20,  42,  93, 158, 132,  60,  57,  83,  71, 109,  65, 162,
     31,  45,  67, 216, 183, 123, 164, 118, 196,  23,  73, 236, 127,  12, 111, 246,
    108, 161,  59,  82,  41, 157,  85, 170, 251,  96, 134, 177, 187, 204,  62,  90,
    203,  89,  95, 176, 156, 169, 160,  81,  11, 245,  22, 235, 122, 117,  44, 215,
     79, 174, 213, 233, 230, 231, 173, 232, 116, 214, 244, 234, 168,  80,  88, 175
};
static pnqr_u8 nq_reedSolomonMultiply(pnqr_u8 x, pnqr_u8 y) {
    // GF(2^8) multiplication with primitive polynomial 0x11D via exp/log tables.
    if (x == 0 || y == 0) return 0;
    return NQ_GF_EXP[(int)NQ_GF_LOG[x] + (int)NQ_GF_LOG[y]];
}

static void nq_reedSolomonComputeDivisor(int degree, pnqr_u8 result[]) {
    pnqr_memset(result, 0, (size_t)degree);
    result[degree - 1] = 1;
    pnqr_u8 root = 1;
    for (int i = 0; i < degree; i++) {
        for (int j = 0; j < degree; j++) {
            result[j] = nq_reedSolomonMultiply(result[j], root);
            if (j + 1 < degree) result[j] ^= result[j + 1];
        }
        root = nq_reedSolomonMultiply(root, 0x02);
    }
}

static void nq_reedSolomonComputeRemainder(const pnqr_u8 data[], int dataLen,
        const pnqr_u8 generator[], int degree, pnqr_u8 result[]) {
    pnqr_memset(result, 0, (size_t)degree);
    for (int i = 0; i < dataLen; i++) {
        pnqr_u8 factor = data[i] ^ result[0];
        nq_memmove(&result[0], &result[1], (size_t)(degree - 1));
        result[degree - 1] = 0;
        for (int j = 0; j < degree; j++)
            result[j] ^= nq_reedSolomonMultiply(generator[j], factor);
    }
}

static void nq_addEccAndInterleave(pnqr_u8 data[], int version, int ecl, pnqr_u8 result[]) {
    int numBlocks = NQ_NUM_ERROR_CORRECTION_BLOCKS[ecl][version];
    int blockEccLen = NQ_ECC_CODEWORDS_PER_BLOCK[ecl][version];
    int rawCodewords = nq_getNumRawDataModules(version) / 8;
    int dataLen = nq_getNumDataCodewords(version, ecl);
    int numShortBlocks = numBlocks - rawCodewords % numBlocks;
    int shortBlockDataLen = rawCodewords / numBlocks - blockEccLen;

    pnqr_u8 rsdiv[NQ_REED_SOLOMON_DEGREE_MAX];
    nq_reedSolomonComputeDivisor(blockEccLen, rsdiv);
    const pnqr_u8 *dat = data;
    for (int i = 0; i < numBlocks; i++) {
        int datLen = shortBlockDataLen + (i < numShortBlocks ? 0 : 1);
        pnqr_u8 *ecc = &data[dataLen];
        nq_reedSolomonComputeRemainder(dat, datLen, rsdiv, blockEccLen, ecc);
        for (int j = 0, k = i; j < datLen; j++, k += numBlocks) {
            if (j == shortBlockDataLen) k -= numShortBlocks;
            result[k] = dat[j];
        }
        for (int j = 0, k = dataLen + i; j < blockEccLen; j++, k += numBlocks)
            result[k] = ecc[j];
        dat += datLen;
    }
}

// ---- отрисовка модулей ----
static int nq_getSize(const pnqr_u8 qrcode[]) {
    return qrcode[0];
}

static int nq_getBit(int x, int i) {
    return ((x >> i) & 1) != 0;
}

static int nq_getModuleBounded(const pnqr_u8 qrcode[], int x, int y) {
    int qrsize = qrcode[0];
    int index = y * qrsize + x;
    return nq_getBit(qrcode[(index >> 3) + 1], index & 7);
}

static void nq_setModuleBounded(pnqr_u8 qrcode[], int x, int y, int isDark) {
    int qrsize = qrcode[0];
    int index = y * qrsize + x;
    int bitIndex = index & 7;
    int byteIndex = (index >> 3) + 1;
    if (isDark)
        qrcode[byteIndex] |= (pnqr_u8)(1 << bitIndex);
    else
        qrcode[byteIndex] &= (pnqr_u8)((1 << bitIndex) ^ 0xFF);
}

static void nq_setModuleUnbounded(pnqr_u8 qrcode[], int x, int y, int isDark) {
    int qrsize = qrcode[0];
    if (0 <= x && x < qrsize && 0 <= y && y < qrsize)
        nq_setModuleBounded(qrcode, x, y, isDark);
}

static int nq_getAlignmentPatternPositions(int version, pnqr_u8 result[7]) {
    if (version == 1) return 0;
    int numAlign = version / 7 + 2;
    int step = (version * 8 + numAlign * 3 + 5) / (numAlign * 4 - 4) * 2;
    for (int i = numAlign - 1, pos = version * 4 + 10; i >= 1; i--, pos -= step)
        result[i] = (pnqr_u8)pos;
    result[0] = 6;
    return numAlign;
}

static void nq_fillRectangle(int left, int top, int width, int height, pnqr_u8 qrcode[]) {
    for (int dy = 0; dy < height; dy++) {
        for (int dx = 0; dx < width; dx++)
            nq_setModuleBounded(qrcode, left + dx, top + dy, 1);
    }
}

static void nq_initializeFunctionModules(int version, pnqr_u8 qrcode[]) {
    int qrsize = version * 4 + 17;
    pnqr_memset(qrcode, 0, (size_t)((qrsize * qrsize + 7) / 8 + 1));
    qrcode[0] = (pnqr_u8)qrsize;

    nq_fillRectangle(6, 0, 1, qrsize, qrcode);
    nq_fillRectangle(0, 6, qrsize, 1, qrcode);
    nq_fillRectangle(0, 0, 9, 9, qrcode);
    nq_fillRectangle(qrsize - 8, 0, 8, 9, qrcode);
    nq_fillRectangle(0, qrsize - 8, 9, 8, qrcode);

    pnqr_u8 alignPatPos[7];
    int numAlign = nq_getAlignmentPatternPositions(version, alignPatPos);
    for (int i = 0; i < numAlign; i++) {
        for (int j = 0; j < numAlign; j++) {
            if (!((i == 0 && j == 0) || (i == 0 && j == numAlign - 1) || (i == numAlign - 1 && j == 0)))
                nq_fillRectangle(alignPatPos[i] - 2, alignPatPos[j] - 2, 5, 5, qrcode);
        }
    }

    if (version >= 7) {
        nq_fillRectangle(qrsize - 11, 0, 3, 6, qrcode);
        nq_fillRectangle(0, qrsize - 11, 6, 3, qrcode);
    }
}

static void nq_drawLightFunctionModules(pnqr_u8 qrcode[], int version) {
    int qrsize = nq_getSize(qrcode);
    for (int i = 7; i < qrsize - 7; i += 2) {
        nq_setModuleBounded(qrcode, 6, i, 0);
        nq_setModuleBounded(qrcode, i, 6, 0);
    }

    for (int dy = -4; dy <= 4; dy++) {
        for (int dx = -4; dx <= 4; dx++) {
            int dist = nq_abs(dx);
            if (nq_abs(dy) > dist) dist = nq_abs(dy);
            if (dist == 2 || dist == 4) {
                nq_setModuleUnbounded(qrcode, 3 + dx, 3 + dy, 0);
                nq_setModuleUnbounded(qrcode, qrsize - 4 + dx, 3 + dy, 0);
                nq_setModuleUnbounded(qrcode, 3 + dx, qrsize - 4 + dy, 0);
            }
        }
    }

    pnqr_u8 alignPatPos[7];
    int numAlign = nq_getAlignmentPatternPositions(version, alignPatPos);
    for (int i = 0; i < numAlign; i++) {
        for (int j = 0; j < numAlign; j++) {
            if ((i == 0 && j == 0) || (i == 0 && j == numAlign - 1) || (i == numAlign - 1 && j == 0))
                continue;
            for (int dy = -1; dy <= 1; dy++) {
                for (int dx = -1; dx <= 1; dx++)
                    nq_setModuleBounded(qrcode, alignPatPos[i] + dx, alignPatPos[j] + dy, dx == 0 && dy == 0);
            }
        }
    }

    if (version >= 7) {
        int rem = version;
        for (int i = 0; i < 12; i++)
            rem = (rem << 1) ^ ((rem >> 11) * 0x1F25);
        long bits = (long)version << 12 | rem;
        for (int i = 0; i < 6; i++) {
            for (int j = 0; j < 3; j++) {
                int k = qrsize - 11 + j;
                nq_setModuleBounded(qrcode, k, i, (bits & 1) != 0);
                nq_setModuleBounded(qrcode, i, k, (bits & 1) != 0);
                bits >>= 1;
            }
        }
    }
}

static void nq_drawFormatBits(int ecl, int mask, pnqr_u8 qrcode[]) {
    static const int table[] = {1, 0, 3, 2};
    int data = table[ecl] << 3 | mask;
    int rem = data;
    for (int i = 0; i < 10; i++)
        rem = (rem << 1) ^ ((rem >> 9) * 0x537);
    int bits = (data << 10 | rem) ^ 0x5412;

    for (int i = 0; i <= 5; i++)
        nq_setModuleBounded(qrcode, 8, i, nq_getBit(bits, i));
    nq_setModuleBounded(qrcode, 8, 7, nq_getBit(bits, 6));
    nq_setModuleBounded(qrcode, 8, 8, nq_getBit(bits, 7));
    nq_setModuleBounded(qrcode, 7, 8, nq_getBit(bits, 8));
    for (int i = 9; i < 15; i++)
        nq_setModuleBounded(qrcode, 14 - i, 8, nq_getBit(bits, i));

    int qrsize = nq_getSize(qrcode);
    for (int i = 0; i < 8; i++)
        nq_setModuleBounded(qrcode, qrsize - 1 - i, 8, nq_getBit(bits, i));
    for (int i = 8; i < 15; i++)
        nq_setModuleBounded(qrcode, 8, qrsize - 15 + i, nq_getBit(bits, i));
    nq_setModuleBounded(qrcode, 8, qrsize - 8, 1);
}

static void nq_drawCodewords(const pnqr_u8 data[], int dataLen, pnqr_u8 qrcode[]) {
    int qrsize = nq_getSize(qrcode);
    int i = 0;
    for (int right = qrsize - 1; right >= 1; right -= 2) {
        if (right == 6) right = 5;
        for (int vert = 0; vert < qrsize; vert++) {
            for (int j = 0; j < 2; j++) {
                int x = right - j;
                int upward = ((right + 1) & 2) == 0;
                int y = upward ? qrsize - 1 - vert : vert;
                if (!nq_getModuleBounded(qrcode, x, y) && i < dataLen * 8) {
                    int dark = nq_getBit(data[i >> 3], 7 - (i & 7));
                    nq_setModuleBounded(qrcode, x, y, dark);
                    i++;
                }
            }
        }
    }
}

static void nq_applyMask(const pnqr_u8 functionModules[], pnqr_u8 qrcode[], int mask) {
    int qrsize = nq_getSize(qrcode);
    for (int y = 0; y < qrsize; y++) {
        for (int x = 0; x < qrsize; x++) {
            if (nq_getModuleBounded(functionModules, x, y)) continue;
            int invert;
            switch (mask) {
                case 0:  invert = (x + y) % 2 == 0;                    break;
                case 1:  invert = y % 2 == 0;                          break;
                case 2:  invert = x % 3 == 0;                          break;
                case 3:  invert = (x + y) % 3 == 0;                    break;
                case 4:  invert = (x / 3 + y / 2) % 2 == 0;            break;
                case 5:  invert = x * y % 2 + x * y % 3 == 0;          break;
                case 6:  invert = (x * y % 2 + x * y % 3) % 2 == 0;    break;
                case 7:  invert = ((x + y) % 2 + x * y % 3) % 2 == 0;  break;
                default: return;
            }
            int val = nq_getModuleBounded(qrcode, x, y);
            nq_setModuleBounded(qrcode, x, y, val ^ invert);
        }
    }
}

static int nq_finderPenaltyCountPatterns(const int runHistory[7]) {
    int n = runHistory[1];
    int core = n > 0 && runHistory[2] == n && runHistory[3] == n * 3 &&
               runHistory[4] == n && runHistory[5] == n;
    return (core && runHistory[0] >= n * 4 && runHistory[6] >= n ? 1 : 0)
         + (core && runHistory[6] >= n * 4 && runHistory[0] >= n ? 1 : 0);
}

static void nq_finderPenaltyAddHistory(int currentRunLength, int runHistory[7], int qrsize) {
    if (runHistory[0] == 0)
        currentRunLength += qrsize;
    nq_memmove(&runHistory[1], &runHistory[0], 6 * sizeof(runHistory[0]));
    runHistory[0] = currentRunLength;
}

static int nq_finderPenaltyTerminateAndCount(int currentRunColor, int currentRunLength,
        int runHistory[7], int qrsize) {
    if (currentRunColor) {
        nq_finderPenaltyAddHistory(currentRunLength, runHistory, qrsize);
        currentRunLength = 0;
    }
    currentRunLength += qrsize;
    nq_finderPenaltyAddHistory(currentRunLength, runHistory, qrsize);
    return nq_finderPenaltyCountPatterns(runHistory);
}

// ---- Быстрый скоринг масок для QR до 32 модулей (версии 1..3) ----
// Маски периодичны по x и y с периодом 6; бит x = инверсия модуля (x, y).
static const pnqr_u32 NQ_MASK32[8][12] = {
    {
        0x55555555u, 0xAAAAAAAAu, 0x55555555u, 0xAAAAAAAAu,
        0x55555555u, 0xAAAAAAAAu, 0x55555555u, 0xAAAAAAAAu,
        0x55555555u, 0xAAAAAAAAu, 0x55555555u, 0xAAAAAAAAu
    },
    {
        0xFFFFFFFFu, 0x00000000u, 0xFFFFFFFFu, 0x00000000u,
        0xFFFFFFFFu, 0x00000000u, 0xFFFFFFFFu, 0x00000000u,
        0xFFFFFFFFu, 0x00000000u, 0xFFFFFFFFu, 0x00000000u
    },
    {
        0x49249249u, 0x49249249u, 0x49249249u, 0x49249249u,
        0x49249249u, 0x49249249u, 0x49249249u, 0x49249249u,
        0x49249249u, 0x49249249u, 0x49249249u, 0x49249249u
    },
    {
        0x49249249u, 0x24924924u, 0x92492492u, 0x49249249u,
        0x24924924u, 0x92492492u, 0x49249249u, 0x24924924u,
        0x92492492u, 0x49249249u, 0x24924924u, 0x92492492u
    },
    {
        0xC71C71C7u, 0xC71C71C7u, 0x38E38E38u, 0x38E38E38u,
        0xC71C71C7u, 0xC71C71C7u, 0x38E38E38u, 0x38E38E38u,
        0xC71C71C7u, 0xC71C71C7u, 0x38E38E38u, 0x38E38E38u
    },
    {
        0xFFFFFFFFu, 0x41041041u, 0x49249249u, 0x55555555u,
        0x49249249u, 0x41041041u, 0xFFFFFFFFu, 0x41041041u,
        0x49249249u, 0x55555555u, 0x49249249u, 0x41041041u
    },
    {
        0xFFFFFFFFu, 0xC71C71C7u, 0xDB6DB6DBu, 0x55555555u,
        0x6DB6DB6Du, 0x71C71C71u, 0xFFFFFFFFu, 0xC71C71C7u,
        0xDB6DB6DBu, 0x55555555u, 0x6DB6DB6Du, 0x71C71C71u
    },
    {
        0x55555555u, 0x38E38E38u, 0x71C71C71u, 0xAAAAAAAAu,
        0xC71C71C7u, 0x8E38E38Eu, 0x55555555u, 0x38E38E38u,
        0x71C71C71u, 0xAAAAAAAAu, 0xC71C71C7u, 0x8E38E38Eu
    }
};

static const pnqr_u64 NQ_MASK64[8][12] = {
    {
        0x5555555555555555ULL, 0xAAAAAAAAAAAAAAAAULL, 0x5555555555555555ULL, 0xAAAAAAAAAAAAAAAAULL,
        0x5555555555555555ULL, 0xAAAAAAAAAAAAAAAAULL, 0x5555555555555555ULL, 0xAAAAAAAAAAAAAAAAULL,
        0x5555555555555555ULL, 0xAAAAAAAAAAAAAAAAULL, 0x5555555555555555ULL, 0xAAAAAAAAAAAAAAAAULL
    },
    {
        0xFFFFFFFFFFFFFFFFULL, 0x0000000000000000ULL, 0xFFFFFFFFFFFFFFFFULL, 0x0000000000000000ULL,
        0xFFFFFFFFFFFFFFFFULL, 0x0000000000000000ULL, 0xFFFFFFFFFFFFFFFFULL, 0x0000000000000000ULL,
        0xFFFFFFFFFFFFFFFFULL, 0x0000000000000000ULL, 0xFFFFFFFFFFFFFFFFULL, 0x0000000000000000ULL
    },
    {
        0x9249249249249249ULL, 0x9249249249249249ULL, 0x9249249249249249ULL, 0x9249249249249249ULL,
        0x9249249249249249ULL, 0x9249249249249249ULL, 0x9249249249249249ULL, 0x9249249249249249ULL,
        0x9249249249249249ULL, 0x9249249249249249ULL, 0x9249249249249249ULL, 0x9249249249249249ULL
    },
    {
        0x9249249249249249ULL, 0x4924924924924924ULL, 0x2492492492492492ULL, 0x9249249249249249ULL,
        0x4924924924924924ULL, 0x2492492492492492ULL, 0x9249249249249249ULL, 0x4924924924924924ULL,
        0x2492492492492492ULL, 0x9249249249249249ULL, 0x4924924924924924ULL, 0x2492492492492492ULL
    },
    {
        0x71C71C71C71C71C7ULL, 0x71C71C71C71C71C7ULL, 0x8E38E38E38E38E38ULL, 0x8E38E38E38E38E38ULL,
        0x71C71C71C71C71C7ULL, 0x71C71C71C71C71C7ULL, 0x8E38E38E38E38E38ULL, 0x8E38E38E38E38E38ULL,
        0x71C71C71C71C71C7ULL, 0x71C71C71C71C71C7ULL, 0x8E38E38E38E38E38ULL, 0x8E38E38E38E38E38ULL
    },
    {
        0xFFFFFFFFFFFFFFFFULL, 0x1041041041041041ULL, 0x9249249249249249ULL, 0x5555555555555555ULL,
        0x9249249249249249ULL, 0x1041041041041041ULL, 0xFFFFFFFFFFFFFFFFULL, 0x1041041041041041ULL,
        0x9249249249249249ULL, 0x5555555555555555ULL, 0x9249249249249249ULL, 0x1041041041041041ULL
    },
    {
        0xFFFFFFFFFFFFFFFFULL, 0x71C71C71C71C71C7ULL, 0xB6DB6DB6DB6DB6DBULL, 0x5555555555555555ULL,
        0xDB6DB6DB6DB6DB6DULL, 0x1C71C71C71C71C71ULL, 0xFFFFFFFFFFFFFFFFULL, 0x71C71C71C71C71C7ULL,
        0xB6DB6DB6DB6DB6DBULL, 0x5555555555555555ULL, 0xDB6DB6DB6DB6DB6DULL, 0x1C71C71C71C71C71ULL
    },
    {
        0x5555555555555555ULL, 0x8E38E38E38E38E38ULL, 0x1C71C71C71C71C71ULL, 0xAAAAAAAAAAAAAAAAULL,
        0x71C71C71C71C71C7ULL, 0xE38E38E38E38E38EULL, 0x5555555555555555ULL, 0x8E38E38E38E38E38ULL,
        0x1C71C71C71C71C71ULL, 0xAAAAAAAAAAAAAAAAULL, 0x71C71C71C71C71C7ULL, 0xE38E38E38E38E38EULL
    }
};

static int nq_popcount32(pnqr_u32 x) {
    x = x - ((x >> 1) & 0x55555555u);
    x = (x & 0x33333333u) + ((x >> 2) & 0x33333333u);
    x = (x + (x >> 4)) & 0x0F0F0F0Fu;
    return (int)((x * 0x01010101u) >> 24);
}

// N3 (1:1:3:1:1 с 4 светлыми модулями по краям) через массив длин серий.
// Точное совпадение с исходным run-history алгоритмом Nayuki, но без
// сдвига истории на каждом переходе.
static int nq_lineN3Bits(pnqr_u32 bits, int size, pnqr_u32 valid) {
    int runs[72];
    int nr = 0, p = 0, color = 0;
    pnqr_u32 changes = (bits ^ (bits << 1)) & valid;
    while (changes != 0) {
        int x = __builtin_ctz(changes);
        changes &= changes - 1;
        runs[nr++] = x - p;
        color ^= 1;
        p = x;
    }
    runs[nr++] = size - p;
    if (color == 1) runs[nr++] = 0;   // виртуальная светлая серия в конце
    if (nr < 7) return 0;             // нужно минимум 7 серий: L D L D L D L
    runs[0] += size;                   // виртуальное светлое поле слева
    runs[nr - 1] += size;              // и справа
    int res = 0;
    for (int k = 1; k + 5 < nr; k += 2) {
        int n = runs[k];
        if (runs[k + 1] == n && runs[k + 2] == n * 3 &&
            runs[k + 3] == n && runs[k + 4] == n) {
            int left = runs[k - 1], right = runs[k + 5];
            res += (right >= n * 4 && left >= n) + (left >= n * 4 && right >= n);
        }
    }
    return res;
}

static int nq_lineN1Bits(pnqr_u32 r, int size, pnqr_u32 valid) {
    pnqr_u32 nr = (~r) & valid;
    pnqr_u32 win = (size >= 5) ? ((1u << (size - 4)) - 1u) : 0u;
    pnqr_u32 s1 = (r & (r >> 1) & (r >> 2) & (r >> 3) & (r >> 4)) & win;
    pnqr_u32 s0 = (nr & (nr >> 1) & (nr >> 2) & (nr >> 3) & (nr >> 4)) & win;
    pnqr_u32 st1 = s1 & ~(r << 1);
    pnqr_u32 st0 = s0 & ~(nr << 1);
    return nq_popcount32(s1) + nq_popcount32(s0)
         + 2 * (nq_popcount32(st1) + nq_popcount32(st0));
}

// Транспонирование битовой матрицы 32x32: a'[x] bit y == a[y] bit x.
static void nq_transpose32(pnqr_u32 a[32]) {
    pnqr_u32 m = 0x0000FFFFu;
    for (int j = 16; j != 0; ) {
        for (int k = 0; k < 32; k = (k + j + 1) & ~j) {
            pnqr_u32 t = ((a[k] >> j) ^ a[k + j]) & m;
            a[k] ^= t << j;
            a[k + j] ^= t;
        }
        j >>= 1;
        if (j) m ^= m << j;
    }
}

static long nq_penaltyRows32(const pnqr_u32 rows[32], int size) {
    pnqr_u32 valid = (size == 32) ? 0xFFFFFFFFu : ((1u << size) - 1u);
    long result = 0;
    for (int y = 0; y < size; y++) {
        result += nq_lineN1Bits(rows[y], size, valid);
        result += nq_lineN3Bits(rows[y], size, valid) * NQ_PENALTY_N3;
    }
    for (int y = 0; y < size - 1; y++) {
        pnqr_u32 a = rows[y], b = rows[y + 1];
        pnqr_u32 v1 = a & b;
        pnqr_u32 v0 = (~a & ~b) & valid;
        pnqr_u32 blk1 = v1 & (v1 >> 1);
        pnqr_u32 blk0 = v0 & (v0 >> 1);
        result += (long)(nq_popcount32(blk1) + nq_popcount32(blk0)) * NQ_PENALTY_N2;
    }
    int dark = 0;
    for (int y = 0; y < size; y++) dark += nq_popcount32(rows[y]);

    pnqr_u32 cols[32];
    for (int i = 0; i < 32; i++) cols[i] = 0;
    for (int y = 0; y < size; y++) cols[y] = rows[y];
    nq_transpose32(cols);
    for (int x = 0; x < size; x++) {
        result += nq_lineN1Bits(cols[x], size, valid);
        result += nq_lineN3Bits(cols[x], size, valid) * NQ_PENALTY_N3;
    }

    int total = size * size;
    int diff = dark * 20 - total * 10;
    if (diff < 0) diff = -diff;
    int k = (diff + total - 1) / total - 1;
    result += (long)k * NQ_PENALTY_N4;
    return result;
}

// ---- Быстрый 64-битный скоринг масок для QR v4..v10 (размеры 33..57) ----
static int nq_popcount64(pnqr_u64 x) {
    x = x - ((x >> 1) & 0x5555555555555555ULL);
    x = (x & 0x3333333333333333ULL) + ((x >> 2) & 0x3333333333333333ULL);
    x = (x + (x >> 4)) & 0x0F0F0F0F0F0F0F0FULL;
    return (int)((x * 0x0101010101010101ULL) >> 56);
}

static int nq_lineN3Bits64(pnqr_u64 bits, int size, pnqr_u64 valid) {
    int runs[80];
    int nr = 0, p = 0, color = 0;
    pnqr_u64 changes = (bits ^ (bits << 1)) & valid;
    while (changes != 0) {
        int x = __builtin_ctzll(changes);
        changes &= changes - 1;
        runs[nr++] = x - p;
        color ^= 1;
        p = x;
    }
    runs[nr++] = size - p;
    if (color == 1) runs[nr++] = 0;
    if (nr < 7) return 0;
    runs[0] += size;
    runs[nr - 1] += size;
    int res = 0;
    for (int k = 1; k + 5 < nr; k += 2) {
        int n = runs[k];
        if (runs[k + 1] == n && runs[k + 2] == n * 3 &&
            runs[k + 3] == n && runs[k + 4] == n) {
            int left = runs[k - 1], right = runs[k + 5];
            res += (right >= n * 4 && left >= n) + (left >= n * 4 && right >= n);
        }
    }
    return res;
}

static int nq_lineN1Bits64(pnqr_u64 r, int size, pnqr_u64 valid) {
    pnqr_u64 nr = (~r) & valid;
    pnqr_u64 win = (size >= 5) ? ((1ULL << (size - 4)) - 1ULL) : 0ULL;
    pnqr_u64 s1 = (r & (r >> 1) & (r >> 2) & (r >> 3) & (r >> 4)) & win;
    pnqr_u64 s0 = (nr & (nr >> 1) & (nr >> 2) & (nr >> 3) & (nr >> 4)) & win;
    pnqr_u64 st1 = s1 & ~(r << 1);
    pnqr_u64 st0 = s0 & ~(nr << 1);
    return nq_popcount64(s1) + nq_popcount64(s0)
         + 2 * (nq_popcount64(st1) + nq_popcount64(st0));
}

static void nq_transpose64(pnqr_u64 a[64]) {
    pnqr_u64 m = 0x00000000FFFFFFFFULL;
    for (int j = 32; j != 0; ) {
        for (int k = 0; k < 64; k = (k + j + 1) & ~j) {
            pnqr_u64 t = ((a[k] >> j) ^ a[k + j]) & m;
            a[k] ^= t << j;
            a[k + j] ^= t;
        }
        j >>= 1;
        if (j) m ^= m << j;
    }
}

static long nq_penaltyRows64(const pnqr_u64 rows[64], int size) {
    pnqr_u64 valid = (size == 64) ? ~0ULL : ((1ULL << size) - 1ULL);
    long result = 0;
    for (int y = 0; y < size; y++) {
        result += nq_lineN1Bits64(rows[y], size, valid);
        result += nq_lineN3Bits64(rows[y], size, valid) * NQ_PENALTY_N3;
    }
    for (int y = 0; y < size - 1; y++) {
        pnqr_u64 a = rows[y], b = rows[y + 1];
        pnqr_u64 v1 = a & b;
        pnqr_u64 v0 = (~a & ~b) & valid;
        pnqr_u64 blk1 = v1 & (v1 >> 1);
        pnqr_u64 blk0 = v0 & (v0 >> 1);
        result += (long)(nq_popcount64(blk1) + nq_popcount64(blk0)) * NQ_PENALTY_N2;
    }
    int dark = 0;
    for (int y = 0; y < size; y++) dark += nq_popcount64(rows[y]);

    pnqr_u64 cols[64];
    for (int i = 0; i < 64; i++) cols[i] = 0;
    for (int y = 0; y < size; y++) cols[y] = rows[y];
    nq_transpose64(cols);
    for (int x = 0; x < size; x++) {
        result += nq_lineN1Bits64(cols[x], size, valid);
        result += nq_lineN3Bits64(cols[x], size, valid) * NQ_PENALTY_N3;
    }

    int total = size * size;
    int diff = dark * 20 - total * 10;
    if (diff < 0) diff = -diff;
    int k = (diff + total - 1) / total - 1;
    result += (long)k * NQ_PENALTY_N4;
    return result;
}

static pnqr_u64 nq_readRowBits64(const pnqr_u8 buf[], int bitPos, int size) {
    int byteIdx = bitPos >> 3;
    int off = bitPos & 7;
    int nbytes = (off + size + 7) >> 3;   // для size<=57 максимум 8 байт
    pnqr_u64 v = 0;
    for (int k = 0; k < nbytes; k++)
        v |= (pnqr_u64)buf[1 + byteIdx + k] << (8 * k);
    pnqr_u64 mask = (size == 64) ? ~0ULL : ((1ULL << size) - 1ULL);
    return (v >> off) & mask;
}

static void nq_rowsDrawFormatBits64(pnqr_u64 rows[64], int qrsize, int ecl, int mask) {
    static const int table[] = {1, 0, 3, 2};
    int data = table[ecl] << 3 | mask;
    int rem = data;
    for (int i = 0; i < 10; i++)
        rem = (rem << 1) ^ ((rem >> 9) * 0x537);
    int bits = (data << 10 | rem) ^ 0x5412;
#define NQ_RSET64(xx, yy, bb) do { \
        if (bb) rows[yy] |= (pnqr_u64)(1ULL << (xx)); \
        else    rows[yy] &= ~(pnqr_u64)(1ULL << (xx)); \
    } while (0)
    for (int i = 0; i <= 5; i++) NQ_RSET64(8, i, (bits >> i) & 1);
    NQ_RSET64(8, 7, (bits >> 6) & 1);
    NQ_RSET64(8, 8, (bits >> 7) & 1);
    NQ_RSET64(7, 8, (bits >> 8) & 1);
    for (int i = 9; i < 15; i++) NQ_RSET64(14 - i, 8, (bits >> i) & 1);
    for (int i = 0; i < 8; i++) NQ_RSET64(qrsize - 1 - i, 8, (bits >> i) & 1);
    for (int i = 8; i < 15; i++) NQ_RSET64(8, qrsize - 15 + i, (bits >> i) & 1);
    NQ_RSET64(8, qrsize - 8, 1);
#undef NQ_RSET64
}

static void nq_writeRows64(pnqr_u8 qrcode[], const pnqr_u64 rows[64], int size) {
    pnqr_u64 valid = (size == 64) ? ~0ULL : ((1ULL << size) - 1ULL);
    pnqr_u64 acc = 0;
    int accBits = 0, out = 1;
    for (int y = 0; y < size; y++) {
        acc |= (rows[y] & valid) << accBits;
        accBits += size;
        while (accBits >= 8) {
            qrcode[out++] = (pnqr_u8)(acc & 0xFF);
            acc >>= 8;
            accBits -= 8;
        }
    }
    if (accBits > 0) qrcode[out] = (pnqr_u8)(acc & 0xFF);
}

static pnqr_u32 nq_readRowBits32(const pnqr_u8 buf[], int bitPos, int size) {
    int byteIdx = bitPos >> 3;
    int off = bitPos & 7;
    int nbytes = (off + size + 7) >> 3;
    pnqr_u64 v = 0;
    for (int k = 0; k < nbytes; k++)
        v |= (pnqr_u64)buf[1 + byteIdx + k] << (8 * k);
    pnqr_u32 mask = (size == 32) ? 0xFFFFFFFFu : ((1u << size) - 1u);
    return (pnqr_u32)((v >> off) & mask);
}

static void nq_rowsDrawFormatBits(pnqr_u32 rows[32], int qrsize, int ecl, int mask) {
    static const int table[] = {1, 0, 3, 2};
    int data = table[ecl] << 3 | mask;
    int rem = data;
    for (int i = 0; i < 10; i++)
        rem = (rem << 1) ^ ((rem >> 9) * 0x537);
    int bits = (data << 10 | rem) ^ 0x5412;
#define NQ_RSET(xx, yy, bb) do {         if (bb) rows[yy] |= (pnqr_u32)(1u << (xx));         else    rows[yy] &= ~(pnqr_u32)(1u << (xx));     } while (0)
    for (int i = 0; i <= 5; i++) NQ_RSET(8, i, (bits >> i) & 1);
    NQ_RSET(8, 7, (bits >> 6) & 1);
    NQ_RSET(8, 8, (bits >> 7) & 1);
    NQ_RSET(7, 8, (bits >> 8) & 1);
    for (int i = 9; i < 15; i++) NQ_RSET(14 - i, 8, (bits >> i) & 1);
    for (int i = 0; i < 8; i++) NQ_RSET(qrsize - 1 - i, 8, (bits >> i) & 1);
    for (int i = 8; i < 15; i++) NQ_RSET(8, qrsize - 15 + i, (bits >> i) & 1);
    NQ_RSET(8, qrsize - 8, 1);
#undef NQ_RSET
}

static void nq_writeRows32(pnqr_u8 qrcode[], const pnqr_u32 rows[32], int size) {
    pnqr_u32 valid = (size == 32) ? 0xFFFFFFFFu : ((1u << size) - 1u);
    pnqr_u64 acc = 0;
    int accBits = 0, out = 1;
    for (int y = 0; y < size; y++) {
        acc |= (pnqr_u64)(rows[y] & valid) << accBits;
        accBits += size;
        while (accBits >= 8) {
            qrcode[out++] = (pnqr_u8)(acc & 0xFF);
            acc >>= 8;
            accBits -= 8;
        }
    }
    if (accBits > 0) qrcode[out] = (pnqr_u8)(acc & 0xFF);
}

static long nq_getPenaltyScore(const pnqr_u8 qrcode[]) {
    int qrsize = nq_getSize(qrcode);
    long result = 0;

    for (int y = 0; y < qrsize; y++) {
        int runColor = 0;
        int runX = 0;
        int runHistory[7] = {0};
        for (int x = 0; x < qrsize; x++) {
            if (nq_getModuleBounded(qrcode, x, y) == runColor) {
                runX++;
                if (runX == 5) result += NQ_PENALTY_N1;
                else if (runX > 5) result++;
            } else {
                nq_finderPenaltyAddHistory(runX, runHistory, qrsize);
                if (!runColor)
                    result += nq_finderPenaltyCountPatterns(runHistory) * NQ_PENALTY_N3;
                runColor = nq_getModuleBounded(qrcode, x, y);
                runX = 1;
            }
        }
        result += nq_finderPenaltyTerminateAndCount(runColor, runX, runHistory, qrsize) * NQ_PENALTY_N3;
    }
    for (int x = 0; x < qrsize; x++) {
        int runColor = 0;
        int runY = 0;
        int runHistory[7] = {0};
        for (int y = 0; y < qrsize; y++) {
            if (nq_getModuleBounded(qrcode, x, y) == runColor) {
                runY++;
                if (runY == 5) result += NQ_PENALTY_N1;
                else if (runY > 5) result++;
            } else {
                nq_finderPenaltyAddHistory(runY, runHistory, qrsize);
                if (!runColor)
                    result += nq_finderPenaltyCountPatterns(runHistory) * NQ_PENALTY_N3;
                runColor = nq_getModuleBounded(qrcode, x, y);
                runY = 1;
            }
        }
        result += nq_finderPenaltyTerminateAndCount(runColor, runY, runHistory, qrsize) * NQ_PENALTY_N3;
    }

    for (int y = 0; y < qrsize - 1; y++) {
        for (int x = 0; x < qrsize - 1; x++) {
            int color = nq_getModuleBounded(qrcode, x, y);
            if (color == nq_getModuleBounded(qrcode, x + 1, y) &&
                color == nq_getModuleBounded(qrcode, x, y + 1) &&
                color == nq_getModuleBounded(qrcode, x + 1, y + 1))
                result += NQ_PENALTY_N2;
        }
    }

    int dark = 0;
    for (int y = 0; y < qrsize; y++) {
        for (int x = 0; x < qrsize; x++) {
            if (nq_getModuleBounded(qrcode, x, y)) dark++;
        }
    }
    int total = qrsize * qrsize;
    int k = (int)((nq_labs(dark * 20L - total * 10L) + total - 1) / total) - 1;
    result += k * NQ_PENALTY_N4;
    return result;
}

// ---- сегменты ----
static int nq_calcSegmentBitLength(int mode, size_t numChars) {
    if (numChars > (size_t)NQ_INT16_MAX) return NQ_LENGTH_OVERFLOW;
    long result = (long)numChars;
    if (mode == NQ_MODE_NUMERIC)
        result = (result * 10 + 2) / 3;
    else if (mode == NQ_MODE_ALPHANUMERIC)
        result = (result * 11 + 1) / 2;
    else if (mode == NQ_MODE_BYTE)
        result *= 8;
    else if (mode == NQ_MODE_KANJI)
        result *= 13;
    else if (mode == NQ_MODE_ECI && numChars == 0)
        result = 3 * 8;
    else
        return NQ_LENGTH_OVERFLOW;
    if (result > NQ_INT16_MAX) return NQ_LENGTH_OVERFLOW;
    return (int)result;
}

static size_t nq_calcSegmentBufferSize(int mode, size_t numChars) {
    int temp = nq_calcSegmentBitLength(mode, numChars);
    if (temp == NQ_LENGTH_OVERFLOW) return NQ_SIZE_MAX;
    return ((size_t)temp + 7) / 8;
}

static int nq_numCharCountBits(int mode, int version) {
    int i = (version + 7) / 17;
    switch (mode) {
        case NQ_MODE_NUMERIC: {
            static const int temp[] = {10, 12, 14};
            return temp[i];
        }
        case NQ_MODE_ALPHANUMERIC: {
            static const int temp[] = {9, 11, 13};
            return temp[i];
        }
        case NQ_MODE_BYTE: {
            static const int temp[] = {8, 16, 16};
            return temp[i];
        }
        case NQ_MODE_KANJI: {
            static const int temp[] = {8, 10, 12};
            return temp[i];
        }
        case NQ_MODE_ECI:
            return 0;
        default:
            return -1;
    }
}

static int nq_getTotalBits(const NayukiQrSegment segs[], size_t len, int version) {
    long result = 0;
    for (size_t i = 0; i < len; i++) {
        int numChars = segs[i].numChars;
        int bitLength = segs[i].bitLength;
        int ccbits = nq_numCharCountBits(segs[i].mode, version);
        if (ccbits < 0 || numChars >= (1L << ccbits))
            return NQ_LENGTH_OVERFLOW;
        result += 4L + ccbits + bitLength;
        if (result > NQ_INT16_MAX)
            return NQ_LENGTH_OVERFLOW;
    }
    return (int)result;
}

static NayukiQrSegment nq_makeNumeric(const char *digits, pnqr_u8 buf[]) {
    NayukiQrSegment result;
    size_t len = pnqr_strlen(digits);
    result.mode = NQ_MODE_NUMERIC;
    int bitLen = nq_calcSegmentBitLength(result.mode, len);
    result.numChars = (int)len;
    if (bitLen > 0)
        pnqr_memset(buf, 0, ((size_t)bitLen + 7) / 8);
    result.bitLength = 0;

    unsigned int accumData = 0;
    int accumCount = 0;
    for (; *digits != 0; digits++) {
        char c = *digits;
        accumData = accumData * 10 + (unsigned int)(c - '0');
        accumCount++;
        if (accumCount == 3) {
            nq_appendBitsToBuffer(accumData, 10, buf, &result.bitLength);
            accumData = 0;
            accumCount = 0;
        }
    }
    if (accumCount > 0)
        nq_appendBitsToBuffer(accumData, accumCount * 3 + 1, buf, &result.bitLength);
    result.data = buf;
    return result;
}

static NayukiQrSegment nq_makeAlphanumeric(const char *text, pnqr_u8 buf[]) {
    NayukiQrSegment result;
    size_t len = pnqr_strlen(text);
    result.mode = NQ_MODE_ALPHANUMERIC;
    int bitLen = nq_calcSegmentBitLength(result.mode, len);
    result.numChars = (int)len;
    if (bitLen > 0)
        pnqr_memset(buf, 0, ((size_t)bitLen + 7) / 8);
    result.bitLength = 0;

    unsigned int accumData = 0;
    int accumCount = 0;
    for (; *text != 0; text++) {
        int idx = nq_alnumIndex(*text);
        if (idx < 0) idx = 0;
        accumData = accumData * 45 + (unsigned int)idx;
        accumCount++;
        if (accumCount == 2) {
            nq_appendBitsToBuffer(accumData, 11, buf, &result.bitLength);
            accumData = 0;
            accumCount = 0;
        }
    }
    if (accumCount > 0)
        nq_appendBitsToBuffer(accumData, 6, buf, &result.bitLength);
    result.data = buf;
    return result;
}

static int nq_encodeSegmentsAdvanced(const NayukiQrSegment segs[], size_t len, int ecl,
        int minVersion, int maxVersion, int mask, int boostEcl,
        pnqr_u8 tempBuffer[], pnqr_u8 qrcode[], int *outMask) {
    if (minVersion < NQ_VERSION_MIN || maxVersion > NQ_VERSION_MAX ||
        minVersion > maxVersion || (ecl < 0 || ecl > 3) ||
        mask < -1 || mask > 7) {
        qrcode[0] = 0;
        if (outMask) *outMask = 0;
        return 0;
    }

    int version, dataUsedBits;
    for (version = minVersion; ; version++) {
        int dataCapacityBits = nq_getNumDataCodewords(version, ecl) * 8;
        dataUsedBits = nq_getTotalBits(segs, len, version);
        if (dataUsedBits != NQ_LENGTH_OVERFLOW && dataUsedBits <= dataCapacityBits)
            break;
        if (version >= maxVersion) {
            qrcode[0] = 0;
            if (outMask) *outMask = 0;
            return 0;
        }
    }

    for (int i = NQ_ECC_MEDIUM; i <= NQ_ECC_HIGH; i++) {
        if (boostEcl && dataUsedBits <= nq_getNumDataCodewords(version, i) * 8)
            ecl = i;
    }

    pnqr_memset(qrcode, 0, (size_t)NQ_BUFFER_LEN_FOR_VERSION(version));
    int bitLen = 0;
    for (size_t i = 0; i < len; i++) {
        const NayukiQrSegment *seg = &segs[i];
        nq_appendBitsToBuffer((unsigned int)seg->mode, 4, qrcode, &bitLen);
        nq_appendBitsToBuffer((unsigned int)seg->numChars, nq_numCharCountBits(seg->mode, version), qrcode, &bitLen);
        for (int j = 0; j < seg->bitLength; j++) {
            int bit = (seg->data[j >> 3] >> (7 - (j & 7))) & 1;
            nq_appendBitsToBuffer((unsigned int)bit, 1, qrcode, &bitLen);
        }
    }

    int dataCapacityBits = nq_getNumDataCodewords(version, ecl) * 8;
    int terminatorBits = dataCapacityBits - bitLen;
    if (terminatorBits > 4) terminatorBits = 4;
    nq_appendBitsToBuffer(0, terminatorBits, qrcode, &bitLen);
    nq_appendBitsToBuffer(0, (8 - bitLen % 8) % 8, qrcode, &bitLen);

    for (pnqr_u8 padByte = 0xEC; bitLen < dataCapacityBits; padByte ^= 0xEC ^ 0x11)
        nq_appendBitsToBuffer(padByte, 8, qrcode, &bitLen);

    nq_addEccAndInterleave(qrcode, version, ecl, tempBuffer);
    nq_initializeFunctionModules(version, qrcode);
    nq_drawCodewords(tempBuffer, nq_getNumRawDataModules(version) / 8, qrcode);
    nq_drawLightFunctionModules(qrcode, version);
    nq_initializeFunctionModules(version, tempBuffer);

    int maskApplied = 0;
    if (mask == NQ_MASK_AUTO) {
        int qrsize = nq_getSize(qrcode);
        if (qrsize <= 32) {
            // Быстрый путь (версии 1..3, размеры 21/25/29): битовая матрица в u32.
            pnqr_u32 base[32], func[32], rows[32], bestRows[32];
            pnqr_u32 valid = (qrsize == 32) ? 0xFFFFFFFFu : ((1u << qrsize) - 1u);
            for (int y = 0; y < qrsize; y++) {
                base[y] = nq_readRowBits32(qrcode, y * qrsize, qrsize);
                func[y] = nq_readRowBits32(tempBuffer, y * qrsize, qrsize);
            }
            long minPenalty = NQ_LONG_MAX;
            for (int m = 0; m < 8; m++) {
                for (int y = 0; y < qrsize; y++)
                    rows[y] = base[y] ^ (NQ_MASK32[m][y % 12] & ~func[y] & valid);
                nq_rowsDrawFormatBits(rows, qrsize, ecl, m);
                long penalty = nq_penaltyRows32(rows, qrsize);
                if (penalty < minPenalty) {
                    minPenalty = penalty;
                    mask = m;
                    for (int y = 0; y < qrsize; y++) bestRows[y] = rows[y];
                }
            }
            nq_writeRows32(qrcode, bestRows, qrsize);
            maskApplied = 1;
        } else if (qrsize <= 57) {
            // Быстрый путь для v4..v10 (размеры 33..57): та же битовая логика в u64.
            pnqr_u64 base[64], func[64], rows[64], bestRows[64];
            pnqr_u64 valid = (1ULL << qrsize) - 1ULL;
            for (int y = 0; y < qrsize; y++) {
                base[y] = nq_readRowBits64(qrcode, y * qrsize, qrsize);
                func[y] = nq_readRowBits64(tempBuffer, y * qrsize, qrsize);
            }
            long minPenalty = NQ_LONG_MAX;
            for (int m = 0; m < 8; m++) {
                for (int y = 0; y < qrsize; y++)
                    rows[y] = base[y] ^ (NQ_MASK64[m][y % 12] & ~func[y] & valid);
                nq_rowsDrawFormatBits64(rows, qrsize, ecl, m);
                long penalty = nq_penaltyRows64(rows, qrsize);
                if (penalty < minPenalty) {
                    minPenalty = penalty;
                    mask = m;
                    for (int y = 0; y < qrsize; y++) bestRows[y] = rows[y];
                }
            }
            nq_writeRows64(qrcode, bestRows, qrsize);
            maskApplied = 1;
        } else {
            long minPenalty = NQ_LONG_MAX;
            for (int i = 0; i < 8; i++) {
                nq_applyMask(tempBuffer, qrcode, i);
                nq_drawFormatBits(ecl, i, qrcode);
                long penalty = nq_getPenaltyScore(qrcode);
                if (penalty < minPenalty) {
                    mask = i;
                    minPenalty = penalty;
                }
                nq_applyMask(tempBuffer, qrcode, i);
            }
        }
    }
    if (!maskApplied) {
        nq_applyMask(tempBuffer, qrcode, mask);
        nq_drawFormatBits(ecl, mask, qrcode);
    }
    if (outMask) *outMask = mask;
    return 1;
}

static int nq_encodeText(const char *text, pnqr_u8 tempBuffer[], pnqr_u8 qrcode[],
        int ecl, int minVersion, int maxVersion, int mask, int boostEcl, int *outMask) {
    size_t textLen = pnqr_strlen(text);
    if (textLen == 0)
        return nq_encodeSegmentsAdvanced(0, 0, ecl, minVersion, maxVersion,
                                         mask, boostEcl, tempBuffer, qrcode, outMask);
    size_t bufLen = (size_t)NQ_BUFFER_LEN_FOR_VERSION(maxVersion);

    NayukiQrSegment seg;
    if (nq_isNumeric(text)) {
        if (nq_calcSegmentBufferSize(NQ_MODE_NUMERIC, textLen) > bufLen)
            goto fail;
        seg = nq_makeNumeric(text, tempBuffer);
    } else if (nq_isAlphanumeric(text)) {
        if (nq_calcSegmentBufferSize(NQ_MODE_ALPHANUMERIC, textLen) > bufLen)
            goto fail;
        seg = nq_makeAlphanumeric(text, tempBuffer);
    } else {
        if (textLen > bufLen)
            goto fail;
        for (size_t i = 0; i < textLen; i++)
            tempBuffer[i] = (pnqr_u8)text[i];
        seg.mode = NQ_MODE_BYTE;
        seg.bitLength = nq_calcSegmentBitLength(seg.mode, textLen);
        if (seg.bitLength == NQ_LENGTH_OVERFLOW)
            goto fail;
        seg.numChars = (int)textLen;
        seg.data = tempBuffer;
    }
    return nq_encodeSegmentsAdvanced(&seg, 1, ecl, minVersion, maxVersion,
                                     mask, boostEcl, tempBuffer, qrcode, outMask);

fail:
    qrcode[0] = 0;
    if (outMask) *outMask = 0;
    return 0;
}


// ---- публичный API (см. qr.h) ----

size_t qr_buffer_len_for_version(int version) {
    if (version < NQ_VERSION_MIN || version > PN_QR_MAX_VERSION)
        return 0;
    return (size_t)NQ_BUFFER_LEN_FOR_VERSION(version);
}

int qr_get_module(const QrMatrix *qr, int x, int y) {
    if (!qr || x < 0 || y < 0 || x >= qr->size || y >= qr->size)
        return 0;
    int index = y * qr->size + x;
    size_t byteIndex = (size_t)(index >> 3) + 1;
    if (byteIndex >= sizeof(qr->modules))
        return 0;
    return (qr->modules[byteIndex] >> (index & 7)) & 1;
}

int qr_encode_text(const char *text, QrMatrix *out) {
    if (!text || !out)
        return -1;
    size_t len = pnqr_strlen(text);
    if (len == 0)
        return -1;

    pnqr_u8 tempBuffer[PN_QR_MAX_BYTES];
    pnqr_u8 qrcode[PN_QR_MAX_BYTES];
    int mask = 0;
    if (!nq_encodeText(text, tempBuffer, qrcode, NQ_ECC_MEDIUM,
                       NQ_VERSION_MIN, PN_QR_MAX_VERSION,
                       NQ_MASK_AUTO, 0 /* boostEcl=false */, &mask))
        return -1;

    int size = qrcode[0];
    if (size < 4 * NQ_VERSION_MIN + 17 ||
        size > 4 * PN_QR_MAX_VERSION + 17)
        return -1;
    int version = (size - 17) / 4;
    size_t bufLen = qr_buffer_len_for_version(version);
    if (bufLen == 0 || bufLen > sizeof(out->modules))
        return -1;

    pnqr_memset(out->modules, 0, sizeof(out->modules));
    for (size_t i = 0; i < bufLen; i++)
        out->modules[i] = qrcode[i];

    out->size = size;
    out->version = version;
    out->mask = mask;
    out->mode = nq_isNumeric(text) ? 0
             : (nq_isAlphanumeric(text) ? 1 : 2);
    return 0;
}
