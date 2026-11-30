#ifndef PYPERL_TRY_PERLAPI_H
#define PYPERL_TRY_PERLAPI_H

SSize_t try_array_len(AV *av);
int try_array_fetch(AV *av, SSize_t index, SV **item);
int try_array_store(AV *av, SSize_t index, SV *value);
int try_array_splice(AV *av, SSize_t start, SSize_t removed, AV *replacement);
typedef enum { HASH_KEYS, HASH_VALUES, HASH_ITEMS } HashProjection;

AV *pyperl_hash_snapshot(pTHX_ HV *hv, HashProjection projection, bool allow_magic);
int try_hash_entries(HV *hv, HashProjection projection, AV **items);
SSize_t try_hash_len(HV *hv);
int try_hash_fetch(HV *hv, SV *key, SV **item);
int try_hash_store(HV *hv, SV *key, SV *value);
int try_hash_exists(HV *hv, SV *key);
int try_hash_delete(HV *hv, SV *key);
int try_hash_clear(HV *hv);
int try_scalar_fetch(SV *value, SV **item);
int try_scalar_store(SV *target, SV *value);
int try_bless(SV *reference, SV *package);

#endif
