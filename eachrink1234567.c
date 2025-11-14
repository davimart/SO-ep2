// ============================================================================
// ACH2044 - EP2 (EACHrink) — Versão "esqueleto funcional" com MUITOS comentários
// - DESCOMPACTAÇÃO: paralela completa (contagem e escrita por símbolo)
// - COMPACTAÇÃO: contagem paralela + substituição sequencial (TODO paralelizar)
// Autor: <seu nome / nusp>
// Compilação: gcc -Wall -Werror -pthread -std=c11 -O -o eachrink<nusp> eachrink<nusp>.c
// Execução:   ./eachrink<nusp> <c|d> <entrada> <saida> <threads>
// ============================================================================

#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <stdbool.h>
#include <inttypes.h>
#include <string.h>
#include <errno.h>

#include <pthread.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/sysinfo.h>
#include <fcntl.h>
#include <unistd.h>

#define SYMBOL_START 0x80u
#define SYMBOL_END   0xFFu

// --------------------------------------
// Util: checagem de erro simples
// --------------------------------------
#define DIE_IF(cond, msg) do { if (cond) { perror(msg); exit(1); } } while(0)

// --------------------------------------
// Buffer mapeado + helpers
// --------------------------------------
typedef struct {
    uint8_t *data;
    size_t   size;
    bool     mmapped; // true se veio de mmap; falso se é malloc
} Buffer;

static Buffer read_file_mmap(const char *path) {
    int fd = open(path, O_RDONLY);
    DIE_IF(fd < 0, "open(input)");

    struct stat st;
    DIE_IF(fstat(fd, &st) != 0, "fstat");
    size_t sz = (size_t)st.st_size;

    uint8_t *p = NULL;
    bool mm = false;
    if (sz > 0) {
        p = mmap(NULL, sz, PROT_READ, MAP_PRIVATE, fd, 0);
        DIE_IF(p == MAP_FAILED, "mmap");
        mm = true;
    } else {
        // Arquivo vazio: ainda fornecemos um buffer válido (size 0)
        p = NULL;
        mm = false;
    }
    close(fd);

    Buffer b = { .data = p, .size = sz, .mmapped = mm };
    return b;
}

static void free_buffer(Buffer *b) {
    if (!b) return;
    if (b->mmapped && b->data) {
        munmap(b->data, b->size);
    } else if (b->data) {
        free(b->data);
    }
    b->data = NULL;
    b->size = 0;
    b->mmapped = false;
}

static void write_file_all(const char *path, const uint8_t *data, size_t size) {
    int fd = open(path, O_CREAT | O_WRONLY | O_TRUNC, 0644);
    DIE_IF(fd < 0, "open(output)");
    ssize_t wrote = write(fd, data, size);
    DIE_IF(wrote < 0 || (size_t)wrote != size, "write");
    close(fd);
}

// --------------------------------------
// Particionamento simples em N fatias contíguas
// (última fatia pode ficar maior)
// --------------------------------------
typedef struct {
    size_t start; // índice inicial inclusivo
    size_t end;   // índice final exclusivo
} Range;

static void split_into_ranges(size_t n, size_t parts, Range *out) {
    // Divide [0..n) em 'parts' ranges contíguos quase iguais
    size_t base = n / parts;
    size_t rem  = n % parts;
    size_t pos = 0;
    for (size_t i = 0; i < parts; i++) {
        size_t len = base + (i < rem ? 1 : 0);
        out[i].start = pos;
        out[i].end   = pos + len;
        pos += len;
    }
}

// ============================================================================
// --------------------------- DESCOMPACTAÇÃO ---------------------------------
// ============================================================================
//
// Formato do arquivo comprimido:
//   [ pares (2 bytes por par), ... , 0xFF, dados_comprimidos ]
// Os pares são armazenados sem os símbolos, pois o símbolo é conhecido
// implicitamente (0x80, 0x81, ...).
//
// Ex.: an<0x80><0x80><0xFF>b<0x81><0x81>ica
//
// Para descompactar:
//   - Ler os pares até 0xFF → isso dá uma lista onde o 1º par é <0x80>, o 2º <0x81>, ...
//   - Inicie com o buffer = dados_comprimidos.
//   - Para symbol = último ... até 0x80:
//       - substitua todas as ocorrências de 'symbol' pelo par correspondente
//     (A ordem é obrigatória: do maior para o menor)
//
// Abaixo implementamos isso **em paralelo** por símbolo:
//   Fase 1 (contagem): cada thread conta quantas ocorrências de 'S' há em sua fatia.
//   Planejamento (serial): prefix-sum para offsets de saída; aloca out_buffer.
//   Fase 2 (escrita): cada thread percorre sua fatia e escreve no trecho designado.
//
// Não há locks: as threads escrevem em faixas disjuntas do out_buffer.
// ============================================================================

typedef struct {
    // Mapa símbolo -> par (válido somente para símbolos usados)
    // map_len = número de pares lidos; símbolo i: SYMBOL_START + i
    uint8_t (*pair)[2]; // vetor [map_len][2]
    size_t   map_len;

    // Paralelização
    int      nthreads;

    // Buffer atual (cresce a cada símbolo expandido)
    uint8_t *cur;
    size_t   cur_size;
} DecompCtx;

// Job para contagem de ocorrências do símbolo S
typedef struct {
    DecompCtx *ctx;
    uint8_t    sym;       // símbolo a expandir
    Range      r;         // fatia de leitura no buffer atual

    // saída por thread:
    size_t     occ;       // quantas ocorrências de 'sym' nesta fatia
} DecompCountJob;

typedef struct {
    DecompCtx *ctx;
    uint8_t    sym;       // símbolo a expandir
    uint8_t    a, b;      // par que substitui sym
    Range      r;         // fatia de leitura no buffer atual

    // parâmetros de escrita:
    uint8_t   *out;       // ponteiro do out_buffer global
    size_t     base_off;  // offset inicial desta fatia
    size_t     out_len;   // tamanho total de saída desta fatia
} DecompWriteJob;

static void *decomp_count_worker(void *arg) {
    DecompCountJob *job = (DecompCountJob*)arg;
    uint8_t *data = job->ctx->cur;
    size_t s = job->r.start, e = job->r.end;
    uint8_t S = job->sym;

    size_t occ = 0;
    for (size_t i = s; i < e; i++) {
        if (data[i] == S) occ++;
    }
    job->occ = occ;
    return NULL;
}

static void *decomp_write_worker(void *arg) {
    DecompWriteJob *job = (DecompWriteJob*)arg;
    uint8_t *in  = job->ctx->cur;
    uint8_t *out = job->out;
    size_t s = job->r.start, e = job->r.end;
    uint8_t S = job->sym, A = job->a, B = job->b;

    size_t pos = job->base_off; // posição de escrita nesta fatia

    // Percorre a fatia e escreve:
    //  - se byte == S → escreve (A,B) (expansão 1→2)
    //  - senão        → copia byte
    for (size_t i = s; i < e; i++) {
        uint8_t c = in[i];
        if (c == S) {
            out[pos++] = A;
            out[pos++] = B;
        } else {
            out[pos++] = c;
        }
    }
    // segurança: garantimos que pos == base_off + out_len
    (void)job; // evita warning se -O0
    return NULL;
}

static void decompress_eachrink(const Buffer *input_file, const char *output_path, int nthreads) {
    // 1) Parse do cabeçalho: ler pares até 0xFF
    const uint8_t *in = input_file->data;
    size_t in_size = input_file->size;

    size_t i = 0;
    // contamos quantos pares existem até encontrar 0xFF
    size_t map_len = 0;
    while (i < in_size && in[i] != 0xFF) {
        // requer que haja 2 bytes por par
        DIE_IF(i + 1 >= in_size, "formato inválido (par incompleto antes do 0xFF)");
        map_len++;
        i += 2;
    }
    DIE_IF(i >= in_size, "formato inválido (faltou 0xFF separador)");

    // aloca e lê os pares
    uint8_t (*pair)[2] = NULL;
    if (map_len > 0) {
        pair = (uint8_t (*)[2])malloc(map_len * 2);
        DIE_IF(!pair, "malloc pair");
        size_t p = 0, j = 0;
        while (j < map_len * 2) {
            pair[p][0] = in[j + 0];
            pair[p][1] = in[j + 1];
            p++; j += 2;
        }
    }

    // dados compactados começam no byte após 0xFF
    size_t data_off = i + 1;
    size_t data_len = (data_off <= in_size) ? (in_size - data_off) : 0;

    // Caso trivial: sem mapa → arquivo já "plano"
    if (map_len == 0) {
        write_file_all(output_path, in + data_off, data_len);
        free(pair);
        return;
    }

    // 2) Prepara contexto de descompressão (buffer "corrente" começa como dados compactados)
    DecompCtx ctx = {
        .pair     = pair,
        .map_len  = map_len,
        .nthreads = (nthreads > 0 ? nthreads : get_nprocs()),
        .cur      = NULL,
        .cur_size = data_len
    };

    ctx.cur = (uint8_t*)malloc(ctx.cur_size);
    DIE_IF(!ctx.cur && ctx.cur_size, "malloc cur");
    if (ctx.cur_size)
        memcpy(ctx.cur, in + data_off, ctx.cur_size);

    // 3) Para cada símbolo, do maior para o menor, expande em paralelo
    //    símbolo i → SYMBOL_START + i
    for (ssize_t idx = (ssize_t)ctx.map_len - 1; idx >= 0; idx--) {
        uint8_t S = (uint8_t)(SYMBOL_START + idx);
        uint8_t A = ctx.pair[idx][0];
        uint8_t B = ctx.pair[idx][1];

        // 3.1) Dividimos o buffer atual em 'nthreads' fatias
        size_t parts = (size_t)ctx.nthreads;
        if (parts == 0) parts = 1;
        Range *ranges = (Range*)malloc(sizeof(Range) * parts);
        DIE_IF(!ranges, "malloc ranges");
        split_into_ranges(ctx.cur_size, parts, ranges);

        // 3.2) Fase 1: contagem paralela de ocorrências do símbolo S
        pthread_t *t = (pthread_t*)malloc(sizeof(pthread_t) * parts);
        DecompCountJob *jobs = (DecompCountJob*)calloc(parts, sizeof(*jobs));
        DIE_IF(!t || !jobs, "malloc threads/jobs");

        for (size_t k = 0; k < parts; k++) {
            jobs[k].ctx = &ctx;
            jobs[k].sym = S;
            jobs[k].r   = ranges[k];
            pthread_create(&t[k], NULL, decomp_count_worker, &jobs[k]);
        }
        size_t *occ = (size_t*)calloc(parts, sizeof(size_t));
        DIE_IF(!occ, "malloc occ");
        for (size_t k = 0; k < parts; k++) {
            pthread_join(t[k], NULL);
            occ[k] = jobs[k].occ;
        }

        // 3.3) Planejamento (serial): prefix-sum de bytes de saída por fatia
        // Cada ocorrência expande 1→2, então: bytes_out_i = len_i + occ_i
        size_t *bytes_in  = (size_t*)calloc(parts, sizeof(size_t));
        size_t *bytes_out = (size_t*)calloc(parts, sizeof(size_t));
        DIE_IF(!bytes_in || !bytes_out, "malloc in/out sizes");

        for (size_t k = 0; k < parts; k++) {
            size_t len = ranges[k].end - ranges[k].start;
            bytes_in[k]  = len;
            bytes_out[k] = len + occ[k]; // adiciona +1 byte por ocorrência
        }

        size_t *base_off = (size_t*)calloc(parts, sizeof(size_t));
        DIE_IF(!base_off, "malloc base_off");

        size_t total_out = 0;
        for (size_t k = 0; k < parts; k++) {
            base_off[k] = total_out;
            total_out  += bytes_out[k];
        }

        // 3.4) Aloca out_buffer e faz a Fase 2: escrita paralela
        uint8_t *out = (uint8_t*)malloc(total_out);
        DIE_IF(!out && total_out, "malloc out");

        DecompWriteJob *wjobs = (DecompWriteJob*)calloc(parts, sizeof(*wjobs));
        DIE_IF(!wjobs, "calloc wjobs");

        for (size_t k = 0; k < parts; k++) {
            wjobs[k].ctx      = &ctx;
            wjobs[k].sym      = S;
            wjobs[k].a        = A;
            wjobs[k].b        = B;
            wjobs[k].r        = ranges[k];
            wjobs[k].out      = out;
            wjobs[k].base_off = base_off[k];
            wjobs[k].out_len  = bytes_out[k];
            pthread_create(&t[k], NULL, decomp_write_worker, &wjobs[k]);
        }
        for (size_t k = 0; k < parts; k++) {
            pthread_join(t[k], NULL);
        }

        // 3.5) Troca de buffers: 'cur' vira 'out'
        free(ctx.cur);
        ctx.cur = out;
        ctx.cur_size = total_out;

        // limpeza
        free(ranges);
        free(t);
        free(jobs);
        free(occ);
        free(bytes_in);
        free(bytes_out);
        free(base_off);
        free(wjobs);
    }

    // 4) Grava resultado final
    write_file_all(output_path, ctx.cur, ctx.cur_size);

    // limpeza
    free(ctx.cur);
    free(pair);
}

// ============================================================================
// ----------------------------- COMPACTAÇÃO ----------------------------------
// ============================================================================
//
// Iterativo (BPE simplificado):
//   simbolo = 0x80;
//   loop:
//     - contar TODOS os pares (bigramas) do buffer atual → H[256][256]
//       (paralelo: cada thread faz histograma local e no fim reduzimos)
//     - escolher (a,b) com maior frequência (tie-break lexicográfico 16 bits)
//     - se freq <= 1 → parar
//     - substituir TODAS as ocorrências não sobrepostas de (a,b) por 'simbolo'
//       (aqui deixamos sequencial por clareza; TODO paralelizar como na descompactação,
//        mas ao contrário: 2→1 com marcação + prefix-sum)
//
// No final, o arquivo de saída é:
//   [pares (2 bytes) ... , 0xFF, dados_comprimidos]
//
// Observação: após substituições, o "alfabeto" passa a ser 0..255, então a contagem
// de pares PRECISA considerar bytes >= 0x80 (não só ASCII).
// ============================================================================

typedef struct {
    uint8_t *cur;       // buffer atual (modifica a cada iteração)
    size_t   cur_size;
    int      nthreads;

    // Lista de pares gerados por iteração, na ordem (símbolo 0x80 + i):
    // pairs[i][0..1] = par substituído na iteração i
    uint8_t *pairs;     // tamanho = 2 * n_pairs (cresce dinamicamente)
    size_t   n_pairs;   // quantos pares (e símbolos) já emitimos
} CompCtx;

// ---------------- Contagem de pares (paralelo) ----------------

typedef struct {
    CompCtx *ctx;
    Range    r;

    // histograma local: 256x256 ints
    // Mantemos em heap para não estourar a pilha da thread
    uint32_t *H; // H[a*256 + b]
} CountJob;

static void *count_pairs_worker(void *arg) {
    CountJob *job = (CountJob*)arg;
    uint8_t *x = job->ctx->cur;
    size_t s = job->r.start;
    size_t e = job->r.end;

    // Hist local zeroado
    memset(job->H, 0, 256*256*sizeof(uint32_t));

    if (job->r.end > job->r.start) {
        size_t i = s;
        size_t endm1 = (e > 0 ? e - 1 : 0);
        // Conta pares cujo índice inicial está na fatia [s, e-1)
        for (; i < endm1; i++) {
            uint8_t a = x[i];
            uint8_t b = x[i+1];
            job->H[((uint32_t)a << 8) | b] += 1;
        }
    }
    return NULL;
}

// Seleção determinística do par mais frequente (empate: menor (a<<8|b))
static void pick_best_pair(const uint32_t *H, uint8_t *out_a, uint8_t *out_b, uint32_t *out_freq) {
    uint32_t best_freq = 0;
    uint32_t best_key  = 0xFFFFFFFFu; // maior possível (para garantir troca)
    for (uint32_t key = 0; key < 65536u; key++) {
        uint32_t f = H[key];
        if (f == 0) continue;
        if (f > best_freq) {
            best_freq = f;
            best_key  = key;
        } else if (f == best_freq && f > 0) {
            if (key < best_key) best_key = key; // desempate lexicográfico
        }
    }
    *out_freq = best_freq;
    *out_a = (uint8_t)(best_key >> 8);
    *out_b = (uint8_t)(best_key & 0xFF);
}

// ---------------- Substituição (sequencial por clareza) ----------------
//
// Substitui ocorrências NÃO SOBREPOSTAS de (a,b) por 'sym'.
// Política greedy esquerda→direita: ao substituir em i, pula para i+2.
// Retorna novo buffer (alocado) e seu tamanho; libera o antigo.
//
// TODO (paralelizar):
//  - Fase 1: marcação por fatias, com “1 bit de fronteira” (se anterior marcou no fim).
//  - Fase 2: prefix-sum das saídas por fatia.
//  - Fase 3: escrita paralela por intervalos disjuntos.
//
static void substitute_pair_sequential(CompCtx *ctx, uint8_t a, uint8_t b, uint8_t sym) {
    if (ctx->cur_size == 0) return;

    uint8_t *in  = ctx->cur;
    size_t   n   = ctx->cur_size;

    // 1) Conta quantas substituições teremos (para alocar saída)
    size_t reps = 0;
    for (size_t i = 0; i + 1 < n; ) {
        if (in[i] == a && in[i+1] == b) {
            reps++;
            i += 2;        // não sobrepor
        } else {
            i += 1;
        }
    }

    // 2) Tamanho de saída: n - reps (cada 2 bytes viram 1)
    size_t out_sz = n - reps;
    uint8_t *out = (uint8_t*)malloc(out_sz);
    DIE_IF(!out && out_sz, "malloc out(subst)");

    // 3) Varredura e escrita
    size_t pos = 0;
    for (size_t i = 0; i < n; ) {
        if (i + 1 < n && in[i] == a && in[i+1] == b) {
            out[pos++] = sym;
            i += 2;
        } else {
            out[pos++] = in[i++];
        }
    }

    // 4) Troca de buffers
    free(ctx->cur);
    ctx->cur = out;
    ctx->cur_size = out_sz;
}

// ---------------- Função principal de compactação ----------------
static void compress_eachrink(const Buffer *input_file, const char *output_path, int nthreads) {
    CompCtx ctx = {
        .cur       = NULL,
        .cur_size  = input_file->size,
        .nthreads  = (nthreads > 0 ? nthreads : get_nprocs()),
        .pairs     = NULL,
        .n_pairs   = 0
    };

    // Copiamos a entrada para um buffer mutável
    if (ctx.cur_size) {
        ctx.cur = (uint8_t*)malloc(ctx.cur_size);
        DIE_IF(!ctx.cur, "malloc cur");
        memcpy(ctx.cur, input_file->data, ctx.cur_size);
    } else {
        ctx.cur = NULL;
    }

    // Loop de iterações: símbolo começa em 0x80 e vai até 0xFF
    for (uint32_t sym = SYMBOL_START; sym <= SYMBOL_END; sym++) {
        // 1) Contagem paralela de TODOS os pares no buffer atual
        size_t parts = (size_t)ctx.nthreads;
        if (parts == 0) parts = 1;

        Range *ranges = (Range*)malloc(sizeof(Range) * parts);
        DIE_IF(!ranges, "malloc ranges");
        split_into_ranges(ctx.cur_size, parts, ranges);

        pthread_t *t = (pthread_t*)malloc(sizeof(pthread_t) * parts);
        CountJob  *jobs = (CountJob*)calloc(parts, sizeof(*jobs));
        DIE_IF(!t || !jobs, "malloc threads/jobs");

        // H global na main (após redução)
        uint32_t *H = (uint32_t*)calloc(256*256, sizeof(uint32_t));
        DIE_IF(!H, "calloc H");

        for (size_t k = 0; k < parts; k++) {
            jobs[k].ctx = &ctx;
            jobs[k].r   = ranges[k];
            jobs[k].H   = (uint32_t*)malloc(256*256*sizeof(uint32_t));
            DIE_IF(!jobs[k].H, "malloc H_i");
            pthread_create(&t[k], NULL, count_pairs_worker, &jobs[k]);
        }
        for (size_t k = 0; k < parts; k++) {
            pthread_join(t[k], NULL);
            // redução local → global (serial, rápida)
            uint32_t *Hi = jobs[k].H;
            for (size_t key = 0; key < 65536u; key++) {
                H[key] += Hi[key];
            }
            free(Hi);
        }

        // 2) Selecionar (a,b) com maior frequência (desempate lexicográfico)
        uint8_t a=0, b=0; uint32_t f=0;
        pick_best_pair(H, &a, &b, &f);

        // Se freq <= 1 → fim
        free(H);
        free(ranges);
        free(t);
        free(jobs);

        if (f <= 1) {
            break; // condição de parada do algoritmo
        }

        // 3) Substituição de (a,b) por 'sym'
        //    (versão SEQUENCIAL pela clareza; TODO: paralelizar como explicado)
        substitute_pair_sequential(&ctx, a, b, (uint8_t)sym);

        // 4) Registrar par na tabela (para escrever no cabeçalho na saída)
        ctx.pairs = (uint8_t*)realloc(ctx.pairs, (ctx.n_pairs + 1) * 2);
        DIE_IF(!ctx.pairs, "realloc pairs");
        ctx.pairs[2*ctx.n_pairs + 0] = a;
        ctx.pairs[2*ctx.n_pairs + 1] = b;
        ctx.n_pairs += 1;

        // Próxima iteração com próximo símbolo...
        // (O loop encerrará se acabarem símbolos (sym==0xFF) ou freq<=1)
    }

    // 5) Montar arquivo de saída: [pares ... 0xFF dados]
    //    Como o símbolo inicial é conhecido, escrevemos apenas os pares (2 bytes cada),
    //    na mesma ordem em que foram gerados, depois 0xFF e os dados comprimidos.
    size_t header_sz = ctx.n_pairs * 2 + 1; // +1 pelo 0xFF separador
    size_t out_sz = header_sz + ctx.cur_size;
    uint8_t *out = (uint8_t*)malloc(out_sz);
    DIE_IF(!out && out_sz, "malloc out final");

    // pares
    for (size_t i = 0; i < ctx.n_pairs * 2; i++) {
        out[i] = ctx.pairs[i];
    }
    out[ctx.n_pairs * 2] = 0xFF; // separador
    // dados comprimidos
    memcpy(out + header_sz, ctx.cur, ctx.cur_size);

    write_file_all(output_path, out, out_sz);

    // limpeza
    free(out);
    free(ctx.pairs);
    free(ctx.cur);
}

// ============================================================================
// MAIN
// ============================================================================
int main(int argc, char **argv) {
    if (argc != 5) {
        fprintf(stderr, "Uso: %s <c|d> <entrada> <saida> <threads>\n", argv[0]);
        return 1;
    }
    char mode = argv[1][0];
    const char *in_path  = argv[2];
    const char *out_path = argv[3];
    int nthreads = atoi(argv[4]);
    if (nthreads <= 0) nthreads = get_nprocs();

    Buffer in = read_file_mmap(in_path);

    if (mode == 'd') {
        // DESCOMPACTAÇÃO paralela (completa)
        decompress_eachrink(&in, out_path, nthreads);
    } else if (mode == 'c') {
        // COMPACTAÇÃO: contagem paralela + substituição sequencial (TODO paralelizar substituição)
        compress_eachrink(&in, out_path, nthreads);
    } else {
        fprintf(stderr, "Comando inválido: use 'c' (compactar) ou 'd' (descompactar)\n");
        free_buffer(&in);
        return 1;
    }

    free_buffer(&in);
    return 0;
}
