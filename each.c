// ============================================================================
// EACHrink — Esqueleto enxuto com blocos lógicos + duas mains
//   - main  : modo EP ( ./prog <c|d> <entrada> <saida> <threads> )
//   - main2 : processa TODOS .txt e .chrinked em ./arquivos_teste → ./resultados
//             e compara arquivos de mesmo nome entre as pastas
//   - leitura/escrita separadas; compress/decompress só assinaturas (TODO)
// ============================================================================

#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <errno.h>
#include <dirent.h>
#include <sys/stat.h>

#ifdef _WIN32
#include <direct.h>
#define MKDIR(p) _mkdir(p)
#else
#define MKDIR(p) mkdir((p), 0755)
#endif

// ============================================================================
// [BLOCO] Tipos básicos
// ============================================================================
typedef struct
{
    uint8_t *data;
    size_t size;
} Buffer;

// ============================================================================
// [BLOCO] Assinaturas (por fazer): compressão e descompressão
//   - Implemente a lógica nessas funções depois. Por ora, stubs retornam cópia.
//   - Recebem nthreads para quando você paralelizar.
// ============================================================================
Buffer compress_eachrink(const Buffer *input, int nthreads);   // TODO
Buffer decompress_eachrink(const Buffer *input, int nthreads); // TODO
// ============================================================================
// [BLOCO] Implementações de stubs (retornam cópia — substitua depois)
// ============================================================================
Buffer compress_eachrink(const Buffer *input, int nthreads)
{
    (void)nthreads;
    Buffer out = {0};
    if (input->size == 0)
        return out;
    out.data = (uint8_t *)malloc(input->size);
    if (!out.data)
        return out;
    memcpy(out.data, input->data, input->size);
    out.size = input->size;
    return out;
}

Buffer decompress_eachrink(const Buffer *input, int nthreads)
{
    (void)nthreads;
    Buffer out = {0};
    if (input->size == 0)
        return out;
    out.data = (uint8_t *)malloc(input->size);
    if (!out.data)
        return out;
    memcpy(out.data, input->data, input->size);
    out.size = input->size;
    return out;
}

// ============================================================================
// [BLOCO] Leitura
// ============================================================================
static Buffer read_file(const char *path)
{
    Buffer b = {0};
    FILE *f = fopen(path, "rb");
    if (!f)
    {
        fprintf(stderr, "[ERRO] Abrindo '%s': %s\n", path, strerror(errno));
        return b;
    }
    if (fseek(f, 0, SEEK_END) != 0)
    {
        fclose(f);
        return b;
    }
    long n = ftell(f);
    if (n < 0)
    {
        fclose(f);
        return b;
    }
    rewind(f);

    if (n == 0)
    {
        fclose(f);
        return b;
    }
    b.data = (uint8_t *)malloc((size_t)n);
    if (!b.data)
    {
        fclose(f);
        return b;
    }
    b.size = (size_t)n;

    size_t rd = fread(b.data, 1, b.size, f);
    if (rd != b.size)
    {
        fprintf(stderr, "[ERRO] Lendo '%s'\n", path);
        free(b.data);
        b.data = NULL;
        b.size = 0;
    }
    fclose(f);
    return b;
}

static void free_buffer(Buffer *b)
{
    if (!b)
        return;
    free(b->data);
    b->data = NULL;
    b->size = 0;
}

// ============================================================================
// [BLOCO] Escrita
// ============================================================================
static int ensure_dir(const char *dir)
{
    struct stat st;
    if (stat(dir, &st) == 0 && (st.st_mode & S_IFDIR))
        return 0;
    if (MKDIR(dir) != 0 && errno != EEXIST)
    {
        fprintf(stderr, "[ERRO] Criando dir '%s': %s\n", dir, strerror(errno));
        return -1;
    }
    return 0;
}

static int write_file_buffer(const char *path, const Buffer *buf)
{
    FILE *f = fopen(path, "wb");
    if (!f)
    {
        fprintf(stderr, "[ERRO] Abrindo saída '%s': %s\n", path, strerror(errno));
        return -1;
    }
    if (buf->size && fwrite(buf->data, 1, buf->size, f) != buf->size)
    {
        fprintf(stderr, "[ERRO] Escrevendo '%s'\n", path);
        fclose(f);
        return -1;
    }
    fclose(f);
    return 0;
}

// ============================================================================
// [BLOCO] main — modo EP (./prog <c|d> <entrada> <saida> <threads>)
// ============================================================================
int main2(int argc, char **argv)
{
    /* Formato esperado:
       ./prog <c|d> <entrada> <saida> <threads>
       (programa + 4 args => argc == 5)
    */
    if (argc != 5)
    {
        fprintf(stderr, "Uso: %s <c|d> <entrada> <saida> <threads>\n", argv[0]);
        return 1;
    }

    char mode = argv[1][0];
    const char *in_path = argv[2];
    const char *out_path = argv[3];

    int nthreads = atoi(argv[4]);
    if (nthreads <= 0)
    {
        nthreads = 1;
    }

    Buffer in = read_file(in_path);
    /* read_file() retorna .data=NULL e .size=0 para arquivo vazio (OK),
       mas .data=NULL e .size!=0 indica erro de leitura/alocação. */
    if (in.data == NULL && in.size != 0)
    {
        fprintf(stderr, "[ERRO] Leitura de '%s'\n", in_path);
        return 1;
    }

    Buffer out = (Buffer){0};

    if (mode == 'c')
    {
        out = compress_eachrink(&in, nthreads);
    }
    else if (mode == 'd')
    {
        out = decompress_eachrink(&in, nthreads);
    }
    else
    {
        fprintf(stderr, "Modo inválido: use 'c' (compactar) ou 'd' (descompactar).\n");
        free_buffer(&in);
        return 1;
    }

    if (write_file_buffer(out_path, &out) != 0)
    {
        fprintf(stderr, "[ERRO] Escrita em '%s'\n", out_path);
        free_buffer(&out);
        free_buffer(&in);
        return 1;
    }

    free_buffer(&out);
    free_buffer(&in);
    return 0;
}

// ============================================================================
// [BLOCO] main2 — processa TODOS os .txt e .chrinked de ./arquivos_teste
//                 salva em ./resultados e compara as duas pastas
//   Observação: renomeie esta função para 'main' quando quiser rodá-la.
// ============================================================================

// ============================================================================
// [BLOCO] Utilitários de caminho/comparação
static const char *baseptr(const char *path)
{
    const char *p = strrchr(path, '/');
#ifdef _WIN32
    const char *q = strrchr(path, '\\');
    if (!p || (q && q > p))
        p = q;
#endif
    return p ? p + 1 : path;
}

// out = <basename sem extensão> + ext
static void with_ext(const char *in_path, const char *ext, char *out, size_t outsz)
{
    const char *base = baseptr(in_path);
    const char *dot = strrchr(base, '.');
    size_t stem_len = dot ? (size_t)(dot - base) : strlen(base);
    if (stem_len + strlen(ext) + 1 > outsz)
    {
        stem_len = (outsz > strlen(ext) + 1) ? outsz - strlen(ext) - 1 : 0;
    }
    memcpy(out, base, stem_len);
    out[stem_len] = '\0';
    strncat(out, ext, outsz - 1 - stem_len);
}

static bool files_equal(const char *A, const char *B)
{
    FILE *fa = fopen(A, "rb");
    if (!fa)
        return false;
    FILE *fb = fopen(B, "rb");
    if (!fb)
    {
        fclose(fa);
        return false;
    }

    bool eq = true;
    const size_t BUFSZ = 64 * 1024;
    uint8_t *ba = (uint8_t *)malloc(BUFSZ);
    uint8_t *bb = (uint8_t *)malloc(BUFSZ);
    if (!ba || !bb)
    {
        eq = false;
        goto done;
    }

    for (;;)
    {
        size_t ra = fread(ba, 1, BUFSZ, fa);
        size_t rb = fread(bb, 1, BUFSZ, fb);
        if (ra != rb)
        {
            eq = false;
            break;
        }
        if (ra == 0)
            break;
        if (memcmp(ba, bb, ra) != 0)
        {
            eq = false;
            break;
        }
    }
done:
    free(ba);
    free(bb);
    fclose(fa);
    fclose(fb);
    return eq;
}

static int compare_dirs_same_names(const char *dirA, const char *dirB)
{
    DIR *d = opendir(dirA);
    if (!d)
    {
        fprintf(stderr, "[ERRO] Abrindo dir '%s': %s\n", dirA, strerror(errno));
        return -1;
    }
    int diffs = 0;
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL)
    {
        if (!strcmp(ent->d_name, ".") || !strcmp(ent->d_name, ".."))
            continue;

        char pA[1024], pB[1024];
        snprintf(pA, sizeof(pA), "%s/%s", dirA, ent->d_name);
        snprintf(pB, sizeof(pB), "%s/%s", dirB, ent->d_name);

        struct stat st;
        if (stat(pA, &st) != 0 || !(st.st_mode & S_IFREG))
            continue; // pula subdir

        if (stat(pB, &st) != 0 || !(st.st_mode & S_IFREG))
        {
            printf("[FALTA] %s (não existe em '%s')\n", ent->d_name, dirB);
            diffs++;
            continue;
        }

        bool ok = files_equal(pA, pB);
        printf("%s %-20s\n", ok ? "[OK]  " : "[DIFF]", ent->d_name);
        if (!ok)
            diffs++;
    }
    closedir(d);
    printf("Resumo: %d diferenças.\n", diffs);
    return diffs;
}
// ============================================================================

int main(void)
{
    /* Configurações fixas (edite aqui se quiser mudar) */
    const char *src_dir = "arquivos_teste";
    const char *dst_dir = "resultados";
    int nthreads = 4;

    /* (Opcional) Garante que a pasta de resultados exista */
    if (ensure_dir(dst_dir) != 0)
    {
        return 1;
    }

    /* Abre diretório de entrada */
    DIR *d = opendir(src_dir);
    if (d == NULL)
    {
        fprintf(stderr, "[ERRO] Abrindo dir '%s': %s\n", src_dir, strerror(errno));
        return 1;
    }

    struct dirent *ent;
    while ((ent = readdir(d)) != NULL)
    {
        /* Pula . e .. */
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0)
        {
            continue;
        }

        /* Monta caminho completo do arquivo de entrada */
        char in_path[1024];
        snprintf(in_path, sizeof(in_path), "%s/%s", src_dir, ent->d_name);

        /* Só processa arquivos regulares */
        struct stat st;
        if (stat(in_path, &st) != 0 || !(st.st_mode & S_IFREG))
        {
            continue;
        }

        /* Decide pela extensão */
        const char *dot = strrchr(ent->d_name, '.');
        if (dot == NULL)
        {
            continue;
        }

        bool is_txt      = (strcmp(dot, ".txt") == 0);
        bool is_chrinked = (strcmp(dot, ".chrinked") == 0);
        if (!is_txt && !is_chrinked)
        {
            continue;
        }

        /* Lê entrada */
        Buffer inb = read_file(in_path);
        if (inb.data == NULL && inb.size != 0)
        {
            closedir(d);
            return 1;
        }

        /* Decide saída e operação */
        char out_name[512];
        char out_path[1024];
        Buffer outb = (Buffer){0};

        if (is_txt)
        {
            /* compactar → .chrinked */
            with_ext(in_path, ".chrinked", out_name, sizeof(out_name));
            outb = compress_eachrink(&inb, nthreads);
        }
        else /* is_chrinked */
        {
            /* descompactar → .txt */
            with_ext(in_path, ".txt", out_name, sizeof(out_name));
            outb = decompress_eachrink(&inb, nthreads);
        }

        /* Caminho final na pasta de resultados (usa apenas o basename) */
        snprintf(out_path, sizeof(out_path), "%s/%s", dst_dir, baseptr(out_name));

        if (write_file_buffer(out_path, &outb) != 0)
        {
            free_buffer(&outb);
            free_buffer(&inb);
            closedir(d);
            return 1;
        }

        printf("[OK] %s -> %s\n", in_path, out_path);

        free_buffer(&outb);
        free_buffer(&inb);
    }

    closedir(d);

    /* Comparar arquivos de mesmo nome entre pastas */
    printf("\n=== Comparando '%s' vs '%s' (mesmos nomes) ===\n", dst_dir, src_dir);
    return compare_dirs_same_names(dst_dir, src_dir);
}