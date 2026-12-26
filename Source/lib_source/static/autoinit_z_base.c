/*
 * Copyright (C) 1995-2017 Jean-loup Gailly and Mark Adler
 * For conditions of distribution and use, see copyright notice in zlib.h
 * Amiga z.library integration by amigazen project
 *
 * autoinit_z_base.c - ZBase, lazy OpenLibrary for stubs.  The first stub call
 * opens the library and atexit() closes it.  SAS/C and AC run no _INIT/_EXIT
 * functions; they are for compilers that do.
 */

#define __USE_SYSBASE

#include <exec/types.h>
#include <proto/exec.h>
#include <stdlib.h>

#ifndef __NOLIBBASE__
struct Library *ZBase = NULL;
#endif

static struct Library *ZBaseAuto;

void _EXIT_5_ZBase(void);

int z_stub_ensure_open(void)
{
    if (ZBase != NULL) {
        return 1;
    }
    ZBaseAuto = OpenLibrary((STRPTR)"z.library", 2);
    ZBase = ZBaseAuto;
    if (ZBase != NULL && atexit(_EXIT_5_ZBase) != 0) {
        _EXIT_5_ZBase();
    }
    return (ZBase != NULL);
}

void _INIT_5_ZBase(void)
{
    (void)z_stub_ensure_open();
}

void _EXIT_5_ZBase(void)
{
    if (ZBaseAuto != NULL) {
        CloseLibrary(ZBaseAuto);
        ZBaseAuto = NULL;
        ZBase = NULL;
    }
}
