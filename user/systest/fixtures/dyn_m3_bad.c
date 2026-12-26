/* DYNLINK-M3 fixture: DSO with an unresolved symbol to test dlopen rollback. */

extern int m3_nonexistent_sym(void);

int m3_bad_fn(void)
{
    return m3_nonexistent_sym();
}
