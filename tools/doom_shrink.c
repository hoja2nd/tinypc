// Host only. Prepare a LittleFS superblock update from a verified backup.
// Include the project's lfs.c for a forced copy-on-write root compaction.
#define LFS_SHRINKNONRELOCATING
#include "lfs.c"
#include <stdio.h>

enum { BLOCK = 4096, BASE = 0x700000, OLD = 2304, TARGET = 1504 };
static unsigned char image[OLD * BLOCK];
static bool live[OLD];
static int read_block(const struct lfs_config *c, lfs_block_t b, lfs_off_t off, void *buf, lfs_size_t n)
{
    if (b >= OLD || off > BLOCK || n > BLOCK - off) return LFS_ERR_IO;
    memcpy(buf, image + b * BLOCK + off, n);
    return 0;
}
static int program(const struct lfs_config *c, lfs_block_t b, lfs_off_t off, const void *buf, lfs_size_t n)
{
    if (b >= TARGET || (b > 1 && live[b]) || off > BLOCK || n > BLOCK - off) return LFS_ERR_IO;
    memcpy(image + b * BLOCK + off, buf, n);
    return 0;
}
static int erase(const struct lfs_config *c, lfs_block_t b)
{
    if (b >= TARGET || (b > 1 && live[b])) return LFS_ERR_IO;
    memset(image + b * BLOCK, 255, BLOCK);
    return 0;
}
static int sync_flash(const struct lfs_config *c) { return 0; }
static int check(void *arg, lfs_block_t b)
{
    unsigned *highest = arg;
    if (b >= OLD) return LFS_ERR_IO;
    live[b] = true;
    if (b > *highest) *highest = b;
    return 0;
}
// Only the flat TinyPC volume. Rewriting a file through the same entry preserves
// its attributes. Never reuse an original live data block before publication.
static int relocate(lfs_t *fs)
{
    struct lfs_info info;
    lfs_dir_t dir;
    if (lfs_dir_open(fs, &dir, "/")) return -1;
    fs->lookahead.start = 2;
    int rc;
    while ((rc = lfs_dir_read(fs, &dir, &info)) > 0) {
        if (!strcmp(info.name, ".") || !strcmp(info.name, "..")) continue;
        if (info.type != LFS_TYPE_REG) return -1;
        lfs_file_t f;
        if (lfs_file_open(fs, &f, info.name, LFS_O_RDWR)) return -1;
        bool move = false;
        unsigned char *buf = malloc(info.size + 1);
        if (!buf) return -1;
        for (unsigned i = 0; i < info.size; i++) {
            if (lfs_file_read(fs, &f, buf+i, 1) != 1) return -1;
            if (!(f.flags & LFS_F_INLINE) && f.block >= TARGET) move = true;
        }
        if (move && (lfs_file_rewind(fs, &f) ||
            lfs_file_write(fs, &f, buf, info.size) != info.size)) return -1;
        free(buf);
        if (lfs_file_close(fs, &f)) return -1;
        if (move) printf("Moved %u bytes in the copy\n", (unsigned)info.size);
    }
    return rc < 0 ? rc : lfs_dir_close(fs, &dir);
}
int main(int argc, char **argv)
{
    if (argc != 3 && (argc != 4 || strcmp(argv[3], "--relocate"))) return 1;
    FILE *in = fopen(argv[1], "rb");
    if (!in || fseek(in, BASE, SEEK_SET) || fread(image, sizeof image, 1, in) != 1 ||
        fgetc(in) != EOF || fclose(in)) return 2;
    const struct lfs_config config = {
        .read = read_block, .prog = program, .erase = erase, .sync = sync_flash,
        .block_size = BLOCK, .read_size = 128, .prog_size = 128, .cache_size = 512,
        .block_cycles = 512, .lookahead_size = 128, .name_max = 64,
    };
    unsigned highest = 0;
    lfs_t fs;
    if (lfs_mount(&fs, &config) || fs.block_count != OLD ||
        lfs_fs_traverse(&fs, check, &highest)) return 3;
    printf("LittleFS highest live block %u, first reserved block %d\n", highest, TARGET);
    lfs_mdir_t root;
    if (lfs_dir_fetch(&fs, &root, fs.root)) return 4;
    unsigned active = root.pair[0];
    unsigned char original[BLOCK];
    memcpy(original, image + active * BLOCK, BLOCK);
    root.erased = false;
    if (lfs_dir_commit(&fs, &root, NULL, 0)) return 4;
    if (highest >= TARGET && (argc != 4 || relocate(&fs))) return 4;
    if (lfs_fs_grow(&fs, TARGET) || lfs_unmount(&fs) ||
        lfs_mount(&fs, &config) || fs.block_count != TARGET || lfs_unmount(&fs)) return 4;
    if (memcmp(original, image + active * BLOCK, BLOCK)) return 4;
    FILE *out = fopen(argv[2], "wbx");
    if (!out || fwrite(image, TARGET * BLOCK, 1, out) != 1 || fclose(out)) return 5;
    return 0;
}
