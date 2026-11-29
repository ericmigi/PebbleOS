/* SPDX-License-Identifier: Apache-2.0 */

/* Keep the upstream core unchanged and charge its working memory to the app. */
#define malloc  app_malloc
#define calloc  app_calloc
#define realloc app_realloc
#define free    app_free
#include "gb_emulator.c"
