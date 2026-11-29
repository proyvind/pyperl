/* Run operations that may invoke Perl magic under a Perl eval frame. */
#include <EXTERN.h>
#include <perl.h>
#include <XSUB.h>
#include <Python.h>

#include "lang_lock.h"
#include "thrd_ctx.h"
#include "perlmodule.h"
#include "try_perlapi.h"

typedef enum {
    ARRAY_LENGTH,
    ARRAY_FETCH,
    GET_MAGIC,
    SET_MAGIC
} Operation;

typedef struct {
    Operation operation;
    SV *value;
    SSize_t index;
    I32 lvalue;
    SSize_t length;
    SV **item;
} Request;

static XS(run_request)
{
    Request *request = CvXSUBANY(cv).any_ptr;

    switch (request->operation) {
    case ARRAY_LENGTH:
        request->length = av_len((AV *)request->value) + 1;
        break;
    case ARRAY_FETCH:
        request->item = av_fetch((AV *)request->value, request->index,
                                 request->lvalue);
        break;
    case GET_MAGIC:
        SvGETMAGIC(request->value);
        break;
    case SET_MAGIC:
        SvSETMAGIC(request->value);
        break;
    }
}

static int
try_request(Request *request)
{
    dCTXP;
    dSP;
    CV *operation;
    int status = 0;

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
    return status;
}

SSize_t
try_array_len(AV *av)
{
    Request request = {.operation = ARRAY_LENGTH, .value = (SV *)av};
    return try_request(&request) == 0 ? request.length : -1;
}

SV **
try_av_fetch(AV *av, SSize_t index, I32 lvalue)
{
    Request request = {
        .operation = ARRAY_FETCH, .value = (SV *)av,
        .index = index, .lvalue = lvalue
    };
    return try_request(&request) == 0 ? request.item : NULL;
}

int
try_SvGETMAGIC(SV *sv)
{
    Request request = {.operation = GET_MAGIC, .value = sv};
    return try_request(&request);
}

int
try_SvSETMAGIC(SV *sv)
{
    Request request = {.operation = SET_MAGIC, .value = sv};
    return try_request(&request);
}
