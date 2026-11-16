/* SPDX-License-Identifier: MIT */
/*
 * lw_top: live terminal view of latewatch. Redraws /dev/latewatch/status and
 * the verdict of the latest black-box incident twice a second, colouring
 * states and actions. Read-only; uses only the files latewatch publishes.
 *
 * Usage: lw_top [-n frames] [-d incident_dir]   (-n 1 prints one frame)
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define RED "\033[1;31m"
#define YEL "\033[1;33m"
#define GRN "\033[1;32m"
#define CYN "\033[1;36m"
#define DIM "\033[2m"
#define OFF "\033[0m"

static const char *colour_for(const char *line)
{
    if (strstr(line, "WITHHELD") || strstr(line, "withhold") || strstr(line, "INTERFERENCE")) {
        return RED;
    }
    if (strstr(line, "restart") || strstr(line, "degrade") || strstr(line, "SELF OVERRUN") ||
        strstr(line, "BLOCKED")) {
        return YEL;
    }
    if (strstr(line, " ok ") || strstr(line, "kicking")) {
        return GRN;
    }
    return "";
}

static int print_file(const char *path, int max_lines)
{
    char line[512];
    int n = 0;
    FILE *f = fopen(path, "r");

    if (f == NULL) {
        return -1;
    }
    while (n < max_lines && fgets(line, sizeof(line), f) != NULL) {
        printf("%s%s" OFF, colour_for(line), line);
        n++;
    }
    fclose(f);
    return n;
}

static int last_incident(void)
{
    char line[512];
    int n = 0;
    FILE *f = fopen("/dev/latewatch/status", "r");

    if (f == NULL) {
        return 0;
    }
    while (fgets(line, sizeof(line), f) != NULL) {
        char *p = strstr(line, "last-incident ");
        if (p != NULL) {
            n = atoi(p + 14);
        }
    }
    fclose(f);
    return n;
}

int main(int argc, char **argv)
{
    int frames = -1, opt;
    const char *dir = "/tmp/latewatch";

    while ((opt = getopt(argc, argv, "n:d:")) != -1) {
        if (opt == 'n') {
            frames = atoi(optarg);
        } else if (opt == 'd') {
            dir = optarg;
        } else {
            fprintf(stderr, "usage: lw_top [-n frames] [-d incident_dir]\n");
            return 2;
        }
    }

    for (int i = 0; frames < 0 || i < frames; i++) {
        char path[300];
        int inc = last_incident();
        time_t now = time(NULL);

        if (frames != 1) {
            printf("\033[H\033[2J");
        }
        printf(CYN "latewatch  deadline supervision for QNX 8.0" OFF DIM "   %s" OFF, ctime(&now));
        printf(DIM "----------------------------------------------------------------------------\n" OFF);
        if (print_file("/dev/latewatch/status", 40) < 0) {
            printf(RED "latewatchd is not running (/dev/latewatch/status missing)\n" OFF);
        }
        printf(DIM "----------------------------------------------------------------------------\n" OFF);
        if (inc > 0) {
            snprintf(path, sizeof(path), "%s/incident-%03d.txt", dir, inc);
            printf(CYN "black box: latest incident %d\n" OFF, inc);
            if (print_file(path, 14) < 0) {
                printf(DIM "  (report not written yet)\n" OFF);
            }
        } else {
            printf(DIM "black box: no incidents recorded\n" OFF);
        }
        fflush(stdout);
        if (frames < 0 || i + 1 < frames) {
            usleep(500000);
        }
    }
    return 0;
}
