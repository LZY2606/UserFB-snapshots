#include "../tests/sp_switch_cases.c"

int task_check(int value, const char *expr, const char *file, int line)
{
    if (!value) fprintf(stderr, "CHKFAIL %s:%d %s\n", file, line, expr);
    return value;
}

int main(void)
{
    int rc = case_poc_type0_sp();
    printf("poc0 rc=%d\n", rc);
    return rc;
}
