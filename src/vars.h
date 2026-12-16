/* vars.h - shell variables.
 *
 * Exported variables live in the process environment (so children inherit
 * them through execv). Unexported ("local") shell variables live in a
 * private table. Assigning to a name that is already exported updates the
 * environment, matching POSIX shells.
 */
#ifndef MYSHELL_VARS_H
#define MYSHELL_VARS_H

const char *var_get(const char *name);
void var_set(const char *name, const char *value); /* keeps export state */
int var_export(const char *name, const char *value); /* value may be NULL */
void var_unset(const char *name);
void vars_free(void);

#endif
