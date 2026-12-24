#ifndef LAND_OWNERSHIP_API_H
#define LAND_OWNERSHIP_API_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define LO_API_VERSION 1u
#define LO_API_VERSION_2 2u
#define LO_API_VERSION_3 3u
#define LO_API_VERSION_4 4u
#define LO_API_VERSION_5 5u
#define LO_API_VERSION_6 6u
#define LO_API_VERSION_7 7u
#define LO_API_VERSION_8 8u
#define LO_API_VERSION_9 9u
#define LO_API_VERSION_10 10u
#define LO_API_VERSION_11 11u

typedef uint32_t LO_SaleFlags;
#define LO_SALE_FORCE_RESALE 0x1u

typedef enum LO_Result {
    LO_OK = 0, LO_UNAVAILABLE, LO_NOT_FOUND, LO_ALREADY_OWNED, LO_NOT_OWNED,
    LO_NOT_LISTED, LO_NO_VALUE, LO_INSUFFICIENT_FUNDS, LO_ALREADY_SET, LO_BALANCE_RANGE,
    LO_CONFLICT, LO_CASH_UNAVAILABLE, LO_PROFILE_SAVE_FAILED, LO_RESALE_DISABLED, LO_INVALID_FLAGS,
    LO_INVALID_ARGUMENT
} LO_Result;

typedef enum LO_SaleAvailability { LO_NEVER = 0, LO_OCCASIONALLY, LO_ALWAYS } LO_SaleAvailability;
typedef enum LO_Action { LO_BUY = 0, LO_SELL, LO_GRANT, LO_REVOKE } LO_Action;

typedef struct LO_Point { double x, z; } LO_Point;

typedef struct LO_Parcel {
    int32_t id;
    uint8_t starts_player_owned;
    uint8_t player_owned;
    uint8_t has_value;
    uint8_t listed;
    LO_SaleAvailability sale_availability;
    int64_t value;
    const LO_Point* boundary; /* Borrowed for the callback only. */
    uint32_t corner_count;
} LO_Parcel;

typedef struct LO_Quote {
    int64_t value;
    double current_balance;
    double resulting_balance;
} LO_Quote;

typedef struct LO_OwnershipChange {
    uintptr_t site;
    int32_t id;
    LO_Action action;
    uint8_t player_owned;
} LO_OwnershipChange;

typedef void (*LO_ParcelVisitor)(const LO_Parcel* parcel, void* user);
typedef void (*LO_OwnershipListener)(const LO_OwnershipChange* change, void* user);

typedef struct LO_Api {
    uint32_t version;
    uint32_t size;
    LO_Result (*enumerate)(uintptr_t site, LO_ParcelVisitor visit, void* user);
    LO_Result (*find_by_id)(uintptr_t site, int32_t id, LO_ParcelVisitor visit, void* user);
    LO_Result (*find_at)(uintptr_t site, LO_Point point, LO_ParcelVisitor visit, void* user);
    LO_Result (*quote)(uintptr_t site, int32_t id, LO_Action action, LO_Quote* quote);
    LO_Result (*buy)(uintptr_t site, int32_t id);
    LO_Result (*sell)(uintptr_t site, int32_t id);
    LO_Result (*set_owned)(uintptr_t site, int32_t id, uint8_t owned);
    uint64_t (*subscribe)(LO_OwnershipListener listener, void* user);
    void (*unsubscribe)(uint64_t subscription);
} LO_Api;

typedef struct LO_ApiV2 {
    LO_Api base; /* Version 2, size sizeof(LO_ApiV2). Base functions use the v1 rules. */
    LO_Result (*quote_sale)(uintptr_t site, int32_t id, LO_SaleFlags flags, LO_Quote* quote);
    LO_Result (*sell_with_flags)(uintptr_t site, int32_t id, LO_SaleFlags flags);
} LO_ApiV2;

typedef struct LO_ResalePermission {
    uint8_t allowed;       /* Effective permission for ordinary sales. */
    uint8_t has_override;  /* The player profile overrides the authored policy. */
} LO_ResalePermission;

typedef struct LO_ApiV3 {
    LO_ApiV2 base; /* base.base reports version 3 and size sizeof(LO_ApiV3). */
    LO_Result (*get_resale_permission)(uintptr_t site, int32_t id, LO_ResalePermission* permission);
    LO_Result (*set_resale_permission)(uintptr_t site, int32_t id, uint8_t allowed);
    LO_Result (*clear_resale_permission)(uintptr_t site, int32_t id);
} LO_ApiV3;

typedef struct LO_ApiV4 {
    LO_ApiV3 base; /* base.base.base reports version 4 and size sizeof(LO_ApiV4). */
    /* Visits authored parcels from a local site without entering a game session. */
    LO_Result (*enumerate_map_parcels)(const wchar_t* filename, const wchar_t* local_root,
                                     LO_ParcelVisitor visit, void* user);
    /* Replaces the live site's complete temporary ownership list. Empty clears it. */
    LO_Result (*replace_temporary_ownership)(uintptr_t site, const int32_t* ids, uint32_t count);
    LO_Result (*get_temporary_ownership)(uintptr_t site, int32_t id, uint8_t* owned);
} LO_ApiV4;

typedef enum LO_AccessStatus { LO_ACCESS_DENIED = 0, LO_ACCESS_GRANTED = 1 } LO_AccessStatus;
typedef enum LO_WorkShape { LO_WORK_RECTANGLE = 0, LO_WORK_CIRCLE = 1 } LO_WorkShape;

typedef struct LO_WorkArea {
    LO_WorkShape shape;
    LO_Point center;
    double width;       /* Full rectangle width in metres, or circle radius (zero for a point). */
    double depth;       /* Full rectangle depth in metres. */
    double yaw_degrees; /* Dirt Town heading for a rectangle. */
} LO_WorkArea;

typedef struct LO_ApiV5 {
    LO_ApiV4 base; /* base.base.base.base reports version 5 and size sizeof(LO_ApiV5). */
    /* Grants or revokes this source's access on one parcel. */
    LO_Result (*set_access)(uintptr_t site, const char* source, int32_t id, LO_AccessStatus status);
    /* Replaces this source's grants with the parcels intersecting its current work areas. */
    LO_Result (*replace_work_access)(uintptr_t site, const char* source, const LO_WorkArea* areas, uint32_t count);
    /* Effective access includes permanent ownership and grants from any source. */
    LO_Result (*get_access)(uintptr_t site, int32_t id, LO_AccessStatus* status);
} LO_ApiV5;

typedef struct LO_JobArea {
    int32_t mission;
    LO_WorkArea area;
    uint8_t terrain_work; /* Traversal and machine locations only grant access. */
} LO_JobArea;

typedef struct LO_JobRepair {
    int32_t parcel;
    LO_Point min;
    LO_Point max;
    double remove_m3;
    double refill_m3;
} LO_JobRepair;

typedef void (*LO_JobRepairVisitor)(const LO_JobRepair* repair, void* user);

typedef struct LO_ApiV6 {
    LO_ApiV5 base;
    /* Replaces Dynamic Missions' active jobs. Call on the site thread. */
    LO_Result (*replace_job_work)(uintptr_t site, const LO_JobArea* areas, uint32_t count);
    LO_Result (*needs_job_inspection)(uintptr_t site, int32_t mission, uint8_t* required);
    /* LO_OK passes. LO_CONFLICT reports the patches that need repair. Call on submission only. */
    LO_Result (*inspect_job)(uintptr_t site, int32_t mission, LO_JobRepairVisitor visit, void* user);
} LO_ApiV6;

typedef struct LO_ApiV7 {
    LO_ApiV6 base;
    /* Pass -1 to inspect and quote. Pass the displayed quote to approve payment.
       LO_CONFLICT returns a quote for confirmation. LO_OK allows the job to close.
       On LO_OK, penalty reports the amount actually charged, or zero. */
    LO_Result (*submit_job)(uintptr_t site, int32_t mission, int64_t accepted_penalty, int64_t* penalty,
                            LO_JobRepairVisitor visit, void* user);
} LO_ApiV7;

/* Prices the latest inspection. The repairs are borrowed for the callback.
   Return a nonnegative whole-dollar charge. */
typedef int64_t (*LO_JobPenaltyQuote)(const LO_JobRepair* repairs, uint32_t count,
                                     double volume_allowance_m3, void* user);

typedef struct LO_ApiV8 {
    LO_ApiV7 base;
    /* Same settlement as v7, using the caller's pricing policy for every inspection. */
    LO_Result (*submit_priced_job)(uintptr_t site, int32_t mission, int64_t accepted_penalty, int64_t* penalty,
                                   LO_JobRepairVisitor visit, void* visit_user, LO_JobPenaltyQuote price, void* price_user);
} LO_ApiV8;

typedef enum LO_JobSiteMode {
    LO_JOB_SITE_TRACKED, LO_JOB_SITE_READ_ONLY, LO_JOB_SITE_NO_PARCELS
} LO_JobSiteMode;

typedef struct LO_ApiV9 {
    LO_ApiV8 base;
    /* Queries the current thread's site. LO_UNAVAILABLE means a tracked site is not ready. */
    LO_Result (*job_site_mode)(uintptr_t site, LO_JobSiteMode* mode);
} LO_ApiV9;

typedef struct LO_ApiV10 {
    LO_ApiV9 base;
    /* Like v8, but dirty jobs require confirmation even when the amount due is zero. */
    LO_Result (*submit_confirmed_job)(uintptr_t site, int32_t mission, int64_t accepted_penalty, int64_t* penalty,
                                      LO_JobRepairVisitor visit, void* visit_user, LO_JobPenaltyQuote price, void* price_user);
} LO_ApiV10;

typedef void (*LO_PurchaseVisitor)(int32_t parcel_id, void* user);
typedef struct LO_ApiV11 {
    LO_ApiV10 base;
    /* Confirmed purchases in this playthrough, including sold parcels. Retry LO_UNAVAILABLE during load. */
    LO_Result (*visit_purchases)(uintptr_t site, LO_PurchaseVisitor visit, void* user);
} LO_ApiV11;

/* The result points to the start of the requested version's table. */
typedef const LO_Api* (*LO_GetApiFn)(uint32_t version);

#ifdef __cplusplus
}
#endif

#endif
