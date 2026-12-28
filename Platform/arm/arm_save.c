/* arm_save.c -- what the game keeps: the cartridge's EEPROM (adventures, best times, options) in save/eeprom.bin, a Controller Pak for each controller port
 * (time-trial ghosts) in save/cpak1.bin..cpak4.bin, and the port's own settings (its menu) in save/settings.bin.
 *
 * The game writes a save as a burst of small writes over a few pictures; each file is written once its burst is over, beside the old one and then put in
 * its place, so a failed write leaves the last good save. A thread of its own does it, from a copy: an SD card can take a good part of a second. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "arm.h"
#include "dkr_host.h"
#include "dkr_settings.h"

#define QUIET 30                /* pictures with no write before a file is stored */
enum { EEPROM, SETTINGS, CPAK, SLOTS = CPAK + HOST_PADS };
static int sQuiet[SLOTS] = { [0 ... SLOTS - 1] = -1 };          /* pictures since the last write; -1 when stored */

static void path_of(int slot, char *p, size_t n)
{
    if (slot == EEPROM) snprintf(p, n, "save/eeprom.bin");
    else if (slot == SETTINGS) snprintf(p, n, "save/settings.bin");
    else snprintf(p, n, "save/cpak%d.bin", slot - CPAK + 1);
}

static int load(int slot, uint8_t *buf, int size)
{
    char p[64];
    FILE *f;
    int ok;

    path_of(slot, p, sizeof(p));
    if ((f = fopen(p, "rb")) == NULL) return 0;
    ok = fread(buf, 1, (size_t)size, f) == (size_t)size;
    fclose(f);
    return ok;
}

typedef struct { int slot, n; uint8_t d[]; } Job;

static void put(const Job *j)
{
    static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
    char p[64], t[72];
    int fd, ok;

    pthread_mutex_lock(&mu);
    mkdir("save", 0755);
    path_of(j->slot, p, sizeof(p));
    snprintf(t, sizeof(t), "%s.new", p);
    fd = open(t, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    ok = fd >= 0 && write(fd, j->d, (size_t)j->n) == j->n;
    if (fd >= 0) { ok = fsync(fd) == 0 && ok; ok = close(fd) == 0 && ok; }
    if (ok) ok = rename(t, p) == 0;
    pthread_mutex_unlock(&mu);
    if (!ok) arm_log("save: %s was not written (%s)\n", p, strerror(errno));
}

/* one thread, one job at a time, in the order they came: the newest copy of a file is always the last one written */
static pthread_mutex_t sMu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t sCv = PTHREAD_COND_INITIALIZER, sIdle = PTHREAD_COND_INITIALIZER;
static Job *sJobs[SLOTS];
static int sBusy, sRunning;

static void *writer(void *arg)
{
    (void)arg;
    pthread_mutex_lock(&sMu);
    for (;;)
    {
        Job *j = NULL;
        int i;

        for (i = 0; i < SLOTS && !j; i++) if (sJobs[i]) { j = sJobs[i]; sJobs[i] = NULL; }
        if (!j) { sBusy = 0; pthread_cond_broadcast(&sIdle); pthread_cond_wait(&sCv, &sMu); continue; }
        sBusy = 1;
        pthread_mutex_unlock(&sMu);
        put(j);
        free(j);
        pthread_mutex_lock(&sMu);
    }
    return NULL;
}

static void store(int slot)
{
    const uint8_t *d;
    int n;
    Job *j;

    if (slot == EEPROM) { d = dkr_eeprom_image(); n = dkr_eeprom_size(); }
    else if (slot == SETTINGS) { d = dkr_settings_image(); n = dkr_settings_size(); }
    else { d = dkr_cpak_image(slot - CPAK); n = dkr_cpak_size(); }
    if ((j = malloc(sizeof(*j) + (size_t)n)) == NULL) return;
    j->slot = slot;
    j->n = n;
    memcpy(j->d, d, (size_t)n);
    if (!sRunning)
    {
        pthread_t th;

        if (pthread_create(&th, NULL, writer, NULL) != 0) { put(j); free(j); return; }
        pthread_detach(th);
        sRunning = 1;
    }
    pthread_mutex_lock(&sMu);
    free(sJobs[slot]);
    sJobs[slot] = j;
    sBusy = 1;
    pthread_cond_signal(&sCv);
    pthread_mutex_unlock(&sMu);
}

int host_eeprom_load(uint8_t *b, int n) { return load(EEPROM, b, n); }
void host_eeprom_changed(void) { sQuiet[EEPROM] = 0; }
int host_cpak_load(int port, uint8_t *b, int n) { return port >= 0 && port < HOST_PADS && load(CPAK + port, b, n); }
void host_cpak_changed(int port) { if (port >= 0 && port < HOST_PADS) sQuiet[CPAK + port] = 0; }
int host_settings_load(uint8_t *b, int n) { return load(SETTINGS, b, n); }
void host_settings_changed(void) { sQuiet[SETTINGS] = 0; }

void arm_save_frame(void)
{
    int i;

    for (i = 0; i < SLOTS; i++) if (sQuiet[i] >= 0 && ++sQuiet[i] >= QUIET) { sQuiet[i] = -1; store(i); }
}

void arm_save_flush(void)
{
    int i;

    for (i = 0; i < SLOTS; i++) if (sQuiet[i] >= 0) { sQuiet[i] = -1; store(i); }
    if (sRunning)               /* leaving: not before the last of them is on the card */
    {
        pthread_mutex_lock(&sMu);
        while (sBusy) pthread_cond_wait(&sIdle, &sMu);
        pthread_mutex_unlock(&sMu);
    }
}
