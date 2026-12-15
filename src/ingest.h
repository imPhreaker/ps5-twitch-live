#ifndef PTL_INGEST_H
#define PTL_INGEST_H

#include "control.h"

/* Fetches and measures the Twitch ingest servers (a few seconds). Returns count or -1. */
int ingest_list(ptl_ingest_t *out, int max);

#endif
