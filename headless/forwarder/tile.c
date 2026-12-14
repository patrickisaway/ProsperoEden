/* ProsperoEden - a home screen shortcut: the app every shortcut the Library makes runs.
 *
 * Adapted from PS5 RetroArch's Game Forwarder (forwarder/tile.c).
 * Copyright (C) 2026 Mihawk
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * First, ProsperoEden runs inside the shortcut's own app: sceSystemServiceLoadExec puts
 * ProsperoEden's eboot in this process, with the arguments in the shortcut's forward.txt (--rom,
 * --exit-after-game: headless/forwarded_launch.h). The console then shows the shortcut as the
 * running game, and closing it closes the game. This needs ProsperoEden's eboot to be readable from
 * here, that is a jailbreak that opens /data to homebrew apps (as ProsperoEden's
 * "elevation=existing" says); the shortcut's param.json asks for ProsperoEden's memory and display
 * modes (headless/home_shortcuts.cpp).
 *
 * When that cannot be done, the launch is handed to a payload, as before: a title cannot start
 * another (sceSystemServiceLaunchApp answers a title 0x8094000f, and sceLncUtilLaunchApp is a null
 * import for one), so the shortcut writes its own title id into launch.c's slot, sends that
 * payload to the console's ELF loader on 127.0.0.1:9021, and closes. The payload waits for it to
 * go and starts ProsperoEden (PPSA99008) with the same arguments. What happened is written to the
 * shortcut's tile.log.
 */
#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include "forwarder.h"

#ifndef FORWARDER_APP0
#define FORWARDER_APP0 "/app0"
#endif
#ifndef FORWARDER_LOADER_PORT
#define FORWARDER_LOADER_PORT 9021
#endif

/* ProsperoEden's eboot: its usual folder (as PS5SX2 runs its own), then where ShadowMountPlus mounts it. */
static const char *const kTargets[] = {"/data/homebrew/PPSA99008/eboot.bin", "/system_ex/app/PPSA99008/eboot.bin"};

int sceSystemServiceHideSplashScreen(void);
int sceSystemServiceLoadExec(const char *path, const char *const *argv);

/* The whole of a small file, NUL-terminated; NULL when it cannot be read. */
static char *read_file(const char *path, long *size)
{
    FILE *file = fopen(path, "rb");
    char *data = NULL;
    long length = -1;
    if (file && fseek(file, 0, SEEK_END) == 0 && (length = ftell(file)) >= 0 &&
        fseek(file, 0, SEEK_SET) == 0 && (data = malloc((size_t)length + 1)) &&
        fread(data, 1, (size_t)length, file) != (size_t)length)
    {
        free(data);
        data = NULL;
    }
    if (file)
        fclose(file);
    if (data)
    {
        data[length] = '\0';
        *size = length;
    }
    return data;
}

/* The "titleId" of this shortcut's param.json into id; 0 when there is no valid one. */
static int title_id(const char *param, char id[FORWARDER_ID_SIZE])
{
    const char *key = param ? strstr(param, "\"titleId\"") : NULL;
    const char *value = key ? strchr(key + 9, '"') : NULL;
    if (!value || !forwarder_valid_id(value + 1, 9) || value[10] != '"')
        return 0;
    memcpy(id, value + 1, 9);
    id[9] = '\0';
    return 1;
}

/* Writes id over the payload's slot, which must be there exactly once; 0 otherwise. */
static int stamp(char *payload, long size, const char *id)
{
    const size_t marker = strlen(FORWARDER_SLOT_MARKER);
    char *slot = NULL;
    for (long at = 0; at + (long)marker <= size; at++)
        if (memcmp(payload + at, FORWARDER_SLOT_MARKER, marker) == 0)
        {
            if (slot)
                return 0;
            slot = payload + at;
        }
    if (!slot)
        return 0;
    memset(slot, 0, marker);
    memcpy(slot, id, strlen(id));
    return 1;
}

/* Sends the payload, whole, to the loader; the bytes sent. */
static long send_to_loader(const char *payload, long size, int *error)
{
    long sent = 0;
    const int fd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in loader;
    memset(&loader, 0, sizeof(loader));
    loader.sin_family = AF_INET;
    loader.sin_port = htons(FORWARDER_LOADER_PORT);
    loader.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    *error = 0;
    if (fd < 0 || connect(fd, (struct sockaddr *)&loader, sizeof(loader)) != 0)
        *error = errno;
    else
        while (sent < size)
        {
            const ssize_t n = send(fd, payload + sent, (size_t)(size - sent), 0);
            if (n <= 0)
            {
                *error = errno;
                break;
            }
            sent += n;
        }
    if (fd >= 0)
        close(fd);
    return sent;
}

/* forward.txt's lines into arguments (NULL after the last); their count, 0 without any. */
static int forward_arguments(char *text, const char *arguments[FORWARDER_MAX_ARGUMENTS + 1])
{
    int count = 0;
    for (char *line = text; line && *line && count < FORWARDER_MAX_ARGUMENTS;)
    {
        char *end = strchr(line, '\n');
        if (end)
            *end = '\0';
        const size_t length = strlen(line);
        if (length && line[length - 1] == '\r')
            line[length - 1] = '\0';
        if (*line && strlen(line) < FORWARDER_MAX_ARGUMENT)
            arguments[count++] = line;
        line = end ? end + 1 : NULL;
    }
    arguments[count] = NULL;
    return count;
}

/* ProsperoEden in this process. Returns only when that did not happen. */
static void run_inside(FILE *log)
{
    long size = 0;
    char *text = read_file(FORWARDER_APP0 "/forward.txt", &size);
    const char *arguments[FORWARDER_MAX_ARGUMENTS + 1];
    if (!text || forward_arguments(text, arguments) == 0)
    {
        if (log)
            fprintf(log, "inside: no arguments in forward.txt\n");
        free(text);
        return;
    }
    for (size_t i = 0; i < sizeof(kTargets) / sizeof(kTargets[0]); i++)
    {
        struct stat target;
        if (stat(kTargets[i], &target) != 0 || target.st_size <= 0)
        {
            if (log)
                fprintf(log, "inside: %s not readable (errno %d)\n", kTargets[i], errno);
            continue;
        }
        if (log)
        {
            fprintf(log, "inside: LoadExec(%s)\n", kTargets[i]);
            fflush(log);
        }
        const int result = sceSystemServiceLoadExec(kTargets[i], arguments);
        if (result == 0)
            /* The system replaces this process asynchronously; still here after 10 s means it
             * did not. */
            for (int wait = 0; wait < 100; wait++)
                usleep(100000);
        if (log)
            fprintf(log, "inside: LoadExec(%s) = %08x, still running\n", kTargets[i], (unsigned)result);
    }
    free(text);
}

int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    FILE *log = fopen(FORWARDER_APP0 "/tile.log", "w");
    run_inside(log);
    /* From here, the hand-over to ProsperoEden's own title. */
    sceSystemServiceHideSplashScreen();
    long param_size = 0, payload_size = 0;
    char *param = read_file(FORWARDER_APP0 "/sce_sys/param.json", &param_size);
    char *payload = read_file(FORWARDER_APP0 "/launch.elf", &payload_size);
    char id[FORWARDER_ID_SIZE] = "";
    if (!title_id(param, id))
    {
        if (log)
            fprintf(log, "shortcut: no title id in sce_sys/param.json\n");
    }
    else if (!payload || !stamp(payload, payload_size, id))
    {
        if (log)
            fprintf(log, "shortcut %s: launch.elf is missing or has no slot for the title id\n", id);
    }
    else
    {
        int error = 0;
        const long sent = send_to_loader(payload, payload_size, &error);
        if (log)
            fprintf(log, "shortcut %s: launch payload %ld bytes, %ld sent to 127.0.0.1:%d (errno %d)\n", id,
                    payload_size, sent, FORWARDER_LOADER_PORT, error);
    }
    free(param);
    free(payload);
    if (log)
        fflush(log);
    /* A title closes through LoadExec("exit"): returning from main ends one with SIGSYS, which
     * the console reports as an error in the game. */
    const int result = sceSystemServiceLoadExec("exit", NULL);
    if (log)
    {
        fprintf(log, "shortcut %s: LoadExec(exit) = %08x\n", id, (unsigned)result);
        fclose(log);
    }
    if (result >= 0)
        for (;;)
            usleep(100000); /* the shell ends the process asynchronously */
    return 0;
}
