/* ProsperoEden - a home screen shortcut's launch payload, and the cleaner for shortcuts removed
 * while ProsperoEden ran.
 *
 * Adapted from PS5 RetroArch's Game Forwarder (forwarder/launch.c).
 * Copyright (C) 2026 Mihawk
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Run by the console's ELF loader, with a title id written into slot (forwarder.h):
 *
 * - A shortcut's id (sent by tile.c): a payload may start a title where a title may not, so this
 *   waits for the shortcut to close (up to 15 s), then starts ProsperoEden (FORWARDER_TARGET)
 *   with the arguments in /data/homebrew/<shortcut>/forward.txt, one a line, through
 *   sceLncUtilLaunchApp as the foreground user, then sceSystemServiceLaunchApp. Each step is
 *   written to the shortcut's launch.log.
 *
 * - ProsperoEden's own id (sent by headless/home_shortcuts.cpp): ShadowMountPlus refuses to
 *   uninstall a title while a game runs, and ProsperoEden is one. So this waits for ProsperoEden
 *   to close, then asks ShadowMountPlus (127.0.0.1:10101) to uninstall every shortcut marked
 *   remove.pending and deletes its folder. Each step is written to
 *   /data/prosperoeden/logs/shortcuts.log.
 */
#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
#include <netinet/in.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>

#include "forwarder.h"

#ifndef FORWARDER_HOMEBREW
#define FORWARDER_HOMEBREW "/data/homebrew"
#endif
#ifndef FORWARDER_TARGET
#define FORWARDER_TARGET "PPSA99008"
#endif
#ifndef FORWARDER_REMOVING
#define FORWARDER_REMOVING "/data/prosperoeden/shortcuts-removing"
#endif
#ifndef FORWARDER_CLEANUP_LOG
#define FORWARDER_CLEANUP_LOG "/data/prosperoeden/logs/shortcuts.log"
#endif
#ifndef FORWARDER_WAIT_STEP_US
#define FORWARDER_WAIT_STEP_US 250000
#endif
#define SHADOWMOUNT_PORT 10101

typedef struct
{
    uint32_t size;
    int user_id;
    uint32_t app_opt;
    uint64_t crash_report;
    uint64_t check_flag;
} lnc_app_param_t;

int sceSystemServiceLaunchApp(const char *title_id, const char *argv[], lnc_app_param_t *param);
int sceLncUtilLaunchApp(const char *title_id, const char *argv[], lnc_app_param_t *param);
uint32_t sceLncUtilGetAppIdOfRunningBigApp(void);
int sceLncUtilGetAppTitleId(uint32_t app_id, char *title_id);
int sceUserServiceInitialize(void *param);
int sceUserServiceGetForegroundUser(int *user_id);

/* A shortcut (or ProsperoEden) writes a title id over the marker in these bytes (forwarder.h). */
__attribute__((used)) char slot[FORWARDER_SLOT_SIZE] = FORWARDER_SLOT_MARKER;

/* The running big app's title id, or "" when none runs. */
static void running_title(char title[16])
{
    const uint32_t app = sceLncUtilGetAppIdOfRunningBigApp();
    memset(title, 0, 16);
    if (app != 0 && app != 0xffffffffu && sceLncUtilGetAppTitleId(app, title) != 0)
        memset(title, 0, 16);
    title[15] = '\0';
}

/* ---- launch -------------------------------------------------------------------------------- */

static int launch(const char *shortcut)
{
    char path[256];
    snprintf(path, sizeof(path), FORWARDER_HOMEBREW "/%s/launch.log", shortcut);
    FILE *log = fopen(path, "w");
    static char lines[FORWARDER_MAX_ARGUMENTS][FORWARDER_MAX_ARGUMENT];
    const char *arguments[FORWARDER_MAX_ARGUMENTS + 1];
    int count = 0;
    snprintf(path, sizeof(path), FORWARDER_HOMEBREW "/%s/forward.txt", shortcut);
    FILE *input = fopen(path, "r");
    while (input && count < FORWARDER_MAX_ARGUMENTS && fgets(lines[count], sizeof lines[count], input))
    {
        lines[count][strcspn(lines[count], "\r\n")] = '\0';
        if (lines[count][0])
        {
            arguments[count] = lines[count];
            count++;
        }
    }
    if (input)
        fclose(input);
    arguments[count] = NULL;
    if (log)
        fprintf(log, "launch %s: %d argument(s) from forward.txt%s\n", shortcut, count,
                input ? "" : " (none: the file could not be read)");
    const int init = sceUserServiceInitialize(NULL);
    int user = -1;
    const int foreground = sceUserServiceGetForegroundUser(&user);
    char title[16];
    int waited = 0;
    for (running_title(title); strcmp(title, shortcut) == 0 && waited < 60; waited++)
    {
        usleep(FORWARDER_WAIT_STEP_US);
        running_title(title);
    }
    if (log)
    {
        fprintf(log, "launch %s: user service %08x, foreground user %d (%08x); waited %d step(s) for the shortcut, "
                     "running now: '%s'\n",
                shortcut, (unsigned)init, user, (unsigned)foreground, waited, title);
        fflush(log);
    }
    lnc_app_param_t param = {sizeof(param), user, 0, 0, 0};
    int result = sceLncUtilLaunchApp(FORWARDER_TARGET, arguments, &param);
    if (log)
        fprintf(log, "launch %s: sceLncUtilLaunchApp(%s) = %08x\n", shortcut, FORWARDER_TARGET, (unsigned)result);
    if (result < 0)
    {
        result = sceSystemServiceLaunchApp(FORWARDER_TARGET, arguments, &param);
        if (log)
            fprintf(log, "launch %s: sceSystemServiceLaunchApp(%s) = %08x\n", shortcut, FORWARDER_TARGET,
                    (unsigned)result);
    }
    if (log)
        fclose(log);
    return result < 0;
}

/* ---- cleanup ------------------------------------------------------------------------------- */

/* One POST to ShadowMountPlus; 1 when it answered with "status": 0. */
static int shadowmount(const char *route, const char *body, char *answer, size_t capacity)
{
    answer[0] = '\0';
    const int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0)
        return 0;
    struct timeval timeout = {20, 0};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof timeout);
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof timeout);
    struct sockaddr_in address;
    memset(&address, 0, sizeof address);
    address.sin_family = AF_INET;
    address.sin_port = htons(SHADOWMOUNT_PORT);
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    size_t got = 0;
    if (connect(fd, (struct sockaddr *)&address, sizeof address) == 0)
    {
        char request[1024];
        const int length = snprintf(request, sizeof request,
                                    "POST %s HTTP/1.0\r\nHost: 127.0.0.1\r\nContent-Type: application/json\r\n"
                                    "Content-Length: %zu\r\n\r\n%s",
                                    route, strlen(body), body);
        if (length > 0 && (size_t)length < sizeof request && send(fd, request, (size_t)length, 0) == length)
        {
            ssize_t n;
            while (got + 1 < capacity && (n = recv(fd, answer + got, capacity - 1 - got, 0)) > 0)
                got += (size_t)n;
        }
    }
    close(fd);
    answer[got] = '\0';
    const char *head = strstr(answer, "\r\n\r\n");
    const char *status = head ? strstr(head, "\"status\"") : NULL;
    if (!status)
        return 0;
    status += 8;
    while (*status == ' ' || *status == ':')
        status++;
    return status[0] == '0' && !(status[1] >= '0' && status[1] <= '9');
}

/* A shortcut's folder and what is in it; no other file system is entered. */
static void remove_tree(const char *path, dev_t device)
{
    DIR *dir = opendir(path);
    if (dir)
    {
        struct dirent *entry;
        while ((entry = readdir(dir)) != NULL)
        {
            if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0)
                continue;
            char child[512];
            snprintf(child, sizeof child, "%s/%s", path, entry->d_name);
            struct stat st;
            if (lstat(child, &st) != 0)
                continue;
            if (!S_ISDIR(st.st_mode))
                unlink(child);
            else if (st.st_dev == device)
                remove_tree(child, device);
        }
        closedir(dir);
    }
    rmdir(path);
}

static int cleanup(void)
{
    FILE *log = fopen(FORWARDER_CLEANUP_LOG, "a");
    char title[16];
    /* Up to twelve hours: ProsperoEden may stay open a long time. */
    int waited = 0;
    for (running_title(title); strcmp(title, FORWARDER_TARGET) == 0 && waited < 12 * 3600; waited++)
    {
        sleep(1);
        running_title(title);
    }
    if (strcmp(title, FORWARDER_TARGET) == 0)
    {
        if (log)
            fprintf(log, "cleanup: ProsperoEden still runs after %d s; removals wait for the next time\n", waited);
        if (log)
            fclose(log);
        return 1;
    }
    /* The console takes a moment to let go of the closed title. */
    sleep(3);
    int left = 0;
    for (int number = FORWARDER_FIRST_NUMBER; number <= FORWARDER_LAST_NUMBER; number++)
    {
        char folder[256], marker[300], body[128], answer[4096];
        snprintf(folder, sizeof folder, FORWARDER_HOMEBREW "/PPSA%05d", number);
        snprintf(marker, sizeof marker, "%s/remove.pending", folder);
        struct stat st;
        if (lstat(marker, &st) != 0)
            continue;
        /* Out of /data/homebrew first: ShadowMountPlus watches it, and installed the title again
         * from its folder as soon as it was uninstalled. The folder waits in ProsperoEden's data
         * (the same filesystem, so a rename) while the title is uninstalled. */
        char parked[256];
        snprintf(parked, sizeof parked, FORWARDER_REMOVING "/PPSA%05d", number);
        mkdir(FORWARDER_REMOVING, 0777);
        struct stat old;
        if (lstat(parked, &old) == 0 && S_ISDIR(old.st_mode))
            remove_tree(parked, old.st_dev);
        if (rename(folder, parked) != 0)
        {
            if (log)
                fprintf(log, "cleanup PPSA%05d: could not move the folder out (errno %d); kept for the next time\n",
                        number, errno);
            left++;
            continue;
        }
        snprintf(body, sizeof body, "{\"title_id\":\"PPSA%05d\"}", number);
        int done = 0;
        for (int attempt = 0; attempt < 5 && !done; attempt++)
        {
            done = shadowmount("/api/v1/games/uninstall", body, answer, sizeof answer);
            if (!done)
                sleep(2);
        }
        /* Put back when refused: a folder deleted under an installed title leaves a tile that
         * starts nothing. ProsperoEden sends this again at its next start while a marker is left.
         * (A shortcut that was never installed has no marker: home_shortcuts.cpp deletes it at
         * once.) */
        if (!done)
        {
            const char *head = strstr(answer, "\r\n\r\n");
            const int back = rename(parked, folder) == 0;
            if (log)
                fprintf(log, "cleanup PPSA%05d: uninstall not done (%s); %s\n", number,
                        head ? head + 4 : "ShadowMountPlus does not answer",
                        back ? "kept for the next time" : "the folder could not be put back");
            left++;
            continue;
        }
        if (log)
            fprintf(log, "cleanup PPSA%05d: uninstalled\n", number);
        struct stat top;
        if (lstat(parked, &top) == 0 && S_ISDIR(top.st_mode))
            remove_tree(parked, top.st_dev);
        if (log)
            fprintf(log, "cleanup PPSA%05d: folder removed\n", number);
    }
    if (log)
        fclose(log);
    return left > 0;
}

int main(void)
{
    char id[FORWARDER_ID_SIZE];
    memcpy(id, (const char *)slot, sizeof(id) - 1);
    id[sizeof(id) - 1] = '\0';
    if (!forwarder_valid_id(id, strlen(id)))
    {
        printf("shortcut payload: no title id in the slot; nothing done\n");
        return 1;
    }
    return strcmp(id, FORWARDER_TARGET) == 0 ? cleanup() : launch(id);
}
