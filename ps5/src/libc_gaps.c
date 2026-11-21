/*
 * PS5 Lichii - libc functions the console lacks that Lichii's dependencies call.
 *
 * These belong in the platform layer (PS5_PayloadSDK's platform/src, bound by PS5_Vulkan's link recipe); they are
 * here until it has them. The link keeps them local (no export: the title converter refuses exports).
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include <time.h>
#include <unistd.h>

/* timegm: Lichii's update check reads release dates (common/net/net.cpp). Days from the civil date (H. Hinnant's
 * algorithm), as UTC; the fields are not normalised. */
time_t timegm(struct tm *tm)
{
   long long year = (long long)tm->tm_year + 1900 - (tm->tm_mon < 2);
   const long long era = (year >= 0 ? year : year - 399) / 400;
   const long long year_of_era = year - era * 400;
   const long long month = tm->tm_mon + 1;
   const long long day_of_year = (153 * (month + (month > 2 ? -3 : 9)) + 2) / 5 + tm->tm_mday - 1;
   const long long day_of_era = year_of_era * 365 + year_of_era / 4 - year_of_era / 100 + day_of_year;
   const long long days = era * 146097 + day_of_era - 719468;
   return (time_t)(days * 86400 + tm->tm_hour * 3600 + tm->tm_min * 60 + tm->tm_sec);
}

/* getresuid, getresgid: SDL3 asks whether it runs set-user-ID before it would use GTK (src/core/unix/SDL_gtk.c).
 * A title is not: real, effective and saved IDs are the same. */
int getresuid(uid_t *real, uid_t *effective, uid_t *saved)
{
   *real = *effective = *saved = getuid();
   return 0;
}

int getresgid(gid_t *real, gid_t *effective, gid_t *saved)
{
   *real = *effective = *saved = getgid();
   return 0;
}

/* _setjmp, _longjmp: OpenSSL's async fibres (pacbrew's libcrypto, crypto/async/arch/async_posix.c) call the BSD
 * names; the console's libc has setjmp and longjmp. A tail jump keeps the caller's frame, which setjmp needs. */
__asm__(".text\n"
        ".globl _setjmp\n"
        ".type _setjmp,@function\n"
        "_setjmp:\n"
        "    jmp *setjmp@GOTPCREL(%rip)\n"
        ".size _setjmp, .-_setjmp\n"
        ".globl _longjmp\n"
        ".type _longjmp,@function\n"
        "_longjmp:\n"
        "    jmp *longjmp@GOTPCREL(%rip)\n"
        ".size _longjmp, .-_longjmp\n");

/* pathconf: libc++'s std::filesystem (operations.cpp) asks it for a path's limits; the console's libc imports it from
 * a module that exports nothing for a title. The limits FreeBSD reports for its file systems. */
#include <errno.h>
long pathconf(const char *path, int name)
{
   (void)path;
   switch (name) {
   case _PC_PATH_MAX: return 1024;
   case _PC_NAME_MAX: return 255;
   case _PC_LINK_MAX: return 32767;
   default: errno = EINVAL; return -1;
   }
}

/* vfork: SDL3's process API (SDL_posixprocess.c), which Lichii does not use; a title cannot start processes. */
pid_t vfork(void)
{
   errno = ENOSYS;
   return -1;
}

/* MB_CUR_MAX's function in FreeBSD's libc (libiconv, which SDL2 links, asks for it); the console's libc has none.
 * The title runs in the C locale, whose characters are one byte. */
size_t ___mb_cur_max(void) { return 1; }

/* chown: the console's libc has none; Lichii's config writer keeps a config's group with it. Through the file, with
 * the platform layer's fchown. */
#include <fcntl.h>
int ps5_fchown(int fd, uid_t owner, gid_t group);
int chown(const char *path, uid_t owner, gid_t group)
{
   const int fd = open(path, O_RDONLY);
   if (fd < 0)
      return -1;
   const int result = ps5_fchown(fd, owner, group);
   const int saved = errno;
   close(fd);
   errno = saved;
   return result;
}
