/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Guest program: a small CPU benchmark in the spirit of CoreMark (written
   for this project): linked-list search, reversal and merge sort, 16-bit
   matrix arithmetic, a number-scanning state machine, and a CRC-16 over
   the results. argv[1] is the iteration count; the output is a checksum,
   timing is measured outside. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#define LIST 600
#define MAT 32
#define TEXT 2048

typedef struct node {
    struct node* next;
    int16_t data;
    int16_t idx;
} node;

static node pool[LIST];
static int16_t A[MAT][MAT], B[MAT][MAT];
static int32_t C[MAT][MAT];
static char text[TEXT];
static uint32_t seed = 12345;

static uint32_t lcg(void) {
    seed = seed * 1103515245u + 12345u;
    return seed >> 8;
}

static uint16_t crc16(uint16_t crc, uint16_t v) {
    for (int i = 0; i < 16; ++i) {
        const int bit = ((crc ^ v) & 1);
        crc >>= 1;
        v >>= 1;
        if (bit) crc ^= 0xA001;
    }
    return crc;
}

static node* list_build(void) {
    for (int i = 0; i < LIST; ++i) {
        pool[i].data = (int16_t)(lcg() & 0x7fff);
        pool[i].idx = (int16_t)i;
        pool[i].next = i + 1 < LIST ? &pool[i + 1] : NULL;
    }
    return &pool[0];
}

static node* list_reverse(node* l) {
    node* r = NULL;
    while (l) {
        node* n = l->next;
        l->next = r;
        r = l;
        l = n;
    }
    return r;
}

static node* list_find(node* l, int16_t v) {
    while (l && l->data != v) l = l->next;
    return l;
}

static int cmp_data(const node* a, const node* b) { return a->data - b->data; }
static int cmp_idx(const node* a, const node* b) { return a->idx - b->idx; }

/* Bottom-up merge sort of a singly linked list. */
static node* list_sort(node* l, int (*cmp)(const node*, const node*)) {
    for (int k = 1;; k *= 2) {
        node *p = l, *tail = NULL;
        l = NULL;
        int merges = 0;
        while (p) {
            ++merges;
            node* q = p;
            int ps = 0;
            for (int i = 0; i < k && q; ++i, q = q->next) ++ps;
            int qs = k;
            while (ps > 0 || (qs > 0 && q)) {
                node* e;
                if (ps == 0) {
                    e = q, q = q->next, --qs;
                } else if (qs == 0 || !q || cmp(p, q) <= 0) {
                    e = p, p = p->next, --ps;
                } else {
                    e = q, q = q->next, --qs;
                }
                if (tail) tail->next = e;
                else l = e;
                tail = e;
            }
            p = q;
        }
        tail->next = NULL;
        if (merges <= 1) return l;
    }
}

static uint16_t bench_list(uint16_t crc, int iter) {
    node* l = list_build();
    for (int i = 0; i < 40; ++i) {
        node* f = list_find(l, (int16_t)(pool[(i * 37 + iter) % LIST].data));
        crc = crc16(crc, f ? (uint16_t)f->idx : 0xffff);
        crc = crc16(crc, list_find(l, -1) ? 1 : 0);
    }
    l = list_reverse(l);
    l = list_sort(l, cmp_data);
    crc = crc16(crc, (uint16_t)l->data);
    l = list_sort(l, cmp_idx);
    for (node* n = l; n; n = n->next) crc = crc16(crc, (uint16_t)n->data);
    return crc;
}

static uint16_t bench_matrix(uint16_t crc, int iter) {
    for (int i = 0; i < MAT; ++i)
        for (int j = 0; j < MAT; ++j) {
            A[i][j] = (int16_t)((i * 7 + j * 3 + iter) & 0xff);
            B[i][j] = (int16_t)((i ^ j) + iter);
        }
    for (int i = 0; i < MAT; ++i)
        for (int j = 0; j < MAT; ++j) A[i][j] = (int16_t)(A[i][j] + 3);
    for (int i = 0; i < MAT; ++i)
        for (int j = 0; j < MAT; ++j) {
            int32_t s = 0;
            for (int k = 0; k < MAT; ++k) s += A[i][k] * B[k][j];
            C[i][j] = s;
        }
    int32_t sum = 0;
    for (int i = 0; i < MAT; ++i)
        for (int j = 0; j < MAT; ++j) sum += (C[i][j] >> 2) & 0x7f;
    crc = crc16(crc, (uint16_t)sum);
    for (int i = 0; i < MAT; ++i) {
        int32_t s = 0;
        for (int j = 0; j < MAT; ++j) s += A[i][j] * (int32_t)B[j][i];
        crc = crc16(crc, (uint16_t)s);
    }
    return crc;
}

enum { S_START, S_INT, S_FRAC, S_EXP, S_SIGN, S_BAD };

static uint16_t bench_state(uint16_t crc) {
    int counts[6] = {0};
    int st = S_START;
    for (int i = 0; i < TEXT; ++i) {
        const char c = text[i];
        if (c == ',') {
            counts[st]++;
            st = S_START;
            continue;
        }
        switch (st) {
        case S_START:
            st = (c >= '0' && c <= '9') ? S_INT : (c == '-' || c == '+') ? S_SIGN : S_BAD;
            break;
        case S_SIGN:
            st = (c >= '0' && c <= '9') ? S_INT : S_BAD;
            break;
        case S_INT:
            st = c == '.' ? S_FRAC : (c >= '0' && c <= '9') ? S_INT : (c == 'e') ? S_EXP : S_BAD;
            break;
        case S_FRAC:
            st = (c >= '0' && c <= '9') ? S_FRAC : (c == 'e') ? S_EXP : S_BAD;
            break;
        case S_EXP:
            st = ((c >= '0' && c <= '9') || c == '-') ? S_EXP : S_BAD;
            break;
        default:
            break;
        }
    }
    for (int i = 0; i < 6; ++i) crc = crc16(crc, (uint16_t)counts[i]);
    return crc;
}

int main(int argc, char** argv) {
    const int iters = argc > 1 ? atoi(argv[1]) : 2000;
    static const char* tok[] = {"5012", "1.23e5", "-874", "+12", "x7", "3.5", "9e-2", "--1", "42"};
    int at = 0;
    while (at < TEXT - 12) {
        const char* t = tok[lcg() % 9];
        while (*t && at < TEXT - 2) text[at++] = *t++;
        text[at++] = ',';
    }
    uint16_t crc = 0;
    for (int i = 0; i < iters; ++i) {
        crc = bench_list(crc, i);
        crc = bench_matrix(crc, i);
        crc = bench_state(crc);
    }
    printf("bench iterations %d crc %04x\n", iters, crc);
    return 0;
}
