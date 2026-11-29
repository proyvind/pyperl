#ifndef PYPERL_TRY_PERLAPI_H
#define PYPERL_TRY_PERLAPI_H

SSize_t try_array_len(AV *av);
SV **try_av_fetch(AV *av, SSize_t index, I32 lvalue);
int try_SvGETMAGIC(SV *sv);
int try_SvSETMAGIC(SV *sv);

#endif
