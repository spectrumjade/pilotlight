/*
 * CPU load in the log, for measuring performance: see pl_cpustat.c.
 */
#pragma once

/* Starts the logger in builds with FreeRTOS run-time statistics; does
 * nothing otherwise. */
void pl_cpustat_start(void);
