/* DYNLINK-M3 fixture: RTLD_GLOBAL plugin providing base symbol for RTLD_NEXT. */

int m3_global_fn(void)
{
    return 42;
}

int m3_chain_fn(void)
{
    return 100;
}
