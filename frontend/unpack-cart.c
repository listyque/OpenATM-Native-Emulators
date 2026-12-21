/* Extract one cartridge into a private, already-created temporary directory.
 * The member name never becomes a filesystem path. Disc sets and arcade sets
 * must be passed unchanged to their own cores by the launcher. */
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>
#include "miniz.h"

static const char *allowed(const char *platform, const char *member)
{
    static const struct { const char *id, *ext; } formats[] = {
        {"FC","nes unf unif"}, {"FDS","fds"}, {"MD","md bin gen smd"},
        {"SFC","sfc smc fig"}, {"GB","gb dmg"}, {"GBC","gbc gb"},
        {"SGB","gb gbc"}, {"GBA","gba agb bin"}, {"MS","sms"},
        {"SG1000","sg"}, {"GG","gg sms"}, {"THIRTYTWOX","32x bin"},
        {"NGP","ngp ngc npc"}, {"WS","ws wsc"}, {"PCE","pce sgx"},
        {"N64","n64 v64 z64"}, {"NDS","nds"}, {"PICO","p8 png"},
        {"LYNX","lnx lyx"}, {"VB","vb vboy"}, {"POKEMINI","min"},
        {"ATARI","a26 bin"}, {"ATARI5200","a52 bin car"},
        {"ATARI7800","a78 bin"}, {"COLECO","col rom bin"},
        {"INTV","int bin rom"}, {"ODYSSEY2","bin"}, {"VECTREX","vec bin"}
    };
    const char *ext = strrchr(member, '.');
    if (!ext || !ext[1]) return NULL;
    ++ext;
    for (size_t i = 0; i < sizeof formats / sizeof *formats; ++i) {
        if (strcmp(platform, formats[i].id)) continue;
        for (const char *p = formats[i].ext; *p;) {
            size_t len = strcspn(p, " ");
            if (strlen(ext) == len && !strncasecmp(p, ext, len)) return ext;
            p += len;
            if (*p) ++p;
        }
    }
    return NULL;
}

int main(int argc, char **argv)
{
    if (argc != 4) return 2;
    struct stat attr;
    if (stat(argv[2], &attr) || !S_ISREG(attr.st_mode) || attr.st_size > 68*1024*1024)
        return 65;
    mz_zip_archive zip = {0};
    if (!mz_zip_reader_init_file(&zip, argv[2], MZ_ZIP_FLAG_DO_NOT_SORT_CENTRAL_DIRECTORY))
        return 65;
    int result = 65, found = -1;
    char target[512];
    unsigned count = mz_zip_reader_get_num_files(&zip);
    if (count > 2048) goto done;
    for (unsigned i = 0; i < count; ++i) {
        mz_zip_archive_file_stat s;
        if (!mz_zip_reader_file_stat(&zip, i, &s)) goto done;
        const char *name = strrchr(s.m_filename, '/');
        name = name ? name + 1 : s.m_filename;
        if (s.m_is_directory || *name == '.' || strstr(s.m_filename, "__MACOSX/")) continue;
        const char *ext = allowed(argv[1], name);
        if (!ext) continue;
        if (found >= 0 || !s.m_uncomp_size || s.m_uncomp_size > 64*1024*1024 ||
            s.m_is_encrypted || !s.m_is_supported) goto done;
        if (snprintf(target, sizeof target, "%s/cart.%s", argv[3], ext) >= (int)sizeof target) goto done;
        found = (int)i;
    }
    if (found >= 0 && mz_zip_reader_extract_to_file(&zip, (unsigned)found, target, 0)) {
        puts(target);
        result = 0;
    }
done:
    mz_zip_reader_end(&zip);
    return result;
}
