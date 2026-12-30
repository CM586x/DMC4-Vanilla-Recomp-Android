// Tables the win32 translator writes (gen/tables.c).
#pragma once
#include "cpu32.h"
typedef struct { uint32_t addr; gfn fn; } GFunc;
typedef struct { uint32_t slot; const char *name; gfn fn; } GImport;   // IAT slot, "dll!name", shim
typedef struct { const char *name; uint32_t va, vsize, foff, fsize, flags; } GSection;
#ifdef RE1_DUAL_ENGINE
typedef struct {
    const GFunc *funcs;
    int nfuncs;
    const GImport *imports;
    int nimports;
    const GSection *sections;
    int nsections;
    uint32_t image_base, image_size, entry;
} Re1EngineTables;
extern const GFunc *rt_gfuncs;       extern int rt_ngfuncs;
extern const GImport *rt_gimports;   extern int rt_ngimports;
extern const GSection *rt_gsections; extern int rt_ngsections;
extern uint32_t rt_gimage_base, rt_gimage_size, rt_gentry;
void rt_bind_engine_tables(const Re1EngineTables *t);
#define gfuncs      rt_gfuncs
#define ngfuncs     rt_ngfuncs
#define gimports    rt_gimports
#define ngimports   rt_ngimports
#define gsections   rt_gsections
#define ngsections  rt_ngsections
#define gimage_base rt_gimage_base
#define gimage_size rt_gimage_size
#define gentry      rt_gentry
#else
extern const GFunc gfuncs[]; extern const int ngfuncs;
extern const GImport gimports[]; extern const int ngimports;
extern const GSection gsections[]; extern const int ngsections;
extern const uint32_t gimage_base, gimage_size, gentry;
#endif
