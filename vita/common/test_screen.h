#ifndef VITA_TEST_SCREEN_H
#define VITA_TEST_SCREEN_H

typedef enum {
    TEST_FAILED,
    TEST_REPORT_FAILED,
    TEST_PASSED,
} VitaTestStatus;

int run_vita_test(VitaTestStatus (*run_and_report)(void));

#endif
