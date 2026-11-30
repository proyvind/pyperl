#ifndef __PERLMODULE_H
#define __PERLMODULE_H

/* Copyright 2000-2001 ActiveState
 */

#ifndef av_count
#define av_count(array) (av_len(array) + 1)
#endif

#ifndef newSVsv_nomg
static inline SV *
pyperl_copy_sv_nomg(pTHX_ SV *source)
{
    SV *copy = newSV(0);
    sv_setsv_flags(copy, source, SV_NOSTEAL);
    return copy;
}
#define newSVsv_nomg(value) pyperl_copy_sv_nomg(aTHX_ value)
#endif

#ifdef BOOT_FROM_PERL
void pyperl_start_python(pTHX);
#endif

void propagate_errsv(void);
PyObject *call_perl(PyObject *method, SV* obj, I32 gimme,
		    PyObject *args, PyObject *keywds);


#ifdef USE_ITHREADS
 #ifdef MULTI_PERL
   #define SET_CUR_PERL /* empty */
   extern PerlInterpreter* new_perl(void);
   extern void free_perl(PerlInterpreter*);
 #else /* MULTI_PERL */
   extern PerlInterpreter *main_perl;
   #define SET_CUR_PERL do { \
          PerlInterpreter *target = pyperl_guest_perl(); \
          if (!target) target = main_perl; \
          if (my_perl != target) { \
             my_perl = target; \
             PERL_SET_CONTEXT(my_perl); \
          } \
       } while (0)
   /* we should probably also restore old my_perl if it was not neither
    * NULL nor main_perl, but that can wait.
    */
 #endif /* MULTI_PERL */
#else /* USE_ITHREADS */
   #define SET_CUR_PERL /* empty */
#endif /* USE_ITHREADS */

#endif
