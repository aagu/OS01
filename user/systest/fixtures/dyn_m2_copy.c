/* Compiled with -fPIE -fdirect-access-external-data so lld emits R_*_COPY for m2_copy_var. */
extern int m2_copy_var;

int m2_read_copy_var(void)
{
    return m2_copy_var;
}

void m2_write_copy_var(int v)
{
    m2_copy_var = v;
}

int *m2_addr_copy_var(void)
{
    return &m2_copy_var;
}
