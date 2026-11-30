/* Operations that can invoke Perl magic need a Perl eval frame. */
#include "pycompat.h"
#include <EXTERN.h>
#include <perl.h>
#include <XSUB.h>

#include "lang_lock.h"
#include "thrd_ctx.h"
#include "perlmodule.h"
#include "try_perlapi.h"

typedef enum {
    ARRAY_LENGTH, ARRAY_FETCH, ARRAY_STORE, ARRAY_SPLICE,
    HASH_FETCH, HASH_STORE, HASH_EXISTS, HASH_DELETE, HASH_CLEAR, HASH_LENGTH, HASH_ENTRIES,
    SCALAR_FETCH, SCALAR_STORE, BLESS
} Operation;

typedef struct {
    Operation operation;
    SV *target;
    SV *key;
    SV *value;
    SSize_t index;
    SSize_t removed;
    SSize_t length;
    int found;
    HashProjection projection;
    SV *item;
} Request;

/* The current Perl temporary scope owns the snapshot. In the plain path,
   leave get-magic for a retry inside the protected Perl frame. */
AV *
pyperl_hash_snapshot(pTHX_ HV *hash, HashProjection projection, bool allow_magic)
{
    if (!allow_magic && SvMAGICAL((SV *)hash))
        return NULL;
    AV *entries = (AV *)sv_2mortal((SV *)newAV());
    HE *entry;
    hv_iterinit(hash);
    while ((entry = hv_iternext(hash))) {
        if (projection != HASH_VALUES) {
            SV *key = hv_iterkeysv(entry);
            if (!allow_magic && SvGMAGICAL(key))
                return NULL;
            av_push(entries, newSVsv(key));
        }
        if (projection != HASH_KEYS) {
            SV *value = hv_iterval(hash, entry);
            if (!allow_magic && value && SvGMAGICAL(value))
                return NULL;
            av_push(entries, value ? newSVsv(value) : newSV(0));
        }
    }
    return entries;
}

XS_INTERNAL(run_request)
{
    Request *request = CvXSUBANY(cv).any_ptr;
    SV *target = request->target;
    SV *value = request->value;
    SV *item = NULL;
    SV **slot;
    HE *entry;

    switch (request->operation) {
    case ARRAY_LENGTH:
        request->length = av_len((AV *)target) + 1;
        break;
    case ARRAY_FETCH:
        slot = av_fetch((AV *)target, request->index, 0);
        item = slot ? *slot : NULL;
        break;
    case ARRAY_STORE:
        slot = av_fetch((AV *)target, request->index, 1);
        if (!slot)
            croak("Cannot store Perl array item");
        sv_setsv_mg(*slot, value);
        break;
    case ARRAY_SPLICE: {
        dSP;
        AV *replacement = (AV *)value;
        PUSHMARK(SP);
        XPUSHs(sv_2mortal(newRV_inc(target)));
        XPUSHs(sv_2mortal(newSViv(request->index)));
        XPUSHs(sv_2mortal(newSViv(request->removed)));
        if (replacement) {
            SSize_t length = av_count(replacement);
            EXTEND(SP, length);
            for (SSize_t i = 0; i < length; i++)
                PUSHs(*av_fetch(replacement, i, 0));
        }
        PUTBACK;
        call_pv("Python::_pyperl_array_splice", G_VOID | G_DISCARD);
        break;
    }
    case HASH_FETCH:
        entry = hv_fetch_ent((HV *)target, request->key, 0, 0);
        item = entry ? HeVAL(entry) : NULL;
        break;
    case HASH_STORE:
        entry = hv_fetch_ent((HV *)target, request->key, 1, 0);
        if (!entry)
            croak("Cannot store Perl hash item");
        sv_setsv_mg(HeVAL(entry), value);
        break;
    case HASH_EXISTS:
        request->found = hv_exists_ent((HV *)target, request->key, 0);
        break;
    case HASH_DELETE:
        if (hv_exists_ent((HV *)target, request->key, 0)) {
            hv_delete_ent((HV *)target, request->key, G_DISCARD, 0);
            request->found = 1;
        }
        break;
    case HASH_CLEAR:
        hv_clear((HV *)target);
        break;
    case HASH_LENGTH:
        hv_iterinit((HV *)target);
        while (hv_iternext((HV *)target))
            request->length++;
        break;
    case HASH_ENTRIES:
        request->item = SvREFCNT_inc((SV *)pyperl_hash_snapshot(aTHX_ (HV *)target,
                                                                request->projection, true));
        break;
    case SCALAR_FETCH:
        item = target;
        break;
    case SCALAR_STORE:
        sv_setsv_mg(target, value);
        break;
    case BLESS:
        sv_bless(target, gv_stashsv(value, GV_ADD));
        break;
    }

    if (item) {
        SvGETMAGIC(item);
        request->item = newSVsv_nomg(item);
    }
}

static int
try_request(Request *request)
{
    dCTXP;
    dSP;
    CV *operation;
    int status = 0;

    PERL_PIN;
    ENTER;
    SAVETMPS;
    save_scalar(PL_errgv);
    operation = newXS(NULL, run_request, __FILE__);
    CvXSUBANY(operation).any_ptr = request;

    PUSHMARK(SP);
    PUTBACK;
    call_sv((SV *)operation, G_VOID | G_DISCARD | G_EVAL);
    if (SvROK(ERRSV) || SvTRUE(ERRSV)) {
        PYTHON_LOCK;
        propagate_errsv();
        PYTHON_UNLOCK;
        status = -1;
    }

    SvREFCNT_dec((SV *)operation);
    FREETMPS;
    LEAVE;
    PERL_UNPIN;
    return status;
}

SSize_t
try_array_len(AV *av)
{
    if (!SvMAGICAL((SV *)av))
        return av_len(av) + 1;
    Request request = {.operation = ARRAY_LENGTH, .target = (SV *)av};
    return try_request(&request) == 0 ? request.length : -1;
}

static int
fetch(Request *request, SV **item)
{
    int status = try_request(request);
    *item = request->item;
    return status;
}

int
try_array_fetch(AV *av, SSize_t index, SV **item)
{
    if (!SvMAGICAL((SV *)av)) {
        SV **slot = av_fetch(av, index, 0);
        if (!slot || !SvGMAGICAL(*slot)) {
            *item = slot ? SvREFCNT_inc(*slot) : NULL;
            return 0;
        }
    }
    Request request = {.operation = ARRAY_FETCH, .target = (SV *)av, .index = index};
    return fetch(&request, item);
}

int
try_array_store(AV *av, SSize_t index, SV *value)
{
    Request request = {
        .operation = ARRAY_STORE, .target = (SV *)av, .index = index, .value = value
    };
    return try_request(&request);
}

int
try_array_splice(AV *av, SSize_t start, SSize_t removed, AV *replacement)
{
    Request request = {
        .operation = ARRAY_SPLICE, .target = (SV *)av, .index = start,
        .removed = removed, .value = (SV *)replacement
    };
    return try_request(&request);
}

int
try_hash_entries(HV *hash, HashProjection projection, AV **items)
{
    Request request = {
        .operation = HASH_ENTRIES, .target = (SV *)hash, .projection = projection
    };
    int status = try_request(&request);
    *items = (AV *)request.item;
    return status;
}

SSize_t
try_hash_len(HV *hv)
{
    if (!SvTIED_mg((SV *)hv, PERL_MAGIC_tied))
        return HvUSEDKEYS(hv);
    Request request = {.operation = HASH_LENGTH, .target = (SV *)hv};
    return try_request(&request) == 0 ? request.length : -1;
}

int
try_hash_fetch(HV *hv, SV *key, SV **item)
{
    if (!SvMAGICAL((SV *)hv) && !SvREADONLY((SV *)hv)) {
        HE *entry = hv_fetch_ent(hv, key, 0, 0);
        if (!entry || !SvGMAGICAL(HeVAL(entry))) {
            *item = entry ? SvREFCNT_inc(HeVAL(entry)) : NULL;
            return 0;
        }
    }
    Request request = {.operation = HASH_FETCH, .target = (SV *)hv, .key = key};
    return fetch(&request, item);
}

int
try_hash_store(HV *hv, SV *key, SV *value)
{
    Request request = {
        .operation = HASH_STORE, .target = (SV *)hv, .key = key, .value = value
    };
    return try_request(&request);
}

int
try_hash_exists(HV *hv, SV *key)
{
    if (!SvMAGICAL((SV *)hv))
        return hv_exists_ent(hv, key, 0);
    Request request = {.operation = HASH_EXISTS, .target = (SV *)hv, .key = key};
    return try_request(&request) == 0 ? request.found : -1;
}

int
try_hash_delete(HV *hv, SV *key)
{
    Request request = {.operation = HASH_DELETE, .target = (SV *)hv, .key = key};
    return try_request(&request) == 0 ? request.found : -1;
}

int
try_hash_clear(HV *hv)
{
    Request request = {.operation = HASH_CLEAR, .target = (SV *)hv};
    return try_request(&request);
}

int
try_scalar_fetch(SV *value, SV **item)
{
    if (!SvGMAGICAL(value)) {
        *item = SvREFCNT_inc(value);
        return 0;
    }
    Request request = {.operation = SCALAR_FETCH, .target = value};
    return fetch(&request, item);
}

int
try_scalar_store(SV *target, SV *value)
{
    Request request = {.operation = SCALAR_STORE, .target = target, .value = value};
    return try_request(&request);
}

int
try_bless(SV *reference, SV *package)
{
    Request request = {.operation = BLESS, .target = reference, .value = package};
    return try_request(&request);
}
