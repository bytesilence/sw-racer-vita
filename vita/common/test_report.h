#ifndef VITA_TEST_REPORT_H
#define VITA_TEST_REPORT_H

#include <stdbool.h>
#include <stdio.h>

typedef struct {
    FILE *file;
    char path[128];
    int previous_clocks[4];
} VitaTestReport;

extern bool open_vita_test_report_internal;  // not on uma0:, even if it is there
void open_vita_test_report(VitaTestReport *report);
void open_vita_test_report_buffered(VitaTestReport *report, char *buffer, size_t size);
bool finish_vita_test_report(VitaTestReport *report);

#endif
